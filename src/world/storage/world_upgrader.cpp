#include "tuff/world/storage/world_upgrader.hpp"

#include "tuff/commands/command.hpp"
#include "tuff/core/nbt.hpp"
#include "tuff/world/chunk/data_fixer.hpp"
#include "tuff/world/chunk/region.hpp"
#include "tuff/world/chunk/storage.hpp"
#include "tuff/world/level/dimension.hpp"
#include "tuff/world/level/poi.hpp"
#include "tuff/world/level/saved_data.hpp"
#include "tuff/world/level/weather.hpp"
#include "tuff/world/level/world.hpp"
#include "tuff/world/level/world_border.hpp"
#include "tuff/world/scores/boss_bar.hpp"

#include <zlib.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <limits>
#include <mutex>
#include <set>
#include <sstream>
#include <stdexcept>
#include <unordered_map>

namespace tuff::storage {
namespace {

constexpr std::uint32_t kZipLocalHeaderSig = 0x04034b50u;
constexpr std::uint32_t kZipCentralHeaderSig = 0x02014b50u;
constexpr std::uint32_t kZipEocdSig = 0x06054b50u;

bool tryReadNumericDataVersion(const nbt::Tag &tag,
                               std::int64_t &outVersion) noexcept {
  if (tag.isInteger()) {
    outVersion = tag.asNumber();
    return true;
  }
  if (tag.isFloat() || tag.isDouble()) {
    const double v = tag.asReal();
    if (!std::isfinite(v) ||
        v < static_cast<double>(std::numeric_limits<std::int32_t>::min()) ||
        v > static_cast<double>(std::numeric_limits<std::int32_t>::max())) {
      return false;
    }
    outVersion = static_cast<std::int64_t>(std::floor(v));
    return true;
  }
  return false;
}

void normalizeSavedDataVersionField(nbt::RootTag &doc, std::string_view dataId,
                                    const char *label) {
  const nbt::Tag *dvTag = doc.value.get("DataVersion");
  std::int64_t dv = SavedData::kDefaultMissingDataVersion;
  if (dvTag) {
    if (tryReadNumericDataVersion(*dvTag, dv)) {
      if (!dvTag->isInt() && dv >= 0 && dv <= kCurrentWorldDataVersion) {
        doc.value.put("DataVersion",
                      nbt::Tag::makeInt(static_cast<std::int32_t>(dv)));
      }
    } else if (!dvTag->isNumeric()) {
      dv = SavedData::kDefaultMissingDataVersion;
      doc.value.put("DataVersion",
                    nbt::Tag::makeInt(SavedData::kDefaultMissingDataVersion));
    } else {
      throw nbt::Error(std::string("invalid ") + label + " DataVersion");
    }
  } else {
    doc.value.put("DataVersion",
                  nbt::Tag::makeInt(SavedData::kDefaultMissingDataVersion));
  }
  if (dv < 0 || dv > kCurrentWorldDataVersion) {
    throw nbt::Error(std::string("unsupported future ") + label +
                     " DataVersion: " + std::to_string(dv));
  }
  if (dv < kCurrentWorldDataVersion)
    (void)DataFixer::upgradeSavedDataNbt(doc, dataId);
}

bool scheduledEventsFileNeedsUpgrade(const WorldLayout &layout) {
  const auto sePath = layout.globalSavedData("minecraft", "scheduled_events");
  std::error_code ec;
  if (!std::filesystem::is_regular_file(sePath, ec) || ec)
    return false;
  try {
    auto doc = saved_data::readGzipNbt(sePath);
    if (!doc || !doc->value.isCompound())
      return false;
    const nbt::Tag *dvTag = doc->value.get("DataVersion");
    if (!dvTag)
      return true;
    std::int64_t dv = 0;
    if (!tryReadNumericDataVersion(*dvTag, dv))
      return !dvTag->isNumeric();
    return dv >= 0 && dv < kCurrentWorldDataVersion;
  } catch (const std::exception &) {
    return false;
  }
}

void appendLe16(std::vector<std::uint8_t> &buf, std::uint16_t v) {
  buf.push_back(static_cast<std::uint8_t>(v & 0xffu));
  buf.push_back(static_cast<std::uint8_t>((v >> 8) & 0xffu));
}

void appendLe32(std::vector<std::uint8_t> &buf, std::uint32_t v) {
  buf.push_back(static_cast<std::uint8_t>(v & 0xffu));
  buf.push_back(static_cast<std::uint8_t>((v >> 8) & 0xffu));
  buf.push_back(static_cast<std::uint8_t>((v >> 16) & 0xffu));
  buf.push_back(static_cast<std::uint8_t>((v >> 24) & 0xffu));
}

std::uint16_t readLe16(const std::uint8_t *p) noexcept {
  return static_cast<std::uint16_t>(p[0]) |
         (static_cast<std::uint16_t>(p[1]) << 8);
}

std::uint32_t readLe32(const std::uint8_t *p) noexcept {
  return static_cast<std::uint32_t>(p[0]) |
         (static_cast<std::uint32_t>(p[1]) << 8) |
         (static_cast<std::uint32_t>(p[2]) << 16) |
         (static_cast<std::uint32_t>(p[3]) << 24);
}

std::vector<std::uint8_t> readBytes(const std::filesystem::path &path) {
  std::ifstream in(path, std::ios::binary | std::ios::ate);
  if (!in)
    throw std::runtime_error("cannot open file: " + path.generic_string());
  const auto sz = in.tellg();
  if (sz < 0)
    throw std::runtime_error("cannot stat file: " + path.generic_string());
  std::vector<std::uint8_t> out(static_cast<std::size_t>(sz));
  in.seekg(0);
  if (!out.empty() &&
      !in.read(reinterpret_cast<char *>(out.data()),
               static_cast<std::streamsize>(out.size()))) {
    throw std::runtime_error("cannot read file: " + path.generic_string());
  }
  return out;
}

void writeBytesAtomic(const std::filesystem::path &path,
                      const std::vector<std::uint8_t> &bytes) {
  std::error_code ec;
  if (!path.parent_path().empty())
    std::filesystem::create_directories(path.parent_path(), ec);
  const auto tmpPath = path.parent_path() /
                       (path.filename().string() + ".tmp." +
                        std::to_string(std::chrono::steady_clock::now()
                                           .time_since_epoch()
                                           .count()));
  {
    std::ofstream out(tmpPath, std::ios::binary | std::ios::trunc);
    if (!out)
      throw std::runtime_error("cannot create temp file: " +
                               tmpPath.generic_string());
    if (!bytes.empty()) {
      out.write(reinterpret_cast<const char *>(bytes.data()),
                static_cast<std::streamsize>(bytes.size()));
    }
    out.flush();
    if (!out)
      throw std::runtime_error("failed writing temp file: " +
                               tmpPath.generic_string());
  }
  std::filesystem::rename(tmpPath, path, ec);
  if (ec) {
    std::error_code rmEc;
    std::filesystem::remove(tmpPath, rmEc);
    throw std::runtime_error("failed renaming temp file to " +
                             path.generic_string() + ": " + ec.message());
  }
}

std::vector<std::uint8_t>
deflateRaw(const std::vector<std::uint8_t> &input) {
  if (input.empty())
    return {};
  z_stream zs{};
  if (deflateInit2(&zs, Z_DEFAULT_COMPRESSION, Z_DEFLATED, -MAX_WBITS, 8,
                   Z_DEFAULT_STRATEGY) != Z_OK) {
    throw std::runtime_error("zlib deflateInit2 failed");
  }
  zs.next_in = const_cast<Bytef *>(reinterpret_cast<const Bytef *>(input.data()));
  zs.avail_in = static_cast<uInt>(input.size());
  std::vector<std::uint8_t> out;
  out.resize(compressBound(static_cast<uLong>(input.size())) + 64);
  zs.next_out = reinterpret_cast<Bytef *>(out.data());
  zs.avail_out = static_cast<uInt>(out.size());
  const int rc = deflate(&zs, Z_FINISH);
  const std::size_t written = zs.total_out;
  deflateEnd(&zs);
  if (rc != Z_STREAM_END)
    throw std::runtime_error("zlib deflate failed");
  out.resize(written);
  return out;
}

std::vector<std::uint8_t> inflateRaw(const std::uint8_t *data,
                                     std::size_t len,
                                     std::size_t expectedSize) {
  if (expectedSize == 0)
    return {};
  z_stream zs{};
  if (inflateInit2(&zs, -MAX_WBITS) != Z_OK)
    throw std::runtime_error("zlib inflateInit2 failed");
  zs.next_in = const_cast<Bytef *>(reinterpret_cast<const Bytef *>(data));
  zs.avail_in = static_cast<uInt>(len);
  std::vector<std::uint8_t> out(expectedSize);
  zs.next_out = reinterpret_cast<Bytef *>(out.data());
  zs.avail_out = static_cast<uInt>(out.size());
  const int rc = inflate(&zs, Z_FINISH);
  const std::size_t totalOut = zs.total_out;
  inflateEnd(&zs);
  if (rc != Z_STREAM_END || totalOut != expectedSize)
    throw std::runtime_error("zlib inflate failed during backup verification");
  return out;
}

std::string sanitizeArchiveStem(std::string_view raw) {
  std::string out;
  out.reserve(raw.size());
  for (unsigned char c : raw) {
    if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
        (c >= '0' && c <= '9') || c == '-' || c == '_' || c == '.') {
      out.push_back(static_cast<char>(c));
    } else if (c == ' ') {
      out.push_back('_');
    }
  }
  return out.empty() ? std::string("world") : out;
}

std::string formatLocalTimestamp() {
  const std::time_t now =
      std::chrono::system_clock::to_time_t(std::chrono::system_clock::now());
  std::tm tmLocal{};
#ifdef _WIN32
  localtime_s(&tmLocal, &now);
#else
  localtime_r(&now, &tmLocal);
#endif
  std::ostringstream oss;
  oss << std::put_time(&tmLocal, "%Y%m%d-%H%M%S");
  return oss.str();
}

std::filesystem::path chooseBackupZipPath(const std::filesystem::path &worldRoot,
                                          const std::filesystem::path &backupsDir,
                                          std::string_view levelName) {
  std::filesystem::path baseDir = backupsDir;
  if (baseDir.empty()) {
    const auto parent = worldRoot.lexically_normal().parent_path();
    baseDir = parent.empty() ? std::filesystem::path("..") / "backups"
                             : parent / "backups";
  }
  const std::string stem =
      sanitizeArchiveStem(levelName) + "_" + formatLocalTimestamp();
  std::error_code ec;
  std::filesystem::path candidate = baseDir / (stem + ".zip");
  for (int suffix = 1; std::filesystem::exists(candidate, ec) && !ec; ++suffix) {
    candidate = baseDir / (stem + "_" + std::to_string(suffix) + ".zip");
  }
  return candidate;
}

struct ZipVerifyResult {
  std::size_t fileCount = 0;
};

void createBackupZip(const std::filesystem::path &worldRoot,
                     const std::filesystem::path &zipPath,
                     std::size_t &outFileCount) {
  struct FileEntry {
    std::string relPath;
    std::filesystem::path absPath;
  };
  std::vector<FileEntry> files;
  std::error_code ec;
  for (const auto &entry :
       std::filesystem::recursive_directory_iterator(worldRoot, ec)) {
    if (ec)
      throw std::runtime_error("failed scanning world for backup: " +
                               ec.message());
    if (!entry.is_regular_file(ec) || ec)
      continue;
    const auto rel = entry.path().lexically_relative(worldRoot);
    const std::string relStr = rel.generic_string();
    if (relStr == "session.lock" ||
        relStr.starts_with(".tuff_upgrade_rollback") ||
        relStr.find(".tmp.") != std::string::npos) {
      continue;
    }
    files.push_back(FileEntry{relStr, entry.path()});
  }
  std::sort(files.begin(), files.end(),
            [](const FileEntry &a, const FileEntry &b) {
              return a.relPath < b.relPath;
            });

  struct CentralRecord {
    std::string name;
    std::uint16_t method = 0;
    std::uint32_t crc = 0;
    std::uint32_t compSize = 0;
    std::uint32_t uncompSize = 0;
    std::uint32_t localOffset = 0;
  };

  std::vector<std::uint8_t> archive;
  std::vector<CentralRecord> records;
  records.reserve(files.size());

  for (const auto &f : files) {
    const std::vector<std::uint8_t> raw = readBytes(f.absPath);
    const std::uint32_t crc = static_cast<std::uint32_t>(
        ::crc32(0L, raw.empty() ? nullptr : raw.data(),
                static_cast<uInt>(raw.size())));
    std::vector<std::uint8_t> compressed = deflateRaw(raw);
    std::uint16_t method = 8; // Deflate
    const std::vector<std::uint8_t> *payload = &compressed;
    if (raw.empty() || compressed.size() >= raw.size()) {
      method = 0; // Store
      payload = &raw;
    }

    CentralRecord rec;
    rec.name = f.relPath;
    rec.method = method;
    rec.crc = crc;
    rec.compSize = static_cast<std::uint32_t>(payload->size());
    rec.uncompSize = static_cast<std::uint32_t>(raw.size());
    rec.localOffset = static_cast<std::uint32_t>(archive.size());

    appendLe32(archive, kZipLocalHeaderSig);
    appendLe16(archive, 20); // version needed
    appendLe16(archive, 0);  // flags
    appendLe16(archive, rec.method);
    appendLe16(archive, 0); // mod time
    appendLe16(archive, 0); // mod date
    appendLe32(archive, rec.crc);
    appendLe32(archive, rec.compSize);
    appendLe32(archive, rec.uncompSize);
    appendLe16(archive, static_cast<std::uint16_t>(rec.name.size()));
    appendLe16(archive, 0); // extra len
    archive.insert(archive.end(), rec.name.begin(), rec.name.end());
    archive.insert(archive.end(), payload->begin(), payload->end());

    records.push_back(std::move(rec));
  }

  const std::uint32_t cdOffset = static_cast<std::uint32_t>(archive.size());
  for (const auto &rec : records) {
    appendLe32(archive, kZipCentralHeaderSig);
    appendLe16(archive, 20); // version made by
    appendLe16(archive, 20); // version needed
    appendLe16(archive, 0);  // flags
    appendLe16(archive, rec.method);
    appendLe16(archive, 0);
    appendLe16(archive, 0);
    appendLe32(archive, rec.crc);
    appendLe32(archive, rec.compSize);
    appendLe32(archive, rec.uncompSize);
    appendLe16(archive, static_cast<std::uint16_t>(rec.name.size()));
    appendLe16(archive, 0); // extra len
    appendLe16(archive, 0); // comment len
    appendLe16(archive, 0); // disk start
    appendLe16(archive, 0); // internal attrs
    appendLe32(archive, 0); // external attrs
    appendLe32(archive, rec.localOffset);
    archive.insert(archive.end(), rec.name.begin(), rec.name.end());
  }
  const std::uint32_t cdSize =
      static_cast<std::uint32_t>(archive.size()) - cdOffset;

  appendLe32(archive, kZipEocdSig);
  appendLe16(archive, 0);
  appendLe16(archive, 0);
  appendLe16(archive, static_cast<std::uint16_t>(records.size()));
  appendLe16(archive, static_cast<std::uint16_t>(records.size()));
  appendLe32(archive, cdSize);
  appendLe32(archive, cdOffset);
  appendLe16(archive, 0);

  writeBytesAtomic(zipPath, archive);
  outFileCount = records.size();
}

void verifyBackupZip(const std::filesystem::path &zipPath,
                     std::size_t expectedEntries) {
  const std::vector<std::uint8_t> archive = readBytes(zipPath);
  if (archive.size() < 22)
    throw std::runtime_error("backup zip truncated");
  std::size_t eocdPos = std::string::npos;
  const std::size_t minPos =
      archive.size() > 65557 ? archive.size() - 65557 : 0;
  for (std::size_t pos = archive.size() - 22;; --pos) {
    if (readLe32(archive.data() + pos) == kZipEocdSig) {
      eocdPos = pos;
      break;
    }
    if (pos == minPos)
      break;
  }
  if (eocdPos == std::string::npos)
    throw std::runtime_error("backup zip missing EOCD");

  const std::uint16_t entryCount = readLe16(archive.data() + eocdPos + 10);
  const std::uint32_t cdSize = readLe32(archive.data() + eocdPos + 12);
  const std::uint32_t cdOffset = readLe32(archive.data() + eocdPos + 16);
  if (entryCount != expectedEntries)
    throw std::runtime_error("backup zip entry count mismatch");
  if (static_cast<std::uint64_t>(cdOffset) + cdSize > eocdPos)
    throw std::runtime_error("backup zip central directory out of bounds");

  std::size_t cursor = cdOffset;
  for (std::size_t i = 0; i < entryCount; ++i) {
    if (cursor + 46 > eocdPos ||
        readLe32(archive.data() + cursor) != kZipCentralHeaderSig) {
      throw std::runtime_error("backup zip invalid central directory entry");
    }
    const std::uint16_t method = readLe16(archive.data() + cursor + 10);
    const std::uint32_t crc = readLe32(archive.data() + cursor + 16);
    const std::uint32_t compSize = readLe32(archive.data() + cursor + 20);
    const std::uint32_t uncompSize = readLe32(archive.data() + cursor + 24);
    const std::uint16_t nameLen = readLe16(archive.data() + cursor + 28);
    const std::uint16_t extraLen = readLe16(archive.data() + cursor + 30);
    const std::uint16_t commentLen = readLe16(archive.data() + cursor + 32);
    const std::uint32_t localOffset = readLe32(archive.data() + cursor + 42);
    cursor += 46 + nameLen + extraLen + commentLen;

    if (static_cast<std::uint64_t>(localOffset) + 30 > cdOffset ||
        readLe32(archive.data() + localOffset) != kZipLocalHeaderSig) {
      throw std::runtime_error("backup zip invalid local header");
    }
    const std::uint16_t lNameLen = readLe16(archive.data() + localOffset + 26);
    const std::uint16_t lExtraLen = readLe16(archive.data() + localOffset + 28);
    const std::size_t dataStart = localOffset + 30 + lNameLen + lExtraLen;
    if (static_cast<std::uint64_t>(dataStart) + compSize > cdOffset) {
      throw std::runtime_error("backup zip payload out of bounds");
    }

    std::vector<std::uint8_t> decoded;
    if (method == 0) {
      if (compSize != uncompSize)
        throw std::runtime_error("backup zip stored entry size mismatch");
      decoded.assign(archive.begin() + static_cast<std::ptrdiff_t>(dataStart),
                     archive.begin() +
                         static_cast<std::ptrdiff_t>(dataStart + compSize));
    } else if (method == 8) {
      decoded = inflateRaw(archive.data() + dataStart, compSize, uncompSize);
    } else {
      throw std::runtime_error("backup zip unsupported compression method");
    }

    const std::uint32_t actualCrc = static_cast<std::uint32_t>(
        ::crc32(0L, decoded.empty() ? nullptr : decoded.data(),
                static_cast<uInt>(decoded.size())));
    if (actualCrc != crc)
      throw std::runtime_error("backup zip CRC32 mismatch");
  }
}

class MigrationRollbackLog {
public:
  explicit MigrationRollbackLog(std::filesystem::path rollbackRoot)
      : rollbackRoot_(std::move(rollbackRoot)) {
    std::error_code ec;
    std::filesystem::remove_all(rollbackRoot_, ec);
    std::filesystem::create_directories(rollbackRoot_, ec);
  }

