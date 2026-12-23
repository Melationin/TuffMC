#include "tuff/world/chunk/atomic_journal.hpp"

#include <zlib.h>

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <limits>
#include <memory>
#include <mutex>
#include <set>
#include <system_error>
#include <unordered_map>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <fcntl.h>
#include <io.h>
#include <windows.h>
#else
#include <fcntl.h>
#include <unistd.h>
#endif

namespace tuff {
namespace {

constexpr char kWalMagic[8] = {'T', 'U', 'F', 'F', 'W', 'A', 'L', '1'};
constexpr char kCommitMagic[8] = {'T', 'U', 'F', 'F', 'C', 'M', 'T', '1'};
constexpr std::uint32_t kFormatVersion = 1;
constexpr std::uint8_t kKindFilePayload = 1;
constexpr std::uint8_t kKindRegionChunk = 2;

std::mutex &journalWorldMutex(const std::filesystem::path &worldDir) {
  std::error_code ec;
  std::filesystem::path norm = std::filesystem::weakly_canonical(worldDir, ec);
  if (ec)
    norm = worldDir.lexically_normal();
  static std::mutex mapMutex;
  static std::unordered_map<std::string, std::unique_ptr<std::mutex>> byPath;
  std::lock_guard<std::mutex> guard(mapMutex);
  auto &slot = byPath[norm.generic_string()];
  if (!slot)
    slot = std::make_unique<std::mutex>();
  return *slot;
}

std::uint64_t nextTransactionId() noexcept {
  static std::atomic<std::uint64_t> counter{
      static_cast<std::uint64_t>(
          std::chrono::steady_clock::now().time_since_epoch().count())};
  return counter.fetch_add(1, std::memory_order_relaxed) + 1;
}

void appendU8(std::vector<std::uint8_t> &buf, std::uint8_t v) {
  buf.push_back(v);
}

void appendU32(std::vector<std::uint8_t> &buf, std::uint32_t v) {
  for (int i = 0; i < 4; ++i)
    buf.push_back(static_cast<std::uint8_t>((v >> (i * 8)) & 0xFFU));
}

void appendI32(std::vector<std::uint8_t> &buf, std::int32_t v) {
  appendU32(buf, static_cast<std::uint32_t>(v));
}

void appendU64(std::vector<std::uint8_t> &buf, std::uint64_t v) {
  for (int i = 0; i < 8; ++i)
    buf.push_back(static_cast<std::uint8_t>((v >> (i * 8)) & 0xFFU));
}

void appendBytes(std::vector<std::uint8_t> &buf,
                 std::span<const std::uint8_t> data) {
  buf.insert(buf.end(), data.begin(), data.end());
}

void appendString(std::vector<std::uint8_t> &buf, std::string_view s) {
  if (s.size() > std::numeric_limits<std::uint32_t>::max())
    throw AtomicJournalError("journal path exceeds maximum length");
  appendU32(buf, static_cast<std::uint32_t>(s.size()));
  buf.insert(buf.end(), reinterpret_cast<const std::uint8_t *>(s.data()),
             reinterpret_cast<const std::uint8_t *>(s.data() + s.size()));
}

class BinaryReader {
public:
  explicit BinaryReader(std::span<const std::uint8_t> data) : data_(data) {}

  std::size_t remaining() const noexcept { return data_.size() - pos_; }

  void readExact(void *dst, std::size_t count) {
    if (count > remaining())
      throw AtomicJournalError("truncated journal record");
    if (count > 0)
      std::memcpy(dst, data_.data() + pos_, count);
    pos_ += count;
  }

  std::uint8_t readU8() {
    if (remaining() < 1)
      throw AtomicJournalError("truncated journal u8");
    return data_[pos_++];
  }

  std::uint32_t readU32() {
    if (remaining() < 4)
      throw AtomicJournalError("truncated journal u32");
    std::uint32_t v = 0;
    for (int i = 0; i < 4; ++i)
      v |= static_cast<std::uint32_t>(data_[pos_ + i]) << (i * 8);
    pos_ += 4;
    return v;
  }

