#pragma once

#include "tuff/world/chunk/region.hpp"

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <optional>
#include <stdexcept>
#include <string>
#include <variant>
#include <vector>

namespace tuff {

class AtomicJournalError final : public std::runtime_error {
public:
  using std::runtime_error::runtime_error;
};

struct AtomicJournalFileEntry {
  std::filesystem::path relativePath;
  std::vector<std::uint8_t> bytes;
  bool keepOldBackup = false;
};

struct AtomicJournalChunkEntry {
  std::filesystem::path relativeRegionDir;
  std::int32_t chunkX = 0;
  std::int32_t chunkZ = 0;
  std::int32_t timestampSeconds = 0;
  std::optional<region::Compression> compression;
  std::vector<std::uint8_t> nbtBytes;
};

enum class AtomicJournalFaultPoint : std::uint8_t {
  None = 0,
  BeforeCommitMarker,
  AfterCommitMarker,
  AfterPartialApply,
};

struct AtomicJournalCommitOptions {
  AtomicJournalFaultPoint faultPoint = AtomicJournalFaultPoint::None;
  std::size_t faultAfterApplyCount = 1;
  // Optional callback used to route chunk writes through callers' serialization
  // wrappers (e.g. SerializedChunkStore / RawEntityStore / RawChunkStore).
  std::function<bool(const AtomicJournalChunkEntry &, std::string &errorOut)>
      chunkWriter;
};

enum class AtomicJournalRecoveryAction : std::uint8_t {
  Clean = 0,
  DiscardedIncomplete,
  ReplayedCommitted,
};

struct AtomicJournalRecoveryReport {
  AtomicJournalRecoveryAction action = AtomicJournalRecoveryAction::Clean;
  std::uint64_t txnId = 0;
  std::size_t entryCount = 0;
};

// Two-phase crash-atomic Write-Ahead Journal (<world>/tuff_txn.wal + <world>/tuff_txn.commit)
// for multi-region chunk/entity/poi writes and metadata (.dat) updates.
class AtomicJournal {
public:
  static constexpr const char *kWalFilename = "tuff_txn.wal";
  static constexpr const char *kCommitFilename = "tuff_txn.commit";

  explicit AtomicJournal(std::filesystem::path worldDir);

  const std::filesystem::path &worldDir() const noexcept { return worldDir_; }
  std::filesystem::path walPath() const { return worldDir_ / kWalFilename; }
  std::filesystem::path commitPath() const { return worldDir_ / kCommitFilename; }

  void stageFile(std::filesystem::path relativePath,
                 std::vector<std::uint8_t> bytes,
                 bool keepOldBackup = false);

  void stageRegionChunk(
      std::filesystem::path relativeRegionDir, std::int32_t chunkX,
      std::int32_t chunkZ, std::vector<std::uint8_t> nbtBytes,
      std::int32_t timestampSeconds,
      std::optional<region::Compression> compression = std::nullopt);

  bool empty() const noexcept { return entries_.empty(); }
  std::size_t entryCount() const noexcept { return entries_.size(); }
  void clear() noexcept { entries_.clear(); }

  // Executes Two-Phase Commit:
  //   Phase 1 (Prepare): bundle all staged payloads into CRC32-checksummed tuff_txn.wal,
  //     fsync .wal & worldDir, atomically write & fsync tuff_txn.commit, fsync worldDir.
  //   Phase 2 (Apply): apply every staged chunk & file payload, fsync targets & dirs,
  //     then remove .commit first and .wal second.
  // Returns true on complete commit; returns false ONLY when an explicit test faultPoint
  // halted execution early. Throws AtomicJournalError on real I/O or validation error.
  bool commit(const AtomicJournalCommitOptions &options = {});

  // Recovers pending transactions in `worldDir`:
  //   - .wal without .commit -> safely discards incomplete .wal (targets untouched).
  //   - .wal + .commit -> verifies CRC32 and deterministically replays all staged writes,
  //     fsyncs targets, then deletes .commit and .wal.
  //   - Corrupted CRC32 or missing .wal alongside .commit -> throws AtomicJournalError.
  static AtomicJournalRecoveryReport recover(const std::filesystem::path &worldDir);

  static std::uint32_t computeCrc32(std::span<const std::uint8_t> data) noexcept;

private:
  using Entry = std::variant<AtomicJournalFileEntry, AtomicJournalChunkEntry>;

  std::filesystem::path worldDir_;
  std::vector<Entry> entries_;
};

} // namespace tuff