  void ensureDir(const std::filesystem::path &dir) {
    if (dir.empty())
      return;
    std::error_code ec;
    if (std::filesystem::exists(dir, ec))
      return;
    // Collect missing ancestor chain so rollback removes only newly created dirs.
    std::vector<std::filesystem::path> missing;
    for (auto cur = dir; !cur.empty(); cur = cur.parent_path()) {
      if (std::filesystem::exists(cur, ec))
        break;
      missing.push_back(cur);
    }
    std::filesystem::create_directories(dir);
    for (auto it = missing.rbegin(); it != missing.rend(); ++it) {
      actions_.push_back(Action{Action::Kind::RemoveEmptyDir, *it, {}});
    }
  }

  void moveFile(const std::filesystem::path &src,
                const std::filesystem::path &dst) {
    ensureDir(dst.parent_path());
    std::error_code ec;
    if (std::filesystem::exists(dst, ec)) {
      const auto backup = nextBackupPath("overwrite");
      std::filesystem::copy_file(
          dst, backup, std::filesystem::copy_options::overwrite_existing);
      actions_.push_back(Action{Action::Kind::RestoreFile, dst, backup});
    } else {
      actions_.push_back(Action{Action::Kind::MoveBack, dst, src});
    }
    std::filesystem::rename(src, dst);
  }

  void writeGzipNbt(const std::filesystem::path &dst, const nbt::RootTag &doc) {
    ensureDir(dst.parent_path());
    std::error_code ec;
    if (std::filesystem::exists(dst, ec)) {
      const auto backup = nextBackupPath("nbt");
      std::filesystem::copy_file(
          dst, backup, std::filesystem::copy_options::overwrite_existing);
      actions_.push_back(Action{Action::Kind::RestoreFile, dst, backup});
    } else {
      actions_.push_back(Action{Action::Kind::DeleteFile, dst, {}});
    }
    saved_data::writeGzipNbtAtomic(dst, doc, false);
  }

  void backupFileForInPlaceEdit(const std::filesystem::path &target) {
    std::error_code ec;
    if (backedUpTargets_.contains(target.generic_string()))
      return;
    backedUpTargets_.insert(target.generic_string());
    if (std::filesystem::is_regular_file(target, ec) && !ec) {
      const auto backup = nextBackupPath("region");
      std::filesystem::copy_file(
          target, backup, std::filesystem::copy_options::overwrite_existing);
      actions_.push_back(Action{Action::Kind::RestoreFile, target, backup});
    } else {
      actions_.push_back(Action{Action::Kind::DeleteFile, target, {}});
    }
  }