  std::int32_t readI32() { return static_cast<std::int32_t>(readU32()); }

  std::uint64_t readU64() {
    if (remaining() < 8)
      throw AtomicJournalError("truncated journal u64");
    std::uint64_t v = 0;
    for (int i = 0; i < 8; ++i)
      v |= static_cast<std::uint64_t>(data_[pos_ + i]) << (i * 8);
    pos_ += 8;
    return v;
  }

  std::string readString() {
    const std::uint32_t len = readU32();
    if (len > remaining())
      throw AtomicJournalError("truncated journal path string");
    std::string out(reinterpret_cast<const char *>(data_.data() + pos_), len);
    pos_ += len;
    return out;
  }

  std::vector<std::uint8_t> readBytes(std::uint64_t len) {
    if (len > remaining())
      throw AtomicJournalError("truncated journal payload bytes");
    std::vector<std::uint8_t> out(data_.begin() + static_cast<std::ptrdiff_t>(pos_),
                                  data_.begin() +
                                      static_cast<std::ptrdiff_t>(pos_ + len));
    pos_ += static_cast<std::size_t>(len);
    return out;
  }

private:
  std::span<const std::uint8_t> data_;
  std::size_t pos_ = 0;
};

std::filesystem::path validateRelativeSubPath(const std::filesystem::path &rel) {
  if (rel.empty() || rel.is_absolute() || rel.has_root_path() ||
      rel.has_root_name()) {
    throw AtomicJournalError("journal path must be relative to world directory: " +
                             rel.string());
  }
  const std::filesystem::path normalized = rel.lexically_normal();
  if (normalized.empty() || normalized == ".")
    throw AtomicJournalError("journal path must not be empty or '.'");
  for (const auto &part : normalized) {
    if (part == "..") {
      throw AtomicJournalError("journal path must not escape world directory: " +
                               rel.string());
    }
  }
  return normalized;
}

void syncDirectory(const std::filesystem::path &dir) {
  if (dir.empty())
    return;
#ifdef _WIN32
  HANDLE h = ::CreateFileW(
      dir.c_str(), GENERIC_READ | GENERIC_WRITE,
      FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
      OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, nullptr);
  if (h == INVALID_HANDLE_VALUE) {
    h = ::CreateFileW(
        dir.c_str(), GENERIC_READ,
        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
        OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, nullptr);
  }
  if (h == INVALID_HANDLE_VALUE) {
    throw AtomicJournalError("failed to open directory for sync: " +
                             dir.string());
  }
  const BOOL ok = ::FlushFileBuffers(h);
  const DWORD errCode = ok ? 0 : ::GetLastError();
  ::CloseHandle(h);
  if (!ok && errCode != ERROR_ACCESS_DENIED &&
      errCode != ERROR_INVALID_FUNCTION) {
    throw AtomicJournalError("failed to flush directory " + dir.string() +
                             " (code " + std::to_string(errCode) + ")");
  }
#else
  const int fd = ::open(dir.c_str(), O_RDONLY | O_DIRECTORY);
  if (fd < 0) {
    throw AtomicJournalError("failed to open directory for fsync " +
                             dir.string() + ": " + std::strerror(errno));
  }
  while (::fsync(fd) != 0) {
    if (errno == EINTR)
      continue;
    if (errno == EINVAL || errno == EROFS)
      break;
    const int err = errno;
    ::close(fd);
    throw AtomicJournalError("failed to fsync directory " + dir.string() +
                             ": " + std::strerror(err));
  }
  ::close(fd);
#endif
}

void writeAndSyncBytesToFile(const std::filesystem::path &path,
                             std::span<const std::uint8_t> data) {
  if (const auto parent = path.parent_path(); !parent.empty())
    std::filesystem::create_directories(parent);
#ifdef _WIN32
  const int fd = ::_wopen(path.c_str(),
                          _O_WRONLY | _O_CREAT | _O_TRUNC | _O_BINARY,
                          _S_IREAD | _S_IWRITE);
  if (fd < 0) {
    throw AtomicJournalError("failed to open journal file for writing: " +
                             path.string());
  }
  std::size_t offset = 0;
  while (offset < data.size()) {
    const unsigned int chunk = static_cast<unsigned int>(
        std::min<std::size_t>(data.size() - offset, 1U << 30));
    const int n = ::_write(fd, data.data() + offset, chunk);
    if (n <= 0) {
      ::_close(fd);
      throw AtomicJournalError("failed while writing file: " + path.string());
    }
    offset += static_cast<std::size_t>(n);
  }
  if (::_commit(fd) != 0) {
    ::_close(fd);
    throw AtomicJournalError("failed to fsync/_commit file: " + path.string());
  }
  ::_close(fd);
#else
  const int fd = ::open(path.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0644);
  if (fd < 0) {
    throw AtomicJournalError("failed to open journal file for writing: " +
                             path.string());
  }
  std::size_t offset = 0;
  while (offset < data.size()) {
    const ssize_t n = ::write(fd, data.data() + offset, data.size() - offset);
    if (n < 0) {
      if (errno == EINTR)
        continue;
      ::close(fd);
      throw AtomicJournalError("failed while writing file: " + path.string());
    }
    offset += static_cast<std::size_t>(n);
  }
  while (::fsync(fd) != 0) {
    if (errno == EINTR)
      continue;
    ::close(fd);
    throw AtomicJournalError("failed to fsync file: " + path.string());
  }
  ::close(fd);
#endif
}

void syncExistingFile(const std::filesystem::path &path) {
  if (!std::filesystem::exists(path))
    return;
#ifdef _WIN32
  HANDLE h = ::CreateFileW(
      path.c_str(), GENERIC_READ | GENERIC_WRITE,
      FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
      OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
  if (h == INVALID_HANDLE_VALUE) {
    throw AtomicJournalError("failed to open target file for flush: " +
                             path.string());
  }
  const BOOL ok = ::FlushFileBuffers(h);
  ::CloseHandle(h);
  if (!ok) {
    throw AtomicJournalError("failed to flush target file: " + path.string());
  }
#else
  int fd = ::open(path.c_str(), O_RDWR);
  if (fd < 0)
    fd = ::open(path.c_str(), O_RDONLY);
  if (fd < 0) {
    throw AtomicJournalError("failed to open target file for fsync: " +
                             path.string());
  }
  while (::fsync(fd) != 0) {
    if (errno == EINTR)
      continue;
    ::close(fd);
    throw AtomicJournalError("failed to fsync target file: " + path.string());
  }
  ::close(fd);
#endif
}

std::vector<std::uint8_t> readAllBytes(const std::filesystem::path &path) {
  std::ifstream in(path, std::ios::binary | std::ios::ate);
  if (!in.is_open())
    throw AtomicJournalError("failed to open file for reading: " + path.string());
  const std::streamoff size = in.tellg();
  if (size < 0)
    throw AtomicJournalError("failed to query size of file: " + path.string());
  std::vector<std::uint8_t> out(static_cast<std::size_t>(size));
  in.seekg(0, std::ios::beg);
  if (!out.empty()) {
    in.read(reinterpret_cast<char *>(out.data()), size);
    if (!in)
      throw AtomicJournalError("failed to read file contents: " + path.string());
  }
  return out;
}

void atomicReplaceFile(const std::filesystem::path &tempPath,
                       const std::filesystem::path &targetPath) {
#ifdef _WIN32
  if (!::MoveFileExW(tempPath.c_str(), targetPath.c_str(),
                     MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
    throw AtomicJournalError("failed to replace file atomically: " +
                             targetPath.string());
  }
#else
  std::error_code ec;
  std::filesystem::rename(tempPath, targetPath, ec);
  if (ec) {
    throw AtomicJournalError("failed to replace file atomically: " +
                             targetPath.string() + ": " + ec.message());
  }
#endif
  syncDirectory(targetPath.parent_path());
}

bool fileMatchesBytes(const std::filesystem::path &path,
                      const std::vector<std::uint8_t> &expected) {
  std::error_code ec;
  if (!std::filesystem::is_regular_file(path, ec) || ec)
    return false;
  const auto sz = std::filesystem::file_size(path, ec);
  if (ec || sz != expected.size())
    return false;
  if (expected.empty())
    return true;
  std::ifstream in(path, std::ios::binary);
  if (!in)
    return false;
  std::vector<std::uint8_t> existing(expected.size());
  in.read(reinterpret_cast<char *>(existing.data()),
          static_cast<std::streamsize>(existing.size()));
  if (!in || static_cast<std::size_t>(in.gcount()) != existing.size())
    return false;
  return existing == expected;
}

void applyFilePayloadEntry(const std::filesystem::path &worldDir,
                           const AtomicJournalFileEntry &entry) {
  const std::filesystem::path rel = validateRelativeSubPath(entry.relativePath);
  const std::filesystem::path target = worldDir / rel;
  if (const auto parent = target.parent_path(); !parent.empty())
    std::filesystem::create_directories(parent);

  const std::filesystem::path temp =
      target.parent_path() /
      (target.filename().string() + ".wal_tmp");

  // Idempotent journal replay (Java 26.1 LevelStorageSource.java:628-636,
  // Util.java:829-845): if target already matches the staged payload bytes
  // (e.g. crash occurred after replacing level.dat but before removing the
  // journal), skip overwriting target_old so the pre-commit backup is preserved.
  if (fileMatchesBytes(target, entry.bytes)) {
    std::error_code ignored;
    std::filesystem::remove(temp, ignored);
    syncExistingFile(target);
    return;
  }

  writeAndSyncBytesToFile(temp, entry.bytes);

  if (entry.keepOldBackup && std::filesystem::exists(target)) {
    const std::filesystem::path backup =
        target.parent_path() / (target.filename().string() + "_old");
    std::error_code ec;
    std::filesystem::copy_file(target, backup,
                               std::filesystem::copy_options::overwrite_existing,
                               ec);
    if (ec) {
      std::filesystem::remove(temp, ec);
      throw AtomicJournalError("failed to update backup file " + backup.string() +
                               ": " + ec.message());
    }
    syncExistingFile(backup);
  }

  atomicReplaceFile(temp, target);
}

void applyChunkPayloadEntry(const std::filesystem::path &worldDir,
                            const AtomicJournalChunkEntry &entry,
                            const AtomicJournalCommitOptions &options,
                            std::set<std::filesystem::path> *deferredFiles = nullptr,
                            std::set<std::filesystem::path> *deferredDirs = nullptr) {
  const std::filesystem::path relDir =
      validateRelativeSubPath(entry.relativeRegionDir);
  const std::filesystem::path regionDir = worldDir / relDir;
  std::filesystem::path externalMccPath;
  if (options.chunkWriter) {
    std::string detail;
    if (!options.chunkWriter(entry, detail)) {
      throw AtomicJournalError("chunk writer failed during WAL apply: " +
                               detail);
    }
    const std::filesystem::path candidate =
        regionDir / ("c." + std::to_string(entry.chunkX) + "." +
                     std::to_string(entry.chunkZ) + ".mcc");
    std::error_code ec;
    if (std::filesystem::is_regular_file(candidate, ec) && !ec)
      externalMccPath = candidate;
  } else {
    const region::WriteResult wr = region::writeChunkNbt(
        regionDir, entry.chunkX, entry.chunkZ, entry.nbtBytes,
        entry.timestampSeconds, entry.compression,
        /*allowRepairMissingExternal=*/true);
    if (!wr.wrote) {
      throw AtomicJournalError("region writeChunkNbt failed during WAL apply: " +
                               wr.warning);
    }
    if (wr.external && !wr.mccPath.empty())
      externalMccPath = wr.mccPath;
  }
  const region::ChunkSlot slot =
      region::locateChunk(regionDir, entry.chunkX, entry.chunkZ);
  if (deferredFiles && deferredDirs) {
    deferredFiles->insert(slot.path);
    if (!externalMccPath.empty())
      deferredFiles->insert(externalMccPath);
    deferredDirs->insert(regionDir);
  } else {
    syncExistingFile(slot.path);
    if (!externalMccPath.empty())
      syncExistingFile(externalMccPath);
    syncDirectory(regionDir);
  }
}

using VariantEntry = std::variant<AtomicJournalFileEntry, AtomicJournalChunkEntry>;

struct ParsedWal {
  std::uint64_t txnId = 0;
  std::uint32_t crc32 = 0;
  std::vector<VariantEntry> entries;
};

ParsedWal parseAndVerifyWal(const std::filesystem::path &walPath) {
  const std::vector<std::uint8_t> raw = readAllBytes(walPath);
  // Minimum header: magic(8) + version(4) + txnId(8) + entryCount(4) + flags(4) + crc32(4) = 32
  if (raw.size() < 32)
    throw AtomicJournalError("corrupted tuff_txn.wal: file too short");

  const std::size_t payloadLen = raw.size() - 4;
  const std::uint32_t expectedCrc = AtomicJournal::computeCrc32(
      std::span<const std::uint8_t>(raw.data(), payloadLen));
  BinaryReader trailerReader(
      std::span<const std::uint8_t>(raw.data() + payloadLen, 4));
  const std::uint32_t storedCrc = trailerReader.readU32();
  if (storedCrc != expectedCrc) {
    throw AtomicJournalError(
        "corrupted tuff_txn.wal: CRC32 checksum mismatch");
  }

  BinaryReader r(std::span<const std::uint8_t>(raw.data(), payloadLen));
  char magic[8]{};
  r.readExact(magic, 8);
  if (std::memcmp(magic, kWalMagic, 8) != 0)
    throw AtomicJournalError("corrupted tuff_txn.wal: bad magic");
  const std::uint32_t version = r.readU32();
  if (version != kFormatVersion)
    throw AtomicJournalError("unsupported tuff_txn.wal version");

  ParsedWal parsed;
  parsed.txnId = r.readU64();
  const std::uint32_t count = r.readU32();
  const std::uint32_t flags = r.readU32();
  if (flags != 0)
    throw AtomicJournalError("unsupported tuff_txn.wal flags");
  parsed.crc32 = storedCrc;
  parsed.entries.reserve(count);

  for (std::uint32_t i = 0; i < count; ++i) {
    const std::uint8_t kind = r.readU8();
    if (kind == kKindFilePayload) {
      AtomicJournalFileEntry e;
      e.relativePath = validateRelativeSubPath(std::filesystem::path(r.readString()));
      const std::uint32_t replaceFlags = r.readU32();
      e.keepOldBackup = (replaceFlags & 1U) != 0;
      const std::uint64_t len = r.readU64();
      e.bytes = r.readBytes(len);
      parsed.entries.emplace_back(std::move(e));
    } else if (kind == kKindRegionChunk) {
      AtomicJournalChunkEntry e;
      e.relativeRegionDir =
          validateRelativeSubPath(std::filesystem::path(r.readString()));
      e.chunkX = r.readI32();
      e.chunkZ = r.readI32();
      e.timestampSeconds = r.readI32();
      const std::uint8_t compCode = r.readU8();
      if (compCode != 0)
        e.compression = static_cast<region::Compression>(compCode);
      const std::uint64_t len = r.readU64();
      e.nbtBytes = r.readBytes(len);
      parsed.entries.emplace_back(std::move(e));
    } else {
      throw AtomicJournalError("corrupted tuff_txn.wal: unknown entry kind");
    }
  }
  if (r.remaining() != 0)
    throw AtomicJournalError("corrupted tuff_txn.wal: trailing bytes before CRC32");
  return parsed;
}

struct ParsedCommitMarker {
  std::uint64_t txnId = 0;
  std::uint32_t walCrc32 = 0;
};

ParsedCommitMarker parseAndVerifyCommitMarker(
    const std::filesystem::path &commitPath) {
  const std::vector<std::uint8_t> raw = readAllBytes(commitPath);
  // magic(8) + version(4) + txnId(8) + walCrc32(4) + commitCrc32(4) = 28
  if (raw.size() != 28)
    throw AtomicJournalError("corrupted tuff_txn.commit: unexpected size");
  const std::uint32_t expectedCrc =
      AtomicJournal::computeCrc32(std::span<const std::uint8_t>(raw.data(), 24));
  BinaryReader r(raw);
  char magic[8]{};
  r.readExact(magic, 8);
  if (std::memcmp(magic, kCommitMagic, 8) != 0)
    throw AtomicJournalError("corrupted tuff_txn.commit: bad magic");
  if (r.readU32() != kFormatVersion)
    throw AtomicJournalError("unsupported tuff_txn.commit version");
  ParsedCommitMarker out;
  out.txnId = r.readU64();
  out.walCrc32 = r.readU32();
  const std::uint32_t storedCrc = r.readU32();
  if (storedCrc != expectedCrc)
    throw AtomicJournalError("corrupted tuff_txn.commit: CRC32 mismatch");
  return out;
}

std::pair<std::vector<std::uint8_t>, std::uint32_t>
serializeWal(std::uint64_t txnId, const std::vector<VariantEntry> &entries) {
  if (entries.size() > std::numeric_limits<std::uint32_t>::max())
    throw AtomicJournalError("too many entries in WAL batch");
  std::vector<std::uint8_t> buf;
  buf.reserve(4096);
  appendBytes(buf, std::span<const std::uint8_t>(
                       reinterpret_cast<const std::uint8_t *>(kWalMagic), 8));
  appendU32(buf, kFormatVersion);
  appendU64(buf, txnId);
  appendU32(buf, static_cast<std::uint32_t>(entries.size()));
  appendU32(buf, 0U);

  for (const auto &entry : entries) {
    if (std::holds_alternative<AtomicJournalFileEntry>(entry)) {
      const auto &fe = std::get<AtomicJournalFileEntry>(entry);
      const auto normRel = validateRelativeSubPath(fe.relativePath);
      appendU8(buf, kKindFilePayload);
      appendString(buf, normRel.generic_string());
      appendU32(buf, fe.keepOldBackup ? 1U : 0U);
      appendU64(buf, static_cast<std::uint64_t>(fe.bytes.size()));
      appendBytes(buf, fe.bytes);
    } else {
      const auto &ce = std::get<AtomicJournalChunkEntry>(entry);
      const auto normDir = validateRelativeSubPath(ce.relativeRegionDir);
      appendU8(buf, kKindRegionChunk);
      appendString(buf, normDir.generic_string());
      appendI32(buf, ce.chunkX);
      appendI32(buf, ce.chunkZ);
      appendI32(buf, ce.timestampSeconds);
      appendU8(buf, ce.compression
                        ? static_cast<std::uint8_t>(*ce.compression)
                        : std::uint8_t{0});
      appendU64(buf, static_cast<std::uint64_t>(ce.nbtBytes.size()));
      appendBytes(buf, ce.nbtBytes);
    }
  }

  const std::uint32_t crc = AtomicJournal::computeCrc32(buf);
  appendU32(buf, crc);
  return {std::move(buf), crc};
}

std::vector<std::uint8_t> serializeCommitMarker(std::uint64_t txnId,
                                                std::uint32_t walCrc32) {
  std::vector<std::uint8_t> buf;
  buf.reserve(28);
  appendBytes(buf, std::span<const std::uint8_t>(
                       reinterpret_cast<const std::uint8_t *>(kCommitMagic), 8));
  appendU32(buf, kFormatVersion);
  appendU64(buf, txnId);
  appendU32(buf, walCrc32);
  const std::uint32_t crc = AtomicJournal::computeCrc32(buf);
  appendU32(buf, crc);
  return buf;
}

} // namespace

AtomicJournal::AtomicJournal(std::filesystem::path worldDir)
    : worldDir_(std::move(worldDir)) {}

void AtomicJournal::stageFile(std::filesystem::path relativePath,
                              std::vector<std::uint8_t> bytes,
                              bool keepOldBackup) {
  AtomicJournalFileEntry e;
  e.relativePath = validateRelativeSubPath(relativePath);
  e.bytes = std::move(bytes);
  e.keepOldBackup = keepOldBackup;
  entries_.emplace_back(std::move(e));
}

void AtomicJournal::stageRegionChunk(
    std::filesystem::path relativeRegionDir, std::int32_t chunkX,
    std::int32_t chunkZ, std::vector<std::uint8_t> nbtBytes,
    std::int32_t timestampSeconds,
    std::optional<region::Compression> compression) {
  AtomicJournalChunkEntry e;
  e.relativeRegionDir = validateRelativeSubPath(relativeRegionDir);
  e.chunkX = chunkX;
  e.chunkZ = chunkZ;
  e.timestampSeconds = timestampSeconds;
  e.compression = compression;
  e.nbtBytes = std::move(nbtBytes);
  entries_.emplace_back(std::move(e));
}

std::uint32_t
AtomicJournal::computeCrc32(std::span<const std::uint8_t> data) noexcept {
  uLong crc = ::crc32(0L, Z_NULL, 0);
  if (!data.empty()) {
    crc = ::crc32(crc, reinterpret_cast<const Bytef *>(data.data()),
                  static_cast<uInt>(data.size()));
  }
  return static_cast<std::uint32_t>(crc);
}

bool AtomicJournal::commit(const AtomicJournalCommitOptions &options) {
  if (entries_.empty())
    return true;
  if (worldDir_.empty())
    throw AtomicJournalError("AtomicJournal worldDir must not be empty");

  std::lock_guard<std::mutex> guard(journalWorldMutex(worldDir_));
  std::filesystem::create_directories(worldDir_);

  const std::filesystem::path wal = walPath();
  const std::filesystem::path cmt = commitPath();
  const std::filesystem::path cmtTmp = worldDir_ / "tuff_txn.commit.tmp";
  if (std::filesystem::exists(cmt) && std::filesystem::exists(wal)) {
    throw AtomicJournalError(
        "pending committed journal exists; call AtomicJournal::recover() first");
  }

  const std::uint64_t txnId = nextTransactionId();
  const auto [walBytes, walCrc] = serializeWal(txnId, entries_);

  // Phase 1 (Prepare): write and fsync WAL, then atomically write and fsync .commit.
  writeAndSyncBytesToFile(wal, walBytes);
  syncDirectory(worldDir_);

  if (options.faultPoint == AtomicJournalFaultPoint::BeforeCommitMarker)
    return false;

  const auto commitBytes = serializeCommitMarker(txnId, walCrc);
  writeAndSyncBytesToFile(cmtTmp, commitBytes);
  atomicReplaceFile(cmtTmp, cmt);

  if (options.faultPoint == AtomicJournalFaultPoint::AfterCommitMarker)
    return false;

  // Phase 2 (Apply): apply all staged payloads, sync each unique touched .mca/dir once,
  // then remove .commit before .wal so crash safety holds without O(N) duplicate fsyncs.
  std::set<std::filesystem::path> touchedChunkFiles;
  std::set<std::filesystem::path> touchedChunkDirs;
  auto flushTouchedChunkSyncs = [&]() {
    for (const auto &p : touchedChunkFiles)
      syncExistingFile(p);
    for (const auto &d : touchedChunkDirs)
      syncDirectory(d);
    touchedChunkFiles.clear();
    touchedChunkDirs.clear();
  };
  for (std::size_t i = 0; i < entries_.size(); ++i) {
    const auto &entry = entries_[i];
    if (std::holds_alternative<AtomicJournalFileEntry>(entry)) {
      applyFilePayloadEntry(worldDir_, std::get<AtomicJournalFileEntry>(entry));
    } else {
      applyChunkPayloadEntry(worldDir_, std::get<AtomicJournalChunkEntry>(entry),
                             options, &touchedChunkFiles, &touchedChunkDirs);
    }
    if (options.faultPoint == AtomicJournalFaultPoint::AfterPartialApply &&
        (i + 1) >= options.faultAfterApplyCount) {
      flushTouchedChunkSyncs();
      return false;
    }
  }
  flushTouchedChunkSyncs();

  // Unlink .commit BEFORE .wal so crash between unlinks discards already-applied .wal cleanly.
  std::error_code ec;
  std::filesystem::remove(cmt, ec);
  if (ec) {
    throw AtomicJournalError("failed to remove commit marker: " + ec.message());
  }
  syncDirectory(worldDir_);

  std::filesystem::remove(wal, ec);
  if (ec) {
    throw AtomicJournalError("failed to remove WAL file: " + ec.message());
  }
  syncDirectory(worldDir_);

  entries_.clear();
  return true;
}

AtomicJournalRecoveryReport
AtomicJournal::recover(const std::filesystem::path &worldDir) {
  AtomicJournalRecoveryReport report;
  if (worldDir.empty() || !std::filesystem::exists(worldDir))
    return report;

  std::lock_guard<std::mutex> guard(journalWorldMutex(worldDir));

  const std::filesystem::path wal = worldDir / kWalFilename;
  const std::filesystem::path cmt = worldDir / kCommitFilename;
  const std::filesystem::path cmtTmp = worldDir / "tuff_txn.commit.tmp";

  std::error_code ec;
  if (std::filesystem::exists(cmtTmp, ec))
    std::filesystem::remove(cmtTmp, ec);

  const bool hasWal = std::filesystem::exists(wal);
  const bool hasCommit = std::filesystem::exists(cmt);

  if (!hasWal && !hasCommit)
    return report;

  if (!hasWal && hasCommit) {
    throw AtomicJournalError(
        "found tuff_txn.commit without tuff_txn.wal in " + worldDir.string());
  }

  if (hasWal && !hasCommit) {
    // Crashed mid-prepare before commit marker became durable: discard incomplete WAL.
    std::filesystem::remove(wal, ec);
    if (ec) {
      throw AtomicJournalError("failed to discard incomplete tuff_txn.wal: " +
                               ec.message());
    }
    syncDirectory(worldDir);
    report.action = AtomicJournalRecoveryAction::DiscardedIncomplete;
    return report;
  }

  // Both .wal and .commit exist: verify integrity before touching any target file.
  const ParsedWal parsedWal = parseAndVerifyWal(wal);
  const ParsedCommitMarker parsedCommit = parseAndVerifyCommitMarker(cmt);
  if (parsedWal.txnId != parsedCommit.txnId ||
      parsedWal.crc32 != parsedCommit.walCrc32) {
    throw AtomicJournalError(
        "tuff_txn.commit does not match tuff_txn.wal txnId/CRC32");
  }

  AtomicJournalCommitOptions replayOpts;
  for (const auto &entry : parsedWal.entries) {
    if (std::holds_alternative<AtomicJournalFileEntry>(entry)) {
      applyFilePayloadEntry(worldDir, std::get<AtomicJournalFileEntry>(entry));
    } else {
      applyChunkPayloadEntry(worldDir, std::get<AtomicJournalChunkEntry>(entry),
                             replayOpts);
    }
  }

  std::filesystem::remove(cmt, ec);
  if (ec)
    throw AtomicJournalError("failed to remove replayed commit marker: " +
                             ec.message());
  syncDirectory(worldDir);

  std::filesystem::remove(wal, ec);
  if (ec)
    throw AtomicJournalError("failed to remove replayed WAL: " + ec.message());
  syncDirectory(worldDir);

  report.action = AtomicJournalRecoveryAction::ReplayedCommitted;
  report.txnId = parsedWal.txnId;
  report.entryCount = parsedWal.entries.size();
  return report;
}

} // namespace tuff
