#include "tuff/world/storage/world_compat.hpp"

#include "tuff/core/json.hpp"
#include "tuff/core/nbt.hpp"
#include "tuff/world/chunk/data_fixer.hpp"
#include "tuff/world/chunk/region.hpp"
#include "tuff/world/level/dimension.hpp"
#include "tuff/world/entity/entity_codec.hpp"
#include "tuff/world/entity/entity_base.hpp"
#include "tuff/world/level/world.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <map>
#include <memory>
#include <span>
#include <set>
#include <sstream>

namespace tuff::storage {
namespace {

constexpr std::size_t kDefaultSampleChunksPerDimension = 64;
constexpr std::size_t kMaxNbtReadBytes = 64u << 20;

std::optional<nbt::RootTag> tryReadNbtFile(const std::filesystem::path &path,
                                           std::string *outErr = nullptr) {
  std::error_code ec;
  if (!std::filesystem::is_regular_file(path, ec) || ec) {
    if (outErr)
      *outErr = "file does not exist";
    return std::nullopt;
  }
  const auto fsize = std::filesystem::file_size(path, ec);
  if (ec || fsize == 0 || fsize > kMaxNbtReadBytes) {
    if (outErr)
      *outErr = ec ? ec.message() : "empty or oversized file";
    return std::nullopt;
  }
  std::ifstream in(path, std::ios::binary);
  if (!in) {
    if (outErr)
      *outErr = "failed to open file";
    return std::nullopt;
  }
  std::vector<std::uint8_t> bytes(static_cast<std::size_t>(fsize));
  if (!in.read(reinterpret_cast<char *>(bytes.data()),
               static_cast<std::streamsize>(bytes.size()))) {
    if (outErr)
      *outErr = "failed to read file";
    return std::nullopt;
  }
  try {
    const bool gzip =
        bytes.size() >= 2 && bytes[0] == 0x1f && bytes[1] == 0x8b;
    const auto payload = gzip ? nbt::decompress(bytes, 31) : bytes;
    return nbt::parseRoot(payload);
  } catch (const std::exception &ex) {
    if (outErr)
      *outErr = ex.what();
    return std::nullopt;
  }
}

bool isBuiltinModeledDimensionId(std::string_view dimId) noexcept {
  return dimId == "minecraft:overworld" || dimId == "minecraft:the_nether" ||
         dimId == "minecraft:the_end";
}

bool isBuiltinDimensionTypeId(std::string_view typeId) noexcept {
  return typeId == "minecraft:overworld" ||
         typeId == "minecraft:overworld_caves" ||
         typeId == "minecraft:the_nether" || typeId == "minecraft:the_end";
}

bool isModeledGeneratorTag(const nbt::Tag &genTag) {
  if (!genTag.isCompound())
    return false;
  const nbt::Tag *typeTag = genTag.get("type");
  if (!typeTag || !typeTag->isString() || typeTag->asStringView().empty())
    return false;
  std::string genType;
  try {
    genType = normalizeDimensionId(typeTag->asStringView());
  } catch (const std::exception &) {
    return false;
  }
  if (genType == "minecraft:flat" || genType == "minecraft:debug")
    return true;
  if (genType != "minecraft:noise")
    return false;
  if (const nbt::Tag *bsTag = genTag.get("biome_source")) {
    if (!bsTag->isCompound())
      return false;
    const nbt::Tag *bsType = bsTag->get("type");
    if (!bsType || !bsType->isString() || bsType->asStringView().empty())
      return false;
    try {
      const std::string normalizedBs = normalizeDimensionId(bsType->asStringView());
      return normalizedBs == "minecraft:fixed" ||
             normalizedBs == "minecraft:checkerboard" ||
             normalizedBs == "minecraft:multi_noise" ||
             normalizedBs == "minecraft:the_end";
    } catch (const std::exception &) {
      return false;
    }
  }
  return true;
}

bool hasUnsupportedDatapackContent(const std::filesystem::path &packRoot) {
  std::error_code ec;
  const auto dataDir = packRoot / "data";
  if (!std::filesystem::is_directory(dataDir, ec) || ec)
    return false;
  for (const auto &nsEntry : std::filesystem::directory_iterator(dataDir, ec)) {
    if (ec)
      break;
    if (!nsEntry.is_directory(ec))
      continue;
    for (std::string_view unsupportedSub :
         {"dimension", "dimension_type", "worldgen", "function", "functions"}) {
      const auto sub = nsEntry.path() / unsupportedSub;
      if (std::filesystem::exists(sub, ec) && !ec)
        return true;
    }
  }
  return false;
}

bool parseRegionCoordsFromName(std::string_view filename,
                               int &outRx,
                               int &outRz) {
  if (!filename.starts_with("r.") || !filename.ends_with(".mca"))
    return false;
  const std::string_view body =
      filename.substr(2, filename.size() - 6);
  const std::size_t dot = body.find('.');
  if (dot == std::string_view::npos || dot == 0 || dot + 1 >= body.size())
    return false;
  const std::string sx(body.substr(0, dot));
  const std::string sz(body.substr(dot + 1));
  auto parseSignedInt = [](const std::string &s, int &val) -> bool {
    if (s.empty())
      return false;
    char *endPtr = nullptr;
    const long v = std::strtol(s.c_str(), &endPtr, 10);
    if (endPtr != s.c_str() + s.size())
      return false;
    val = static_cast<int>(v);
    return true;
  };
  return parseSignedInt(sx, outRx) && parseSignedInt(sz, outRz);
}

std::uint32_t be32(const std::uint8_t *p) noexcept {
  return (static_cast<std::uint32_t>(p[0]) << 24) |
         (static_cast<std::uint32_t>(p[1]) << 16) |
         (static_cast<std::uint32_t>(p[2]) << 8) |
         static_cast<std::uint32_t>(p[3]);
}

// Match the two stages used by the chunk worker and installLoaded. A scratch
// world is needed only for general entities and is never ticked or saved.
std::string checkStoredEntities(std::span<const std::uint8_t> bytes, int cx,
                                int cz, std::unique_ptr<World> &scratch) {
  auto decoded = entity_codec::decodeEntityChunk(bytes);
  if (decoded.status != entity_codec::DecodeStatus::Ok)
    return decoded.detail.empty() ? "entity decode failed" : decoded.detail;
  if (decoded.chunkX != cx || decoded.chunkZ != cz)
    return "entity chunk Position does not match slot";
  std::set<entity_codec::EntityUuid> seen;
  for (const auto &record : decoded.records) {
    const auto *general =
        std::get_if<entity_codec::GeneralEntityData>(&record.payload);
    if (!general) {
      if (!seen.insert(entity_codec::recordUuid(record)).second)
        return "duplicate entity UUID";
      continue;
    }
    if (!scratch)
      scratch = std::make_unique<World>();
    auto tree = entity_codec::decodeStoredEntity(*scratch, general->tag);
    if (tree.status != entity_codec::DecodeStatus::Ok || !tree.entity)
      return general->tag.get("id")->asString() + ": " + tree.detail;
    for (const auto &node : tree.entities) {
      if (node->uuid == entity_codec::EntityUuid{} ||
          !seen.insert(node->uuid).second)
        return "duplicate or zero entity UUID in " + node->typeName();
    }
  }
  return {};
}

enum class RegionKind { Terrain, Entities };

void scanRegionDirectory(const std::filesystem::path &regDir,
                         bool fullScan,
                         DimensionCompatInfo &dimInfo,
                         WorldCompatReport &report,
                         bool &needsUpgrade,
                         bool &mustRefuse,
                         RegionKind kind = RegionKind::Terrain) {
  const bool entities = kind == RegionKind::Entities;
  std::unique_ptr<World> scratch;
  std::size_t entityChunks = 0;
  auto &sampled = entities ? entityChunks : dimInfo.sampledChunks;
  std::error_code ec;
  if (!std::filesystem::is_directory(regDir, ec) || ec)
    return;

  struct McaEntry {
    std::filesystem::path path;
    int rx = 0;
    int rz = 0;
  };
  std::vector<McaEntry> mcas;
  for (const auto &entry : std::filesystem::directory_iterator(regDir, ec)) {
    if (ec)
      break;
    if (!entry.is_regular_file(ec) || ec)
      continue;
    int rx = 0;
    int rz = 0;
    if (parseRegionCoordsFromName(entry.path().filename().string(), rx, rz)) {
      mcas.push_back(McaEntry{entry.path(), rx, rz});
    }
  }
  std::sort(mcas.begin(), mcas.end(), [](const McaEntry &a, const McaEntry &b) {
    if (a.rx != b.rx)
      return a.rx < b.rx;
    return a.rz < b.rz;
  });

  if (!entities) {
    dimInfo.regionFiles += mcas.size();
    report.totalRegionFiles += mcas.size();
  }

  const std::size_t cap =
      fullScan ? std::numeric_limits<std::size_t>::max()
               : kDefaultSampleChunksPerDimension;

  for (const auto &mca : mcas) {
    if (sampled >= cap)
      break;
    std::ifstream in(mca.path, std::ios::binary);
    if (!in) {
      ++report.corruptChunks;
      mustRefuse = true;
      report.reasons.push_back("failed to open region file: " +
                               mca.path.generic_string());
      report.evidencePaths.push_back(mca.path.generic_string());
      continue;
    }
    std::array<std::uint8_t, 4096> locations{};
    if (!in.read(reinterpret_cast<char *>(locations.data()),
                 static_cast<std::streamsize>(locations.size()))) {
      // Empty 0-byte .mca files can exist before chunks are written.
      const auto fsize = std::filesystem::file_size(mca.path, ec);
      if (!ec && fsize == 0)
        continue;
      ++report.corruptChunks;
      mustRefuse = true;
      report.reasons.push_back("truncated region header in: " +
                               mca.path.generic_string());
      report.evidencePaths.push_back(mca.path.generic_string());
      continue;
    }
    in.close();

    for (std::size_t slot = 0; slot < 1024; ++slot) {
      if (sampled >= cap)
        break;
      const std::uint32_t loc = be32(locations.data() + slot * 4);
      if (loc == 0)
        continue;
      const int localX = static_cast<int>(slot % 32);
      const int localZ = static_cast<int>(slot / 32);
      const int cx = mca.rx * 32 + localX;
      const int cz = mca.rz * 32 + localZ;

      const auto rr = region::readChunkNbt(regDir, cx, cz);
      if (rr.status == region::ReadStatus::Missing)
        continue;
      if (rr.status != region::ReadStatus::Found) {
        ++report.corruptChunks;
        mustRefuse = true;
        report.reasons.push_back("corrupt or unsupported chunk (" +
                                 std::to_string(cx) + "," + std::to_string(cz) +
                                 ") in " + mca.path.generic_string() + ": " +
                                 rr.detail);
        report.evidencePaths.push_back(mca.path.generic_string());
        continue;
      }

      if (entities) {
        ++sampled;
        ++report.sampledEntityChunks;
        std::string error;
        try {
          error = checkStoredEntities(rr.nbt, cx, cz, scratch);
        } catch (const std::exception &ex) {
          error = ex.what();
        }
        if (!error.empty()) {
          mustRefuse = true;
          report.reasons.push_back("cannot load entity chunk (" +
                                   std::to_string(cx) + "," + std::to_string(cz) +
                                   ") in " + mca.path.generic_string() + ": " + error);
          report.evidencePaths.push_back(mca.path.generic_string());
        }
        continue;
      }

      std::optional<std::int32_t> chunkDv;
      try {
        const auto chunkRoot = nbt::parseRoot(rr.nbt);
        chunkDv = DataFixer::extractDataVersion(chunkRoot.value, FixDomain::Chunk);
      } catch (const std::exception &ex) {
        ++report.corruptChunks;
        mustRefuse = true;
        report.reasons.push_back("corrupt chunk NBT (" + std::to_string(cx) +
                                 "," + std::to_string(cz) + "): " + ex.what());
        report.evidencePaths.push_back(mca.path.generic_string());
        continue;
      }

      ++dimInfo.sampledChunks;
      ++report.sampledChunks;

      if (!chunkDv.has_value()) {
        ++report.corruptChunks;
        mustRefuse = true;
        report.reasons.push_back("chunk (" + std::to_string(cx) + "," +
                                 std::to_string(cz) +
                                 ") is missing DataVersion");
        report.evidencePaths.push_back(mca.path.generic_string());
        continue;
      }

      const std::int32_t dv = *chunkDv;
      dimInfo.chunkDvMin = dimInfo.chunkDvMin
                               ? std::min(*dimInfo.chunkDvMin, dv)
                               : dv;
      dimInfo.chunkDvMax = dimInfo.chunkDvMax
                               ? std::max(*dimInfo.chunkDvMax, dv)
                               : dv;
      report.chunkDvMin = report.chunkDvMin
                              ? std::min(*report.chunkDvMin, dv)
                              : dv;
      report.chunkDvMax = report.chunkDvMax
                              ? std::max(*report.chunkDvMax, dv)
                              : dv;

      if (dv > kCurrentWorldDataVersion) {
        mustRefuse = true;
        report.reasons.push_back("chunk (" + std::to_string(cx) + "," +
                                 std::to_string(cz) + ") has future DataVersion " +
                                 std::to_string(dv) + " > " +
                                 std::to_string(kCurrentWorldDataVersion));
        report.evidencePaths.push_back(mca.path.generic_string());
      } else if (dv < kMinSupportedDataVersion) {
        mustRefuse = true;
        report.reasons.push_back("chunk (" + std::to_string(cx) + "," +
                                 std::to_string(cz) + ") has DataVersion " +
                                 std::to_string(dv) +
                                 " below DataFixer minimum " +
                                 std::to_string(kMinSupportedDataVersion));
        report.evidencePaths.push_back(mca.path.generic_string());
      } else if (dv < kCurrentWorldDataVersion) {
        needsUpgrade = true;
      }
    }
  }
}

std::uint64_t estimateDirectoryBytes(const std::filesystem::path &root) {
  std::uint64_t total = 0;
  std::error_code ec;
  if (!std::filesystem::is_directory(root, ec) || ec)
    return 0;
  for (const auto &entry :
       std::filesystem::recursive_directory_iterator(
           root, std::filesystem::directory_options::skip_permission_denied, ec)) {
    if (ec)
      break;
    if (entry.is_regular_file(ec) && !ec) {
      const auto sz = entry.file_size(ec);
      if (!ec)
        total += sz;
    }
  }
  return total;
}

void addUnique(std::vector<std::string> &vec, std::string val) {
  if (std::find(vec.begin(), vec.end(), val) == vec.end())
    vec.push_back(std::move(val));
}

std::filesystem::path chooseCorruptedLevelDatPath(
    const std::filesystem::path &worldRoot) {
  const auto now = std::chrono::system_clock::now();
  const std::time_t t = std::chrono::system_clock::to_time_t(now);
  std::tm tmBuf{};
#if defined(_WIN32)
  localtime_s(&tmBuf, &t);
#else
  localtime_r(&t, &tmBuf);
#endif
  std::ostringstream oss;
  oss << "level.dat_corrupted_" << std::put_time(&tmBuf, "%Y-%m-%d_%H-%M-%S");
  const std::string base = oss.str();
  std::error_code ec;
  std::filesystem::path candidate = worldRoot / base;
  if (!std::filesystem::exists(candidate, ec) && !ec)
    return candidate;
  for (int suffix = 1; suffix < 10000; ++suffix) {
    candidate = worldRoot / (base + "_" + std::to_string(suffix));
    ec.clear();
    if (!std::filesystem::exists(candidate, ec) && !ec)
      return candidate;
  }
  return worldRoot / (base + "_overflow");
}

} // namespace

bool restoreLevelDataFromOld(const WorldLayout &layout,
                             std::string *outError) {
  const auto oldPath = layout.levelDatOld();
  const auto mainPath = layout.levelDat();
  std::error_code ec;
  if (!std::filesystem::is_regular_file(oldPath, ec) || ec) {
    if (outError)
      *outError = "level.dat_old does not exist";
    return false;
  }
  const auto fsize = std::filesystem::file_size(oldPath, ec);
  if (ec || fsize == 0 || fsize > kMaxNbtReadBytes) {
    if (outError)
      *outError = ec ? ec.message() : "level.dat_old is empty or oversized";
    return false;
  }
  std::ifstream in(oldPath, std::ios::binary);
  if (!in) {
    if (outError)
      *outError = "failed to open level.dat_old";
    return false;
  }
  std::vector<std::uint8_t> bytes(static_cast<std::size_t>(fsize));
  if (!in.read(reinterpret_cast<char *>(bytes.data()),
               static_cast<std::streamsize>(bytes.size()))) {
    if (outError)
      *outError = "failed to read level.dat_old";
    return false;
  }
  in.close();

  // Create exclusive temp file in world root before touching existing level.dat.
  static std::atomic<std::uint64_t> serial{0};
  const auto parent = mainPath.parent_path();
  std::filesystem::path tempPath;
  for (int attempt = 0; attempt < 100; ++attempt) {
    const auto seq = serial.fetch_add(1);
    const auto stamp = static_cast<std::uint64_t>(
        std::chrono::steady_clock::now().time_since_epoch().count());
    const auto candidate =
        parent / ("level.dat.restore.tmp." + std::to_string(seq) + "." +
                  std::to_string(stamp));
    std::FILE *out = std::fopen(candidate.string().c_str(), "wbx");
    if (!out) {
      if (errno == EEXIST)
        continue;
      if (outError)
        *outError = "failed to create temp file for level.dat restore";
      return false;
    }
    const std::size_t written =
        std::fwrite(bytes.data(), 1, bytes.size(), out);
    const bool flushed = std::fflush(out) == 0;
    const bool closed = std::fclose(out) == 0;
    if (written != bytes.size() || !flushed || !closed) {
      std::error_code ignored;
      std::filesystem::remove(candidate, ignored);
      if (outError)
        *outError = "failed to write temp file for level.dat restore";
      return false;
    }
    tempPath = candidate;
    break;
  }
  if (tempPath.empty()) {
    if (outError)
      *outError = "failed to allocate exclusive temp file for level.dat restore";
    return false;
  }

  auto cleanupTemp = [&]() {
    if (!tempPath.empty()) {
      std::error_code ignored;
      std::filesystem::remove(tempPath, ignored);
    }
  };

  // Move any existing corrupt level.dat aside to level.dat_corrupted_<timestamp>.
  ec.clear();
  if (std::filesystem::exists(mainPath, ec) && !ec) {
    const auto corruptedPath = chooseCorruptedLevelDatPath(parent);
    std::filesystem::rename(mainPath, corruptedPath, ec);
    if (ec) {
      cleanupTemp();
      if (outError)
        *outError = "failed moving corrupt level.dat aside: " + ec.message();
      return false;
    }
  }

  ec.clear();
  std::filesystem::rename(tempPath, mainPath, ec);
  if (ec) {
    cleanupTemp();
    if (outError)
      *outError = "failed installing restored level.dat: " + ec.message();
    return false;
  }
  return true;
}

LevelDatReadResult readLevelDatWithFallback(const WorldLayout &layout,
                                            bool restorePrimaryFromBackup) {
  LevelDatReadResult result;
  result.usedPath = layout.levelDat();

  auto mainRoot = tryReadNbtFile(layout.levelDat(), &result.primaryError);
  if (mainRoot.has_value() && !mainRoot->value.isCompound()) {
    result.primaryError = "root tag is not a compound";
    mainRoot.reset();
  }
  if (mainRoot.has_value()) {
    result.root = std::move(mainRoot);
    return result;
  }

  auto oldRoot = tryReadNbtFile(layout.levelDatOld(), &result.fallbackError);
  if (oldRoot.has_value() && !oldRoot->value.isCompound()) {
    result.fallbackError = "root tag is not a compound";
    oldRoot.reset();
  }
  if (!oldRoot.has_value()) {
    return result;
  }

  result.root = std::move(oldRoot);
  result.usedFallback = true;
  result.usedPath = layout.levelDatOld();

  if (restorePrimaryFromBackup) {
    std::string restoreErr;
    if (restoreLevelDataFromOld(layout, &restoreErr)) {
      result.restoredPrimary = true;
    } else {
      std::cerr << "Warning: fell back to " << layout.levelDatOld()
                << " but could not restore " << layout.levelDat() << ": "
                << restoreErr << '\n';
    }
  }
  return result;
}

std::string_view compatTierName(CompatTier tier) noexcept {
  switch (tier) {
  case CompatTier::A_ReadWrite:
    return "A_ReadWrite";
  case CompatTier::B_ReadOnly:
    return "B_ReadOnly";
  case CompatTier::C_NeedsUpgrade:
    return "C_NeedsUpgrade";
  case CompatTier::D_Refuse:
    return "D_Refuse";
  }
  return "D_Refuse";
}

std::string_view accessIntentName(AccessIntent intent) noexcept {
  switch (intent) {
  case AccessIntent::ReadWrite:
    return "read-write";
  case AccessIntent::ReadOnly:
    return "read-only";
  case AccessIntent::CheckOnly:
    return "check-only";
  }
  return "read-write";
}

std::string WorldCompatReport::formatText() const {
  std::ostringstream oss;
  oss << "World compat: " << compatTierName(tier) << " (exit " << exitCode()
      << ") | intent " << accessIntentName(intent) << " | layout "
      << layoutKindName(layoutKind);
  if (dataVersion.has_value())
    oss << " | DV " << *dataVersion;
  if (levelVersion.has_value())
    oss << " | version " << *levelVersion;
  if (chunkDvMin.has_value() && chunkDvMax.has_value()) {
    oss << " | chunk DV " << *chunkDvMin;
    if (*chunkDvMax != *chunkDvMin)
      oss << ".." << *chunkDvMax;
  }
  oss << " | sampled " << sampledChunks << " chunks (" << totalRegionFiles
      << " regions) | entity chunks checked " << sampledEntityChunks;
  if (usedLevelDatOld)
    oss << " | restored-from-level.dat_old";
  if (!dimensions.empty()) {
    std::size_t modeledCount = 0;
    for (const auto &d : dimensions) {
      if (d.modeled)
        ++modeledCount;
    }
    oss << " | dims " << modeledCount << "/" << dimensions.size() << " modeled";
  }
  if (!reasons.empty()) {
    oss << "\nReasons:";
    for (const auto &r : reasons)
      oss << "\n  - " << r;
  }
  if (!warnings.empty()) {
    oss << "\nWarnings:";
    for (const auto &w : warnings)
      oss << "\n  - " << w;
  }
  if (!evidencePaths.empty()) {
    oss << "\nEvidence:";
    for (const auto &p : evidencePaths)
      oss << "\n  - " << p;
  }
  return oss.str();
}

std::string WorldCompatReport::formatJson() const {
  JsonMutDoc doc;
  JsonMutVal root = doc.makeObject();
  root.putString("tier", compatTierName(tier));
  root.putInt("exit_code", exitCode());
  root.putString("intent", accessIntentName(intent));
  root.putString("layout_kind", layoutKindName(layoutKind));
  root.putBool("has_level_dat", hasLevelDat);
  root.putBool("used_level_dat_old", usedLevelDatOld);
  if (levelVersion.has_value()) {
    root.putInt("level_version", *levelVersion);
  } else {
    root.putNull("level_version");
  }
  if (dataVersion.has_value()) {
    root.putInt("data_version", *dataVersion);
  } else {
    root.putNull("data_version");
  }
  if (chunkDvMin.has_value()) {
    root.putInt("chunk_dv_min", *chunkDvMin);
  } else {
    root.putNull("chunk_dv_min");
  }
  if (chunkDvMax.has_value()) {
    root.putInt("chunk_dv_max", *chunkDvMax);
  } else {
    root.putNull("chunk_dv_max");
  }
  root.putInt("sampled_chunks", static_cast<std::int64_t>(sampledChunks));
  root.putInt("sampled_entity_chunks", static_cast<std::int64_t>(sampledEntityChunks));
  root.putInt("total_region_files",
              static_cast<std::int64_t>(totalRegionFiles));
  root.putInt("corrupt_chunks", static_cast<std::int64_t>(corruptChunks));
  root.putBool("lock_conflict", lockConflict);
  root.putBool("assets_valid", assetsValid);
  root.putBool("disk_space_sufficient", diskSpaceSufficient);

  JsonMutVal dimsArr = doc.makeArray();
  for (const auto &d : dimensions) {
    JsonMutVal obj = doc.makeObject();
    obj.putString("id", d.id);
    obj.putString("type_id", d.typeId);
    obj.putBool("modeled", d.modeled);
    obj.putInt("region_files", static_cast<std::int64_t>(d.regionFiles));
    obj.putInt("sampled_chunks", static_cast<std::int64_t>(d.sampledChunks));
    if (d.chunkDvMin.has_value())
      obj.putInt("chunk_dv_min", *d.chunkDvMin);
    if (d.chunkDvMax.has_value())
      obj.putInt("chunk_dv_max", *d.chunkDvMax);
    dimsArr.push(obj);
  }
  root.put("dimensions", dimsArr);

  auto toJsonArray = [&doc](const std::vector<std::string> &items) {
    JsonMutVal arr = doc.makeArray();
    for (const auto &s : items)
      arr.pushString(s);
    return arr;
  };
  root.put("enabled_datapacks", toJsonArray(enabledDataPacks));
  root.put("unknown_datapacks", toJsonArray(unknownDataPacks));
  root.put("enabled_features", toJsonArray(enabledFeatures));
  root.put("unknown_features", toJsonArray(unknownFeatures));
  root.put("unmodeled_dimensions", toJsonArray(unmodeledDimensions));
  root.put("reasons", toJsonArray(reasons));
  root.put("warnings", toJsonArray(warnings));
  root.put("evidence_paths", toJsonArray(evidencePaths));

  doc.setRoot(root);
  return doc.serialize(true);
}

WorldCompatReport assessWorld(const WorldLayout &layout,
                              const AssetLocatorResult *assets,
                              AccessIntent intent,
                              bool fullScan,
                              bool lockHeldByOther) {
  WorldCompatReport report;
  report.intent = intent;
  report.layoutKind = layout.kind();
  report.lockConflict = lockHeldByOther;

  bool mustRefuse = false;
  bool needsUpgrade = false;
  bool readOnlyOnly = (intent == AccessIntent::ReadOnly);

  if (assets != nullptr && !assets->ok) {
    report.assetsValid = false;
    mustRefuse = true;
    report.reasons.push_back("missing or invalid required assets: " +
                             assets->formatError());
  }

  if (lockHeldByOther) {
    if (intent == AccessIntent::ReadWrite) {
      mustRefuse = true;
      report.reasons.push_back(
          "world is locked by another process (session.lock held)");
      report.evidencePaths.push_back(layout.sessionLock().generic_string());
    } else {
      report.warnings.push_back(
          "world is locked by another process (session.lock held); read-only inspection only");
      report.evidencePaths.push_back(layout.sessionLock().generic_string());
    }
  }

  if (layout.kind() == LayoutKind::Empty) {
    report.hasLevelDat = false;
    if (mustRefuse) {
      report.tier = CompatTier::D_Refuse;
    } else if (intent == AccessIntent::ReadOnly) {
      report.tier = CompatTier::B_ReadOnly;
      report.reasons.push_back("empty world opened with read-only intent");
    } else {
      report.tier = CompatTier::A_ReadWrite;
      report.warnings.push_back(
          "world directory has no level.dat; ready to initialize a fresh 26.1 world");
    }
    return report;
  }

  if (layout.kind() == LayoutKind::Mixed) {
    mustRefuse = true;
    report.reasons.push_back(
        "mixed world layout detected (DataVersion >= 4772 alongside non-empty legacy directories)");
    for (const auto &art : layout.legacyArtifacts()) {
      report.evidencePaths.push_back(art.generic_string());
    }
  } else if (layout.kind() == LayoutKind::LegacyPre4772) {
    needsUpgrade = true;
    report.reasons.push_back(
        "legacy pre-4772 directory layout requires --forceUpgrade");
  }

  // Parse level.dat (with fallback to level.dat_old) purely read-only.
  const LevelDatReadResult levelRead =
      readLevelDatWithFallback(layout, /*restorePrimaryFromBackup=*/false);
  std::optional<nbt::RootTag> levelRoot = levelRead.root;
  std::filesystem::path usedLevelPath = levelRead.usedPath;
  if (levelRead.usedFallback) {
    report.usedLevelDatOld = true;
    report.warnings.push_back(
        "level.dat missing or unreadable (" + levelRead.primaryError +
        "); fell back to level.dat_old");
  } else if (!levelRoot.has_value()) {
    mustRefuse = true;
    report.reasons.push_back("cannot read level.dat (" +
                             levelRead.primaryError + ") or level.dat_old (" +
                             levelRead.fallbackError + ")");
    report.evidencePaths.push_back(layout.levelDat().generic_string());
  }

  const nbt::Tag *dataTag = nullptr;
  if (levelRoot.has_value()) {
    report.hasLevelDat = true;
    dataTag = levelRoot->value.isCompound() ? levelRoot->value.get("Data")
                                            : nullptr;
    if (!dataTag || !dataTag->isCompound()) {
      mustRefuse = true;
      report.reasons.push_back("level.dat is missing 'Data' compound");
      report.evidencePaths.push_back(usedLevelPath.generic_string());
    }
  }

  if (dataTag != nullptr) {
    // Validate level format `version` in {19132, 19133}.
    const nbt::Tag *versionTag = dataTag->get("version");
    if (!versionTag || !versionTag->isInteger()) {
      mustRefuse = true;
      report.reasons.push_back(
          "level.dat is missing integer 'version' (expected 19132 or 19133)");
      report.evidencePaths.push_back(usedLevelPath.generic_string());
    } else {
      const auto ver = static_cast<std::int32_t>(versionTag->asNumber());
      report.levelVersion = ver;
      if (ver != kRegionFormatMcRegion && ver != kRegionFormatAnvil) {
        mustRefuse = true;
        report.reasons.push_back("unsupported level.dat version " +
                                 std::to_string(ver) +
                                 " (expected 19132 or 19133)");
        report.evidencePaths.push_back(usedLevelPath.generic_string());
      } else if (ver == kRegionFormatMcRegion) {
        needsUpgrade = true;
        report.warnings.push_back("legacy McRegion format version 19132");
      }
    }

    // Validate DataVersion.
    report.dataVersion =
        DataFixer::extractDataVersion(levelRoot->value, FixDomain::LevelDat);
    if (!report.dataVersion.has_value()) {
      mustRefuse = true;
      report.reasons.push_back("level.dat is missing numeric DataVersion");
      report.evidencePaths.push_back(usedLevelPath.generic_string());
    } else {
      const std::int32_t dv = *report.dataVersion;
      if (dv > kCurrentWorldDataVersion) {
        mustRefuse = true;
        report.reasons.push_back("world DataVersion " + std::to_string(dv) +
                                 " is newer than supported " +
                                 std::to_string(kCurrentWorldDataVersion));
        report.evidencePaths.push_back(usedLevelPath.generic_string());
      } else if (dv < kMinSupportedDataVersion) {
        mustRefuse = true;
        report.reasons.push_back("world DataVersion " + std::to_string(dv) +
                                 " is below DataFixer minimum " +
                                 std::to_string(kMinSupportedDataVersion));
        report.evidencePaths.push_back(usedLevelPath.generic_string());
      } else if (dv < kCurrentWorldDataVersion) {
        needsUpgrade = true;
        addUnique(report.reasons, "world DataVersion " + std::to_string(dv) +
                                      " < " +
                                      std::to_string(kCurrentWorldDataVersion) +
                                      " requires --forceUpgrade");
      }
    }

    // Check DataPacks.Enabled.
    if (const nbt::Tag *packs = dataTag->get("DataPacks");
        packs && packs->isCompound()) {
      if (const nbt::Tag *enabled = packs->get("Enabled");
          enabled && enabled->isList()) {
        for (const nbt::Tag &entry : enabled->asList()) {
          if (!entry.isString()) {
            readOnlyOnly = true;
            addUnique(report.unknownDataPacks, "<non-string-entry>");
            continue;
          }
          const std::string id(entry.asStringView());
          report.enabledDataPacks.push_back(id);
          if (id == "vanilla")
            continue;
          if (id.starts_with("file/")) {
            const std::string name = id.substr(5);
            std::error_code ec;
            const std::u8string u8Name(
                reinterpret_cast<const char8_t *>(name.data()),
                reinterpret_cast<const char8_t *>(name.data() + name.size()));
            const auto packPath =
                layout.datapacksDir() / std::filesystem::path(u8Name);
            if (name.empty() || name == "." || name == ".." ||
                name.find_first_of("/\\") != std::string::npos ||
                name.find(':') != std::string::npos ||
                !std::filesystem::exists(packPath, ec) || ec ||
                hasUnsupportedDatapackContent(packPath)) {
              readOnlyOnly = true;
              addUnique(report.unknownDataPacks, id);
            }
          } else {
            readOnlyOnly = true;
            addUnique(report.unknownDataPacks, id);
          }
        }
      }
    }
    if (!report.unknownDataPacks.empty()) {
      report.reasons.push_back("unsupported or missing enabled datapack(s)");
    }

    // Check enabled_features.
    if (const nbt::Tag *feats = dataTag->get("enabled_features");
        feats && feats->isList()) {
      for (const nbt::Tag &entry : feats->asList()) {
        if (!entry.isString()) {
          readOnlyOnly = true;
          addUnique(report.unknownFeatures, "<non-string-feature>");
          continue;
        }
        const std::string feat(entry.asStringView());
        report.enabledFeatures.push_back(feat);
        if (feat != "minecraft:vanilla" && feat != "vanilla") {
          readOnlyOnly = true;
          addUnique(report.unknownFeatures, feat);
        }
      }
    }
    if (!report.unknownFeatures.empty()) {
      report.reasons.push_back("unsupported enabled feature flag(s)");
    }
  }

  // Inspect dimensions from world_gen_settings.dat (or legacy Level.WorldGenSettings).
  std::set<std::string> dimIdsToScan = {
      "minecraft:overworld",
      "minecraft:the_nether",
      "minecraft:the_end",
  };
  const auto wgsPath = layout.globalSavedData("minecraft", "world_gen_settings");
  const nbt::Tag *dimsCompound = nullptr;
  std::optional<nbt::RootTag> wgsRoot;
  std::error_code ec;
  if (std::filesystem::is_regular_file(wgsPath, ec) && !ec) {
    std::string wgsErr;
    wgsRoot = tryReadNbtFile(wgsPath, &wgsErr);
    if (!wgsRoot.has_value()) {
      mustRefuse = true;
      report.reasons.push_back("corrupt world_gen_settings.dat: " + wgsErr);
      report.evidencePaths.push_back(wgsPath.generic_string());
    } else if (wgsRoot->value.isCompound()) {
      const auto wgsDv = DataFixer::extractDataVersion(wgsRoot->value,
                                                       FixDomain::SavedData);
      if (wgsDv.has_value() && *wgsDv > kCurrentWorldDataVersion) {
        mustRefuse = true;
        report.reasons.push_back("world_gen_settings.dat has future DataVersion " +
                                 std::to_string(*wgsDv));
        report.evidencePaths.push_back(wgsPath.generic_string());
      } else if (wgsDv.has_value() && *wgsDv < kCurrentWorldDataVersion) {
        needsUpgrade = true;
      }
      if (const nbt::Tag *wgsData = wgsRoot->value.get("data");
          wgsData && wgsData->isCompound()) {
        dimsCompound = wgsData->get("dimensions");
      }
    }
  } else if (dataTag != nullptr) {
    if (const nbt::Tag *legacyWgs = dataTag->get("WorldGenSettings");
        legacyWgs && legacyWgs->isCompound()) {
      dimsCompound = legacyWgs->get("dimensions");
    } else if (const nbt::Tag *migratedWgs = dataTag->get("world_gen_settings");
               migratedWgs && migratedWgs->isCompound()) {
      dimsCompound = migratedWgs->get("dimensions");
    }
  }

  std::map<std::string, DimensionCompatInfo, std::less<>> dimInfos;
  if (dimsCompound && dimsCompound->isCompound()) {
    for (const auto &[rawKey, stemTag] : dimsCompound->asCompound()) {
      std::string dimId;
      try {
        dimId = normalizeDimensionId(rawKey);
      } catch (const std::exception &) {
        readOnlyOnly = true;
        addUnique(report.unmodeledDimensions, rawKey);
        continue;
      }
      dimIdsToScan.insert(dimId);
      DimensionCompatInfo info;
      info.id = dimId;
      info.modeled = isBuiltinModeledDimensionId(dimId);
      if (stemTag.isCompound()) {
        if (const nbt::Tag *typeTag = stemTag.get("type")) {
          if (typeTag->isString()) {
            try {
              info.typeId = normalizeDimensionId(typeTag->asStringView());
              if (!isBuiltinDimensionTypeId(info.typeId))
                info.modeled = false;
            } catch (const std::exception &) {
              info.typeId = std::string(typeTag->asStringView());
              info.modeled = false;
            }
          } else if (typeTag->isCompound()) {
            info.typeId = dimId;
          } else {
            info.modeled = false;
          }
        } else {
          info.modeled = false;
        }
        if (const nbt::Tag *genTag = stemTag.get("generator")) {
          if (!isModeledGeneratorTag(*genTag))
            info.modeled = false;
        }
      } else {
        info.modeled = false;
      }
      if (!info.modeled) {
        readOnlyOnly = true;
        addUnique(report.unmodeledDimensions, dimId);
      }
      dimInfos[dimId] = std::move(info);
    }
  }

  // Also discover any custom dimension directories under <root>/dimensions/<ns>/...
  const auto dimsDir = layout.worldRoot() / "dimensions";
  if (std::filesystem::is_directory(dimsDir, ec) && !ec) {
    for (const auto &nsEntry :
         std::filesystem::directory_iterator(dimsDir, ec)) {
      if (ec)
        break;
      if (!nsEntry.is_directory(ec))
        continue;
      const std::string ns = nsEntry.path().filename().string();
      for (const auto &subEntry :
           std::filesystem::recursive_directory_iterator(nsEntry.path(), ec)) {
        if (ec)
          break;
        if (subEntry.is_directory(ec) &&
            subEntry.path().filename() == "region") {
          const auto rel =
              subEntry.path().parent_path().lexically_relative(nsEntry.path());
          const std::string dimId = ns + ":" + rel.generic_string();
          dimIdsToScan.insert(dimId);
          if (dimInfos.find(dimId) == dimInfos.end()) {
            DimensionCompatInfo info;
            info.id = dimId;
            info.typeId = dimId;
            info.modeled = isBuiltinModeledDimensionId(dimId);
            if (!info.modeled) {
              readOnlyOnly = true;
              addUnique(report.unmodeledDimensions, dimId);
            }
            dimInfos[dimId] = std::move(info);
          }
        }
      }
    }
  }
  if (!report.unmodeledDimensions.empty()) {
    report.reasons.push_back("unmodeled custom dimension(s) present");
  }

  // Sample region chunks per dimension.
  for (const std::string &dimId : dimIdsToScan) {
    auto &info = dimInfos[dimId];
    if (info.id.empty()) {
      info.id = dimId;
      info.typeId = dimId;
      info.modeled = isBuiltinModeledDimensionId(dimId);
    }

    scanRegionDirectory(layout.regionDir(dimId), fullScan, info, report,
                        needsUpgrade, mustRefuse);
    // Entities have their own sparse region index and independent sample cap.
    scanRegionDirectory(layout.entitiesDir(dimId), fullScan, info, report,
                        needsUpgrade, mustRefuse, RegionKind::Entities);

    if (layout.kind() == LayoutKind::LegacyPre4772 ||
        layout.kind() == LayoutKind::Mixed) {
      if (dimId == "minecraft:overworld") {
        scanRegionDirectory(layout.worldRoot() / "region", fullScan, info,
                            report, needsUpgrade, mustRefuse);
      } else if (dimId == "minecraft:the_nether") {
        scanRegionDirectory(layout.worldRoot() / "DIM-1" / "region", fullScan,
                            info, report, needsUpgrade, mustRefuse);
      } else if (dimId == "minecraft:the_end") {
        scanRegionDirectory(layout.worldRoot() / "DIM1" / "region", fullScan,
                            info, report, needsUpgrade, mustRefuse);
      }
    }
  }

  for (auto &[_, info] : dimInfos) {
    if (info.regionFiles > 0 || info.sampledChunks > 0 || !info.modeled ||
        isBuiltinModeledDimensionId(info.id)) {
      report.dimensions.push_back(std::move(info));
    }
  }

  // Check disk space for backup if Tier C would apply.
  if (needsUpgrade && !mustRefuse) {
    const std::uint64_t worldBytes = estimateDirectoryBytes(layout.worldRoot());
    const auto spaceInfo = std::filesystem::space(layout.worldRoot(), ec);
    if (!ec && worldBytes > 0 && spaceInfo.available < worldBytes) {
      report.diskSpaceSufficient = false;
      mustRefuse = true;
      report.reasons.push_back(
          "insufficient free disk space for backup before --forceUpgrade");
    }
  }

  if (mustRefuse) {
    report.tier = CompatTier::D_Refuse;
  } else if (needsUpgrade) {
    if (intent == AccessIntent::ReadOnly &&
        layout.kind() != LayoutKind::LegacyPre4772) {
      report.tier = CompatTier::B_ReadOnly;
      report.warnings.push_back(
          "world has legacy DataVersion (< 4786); opened read-only without disk writes");
    } else {
      report.tier = CompatTier::C_NeedsUpgrade;
    }
  } else if (readOnlyOnly) {
    report.tier = CompatTier::B_ReadOnly;
    if (intent == AccessIntent::ReadOnly && report.unknownDataPacks.empty() &&
        report.unknownFeatures.empty() && report.unmodeledDimensions.empty()) {
      report.reasons.push_back("explicit read-only mode requested");
    }
  } else {
    report.tier = CompatTier::A_ReadWrite;
  }

  return report;
}

} // namespace tuff::storage