  void removeEmptyDir(const std::filesystem::path &dir) {
    std::error_code ec;
    if (!std::filesystem::is_directory(dir, ec) || ec)
      return;
    if (!std::filesystem::is_empty(dir, ec) || ec)
      return;
    if (std::filesystem::remove(dir, ec) && !ec) {
      actions_.push_back(Action{Action::Kind::RecreateDir, dir, {}});
    }
  }

  void rollback() noexcept {
    std::error_code ec;
    for (auto it = actions_.rbegin(); it != actions_.rend(); ++it) {
      switch (it->kind) {
      case Action::Kind::MoveBack:
        std::filesystem::create_directories(it->dst.parent_path(), ec);
        std::filesystem::rename(it->src, it->dst, ec);
        break;
      case Action::Kind::RestoreFile:
        std::filesystem::create_directories(it->src.parent_path(), ec);
        std::filesystem::copy_file(
            it->dst, it->src,
            std::filesystem::copy_options::overwrite_existing, ec);
        break;
      case Action::Kind::DeleteFile:
        std::filesystem::remove(it->src, ec);
        break;
      case Action::Kind::RemoveEmptyDir:
        std::filesystem::remove(it->src, ec);
        break;
      case Action::Kind::RecreateDir:
        std::filesystem::create_directories(it->src, ec);
        break;
      }
    }
    cleanup();
  }

  void cleanup() noexcept {
    std::error_code ec;
    std::filesystem::remove_all(rollbackRoot_, ec);
  }

private:
  struct Action {
    enum class Kind {
      MoveBack,
      RestoreFile,
      DeleteFile,
      RemoveEmptyDir,
      RecreateDir,
    };
    Kind kind;
    std::filesystem::path src;
    std::filesystem::path dst;
  };

  std::filesystem::path nextBackupPath(std::string_view tag) {
    return rollbackRoot_ /
           (std::string(tag) + "_" + std::to_string(counter_++) + ".bak");
  }

  std::filesystem::path rollbackRoot_;
  std::vector<Action> actions_;
  std::set<std::string> backedUpTargets_;
  std::size_t counter_ = 0;
};

nbt::Tag makeBiomeSourceTagForDimension(std::string_view dimId) {
  nbt::Tag bs = nbt::Tag::makeCompound();
  if (dimId == "minecraft:the_end") {
    bs.put("type", nbt::Tag::makeString("minecraft:the_end"));
  } else if (dimId == "minecraft:the_nether") {
    bs.put("type", nbt::Tag::makeString("minecraft:multi_noise"));
    bs.put("preset", nbt::Tag::makeString("minecraft:nether"));
  } else {
    bs.put("type", nbt::Tag::makeString("minecraft:multi_noise"));
    bs.put("preset", nbt::Tag::makeString("minecraft:overworld"));
  }
  return bs;
}

std::string defaultSettingsIdForDimension(std::string_view dimId) {
  if (dimId == "minecraft:the_nether")
    return "minecraft:nether";
  if (dimId == "minecraft:the_end")
    return "minecraft:end";
  return "minecraft:overworld";
}

bool parseDashedUuidWords(std::string_view uuidStr,
                          std::array<std::int32_t, 4> &outWords) {
  std::string hex;
  hex.reserve(32);
  for (char c : uuidStr) {
    if (c == '-')
      continue;
    if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') ||
          (c >= 'A' && c <= 'F'))) {
      return false;
    }
    hex.push_back(c);
  }
  if (hex.size() != 32)
    return false;
  for (std::size_t i = 0; i < 4; ++i) {
    const std::string chunk = hex.substr(i * 8, 8);
    const unsigned long val = std::strtoul(chunk.c_str(), nullptr, 16);
    outWords[i] = static_cast<std::int32_t>(static_cast<std::uint32_t>(val));
  }
  return true;
}

std::string formatUuidWords(const std::vector<std::int32_t> &words) {
  if (words.size() != 4)
    return {};
  const std::uint32_t w0 = static_cast<std::uint32_t>(words[0]);
  const std::uint32_t w1 = static_cast<std::uint32_t>(words[1]);
  const std::uint32_t w2 = static_cast<std::uint32_t>(words[2]);
  const std::uint32_t w3 = static_cast<std::uint32_t>(words[3]);
  char buf[40]{};
  std::snprintf(buf, sizeof(buf), "%08x-%04x-%04x-%04x-%04x%08x", w0,
                (w1 >> 16) & 0xFFFFu, w1 & 0xFFFFu, (w2 >> 16) & 0xFFFFu,
                w2 & 0xFFFFu, w3);
  return std::string(buf);
}

std::uint32_t be32(const std::uint8_t *p) noexcept {
  return (static_cast<std::uint32_t>(p[0]) << 24) |
         (static_cast<std::uint32_t>(p[1]) << 16) |
         (static_cast<std::uint32_t>(p[2]) << 8) |
         static_cast<std::uint32_t>(p[3]);
}

bool parseMcaFilename(std::string_view name, int &outRx, int &outRz) {
  if (!name.starts_with("r.") || !name.ends_with(".mca"))
    return false;
  const std::string_view body = name.substr(2, name.size() - 6);
  const std::size_t dot = body.find('.');
  if (dot == std::string_view::npos || dot == 0 || dot + 1 >= body.size())
    return false;
  char *e1 = nullptr;
  char *e2 = nullptr;
  const std::string s1(body.substr(0, dot));
  const std::string s2(body.substr(dot + 1));
  outRx = static_cast<int>(std::strtol(s1.c_str(), &e1, 10));
  outRz = static_cast<int>(std::strtol(s2.c_str(), &e2, 10));
  return e1 == s1.c_str() + s1.size() && e2 == s2.c_str() + s2.size();
}

void migrateDirectoryContents(const std::filesystem::path &srcDir,
                              const std::filesystem::path &dstDir,
                              MigrationRollbackLog &rollback,
                              std::size_t &movedFiles) {
  std::error_code ec;
  if (!std::filesystem::is_directory(srcDir, ec) || ec)
    return;
  std::vector<std::filesystem::path> entries;
  for (const auto &entry : std::filesystem::directory_iterator(srcDir, ec)) {
    if (ec)
      throw std::runtime_error("failed iterating " + srcDir.generic_string());
    if (entry.is_regular_file(ec) && !ec)
      entries.push_back(entry.path());
  }
  std::sort(entries.begin(), entries.end());
  for (const auto &srcFile : entries) {
    const auto dstFile = dstDir / srcFile.filename();
    if (!std::filesystem::exists(dstFile, ec)) {
      rollback.moveFile(srcFile, dstFile);
      ++movedFiles;
    } else {
      // Remove duplicate legacy file if modern destination already exists.
      rollback.backupFileForInPlaceEdit(srcFile);
      std::filesystem::remove(srcFile, ec);
    }
  }
  rollback.removeEmptyDir(srcDir);
}

void migrateSingleFileIfPresent(const std::filesystem::path &src,
                                const std::filesystem::path &dst,
                                MigrationRollbackLog &rollback,
                                std::size_t &count) {
  std::error_code ec;
  if (!std::filesystem::is_regular_file(src, ec) || ec)
    return;
  if (!std::filesystem::exists(dst, ec)) {
    rollback.moveFile(src, dst);
    ++count;
  }
}

std::mutex &stopwatchStoreMutex() {
  static std::mutex mtx;
  return mtx;
}

std::unordered_map<const World *, command::StopwatchStore> &
stopwatchStoreMap() {
  static std::unordered_map<const World *, command::StopwatchStore> map;
  return map;
}

bool eraseSectionListLightCaches(nbt::Tag &container, const char *listKey) {
  bool changed = false;
  if (nbt::Tag *sections = container.get(listKey);
      sections && sections->isList()) {
    for (nbt::Tag &section : sections->asList()) {
      if (!section.isCompound())
        continue;
      if (section.erase("BlockLight"))
        changed = true;
      if (section.erase("SkyLight"))
        changed = true;
    }
  }
  return changed;
}

// Mirrors Java 26.1 `WorldUpgrader.verifyChunkPos` + `verifyChunkPosAndEraseCache`.
void verifyChunkPos(const nbt::Tag &chunkRoot, int cx, int cz) {
  const nbt::Tag *posContainer = &chunkRoot;
  if (!chunkRoot.contains("xPos") && !chunkRoot.contains("zPos")) {
    if (const nbt::Tag *level = chunkRoot.get("Level");
        level && level->isCompound()) {
      posContainer = level;
    }
  }
  const nbt::Tag *xTag = posContainer->get("xPos");
  const nbt::Tag *zTag = posContainer->get("zPos");
  const int storedX =
      (xTag && xTag->isInteger()) ? static_cast<int>(xTag->asNumber()) : 0;
  const int storedZ =
      (zTag && zTag->isInteger()) ? static_cast<int>(zTag->asNumber()) : 0;
  if (storedX != cx || storedZ != cz) {
    std::cerr << "Warning: Chunk (" << cx << "," << cz
              << ") has invalid position (" << storedX << "," << storedZ
              << ")\n";
  }
}

bool eraseChunkCacheFields(nbt::Tag &chunkRoot) {
  if (!chunkRoot.isCompound())
    return false;
  bool changed = false;
  if (chunkRoot.erase("Heightmaps"))
    changed = true;
  if (chunkRoot.erase("isLightOn"))
    changed = true;
  if (eraseSectionListLightCaches(chunkRoot, "sections"))
    changed = true;
  if (eraseSectionListLightCaches(chunkRoot, "Sections"))
    changed = true;
  if (nbt::Tag *level = chunkRoot.get("Level"); level && level->isCompound()) {
    if (level->erase("Heightmaps"))
      changed = true;
    if (level->erase("isLightOn"))
      changed = true;
    if (eraseSectionListLightCaches(*level, "Sections"))
      changed = true;
    if (eraseSectionListLightCaches(*level, "sections"))
      changed = true;
  }
  return changed;
}

} // namespace

