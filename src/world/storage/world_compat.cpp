#include "tuff/world/storage/world_compat.hpp"

#include "picojson.h"
#include "tuff/core/nbt.hpp"
#include "tuff/world/chunk/data_fixer.hpp"
#include "tuff/world/chunk/region.hpp"
#include "tuff/world/level/dimension.hpp"

#include <algorithm>
#include <array>
#include <cstdlib>
#include <fstream>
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

void scanRegionDirectory(const std::filesystem::path &regDir,
                         bool fullScan,
                         DimensionCompatInfo &dimInfo,
                         WorldCompatReport &report,
                         bool &needsUpgrade,
                         bool &mustRefuse) {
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

  dimInfo.regionFiles += mcas.size();
  report.totalRegionFiles += mcas.size();

  const std::size_t cap =
      fullScan ? std::numeric_limits<std::size_t>::max()
               : kDefaultSampleChunksPerDimension;

  for (const auto &mca : mcas) {
    if (dimInfo.sampledChunks >= cap)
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
      if (dimInfo.sampledChunks >= cap)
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

} // namespace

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
      << " regions)";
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
  picojson::object root;
  root.emplace("tier", picojson::value(std::string(compatTierName(tier))));
  root.emplace("exit_code", picojson::value(static_cast<double>(exitCode())));
  root.emplace("intent",
               picojson::value(std::string(accessIntentName(intent))));
  root.emplace("layout_kind",
               picojson::value(std::string(layoutKindName(layoutKind))));
  root.emplace("has_level_dat", picojson::value(hasLevelDat));
  root.emplace("used_level_dat_old", picojson::value(usedLevelDatOld));
  if (levelVersion.has_value()) {
    root.emplace("level_version",
                 picojson::value(static_cast<double>(*levelVersion)));
  } else {
    root.emplace("level_version", picojson::value());
  }
  if (dataVersion.has_value()) {
    root.emplace("data_version",
                 picojson::value(static_cast<double>(*dataVersion)));
  } else {
    root.emplace("data_version", picojson::value());
  }
  if (chunkDvMin.has_value()) {
    root.emplace("chunk_dv_min",
                 picojson::value(static_cast<double>(*chunkDvMin)));
  } else {
    root.emplace("chunk_dv_min", picojson::value());
  }
  if (chunkDvMax.has_value()) {
    root.emplace("chunk_dv_max",
                 picojson::value(static_cast<double>(*chunkDvMax)));
  } else {
    root.emplace("chunk_dv_max", picojson::value());
  }
  root.emplace("sampled_chunks",
               picojson::value(static_cast<double>(sampledChunks)));
  root.emplace("total_region_files",
               picojson::value(static_cast<double>(totalRegionFiles)));
  root.emplace("corrupt_chunks",
               picojson::value(static_cast<double>(corruptChunks)));
  root.emplace("lock_conflict", picojson::value(lockConflict));
  root.emplace("assets_valid", picojson::value(assetsValid));
  root.emplace("disk_space_sufficient", picojson::value(diskSpaceSufficient));

  picojson::array dimsArr;
  for (const auto &d : dimensions) {
    picojson::object obj;
    obj.emplace("id", picojson::value(d.id));
    obj.emplace("type_id", picojson::value(d.typeId));
    obj.emplace("modeled", picojson::value(d.modeled));
    obj.emplace("region_files",
                picojson::value(static_cast<double>(d.regionFiles)));
    obj.emplace("sampled_chunks",
                picojson::value(static_cast<double>(d.sampledChunks)));
    if (d.chunkDvMin.has_value())
      obj.emplace("chunk_dv_min",
                  picojson::value(static_cast<double>(*d.chunkDvMin)));
    if (d.chunkDvMax.has_value())
      obj.emplace("chunk_dv_max",
                  picojson::value(static_cast<double>(*d.chunkDvMax)));
    dimsArr.emplace_back(std::move(obj));
  }
  root.emplace("dimensions", picojson::value(std::move(dimsArr)));

  auto toJsonArray = [](const std::vector<std::string> &items) {
    picojson::array arr;
    for (const auto &s : items)
      arr.emplace_back(s);
    return picojson::value(std::move(arr));
  };
  root.emplace("enabled_datapacks", toJsonArray(enabledDataPacks));
  root.emplace("unknown_datapacks", toJsonArray(unknownDataPacks));
  root.emplace("enabled_features", toJsonArray(enabledFeatures));
  root.emplace("unknown_features", toJsonArray(unknownFeatures));
  root.emplace("unmodeled_dimensions", toJsonArray(unmodeledDimensions));
  root.emplace("reasons", toJsonArray(reasons));
  root.emplace("warnings", toJsonArray(warnings));
  root.emplace("evidence_paths", toJsonArray(evidencePaths));

  return picojson::value(std::move(root)).serialize(true);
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
  std::string mainErr;
  std::optional<nbt::RootTag> levelRoot =
      tryReadNbtFile(layout.levelDat(), &mainErr);
  std::filesystem::path usedLevelPath = layout.levelDat();
  if (!levelRoot.has_value()) {
    std::string oldErr;
    auto oldRoot = tryReadNbtFile(layout.levelDatOld(), &oldErr);
    if (oldRoot.has_value()) {
      levelRoot = std::move(oldRoot);
      report.usedLevelDatOld = true;
      usedLevelPath = layout.levelDatOld();
      report.warnings.push_back(
          "level.dat missing or unreadable (" + mainErr +
          "); fell back to level.dat_old");
    } else {
      mustRefuse = true;
      report.reasons.push_back("cannot read level.dat (" + mainErr +
                               ") or level.dat_old (" + oldErr + ")");
      report.evidencePaths.push_back(layout.levelDat().generic_string());
    }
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