void normalizeWorldGenSettingsDocument(nbt::RootTag &document,
                                       std::int64_t fallbackSeed) {
  if (!document.value.isCompound())
    document.value = nbt::Tag::makeCompound();
  document.name.clear();
  document.value.put("DataVersion", nbt::Tag::makeInt(kCurrentWorldDataVersion));

  nbt::Tag *data = document.value.get("data");
  if (!data || !data->isCompound()) {
    document.value.put("data", nbt::Tag::makeCompound());
    data = document.value.get("data");
  }

  if (!data->get("seed") || !data->get("seed")->isLong()) {
    data->put("seed", nbt::Tag::makeLong(fallbackSeed));
  }

  if (const nbt::Tag *gs = data->get("generate_structures")) {
    const bool enabled = gs->isInteger() ? (gs->asNumber() != 0) : true;
    data->put("generate_structures", nbt::Tag::makeByte(enabled ? 1 : 0));
  } else if (const nbt::Tag *gf = data->get("generate_features")) {
    const bool enabled = gf->isInteger() ? (gf->asNumber() != 0) : true;
    data->put("generate_structures", nbt::Tag::makeByte(enabled ? 1 : 0));
  } else {
    data->put("generate_structures", nbt::Tag::makeByte(1));
  }
  data->erase("generate_features");

  nbt::Tag *dims = data->get("dimensions");
  if (!dims || !dims->isCompound()) {
    data->put("dimensions", nbt::Tag::makeCompound());
    dims = data->get("dimensions");
  }

  const std::array<std::string_view, 3> builtinDims = {
      "minecraft:overworld",
      "minecraft:the_nether",
      "minecraft:the_end",
  };
  for (std::string_view dimId : builtinDims) {
    nbt::Tag *entry = dims->get(dimId);
    if (!entry || !entry->isCompound()) {
      dims->put(std::string(dimId), nbt::Tag::makeCompound());
      entry = dims->get(dimId);
    }
    if (!entry->get("type")) {
      entry->put("type", nbt::Tag::makeString(dimId));
    }
    nbt::Tag *gen = entry->get("generator");
    if (!gen || !gen->isCompound()) {
      entry->put("generator", nbt::Tag::makeCompound());
      gen = entry->get("generator");
    }
    if (!gen->get("type") || !gen->get("type")->isString()) {
      gen->put("type", nbt::Tag::makeString("minecraft:noise"));
    }
    const nbt::Tag *genType = gen->get("type");
    if (genType && genType->isString() &&
        (genType->asStringView() == "minecraft:noise" ||
         genType->asStringView() == "noise")) {
      gen->put("type", nbt::Tag::makeString("minecraft:noise"));
      if (!gen->get("settings")) {
        gen->put("settings",
                 nbt::Tag::makeString(defaultSettingsIdForDimension(dimId)));
      }
      if (!gen->get("biome_source") || !gen->get("biome_source")->isCompound()) {
        gen->put("biome_source", makeBiomeSourceTagForDimension(dimId));
      }
    }
  }
}

bool loadWeatherSavedData(const WorldLayout &layout, WeatherState &out,
                          nbt::RootTag *outRawDocument) {
  const auto path = layout.globalSavedData("minecraft", "weather");
  auto doc = saved_data::readGzipNbt(path);
  if (!doc.has_value())
    return false;
  if (!doc->value.isCompound())
    throw nbt::Error("weather.dat root must be a compound");
  normalizeSavedDataVersionField(*doc, "minecraft:weather", "weather");

  const nbt::Tag *data = doc->value.get("data");
  if (!data || !data->isCompound())
    throw nbt::Error("weather.dat is missing 'data' compound");

  auto intOr = [](const nbt::Tag &c, std::string_view k, int fb) {
    const nbt::Tag *t = c.get(k);
    return (t && t->isInteger()) ? static_cast<int>(t->asNumber()) : fb;
  };
  auto boolOr = [](const nbt::Tag &c, std::string_view k, bool fb) {
    const nbt::Tag *t = c.get(k);
    return (t && t->isInteger()) ? (t->asNumber() != 0) : fb;
  };
  out.clearWeatherTime = intOr(*data, "clear_weather_time", 0);
  out.rainTime = intOr(*data, "rain_time", 0);
  out.thunderTime = intOr(*data, "thunder_time", 0);
  out.raining = boolOr(*data, "raining", false);
  out.thundering = boolOr(*data, "thundering", false);
  if (outRawDocument)
    *outRawDocument = std::move(*doc);
  return true;
}

bool saveWeatherSavedData(const WorldLayout &layout, const WeatherState &state,
                          const nbt::RootTag *existingDocument) {
  const auto path = layout.globalSavedData("minecraft", "weather");
  nbt::RootTag doc;
  std::optional<nbt::RootTag> diskDoc;
  if (existingDocument && existingDocument->value.isCompound()) {
    doc = *existingDocument;
  } else {
    diskDoc = saved_data::readGzipNbt(path);
    if (diskDoc && diskDoc->value.isCompound()) {
      doc = *diskDoc;
    } else {
      doc.value = nbt::Tag::makeCompound();
    }
  }
  doc.name.clear();
  doc.value.put("DataVersion", nbt::Tag::makeInt(kCurrentWorldDataVersion));
  nbt::Tag *data = doc.value.get("data");
  if (!data || !data->isCompound()) {
    doc.value.put("data", nbt::Tag::makeCompound());
    data = doc.value.get("data");
  }

  // Skip disk write if weather.dat already exists with identical fields.
  if (diskDoc.has_value()) {
    WeatherState prev{};
    const nbt::Tag *prevData = diskDoc->value.get("data");
    if (prevData && prevData->isCompound()) {
      auto iOr = [&](std::string_view k) {
        const nbt::Tag *t = prevData->get(k);
        return (t && t->isInteger()) ? static_cast<int>(t->asNumber()) : 0;
      };
      auto bOr = [&](std::string_view k) {
        const nbt::Tag *t = prevData->get(k);
        return (t && t->isInteger()) ? (t->asNumber() != 0) : false;
      };
      prev.clearWeatherTime = iOr("clear_weather_time");
      prev.rainTime = iOr("rain_time");
      prev.thunderTime = iOr("thunder_time");
      prev.raining = bOr("raining");
      prev.thundering = bOr("thundering");
      if (prev.clearWeatherTime == state.clearWeatherTime &&
          prev.rainTime == state.rainTime &&
          prev.thunderTime == state.thunderTime &&
          prev.raining == state.raining &&
          prev.thundering == state.thundering) {
        return false;
      }
    }
  }

  data->put("clear_weather_time", nbt::Tag::makeInt(state.clearWeatherTime));
  data->put("rain_time", nbt::Tag::makeInt(state.rainTime));
  data->put("thunder_time", nbt::Tag::makeInt(state.thunderTime));
  data->put("raining", nbt::Tag::makeByte(state.raining ? 1 : 0));
  data->put("thundering", nbt::Tag::makeByte(state.thundering ? 1 : 0));
  saved_data::writeGzipNbtAtomic(path, doc, false);
  return true;
}

bool loadCustomBossEventsSavedData(const WorldLayout &layout,
                                   BossBarManager &manager,
                                   nbt::RootTag *outRawDocument) {
  const auto path = layout.globalSavedData("minecraft", "custom_boss_events");
  auto doc = saved_data::readGzipNbt(path);
  if (!doc.has_value())
    return false;
  if (!doc->value.isCompound())
    throw nbt::Error("custom_boss_events.dat root must be a compound");
  normalizeSavedDataVersionField(*doc, "minecraft:custom_boss_events",
                                 "custom_boss_events");

  const nbt::Tag *data = doc->value.get("data");
  if (!data || !data->isCompound())
    throw nbt::Error("custom_boss_events.dat is missing 'data' compound");

  manager.clear();
  for (const auto &[rawId, entry] : data->asCompound()) {
    if (!entry.isCompound())
      continue;
    std::string id = rawId;
    try {
      id = normalizeDimensionId(rawId);
    } catch (const std::exception &) {
    }
    nbt::Tag nameTag = entry.get("Name") ? *entry.get("Name")
                                       : nbt::Tag::makeString(id);
    std::string displayText;
    if (auto txt = DataFixer::textComponentTagToString(nameTag))
      displayText = *txt;
    else if (nameTag.isString())
      displayText = nameTag.asString();
    else
      displayText = id;

    CustomBossBar *bar =
        manager.create(id, std::move(nameTag), std::move(displayText));
    if (!bar)
      continue;

    auto boolOr = [&](std::string_view k, bool fb) {
      const nbt::Tag *t = entry.get(k);
      return (t && t->isInteger()) ? (t->asNumber() != 0) : fb;
    };
    auto intOr = [&](std::string_view k, int fb) {
      const nbt::Tag *t = entry.get(k);
      return (t && t->isInteger()) ? static_cast<int>(t->asNumber()) : fb;
    };

    bar->visible = boolOr("Visible", false);
    bar->value = intOr("Value", 0);
    bar->max = std::max(1, intOr("Max", 100));
    bar->darkenScreen = boolOr("DarkenScreen", false);
    bar->playMusic = boolOr("PlayBossMusic", false);
    bar->createWorldFog = boolOr("CreateWorldFog", false);
    if (const nbt::Tag *col = entry.get("Color"); col && col->isString()) {
      if (auto parsed = parseBossBarColor(col->asStringView()))
        bar->color = *parsed;
    }
    if (const nbt::Tag *ov = entry.get("Overlay"); ov && ov->isString()) {
      if (auto parsed = parseBossBarOverlay(ov->asStringView()))
        bar->overlay = *parsed;
    }
    if (const nbt::Tag *players = entry.get("Players");
        players && players->isList()) {
      for (const nbt::Tag &p : players->asList()) {
        if (p.isIntArray() && p.asInts().size() == 4) {
          const std::string uuid = formatUuidWords(p.asInts());
          if (!uuid.empty())
            bar->players.insert(uuid);
        } else if (p.isString() && !p.asStringView().empty()) {
          std::array<std::int32_t, 4> words{};
          if (parseDashedUuidWords(p.asStringView(), words)) {
            const std::vector<std::int32_t> vec(words.begin(), words.end());
            const std::string uuid = formatUuidWords(vec);
            if (!uuid.empty())
              bar->players.insert(uuid);
          }
        }
      }
    }
  }
  if (outRawDocument)
    *outRawDocument = std::move(*doc);
  return true;
}

bool saveCustomBossEventsSavedData(const WorldLayout &layout,
                                   const BossBarManager &manager,
                                   const nbt::RootTag *existingDocument) {
  const auto path = layout.globalSavedData("minecraft", "custom_boss_events");
  std::error_code ec;
  const auto bars = manager.list();
  if (bars.empty() && !std::filesystem::exists(path, ec))
    return false;

  nbt::RootTag doc;
  if (existingDocument && existingDocument->value.isCompound()) {
    doc = *existingDocument;
  } else if (auto disk = saved_data::readGzipNbt(path);
             disk && disk->value.isCompound()) {
    doc = std::move(*disk);
  } else {
    doc.value = nbt::Tag::makeCompound();
  }
  doc.name.clear();
  doc.value.put("DataVersion", nbt::Tag::makeInt(kCurrentWorldDataVersion));
  nbt::Tag data = nbt::Tag::makeCompound();

  for (const CustomBossBar *bar : bars) {
    if (!bar)
      continue;
    nbt::Tag entry = nbt::Tag::makeCompound();
    if (bar->name.type() != 0) {
      entry.put("Name", bar->name);
    } else {
      nbt::Tag comp = nbt::Tag::makeCompound();
      comp.put("text", nbt::Tag::makeString(bar->displayText));
      entry.put("Name", std::move(comp));
    }
    entry.put("Visible", nbt::Tag::makeByte(bar->visible ? 1 : 0));
    entry.put("Value", nbt::Tag::makeInt(bar->value));
    entry.put("Max", nbt::Tag::makeInt(bar->max));
    entry.put("Color", nbt::Tag::makeString(bossBarColorName(bar->color)));
    entry.put("Overlay", nbt::Tag::makeString(bossBarOverlayName(bar->overlay)));
    entry.put("DarkenScreen", nbt::Tag::makeByte(bar->darkenScreen ? 1 : 0));
    entry.put("PlayBossMusic", nbt::Tag::makeByte(bar->playMusic ? 1 : 0));
    entry.put("CreateWorldFog",
              nbt::Tag::makeByte(bar->createWorldFog ? 1 : 0));

    std::vector<nbt::Tag> playerList;
    playerList.reserve(bar->players.size());
    for (const std::string &uuid : bar->players) {
      std::array<std::int32_t, 4> words{};
      if (parseDashedUuidWords(uuid, words)) {
        playerList.push_back(nbt::Tag::makeIntArray(
            {words[0], words[1], words[2], words[3]}));
      }
    }
    entry.put("Players",
              nbt::Tag::makeList(playerList.empty() ? 0 : 11,
                                 std::move(playerList)));
    data.put(bar->id, std::move(entry));
  }

  doc.value.put("data", std::move(data));
  saved_data::writeGzipNbtAtomic(path, doc, false);
  return true;
}

bool loadStopwatchesSavedData(const WorldLayout &layout,
                              command::StopwatchStore &store,
                              nbt::RootTag *outRawDocument) {
  const auto path = layout.globalSavedData("minecraft", "stopwatches");
  auto doc = saved_data::readGzipNbt(path);
  if (!doc.has_value())
    return false;
  if (!doc->value.isCompound())
    throw nbt::Error("stopwatches.dat root must be a compound");
  normalizeSavedDataVersionField(*doc, "minecraft:stopwatches", "stopwatches");

  const nbt::Tag *data = doc->value.get("data");
  if (!data || !data->isCompound())
    throw nbt::Error("stopwatches.dat is missing 'data' compound");

  store.entries.clear();
  if (const nbt::Tag *sw = data->get("stopwatches"); sw && sw->isCompound()) {
    const std::int64_t now = store.nowMs();
    for (const auto &[rawId, val] : sw->asCompound()) {
      if (!val.isInteger())
        continue;
      std::string id = rawId;
      try {
        id = normalizeDimensionId(rawId);
      } catch (const std::exception &) {
      }
      store.entries.emplace(std::move(id),
                            command::StopwatchEntry{now, val.asNumber()});
    }
  }
  if (outRawDocument)
    *outRawDocument = std::move(*doc);
  return true;
}

bool saveStopwatchesSavedData(const WorldLayout &layout,
                              const command::StopwatchStore &store,
                              const nbt::RootTag *existingDocument) {
  const auto path = layout.globalSavedData("minecraft", "stopwatches");
  std::error_code ec;
  if (store.entries.empty() && !std::filesystem::exists(path, ec))
    return false;

  nbt::RootTag doc;
  if (existingDocument && existingDocument->value.isCompound()) {
    doc = *existingDocument;
  } else if (auto disk = saved_data::readGzipNbt(path);
             disk && disk->value.isCompound()) {
    doc = std::move(*disk);
  } else {
    doc.value = nbt::Tag::makeCompound();
  }
  doc.name.clear();
  doc.value.put("DataVersion", nbt::Tag::makeInt(kCurrentWorldDataVersion));
  nbt::Tag *data = doc.value.get("data");
  if (!data || !data->isCompound()) {
    doc.value.put("data", nbt::Tag::makeCompound());
    data = doc.value.get("data");
  }

  const std::int64_t now = store.nowMs();
  nbt::Tag sw = nbt::Tag::makeCompound();
  for (const auto &[id, entry] : store.entries) {
    const std::int64_t elapsed =
        entry.accumulatedElapsedMs + (now - entry.creationTimeMs);
    sw.put(id, nbt::Tag::makeLong(elapsed));
  }
  data->put("stopwatches", std::move(sw));
  saved_data::writeGzipNbtAtomic(path, doc, false);
  return true;
}

command::StopwatchStore &stopwatchesForWorld(const World &world) {
  std::lock_guard<std::mutex> lock(stopwatchStoreMutex());
  return stopwatchStoreMap()[&world];
}

void clearStopwatchesForWorld(const World &world) {
  std::lock_guard<std::mutex> lock(stopwatchStoreMutex());
  stopwatchStoreMap().erase(&world);
}

WorldUpgradeResult WorldUpgrader::run(const WorldUpgradeOptions &options) {
  WorldUpgradeResult result;
  const WorldLayout layout = WorldLayout::detect(options.worldRoot);
  if (layout.kind() == LayoutKind::Empty) {
    result.errorMessage = "world directory has no level.dat to upgrade";
    return result;
  }

  const WorldCompatReport compat = assessWorld(
      layout, nullptr, AccessIntent::CheckOnly, /*fullScan=*/true, false);
  if (compat.tier == CompatTier::D_Refuse) {
    result.errorMessage =
        "refused upgrade (Tier D): " +
        (compat.reasons.empty() ? std::string("incompatible world")
                                : compat.reasons.front());
    return result;
  }

  if (compat.tier == CompatTier::A_ReadWrite &&
      !options.recreateRegionFiles && !options.eraseCache &&
      !scheduledEventsFileNeedsUpgrade(layout)) {
    if (compat.usedLevelDatOld) {
      std::string restoreErr;
      if (!restoreLevelDataFromOld(layout, &restoreErr)) {
        result.errorMessage =
            "failed restoring level.dat from level.dat_old: " + restoreErr;
        return result;
      }
    }
    result.ok = true;
    return result;
  }

  // Load level.dat (or fallback level.dat_old) before making any changes,
  // using the same non-throwing fallback helper as assessWorld/loadWorldMetadata.
  const LevelDatReadResult levelRead =
      readLevelDatWithFallback(layout, /*restorePrimaryFromBackup=*/false);
  if (!levelRead.root.has_value() || !levelRead.root->value.isCompound()) {
    result.errorMessage = "cannot read level.dat (" + levelRead.primaryError +
                          ") or level.dat_old (" + levelRead.fallbackError +
                          ")";
    return result;
  }
  nbt::RootTag levelRoot = *levelRead.root;
  std::string levelName = options.worldRoot.filename().string();
  if (const nbt::Tag *data = levelRoot.value.get("Data");
      data && data->isCompound()) {
    if (const nbt::Tag *ln = data->get("LevelName");
        ln && ln->isString() && !ln->asStringView().empty()) {
      levelName = ln->asString();
    }
  }

  const auto reportProgress = [&](std::string phase, std::string dimId,
                                  std::size_t total, std::size_t upgraded,
                                  std::size_t skipped, std::string item) {
    if (options.progressCallback) {
      options.progressCallback(UpgradeProgress{
          std::move(phase), std::move(dimId), total, upgraded, skipped,
          std::move(item)});
    }
  };

  // Step 1: Backup and verify before touching source.
  if (options.createBackup) {
    try {
      result.backupArchivePath = chooseBackupZipPath(
          options.worldRoot, options.backupsDir, levelName);
      reportProgress("backup", "", 0, 0, 0,
                     result.backupArchivePath.generic_string());
      createBackupZip(options.worldRoot, result.backupArchivePath,
                      result.backupFileCount);
      if (options.verifyBackup) {
        verifyBackupZip(result.backupArchivePath, result.backupFileCount);
      }
    } catch (const std::exception &ex) {
      result.errorMessage = std::string("backup failed: ") + ex.what();
      return result;
    }
  }

  MigrationRollbackLog rollback(options.worldRoot / ".tuff_upgrade_rollback");

  try {
    if (options.testFaultPoint == UpgradeFaultPoint::AfterBackup) {
      throw std::runtime_error("injected fault after backup");
    }

    // Step 2: Atomic directory & SavedData migration (keeping level.dat untouched).
    reportProgress("migrate_layout", "", 0, 0, 0, "");

    // 2a. Player directories
    auto migratePlayerDir = [&](const std::filesystem::path &src,
                                const std::filesystem::path &dst) {
      std::error_code ec;
      if (!std::filesystem::is_directory(src, ec) || ec)
        return;
      std::size_t moved = 0;
      migrateDirectoryContents(src, dst, rollback, moved);
      result.migratedPlayerFiles += moved;
      ++result.migratedDirectories;
    };
    migratePlayerDir(options.worldRoot / "playerdata", layout.playerDataDir());
    migratePlayerDir(options.worldRoot / "stats", layout.playerStatsDir());
    migratePlayerDir(options.worldRoot / "advancements",
                     layout.playerAdvancementsDir());

    // Upgrade player NBT files in players/data/ if DV < 4786
    {
      std::error_code ec;
      if (std::filesystem::is_directory(layout.playerDataDir(), ec) && !ec) {
        for (const auto &entry :
             std::filesystem::directory_iterator(layout.playerDataDir(), ec)) {
          if (ec)
            break;
          if (!entry.is_regular_file(ec) ||
              entry.path().extension() != ".dat") {
            continue;
          }
          auto pdoc = saved_data::readGzipNbt(entry.path());
          if (!pdoc || !pdoc->value.isCompound())
            continue;
          const auto pdv =
              DataFixer::extractDataVersion(pdoc->value, FixDomain::Entity);
          if (!pdv || *pdv < kCurrentWorldDataVersion) {
            (void)DataFixer::upgradeEntityNbt(*pdoc);
            pdoc->value.put("DataVersion",
                            nbt::Tag::makeInt(kCurrentWorldDataVersion));
            rollback.writeGzipNbt(entry.path(), *pdoc);
          }
        }
      }
    }

    if (options.testFaultPoint == UpgradeFaultPoint::DuringDirMigration) {
      throw std::runtime_error("injected fault during directory migration");
    }

    // 2b. Dimension directories (Overworld, Nether DIM-1, End DIM1)
    auto migrateDimension = [&](const std::filesystem::path &legacyDimRoot,
                                std::string_view dimId,
                                bool removeLegacyDimDir) {
      for (std::string_view sub : {"region", "entities", "poi"}) {
        const auto srcSub = legacyDimRoot / sub;
        std::error_code ec;
        if (!std::filesystem::is_directory(srcSub, ec) || ec)
          continue;
        std::size_t moved = 0;
        migrateDirectoryContents(srcSub, layout.dimensionRoot(dimId) / sub,
                                 rollback, moved);
        ++result.migratedDirectories;
      }
      const auto srcData = legacyDimRoot / "data";
      std::error_code ec;
      if (std::filesystem::is_directory(srcData, ec) && !ec) {
        migrateSingleFileIfPresent(
            srcData / "chunks.dat",
            layout.dimensionSavedData(dimId, "minecraft", "chunk_tickets"),
            rollback, result.extractedSavedDataFiles);
        migrateSingleFileIfPresent(
            srcData / "raids.dat",
            layout.dimensionSavedData(dimId, "minecraft", "raids"), rollback,
            result.extractedSavedDataFiles);
        migrateSingleFileIfPresent(
            srcData / "raids_end.dat",
            layout.dimensionSavedData(dimId, "minecraft", "raids"), rollback,
            result.extractedSavedDataFiles);
        migrateSingleFileIfPresent(
            srcData / "world_border.dat",
            layout.dimensionSavedData(dimId, "minecraft", "world_border"),
            rollback, result.extractedSavedDataFiles);
        if (removeLegacyDimDir)
          rollback.removeEmptyDir(srcData);
      }
      if (removeLegacyDimDir)
        rollback.removeEmptyDir(legacyDimRoot);
    };

    migrateDimension(options.worldRoot, "minecraft:overworld", false);
    migrateDimension(options.worldRoot / "DIM-1", "minecraft:the_nether", true);
    migrateDimension(options.worldRoot / "DIM1", "minecraft:the_end", true);

    // 2c. Global data/ flat files -> data/<ns>/...
    {
      const auto dataDir = options.worldRoot / "data";
      std::error_code ec;
      if (std::filesystem::is_directory(dataDir, ec) && !ec) {
        migrateSingleFileIfPresent(
            dataDir / "scoreboard.dat",
            layout.globalSavedData("minecraft", "scoreboard"), rollback,
            result.extractedSavedDataFiles);
        migrateSingleFileIfPresent(
            dataDir / "stopwatches.dat",
            layout.globalSavedData("minecraft", "stopwatches"), rollback,
            result.extractedSavedDataFiles);
        migrateSingleFileIfPresent(
            dataDir / "random_sequences.dat",
            layout.globalSavedData("minecraft", "random_sequences"), rollback,
            result.extractedSavedDataFiles);
        migrateSingleFileIfPresent(
            dataDir / "idcounts.dat",
            layout.globalSavedData("minecraft", "maps/last_id"), rollback,
            result.extractedSavedDataFiles);
        std::vector<std::filesystem::path> dataFiles;
        for (const auto &entry :
             std::filesystem::directory_iterator(dataDir, ec)) {
          if (!ec && entry.is_regular_file(ec))
            dataFiles.push_back(entry.path());
        }
        std::sort(dataFiles.begin(), dataFiles.end());
        for (const auto &f : dataFiles) {
          const std::string fname = f.filename().string();
          if (fname.starts_with("map_") && fname.ends_with(".dat") &&
              fname.size() > 8) {
            const std::string num = fname.substr(4, fname.size() - 8);
            migrateSingleFileIfPresent(
                f, layout.globalSavedData("minecraft", "maps/" + num), rollback,
                result.extractedSavedDataFiles);
          } else if (fname.starts_with("command_storage_") &&
                     fname.ends_with(".dat") && fname.size() > 20) {
            const std::string ns = fname.substr(16, fname.size() - 20);
            migrateSingleFileIfPresent(
                f, layout.globalSavedData(ns, "command_storage"), rollback,
                result.extractedSavedDataFiles);
          }
        }
      }
    }

    // 2d. Extract embedded legacy level.dat fields into SavedData files
    const auto levelSourceDv =
        DataFixer::extractDataVersion(levelRoot.value, FixDomain::LevelDat);
    nbt::Tag *dataTag = levelRoot.value.get("Data");
    if (!dataTag || !dataTag->isCompound()) {
      throw std::runtime_error("level.dat missing 'Data' compound");
    }

    auto wrapSavedDataDoc = [](nbt::Tag payload) {
      nbt::RootTag doc;
      doc.name.clear();
      doc.value = nbt::Tag::makeCompound();
      doc.value.put("DataVersion", nbt::Tag::makeInt(kCurrentWorldDataVersion));
      doc.value.put("data", std::move(payload));
      return doc;
    };

    std::error_code ec;
    // Weather
    const auto weatherPath = layout.globalSavedData("minecraft", "weather");
    if (!std::filesystem::exists(weatherPath, ec)) {
      if (const nbt::Tag *wd = dataTag->get("weather_data");
          wd && wd->isCompound()) {
        rollback.writeGzipNbt(weatherPath, wrapSavedDataDoc(*wd));
        ++result.extractedSavedDataFiles;
      } else if (dataTag->get("clearWeatherTime") || dataTag->get("rainTime") ||
                 dataTag->get("thunderTime") || dataTag->get("raining") ||
                 dataTag->get("thundering")) {
        auto iOr = [&](std::string_view k) {
          const nbt::Tag *t = dataTag->get(k);
          return (t && t->isInteger()) ? static_cast<int>(t->asNumber()) : 0;
        };
        auto bOr = [&](std::string_view k) {
          const nbt::Tag *t = dataTag->get(k);
          return (t && t->isInteger()) ? (t->asNumber() != 0) : false;
        };
        nbt::Tag wData = nbt::Tag::makeCompound();
        wData.put("clear_weather_time", nbt::Tag::makeInt(iOr("clearWeatherTime")));
        wData.put("rain_time", nbt::Tag::makeInt(iOr("rainTime")));
        wData.put("thunder_time", nbt::Tag::makeInt(iOr("thunderTime")));
        wData.put("raining", nbt::Tag::makeByte(bOr("raining") ? 1 : 0));
        wData.put("thundering", nbt::Tag::makeByte(bOr("thundering") ? 1 : 0));
        rollback.writeGzipNbt(weatherPath, wrapSavedDataDoc(std::move(wData)));
        ++result.extractedSavedDataFiles;
      }
    }
    dataTag->erase("weather_data");
    dataTag->erase("clearWeatherTime");
    dataTag->erase("rainTime");
    dataTag->erase("thunderTime");
    dataTag->erase("raining");
    dataTag->erase("thundering");

    // WorldBorder -> per-dimension world_border.dat (Nether / 8.0)
    if (dataTag->get("world_border") || dataTag->get("BorderCenterX") ||
        dataTag->get("BorderCenterZ") || dataTag->get("BorderSize")) {
      WorldBorder baseBorder;
      baseBorder.loadFromLevelData(*dataTag);
      for (const auto &[dimId, div] :
           std::array<std::pair<std::string_view, double>, 3>{
               {{"minecraft:overworld", 1.0},
                {"minecraft:the_nether", 8.0},
                {"minecraft:the_end", 1.0}}}) {
        const auto wbPath =
            layout.dimensionSavedData(dimId, "minecraft", "world_border");
        if (!std::filesystem::exists(wbPath, ec)) {
          nbt::Tag wbData = baseBorder.saveNbt();
          wbData.put("center_x",
                     nbt::Tag::makeDouble(baseBorder.centerX() / div));
          wbData.put("center_z",
                     nbt::Tag::makeDouble(baseBorder.centerZ() / div));
          rollback.writeGzipNbt(wbPath, wrapSavedDataDoc(std::move(wbData)));
          ++result.extractedSavedDataFiles;
        }
      }
    }
    dataTag->erase("world_border");
    for (std::string_view k :
         {"BorderCenterX", "BorderCenterZ", "BorderSize",
          "BorderSizeLerpTarget", "BorderSizeLerpTime", "BorderDamagePerBlock",
          "BorderSafeZone", "BorderWarningBlocks", "BorderWarningTime"}) {
      dataTag->erase(k);
    }

    // DragonFight
    if (const nbt::Tag *df = dataTag->get("dragon_fight")
                                 ? dataTag->get("dragon_fight")
                                 : dataTag->get("DragonFight");
        df && df->isCompound()) {
      const auto dfPath = layout.dimensionSavedData(
          "minecraft:the_end", "minecraft", "ender_dragon_fight");
      if (!std::filesystem::exists(dfPath, ec)) {
        rollback.writeGzipNbt(dfPath, wrapSavedDataDoc(*df));
        ++result.extractedSavedDataFiles;
      }
    }
    dataTag->erase("dragon_fight");
    dataTag->erase("DragonFight");

    // CustomBossEvents
    if (const nbt::Tag *cbe = dataTag->get("CustomBossEvents");
        cbe && cbe->isCompound()) {
      const auto cbePath =
          layout.globalSavedData("minecraft", "custom_boss_events");
      if (!std::filesystem::exists(cbePath, ec)) {
        rollback.writeGzipNbt(cbePath, wrapSavedDataDoc(*cbe));
        ++result.extractedSavedDataFiles;
      }
    }
    dataTag->erase("CustomBossEvents");

    // ScheduledEvents (Java 26.1 LevelDatToSavedDataPreparationFix.java:69-82 +
    // LevelDatToSavedDataFileFix.java:58-60,90)
    {
      const auto sePath =
          layout.globalSavedData("minecraft", "scheduled_events");
      auto normalizeEventEntry = [](const nbt::Tag &rawEvent) -> nbt::Tag {
        nbt::Tag ev = rawEvent;
        if (!ev.isCompound())
          return ev;
        if (nbt::Tag *n = ev.get("Name"); n && !ev.contains("id")) {
          ev.put("id", std::move(*n));
        }
        ev.erase("Name");
        if (nbt::Tag *t = ev.get("TriggerTime");
            t && !ev.contains("trigger_time")) {
          ev.put("trigger_time", std::move(*t));
        }
        ev.erase("TriggerTime");
        if (nbt::Tag *cb = ev.get("Callback"); cb && !ev.contains("callback")) {
          nbt::Tag movedCb = std::move(*cb);
          ev.erase("Callback");
          ev.put("callback", std::move(movedCb));
        } else {
          ev.erase("Callback");
        }
        if (nbt::Tag *cb = ev.get("callback"); cb && cb->isCompound()) {
          if (nbt::Tag *ct = cb->get("Type"); ct && !cb->contains("type")) {
            cb->put("type", std::move(*ct));
          }
          cb->erase("Type");
          if (nbt::Tag *cn = cb->get("Name"); cn && !cb->contains("id")) {
            cb->put("id", std::move(*cn));
          }
          cb->erase("Name");
          if (nbt::Tag *ct = cb->get("type"); ct && ct->isString()) {
            const std::string_view tv = ct->asStringView();
            if (tv == "function")
              cb->put("type", nbt::Tag::makeString("minecraft:function"));
            else if (tv == "function_tag")
              cb->put("type", nbt::Tag::makeString("minecraft:function_tag"));
          }
        }
        return ev;
      };

      if (const nbt::Tag *se = dataTag->get("scheduled_events");
          se && se->isCompound()) {
        if (!std::filesystem::exists(sePath, ec)) {
          nbt::Tag payload = *se;
          if (nbt::Tag *evs = payload.get("events"); evs && evs->isList()) {
            for (nbt::Tag &ev : evs->asList())
              ev = normalizeEventEntry(ev);
          }
          rollback.writeGzipNbt(sePath, wrapSavedDataDoc(std::move(payload)));
          ++result.extractedSavedDataFiles;
        }
      } else if (const nbt::Tag *legacySe = dataTag->get("ScheduledEvents")) {
        if (!std::filesystem::exists(sePath, ec)) {
          if (legacySe->isList()) {
            std::vector<nbt::Tag> converted;
            converted.reserve(legacySe->asList().size());
            for (const nbt::Tag &rawEv : legacySe->asList()) {
              if (rawEv.isCompound())
                converted.push_back(normalizeEventEntry(rawEv));
            }
            nbt::Tag payload = nbt::Tag::makeCompound();
            payload.put("events", nbt::Tag::makeList(10, std::move(converted)));
            rollback.writeGzipNbt(sePath, wrapSavedDataDoc(std::move(payload)));
            ++result.extractedSavedDataFiles;
          } else if (legacySe->isCompound()) {
            nbt::Tag payload = *legacySe;
            if (nbt::Tag *evs = payload.get("events"); evs && evs->isList()) {
              for (nbt::Tag &ev : evs->asList())
                ev = normalizeEventEntry(ev);
            }
            rollback.writeGzipNbt(sePath, wrapSavedDataDoc(std::move(payload)));
            ++result.extractedSavedDataFiles;
          }
        }
      }
      if (std::filesystem::is_regular_file(sePath, ec) && !ec) {
        // Java 26.1 LevelDatToSavedDataFileFix writes scheduled_events.dat at
        // DataVersion 4772; upgrade & stamp any existing < 4786 file to 4786.
        try {
          auto seDoc = saved_data::readGzipNbt(sePath);
          if (seDoc && seDoc->value.isCompound()) {
            const nbt::Tag *dvTag = seDoc->value.get("DataVersion");
            std::int64_t dv = SavedData::kDefaultMissingDataVersion;
            bool shouldUpgrade = false;
            if (!dvTag) {
              seDoc->value.put(
                  "DataVersion",
                  nbt::Tag::makeInt(SavedData::kDefaultMissingDataVersion));
              shouldUpgrade = true;
            } else if (tryReadNumericDataVersion(*dvTag, dv)) {
              if (dv >= 0 && dv < kCurrentWorldDataVersion) {
                seDoc->value.put("DataVersion",
                                 nbt::Tag::makeInt(static_cast<std::int32_t>(dv)));
                shouldUpgrade = true;
              }
            } else if (!dvTag->isNumeric()) {
              seDoc->value.put(
                  "DataVersion",
                  nbt::Tag::makeInt(SavedData::kDefaultMissingDataVersion));
              shouldUpgrade = true;
            }
            if (shouldUpgrade) {
              (void)DataFixer::upgradeSavedDataNbt(*seDoc, "scheduled_events");
              seDoc->value.put("DataVersion",
                               nbt::Tag::makeInt(kCurrentWorldDataVersion));
              rollback.writeGzipNbt(sePath, *seDoc);
              ++result.extractedSavedDataFiles;
            }
          }
        } catch (const std::exception &ex) {
          std::cerr << "Warning: could not upgrade existing scheduled_events.dat: "
                    << ex.what() << '\n';
        }
      }
      dataTag->erase("scheduled_events");
      dataTag->erase("ScheduledEvents");
    }

    // GameRules
    if (dataTag->get("game_rules") || dataTag->get("GameRules")) {
      const auto grPath = layout.globalSavedData("minecraft", "game_rules");
      if (!std::filesystem::exists(grPath, ec)) {
        const WorldGameRules rules = loadWorldGameRulesFromLevel(levelRoot);
        nbt::RootTag grDoc = wrapSavedDataDoc(nbt::Tag::makeCompound());
        // Write canonical 26.1 game_rules.dat via a temp save or rollback write
        rollback.ensureDir(grPath.parent_path());
        rollback.writeGzipNbt(grPath, grDoc);
        saveWorldGameRules(options.worldRoot, rules);
        ++result.extractedSavedDataFiles;
      }
    }
    dataTag->erase("game_rules");
    dataTag->erase("GameRules");

    // WorldGenSettings (either from existing world_gen_settings.dat or embedded in level.dat)
    {
      const auto wgsPath =
          layout.globalSavedData("minecraft", "world_gen_settings");
      std::int64_t seed = 0;
      if (const nbt::Tag *rs = dataTag->get("RandomSeed");
          rs && rs->isInteger()) {
        seed = rs->asNumber();
      }
      if (std::filesystem::is_regular_file(wgsPath, ec) && !ec) {
        auto wgsDoc = saved_data::readGzipNbt(wgsPath);
        if (wgsDoc && wgsDoc->value.isCompound()) {
          normalizeWorldGenSettingsDocument(*wgsDoc, seed);
          rollback.writeGzipNbt(wgsPath, *wgsDoc);
        }
      } else if (const nbt::Tag *embeddedWgs = dataTag->get("world_gen_settings")
                                                   ? dataTag->get("world_gen_settings")
                                                   : dataTag->get("WorldGenSettings");
                 embeddedWgs && embeddedWgs->isCompound()) {
        nbt::RootTag wgsDoc = wrapSavedDataDoc(*embeddedWgs);
        normalizeWorldGenSettingsDocument(wgsDoc, seed);
        rollback.writeGzipNbt(wgsPath, wgsDoc);
        ++result.extractedSavedDataFiles;
      }
      dataTag->erase("world_gen_settings");
      dataTag->erase("WorldGenSettings");
    }

    // WorldClocks (Java 26.1 DayTimeToClockFix.java:15-29 +
    // LevelDatToSavedDataFileFix.java:76-95)
    {
      const auto wcPath = layout.globalSavedData("minecraft", "world_clocks");
      if (const nbt::Tag *wc = dataTag->get("world_clocks");
          wc && wc->isCompound()) {
        if (!std::filesystem::exists(wcPath, ec)) {
          rollback.writeGzipNbt(wcPath, wrapSavedDataDoc(*wc));
          ++result.extractedSavedDataFiles;
        }
      } else if ((!levelSourceDv || *levelSourceDv < 4766) ||
                 dataTag->contains("DayTime")) {
        if (!std::filesystem::exists(wcPath, ec)) {
          std::int64_t gameTime = 0;
          if (const nbt::Tag *t = dataTag->get("Time"); t && t->isInteger()) {
            gameTime = t->asNumber();
          }
          std::int64_t dayTime = gameTime;
          if (const nbt::Tag *dt = dataTag->get("DayTime");
              dt && dt->isInteger()) {
            dayTime = dt->asNumber();
          }
          nbt::Tag owClock = nbt::Tag::makeCompound();
          owClock.put("total_ticks", nbt::Tag::makeLong(dayTime));
          owClock.put("paused", nbt::Tag::makeByte(0));
          nbt::Tag clocks = nbt::Tag::makeCompound();
          clocks.put("minecraft:overworld", std::move(owClock));
          rollback.writeGzipNbt(wcPath, wrapSavedDataDoc(std::move(clocks)));
          ++result.extractedSavedDataFiles;
        }
      }
      dataTag->erase("world_clocks");
      dataTag->erase("DayTime");
    }

    // WanderingTrader
    if (const nbt::Tag *wt = dataTag->get("wandering_trader_migration_data");
        wt && wt->isCompound()) {
      const auto wtPath =
          layout.globalSavedData("minecraft", "wandering_trader");
      if (!std::filesystem::exists(wtPath, ec)) {
        rollback.writeGzipNbt(wtPath, wrapSavedDataDoc(*wt));
        ++result.extractedSavedDataFiles;
      }
    }
    dataTag->erase("wandering_trader_migration_data");
    dataTag->erase("WanderingTraderId");
    dataTag->erase("WanderingTraderSpawnChance");
    dataTag->erase("WanderingTraderSpawnDelay");

    // Step 3: Upgrade all region & entity chunks via DataFixer.
    std::unordered_map<std::string, std::string> dimensionGeneratorTypes;
    {
      const auto wgsPath =
          layout.globalSavedData("minecraft", "world_gen_settings");
      if (std::filesystem::is_regular_file(wgsPath, ec) && !ec) {
        try {
          auto wgsDoc = saved_data::readGzipNbt(wgsPath);
          if (wgsDoc && wgsDoc->value.isCompound()) {
            if (const nbt::Tag *wgsData = wgsDoc->value.get("data");
                wgsData && wgsData->isCompound()) {
              if (const nbt::Tag *dims = wgsData->get("dimensions");
                  dims && dims->isCompound()) {
                for (const auto &[rawDim, dimEntry] : dims->asCompound()) {
                  if (!dimEntry.isCompound())
                    continue;
                  const nbt::Tag *gen = dimEntry.get("generator");
                  if (!gen || !gen->isCompound())
                    continue;
                  if (const nbt::Tag *gt = gen->get("type");
                      gt && gt->isString()) {
                    dimensionGeneratorTypes[normalizeDimensionId(rawDim)] =
                        gt->asString();
                  }
                }
              }
            }
          }
        } catch (const std::exception &) {
        }
      }
    }

    std::vector<std::pair<std::string, std::filesystem::path>> dimDirs;
    const auto dimsRoot = options.worldRoot / "dimensions";
    if (std::filesystem::is_directory(dimsRoot, ec) && !ec) {
      for (const auto &nsEntry :
           std::filesystem::directory_iterator(dimsRoot, ec)) {
        if (ec || !nsEntry.is_directory(ec))
          continue;
        const std::string ns = nsEntry.path().filename().string();
        for (const auto &subEntry :
             std::filesystem::recursive_directory_iterator(nsEntry.path(), ec)) {
          if (ec)
            break;
          if (subEntry.is_directory(ec)) {
            const auto dirName = subEntry.path().filename();
            if (dirName == "region" || dirName == "entities" ||
                dirName == "poi") {
              const auto dimRoot = subEntry.path().parent_path();
              const auto rel = dimRoot.lexically_relative(nsEntry.path());
              dimDirs.emplace_back(ns + ":" + rel.generic_string(), dimRoot);
            }
          }
        }
      }
    }
    std::sort(dimDirs.begin(), dimDirs.end());
    dimDirs.erase(std::unique(dimDirs.begin(), dimDirs.end()), dimDirs.end());

    auto upgradeMcaDir = [&](const std::string &dimId,
                             const std::filesystem::path &dir,
                             bool isEntities) {
      if (!std::filesystem::is_directory(dir, ec) || ec)
        return;
      std::vector<std::filesystem::path> mcaFiles;
      for (const auto &entry : std::filesystem::directory_iterator(dir, ec)) {
        if (ec)
          break;
        if (entry.is_regular_file(ec) && entry.path().extension() == ".mca")
          mcaFiles.push_back(entry.path());
      }
      std::sort(mcaFiles.begin(), mcaFiles.end());

      for (const auto &mcaPath : mcaFiles) {
        int rx = 0;
        int rz = 0;
        if (!parseMcaFilename(mcaPath.filename().string(), rx, rz))
          continue;
        std::ifstream in(mcaPath, std::ios::binary);
        if (!in)
          continue;
        std::array<std::uint8_t, 4096> locations{};
        if (!in.read(reinterpret_cast<char *>(locations.data()),
                     static_cast<std::streamsize>(locations.size()))) {
          continue;
        }
        in.close();

        bool mcaBackedUp = false;
        for (std::size_t slot = 0; slot < 1024; ++slot) {
          if (be32(locations.data() + slot * 4) == 0)
            continue;
          const int cx = rx * 32 + static_cast<int>(slot % 32);
          const int cz = rz * 32 + static_cast<int>(slot / 32);
          const auto rr = region::readChunkNbt(dir, cx, cz);
          if (rr.status == region::ReadStatus::Missing)
            continue;
          if (rr.status != region::ReadStatus::Found) {
            throw std::runtime_error("corrupt chunk during upgrade (" +
                                     std::to_string(cx) + "," +
                                     std::to_string(cz) + "): " + rr.detail);
          }
          nbt::RootTag chunkDoc = nbt::parseRoot(rr.nbt);
          const auto dv = DataFixer::extractDataVersion(
              chunkDoc.value, isEntities ? FixDomain::Entity : FixDomain::Chunk);
          const bool needsFix =
              !dv.has_value() || *dv < kCurrentWorldDataVersion;
          if (needsFix) {
            if (isEntities) {
              (void)DataFixer::upgradeEntityChunkNbt(chunkDoc);
              chunkDoc.value.put("DataVersion",
                                 nbt::Tag::makeInt(kCurrentWorldDataVersion));
            } else {
              std::string genType = "minecraft:noise";
              if (auto it = dimensionGeneratorTypes.find(dimId);
                  it != dimensionGeneratorTypes.end() && !it->second.empty()) {
                genType = it->second;
              }
              nbt::Tag ctxTag = nbt::Tag::makeCompound();
              ctxTag.put("dimension", nbt::Tag::makeString(dimId));
              ctxTag.put("generator", nbt::Tag::makeString(genType));
              chunkDoc.value.put("__context", std::move(ctxTag));
              (void)DataFixer::upgradeChunkNbt(chunkDoc, dimId);
              chunkDoc.value.erase("__context");
            }
          }
          bool cacheErased = false;
          if (!isEntities) {
            verifyChunkPos(chunkDoc.value, cx, cz);
            if (options.eraseCache) {
              cacheErased = eraseChunkCacheFields(chunkDoc.value);
            }
          }
          if (needsFix || cacheErased || options.recreateRegionFiles) {
            if (!mcaBackedUp) {
              rollback.backupFileForInPlaceEdit(mcaPath);
              mcaBackedUp = true;
            }
            const auto mccPath = dir / ("c." + std::to_string(cx) + "." +
                                        std::to_string(cz) + ".mcc");
            if (std::filesystem::exists(mccPath, ec))
              rollback.backupFileForInPlaceEdit(mccPath);

            const auto outBytes = nbt::writeRoot(chunkDoc);
            (void)region::writeChunkNbt(dir, cx, cz, outBytes);
            ++result.upgradedChunks;
          } else {
            ++result.skippedChunks;
          }

          if (!isEntities) {
            reportProgress("upgrade_chunks", dimId, 0, result.upgradedChunks,
                           result.skippedChunks,
                           std::to_string(cx) + "," + std::to_string(cz));
          }
        }
        if (!isEntities && options.testFaultPoint ==
                               UpgradeFaultPoint::DuringChunkUpgrade) {
          throw std::runtime_error("injected fault during chunk upgrade");
        }
      }
    };

    // Matches 26.1 WorldUpgrader POI pass (WorldUpgrader.java:123-131,
    // RegionStorageUpgrader.java:222-251): decode each poi/r.*.mca chunk with
    // default missing DataVersion 1945 (running ReorganizePoi / PoiTypeRenameFix /
    // ForcePoiRebuild / PoiTypeRemoveFix) and re-encode at DataVersion 4786 when
    // upgraded or recreating region files.
    auto upgradePoiMcaDir = [&](const std::string &dimId,
                                const std::filesystem::path &dir) {
      if (!std::filesystem::is_directory(dir, ec) || ec)
        return;
      std::vector<std::filesystem::path> mcaFiles;
      for (const auto &entry : std::filesystem::directory_iterator(dir, ec)) {
        if (ec)
          break;
        if (entry.is_regular_file(ec) && entry.path().extension() == ".mca")
          mcaFiles.push_back(entry.path());
      }
      std::sort(mcaFiles.begin(), mcaFiles.end());

      constexpr int kPoiMinSectionY = -128;
      constexpr int kPoiMaxSectionY = 127;

      for (const auto &mcaPath : mcaFiles) {
        int rx = 0;
        int rz = 0;
        if (!parseMcaFilename(mcaPath.filename().string(), rx, rz))
          continue;
        std::ifstream in(mcaPath, std::ios::binary);
        if (!in)
          continue;
        std::array<std::uint8_t, 4096> locations{};
        if (!in.read(reinterpret_cast<char *>(locations.data()),
                     static_cast<std::streamsize>(locations.size()))) {
          continue;
        }
        in.close();

        bool mcaBackedUp = false;
        for (std::size_t slot = 0; slot < 1024; ++slot) {
          if (be32(locations.data() + slot * 4) == 0)
            continue;
          const int cx = rx * 32 + static_cast<int>(slot % 32);
          const int cz = rz * 32 + static_cast<int>(slot / 32);
          const auto rr = region::readChunkNbt(dir, cx, cz);
          if (rr.status == region::ReadStatus::Missing)
            continue;
          // Matches Java 26.1 RegionFile.createExternalChunkInputStream /
          // doesChunkExist (RegionFile.java:192-197,244-246) and
          // RegionStorageUpgrader.tryProcessOnePosition (line 222):
          // missing external .mcc payload logs a warning and skips that slot
          // rather than aborting and rolling back the entire world upgrade.
          if (rr.status == region::ReadStatus::Corrupt &&
              rr.detail.find("external chunk file missing") !=
                  std::string::npos) {
            std::cerr << "Warning: skipping POI chunk (" << cx << "," << cz
                      << ") in " << dimId << " during upgrade: " << rr.detail
                      << "\n";
            ++result.skippedChunks;
            reportProgress("upgrade_poi", dimId, 0, result.upgradedChunks,
                           result.skippedChunks,
                           std::to_string(cx) + "," + std::to_string(cz));
            continue;
          }
          if (rr.status != region::ReadStatus::Found) {
            throw std::runtime_error("corrupt poi chunk during upgrade (" +
                                     std::to_string(cx) + "," +
                                     std::to_string(cz) + "): " + rr.detail);
          }
          const DecodedPoiChunk decoded =
              decodePoiChunk(rr.nbt, kPoiMinSectionY, kPoiMaxSectionY);
          if (decoded.status != DecodedPoiChunk::Status::Ok) {
            throw std::runtime_error("invalid poi chunk during upgrade (" +
                                     std::to_string(cx) + "," +
                                     std::to_string(cz) + "): " +
                                     decoded.detail);
          }
          const bool needsWrite =
              decoded.upgraded ||
              decoded.sourceDataVersion < kCurrentWorldDataVersion ||
              options.recreateRegionFiles;
          if (needsWrite) {
            if (!mcaBackedUp) {
              rollback.backupFileForInPlaceEdit(mcaPath);
              mcaBackedUp = true;
            }
            const auto mccPath = dir / ("c." + std::to_string(cx) + "." +
                                        std::to_string(cz) + ".mcc");
            if (std::filesystem::exists(mccPath, ec))
              rollback.backupFileForInPlaceEdit(mccPath);

            PoiChunkColumn column;
            int minSec = 0;
            int secCount = 0;
            if (!decoded.sections.empty()) {
              minSec = decoded.sections.front().sectionY;
              int maxSec = minSec;
              for (const DecodedPoiSection &sec : decoded.sections) {
                minSec = std::min(minSec, sec.sectionY);
                maxSec = std::max(maxSec, sec.sectionY);
              }
              secCount = maxSec - minSec + 1;
              column.ensureSectionCapacity(secCount);
              for (const DecodedPoiSection &sec : decoded.sections) {
                const int idx = sec.sectionY - minSec;
                auto &slotPtr = column.sections[static_cast<std::size_t>(idx)];
                if (!slotPtr)
                  slotPtr = std::make_unique<PoiSection>();
                slotPtr->valid = sec.valid;
                for (const PackedPoiEntry entry : sec.entries) {
                  (void)slotPtr->add(entry.localPos(), entry.type(),
                                     entry.freeTickets());
                }
              }
            }
            const auto outBytes =
                encodePoiChunk(cx, cz, minSec, secCount, column);
            (void)region::writeChunkNbt(dir, cx, cz, outBytes);
            ++result.upgradedChunks;
          } else {
            ++result.skippedChunks;
          }
          reportProgress("upgrade_poi", dimId, 0, result.upgradedChunks,
                         result.skippedChunks,
                         std::to_string(cx) + "," + std::to_string(cz));
        }
      }
    };

    for (const auto &[dimId, dimRoot] : dimDirs) {
      upgradeMcaDir(dimId, dimRoot / "region", false);
      upgradeMcaDir(dimId, dimRoot / "entities", true);
      upgradePoiMcaDir(dimId, dimRoot / "poi");
    }

    if (options.testFaultPoint == UpgradeFaultPoint::BeforeWriteLevelDat) {
      throw std::runtime_error("injected fault before writing level.dat");
    }

    // Step 4: Write level.dat LAST (DataVersion = 4786, version = 19133)
    // so an interrupted upgrade never leaves a Mixed layout.
    reportProgress("commit_level_dat", "", 0, result.upgradedChunks,
                   result.skippedChunks, layout.levelDat().generic_string());
    (void)DataFixer::upgradeLevelDatNbt(levelRoot);
    nbt::Tag *finalData = levelRoot.value.get("Data");
    if (!finalData || !finalData->isCompound()) {
      throw std::runtime_error("level.dat missing 'Data' after upgrade");
    }
    finalData->put("DataVersion", nbt::Tag::makeInt(kCurrentWorldDataVersion));
    finalData->put("version", nbt::Tag::makeInt(kRegionFormatAnvil));
    nbt::Tag verTag = nbt::Tag::makeCompound();
    verTag.put("Id", nbt::Tag::makeInt(kCurrentWorldDataVersion));
    verTag.put("Name", nbt::Tag::makeString("26.1"));
    verTag.put("Series", nbt::Tag::makeString("main"));
    verTag.put("Snapshot", nbt::Tag::makeByte(0));
    finalData->put("Version", std::move(verTag));

    if (levelRead.usedFallback) {
      // Preserve any corrupt level.dat as level.dat_corrupted_<timestamp>
      // and avoid overwriting the valid level.dat_old with corrupt bytes.
      std::string restoreErr;
      if (!restoreLevelDataFromOld(layout, &restoreErr)) {
        std::cerr << "Warning: could not restore corrupt level.dat from "
                     "level.dat_old before commit; preserving existing "
                     "level.dat_old ("
                  << restoreErr << ")\n";
      }
    }
    saved_data::writeGzipNbtAtomic(layout.levelDat(), levelRoot,
                                   /*keepOldBackup=*/!levelRead.usedFallback);
    rollback.cleanup();
    result.ok = true;
    return result;
  } catch (const std::exception &ex) {
    rollback.rollback();
    result.rolledBack = true;
    result.errorMessage = ex.what();
    return result;
  }
}

} // namespace tuff::storage
