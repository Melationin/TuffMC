#include "tuff/world/level/chunk_lifecycle.hpp"
#include "tuff/core/flat_hash_map.hpp"
#include "tuff/world/levelgen/proto_chunk.hpp"
#include <atomic>
#include <lz4.h>

#include <algorithm>
#include <bit>
#include <condition_variable>
#include <ctime>
#include <deque>
#include <limits>
#include <list>
#include <map>
#include <mutex>
#include <stdexcept>
#include <thread>
#include <utility>

namespace tuff {
namespace {

struct CompressedNbtBlob {
  std::uint32_t rawSize = 0;
  std::vector<std::uint8_t> lz4Data;

  bool empty() const noexcept { return rawSize == 0; }
};

CompressedNbtBlob compressNbtBytes(std::span<const std::uint8_t> raw) {
  CompressedNbtBlob blob;
  if (raw.empty())
    return blob;
  if (raw.size() > static_cast<std::size_t>(LZ4_MAX_INPUT_SIZE))
    throw std::runtime_error("NBT payload exceeds LZ4 max input size");
  const int srcSize = static_cast<int>(raw.size());
  const int maxDstSize = LZ4_compressBound(srcSize);
  if (maxDstSize <= 0)
    throw std::runtime_error("LZ4_compressBound failed for NBT payload");
  std::vector<std::uint8_t> scratch(static_cast<std::size_t>(maxDstSize));
  const int compressedSize = LZ4_compress_default(
      reinterpret_cast<const char *>(raw.data()),
      reinterpret_cast<char *>(scratch.data()), srcSize, maxDstSize);
  if (compressedSize <= 0)
    throw std::runtime_error("LZ4_compress_default failed for NBT payload");
  blob.rawSize = static_cast<std::uint32_t>(raw.size());
  blob.lz4Data.assign(scratch.begin(),
                      scratch.begin() + static_cast<std::ptrdiff_t>(compressedSize));
  return blob;
}

std::vector<std::uint8_t> decompressNbtBlob(const CompressedNbtBlob &blob) {
  if (blob.rawSize == 0)
    return {};
  std::vector<std::uint8_t> raw(blob.rawSize);
  const int decoded = LZ4_decompress_safe(
      reinterpret_cast<const char *>(blob.lz4Data.data()),
      reinterpret_cast<char *>(raw.data()),
      static_cast<int>(blob.lz4Data.size()), static_cast<int>(blob.rawSize));
  if (decoded != static_cast<int>(blob.rawSize))
    throw std::runtime_error("LZ4_decompress_safe failed for cached NBT template");
  return raw;
}

CompressedNbtBlob compressRootTag(const nbt::RootTag &root) {
  const std::vector<std::uint8_t> encoded = terrain::encodeChunkNbt(root);
  return compressNbtBytes(encoded);
}

nbt::RootTag decompressRootTag(const CompressedNbtBlob &blob) {
  const std::vector<std::uint8_t> raw = decompressNbtBlob(blob);
  return nbt::parseRoot(raw);
}

template <typename MapT>
void maybeShrinkEmptyMap(MapT &map) {
  if (map.empty() && map.bucket_count() > 64)
    map.rehash(0);
}

bool rootMatchesPosition(const nbt::RootTag &root,
                         const ChunkTicketPos &position, std::string &error) {
  if (!root.value.isCompound()) {
    error = "owned NBT root is not a compound";
    return false;
  }
  const nbt::Tag *x = root.value.get("xPos");
  const nbt::Tag *z = root.value.get("zPos");
  if (!x || !z || !x->isInt() || !z->isInt() ||
      x->asNumber() != position.x || z->asNumber() != position.z) {
    error = "owned NBT root coordinates do not match save position";
    return false;
  }
  return true;
}

ChunkLoadFailure mapReadFailure(StoreReadStatus status) {
  switch (status) {
  case StoreReadStatus::Missing:
    return ChunkLoadFailure::Missing;
  case StoreReadStatus::Unsupported:
    return ChunkLoadFailure::Unsupported;
  case StoreReadStatus::Corrupt:
    return ChunkLoadFailure::Corrupt;
  case StoreReadStatus::Found:
  case StoreReadStatus::Io:
    return ChunkLoadFailure::Io;
  }
  return ChunkLoadFailure::Io;
}

} // namespace

RegionFileStore::RegionFileStore(std::filesystem::path regionDirectory)
    : regionDirectory_(std::move(regionDirectory)),
      cache_(std::make_unique<region::RegionFileCache>(regionDirectory_)) {}

RegionFileStore::~RegionFileStore() = default;

StoreReadResult RegionFileStore::readChunk(const ChunkTicketPos &position) {
  try {
    region::ReadResult raw = cache_->readChunk(position.x, position.z);
    StoreReadResult result;
    result.status =
        raw.status == region::ReadStatus::Found
            ? StoreReadStatus::Found
            : raw.status == region::ReadStatus::Missing
                  ? StoreReadStatus::Missing
                  : raw.status == region::ReadStatus::Unsupported
                        ? StoreReadStatus::Unsupported
                        : StoreReadStatus::Corrupt;
    result.nbt = std::move(raw.nbt);
    result.detail = std::move(raw.detail);
    return result;
  } catch (const std::exception &error) {
    return {StoreReadStatus::Io, {}, error.what()};
  }
}

StoreWriteResult RegionFileStore::writeChunk(
    const ChunkTicketPos &position, std::span<const std::uint8_t> bytes,
    int timestampSeconds) {
  try {
    region::WriteResult raw =
        cache_->writeChunk(position.x, position.z, bytes, timestampSeconds);
    return {raw.wrote, raw.cleanupPending,
            raw.cleanupPending ? raw.warning : std::string{}};
  } catch (const std::exception &error) {
    return {false, false, error.what()};
  }
}

bool RegionFileStore::syncAll(std::string *errorOut) {
  if (!cache_)
    return true;
  return cache_->syncAll(errorOut);
}

struct SerializedChunkStore::Impl {
  struct KeyVersionState {
    std::uint64_t version = 0;
    std::uint64_t seq = 0;
  };
  struct CacheEntry {
    ChunkTicketPos position;
    std::vector<std::uint8_t> bytes;
    int timestampSeconds = 0;
    std::uint64_t version = 0;
    std::uint64_t seq = 0;
    bool flushed = false;
    bool failed = false;
    std::uint64_t queuedSeq = 0;
    bool inFlushedList = false;
    std::list<std::uint64_t>::iterator flushedIt{};
  };
  struct PendingWrite {
    ChunkTicketPos position;
    std::uint64_t key = 0;
    std::uint64_t version = 0;
    std::uint64_t seq = 0;
    std::size_t autoRetriesRemaining = 0;
  };
  struct FailureEntry {
    AsyncChunkWriteFailure info;
    std::uint64_t seq = 0;
  };

  Impl(std::shared_ptr<RawChunkStore> innerStore, std::size_t retained,
       std::size_t maxRetries)
      : inner(std::move(innerStore)),
        innerConcurrent(inner && inner->supportsConcurrentAccess()),
        retainedChunks(retained), maxAutoRetries(maxRetries) {
    if (!inner)
      throw std::invalid_argument("serialized chunk store requires inner store");
    worker = std::thread([this] { runWriter(); });
  }

  ~Impl() {
    {
      std::lock_guard lock(mutex);
      stopping = true;
      cv.notify_all();
    }
    if (worker.joinable())
      worker.join();
  }

  static std::uint64_t packKey(const ChunkTicketPos &position) noexcept {
    return (static_cast<std::uint64_t>(
                static_cast<std::uint32_t>(position.x))
            << 32) |
           static_cast<std::uint32_t>(position.z);
  }

  void detachFlushedLocked(CacheEntry &entry) {
    if (entry.inFlushedList) {
      flushedList.erase(entry.flushedIt);
      entry.inFlushedList = false;
      --flushedCount;
    }
  }

  void pruneVersionIfIdleLocked(std::uint64_t key) {
    if (cache.contains(key) || failures.contains(key) ||
        inFlightPerKey.contains(key)) {
      return;
    }
    latestVersions.erase(key);
    maybeShrinkEmptyMap(latestVersions);
    maybeShrinkEmptyMap(inFlightPerKey);
    maybeShrinkEmptyMap(cache);
  }

  void releaseInFlightLocked(std::uint64_t key) {
    auto it = inFlightPerKey.find(key);
    if (it != inFlightPerKey.end()) {
      if (it->second <= 1)
        inFlightPerKey.erase(it);
      else
        --it->second;
    }
    pruneVersionIfIdleLocked(key);
  }

  KeyVersionState putCacheLocked(const ChunkTicketPos &position,
                                 std::uint64_t key,
                                 std::vector<std::uint8_t> bytes,
                                 int timestampSeconds) {
    KeyVersionState &vstate = latestVersions[key];
    ++vstate.version;
    vstate.seq = ++nextWriteSeq;
    const KeyVersionState assigned = vstate;
    auto [it, inserted] = cache.try_emplace(key);
    if (!inserted)
      detachFlushedLocked(it->second);
    it->second.position = position;
    it->second.bytes = std::move(bytes);
    it->second.timestampSeconds = timestampSeconds;
    it->second.version = assigned.version;
    it->second.seq = assigned.seq;
    it->second.flushed = false;
    it->second.failed = false;
    it->second.queuedSeq = 0;
    return assigned;
  }

  void markFlushedLocked(std::uint64_t key, std::uint64_t seq) {
    auto it = cache.find(key);
    if (it != cache.end() && it->second.seq == seq && !it->second.flushed) {
      it->second.flushed = true;
      it->second.failed = false;
      if (it->second.inFlushedList) {
        flushedList.splice(flushedList.end(), flushedList, it->second.flushedIt);
      } else {
        flushedList.push_back(key);
        it->second.flushedIt = std::prev(flushedList.end());
        it->second.inFlushedList = true;
        ++flushedCount;
      }
    }
    while (flushedCount > retainedChunks && !flushedList.empty()) {
      const std::uint64_t victimKey = flushedList.front();
      flushedList.pop_front();
      --flushedCount;
      auto fit = cache.find(victimKey);
      if (fit != cache.end()) {
        fit->second.inFlushedList = false;
        cache.erase(fit);
      }
      pruneVersionIfIdleLocked(victimKey);
    }
  }

  void markWriteOutcomeLocked(std::uint64_t key, const ChunkTicketPos &position,
                              std::uint64_t version, std::uint64_t seq,
                              bool wrote, const std::string &detail) {
    const auto vit = latestVersions.find(key);
    if (vit != latestVersions.end() && seq < vit->second.seq) {
      // Stale older write completion must never clear a newer failure or
      // overwrite a newer write's outcome.
      return;
    }
    if (wrote) {
      failures.erase(key);
      markFlushedLocked(key, seq);
      return;
    }
    auto [fit, inserted] = failures.try_emplace(key);
    if (inserted || fit->second.seq != seq) {
      fit->second.info.position = position;
      fit->second.info.version = version;
      fit->second.info.attempts = 1;
      fit->second.seq = seq;
    } else {
      ++fit->second.info.attempts;
    }
    fit->second.info.detail =
        detail.empty() ? "chunk store write returned wrote=false" : detail;
    auto it = cache.find(key);
    if (it != cache.end() && it->second.seq == seq) {
      detachFlushedLocked(it->second);
      it->second.flushed = false;
      it->second.failed = true;
    }
  }

  std::mutex &writeMutexFor(std::uint64_t key) noexcept {
    if (!innerConcurrent)
      return ioMutex;
    return writeStripes[(key * 0x9E3779B97F4A7C15ull) >> 58];
  }

  StoreReadResult readChunk(const ChunkTicketPos &position) {
    const std::uint64_t key = packKey(position);
    {
      std::lock_guard lock(mutex);
      if (auto it = cache.find(key); it != cache.end())
        return {StoreReadStatus::Found, it->second.bytes, {}};
    }
    if (innerConcurrent)
      return inner->readChunk(position);
    std::lock_guard ioLock(ioMutex);
    return inner->readChunk(position);
  }

  StoreWriteResult writeChunk(const ChunkTicketPos &position,
                              std::span<const std::uint8_t> bytes,
                              int timestampSeconds) {
    const std::uint64_t key = packKey(position);
    KeyVersionState assigned{};
    {
      std::lock_guard lock(mutex);
      assigned = putCacheLocked(
          position, key, std::vector<std::uint8_t>(bytes.begin(), bytes.end()),
          timestampSeconds);
      ++inFlightPerKey[key];
    }
    struct InFlightGuard {
      Impl &self;
      std::uint64_t k;
      ~InFlightGuard() {
        std::lock_guard lock(self.mutex);
        self.releaseInFlightLocked(k);
      }
    } inFlightGuard{*this, key};

    std::lock_guard ioLock(writeMutexFor(key));
    std::vector<std::uint8_t> localBytes;
    int localTs = timestampSeconds;
    {
      std::lock_guard lock(mutex);
      auto it = cache.find(key);
      if (it == cache.end() || it->second.seq != assigned.seq)
        return {true, false, {}};
      localBytes = it->second.bytes;
      localTs = it->second.timestampSeconds;
    }
    try {
      StoreWriteResult result =
          inner->writeChunk(position, localBytes, localTs);
      {
        std::lock_guard lock(mutex);
        markWriteOutcomeLocked(key, position, assigned.version, assigned.seq,
                               result.wrote, result.detail);
      }
      return result;
    } catch (const std::exception &error) {
      {
        std::lock_guard lock(mutex);
        markWriteOutcomeLocked(key, position, assigned.version, assigned.seq,
                               false, error.what());
      }
      throw;
    } catch (...) {
      {
        std::lock_guard lock(mutex);
        markWriteOutcomeLocked(key, position, assigned.version, assigned.seq,
                               false, "unknown exception during chunk write");
      }
      throw;
    }
  }

  void writeChunkAsync(const ChunkTicketPos &position,
                       std::vector<std::uint8_t> bytes,
                       int timestampSeconds) {
    const std::uint64_t key = packKey(position);
    std::lock_guard lock(mutex);
    if (stopping)
      return;
    const KeyVersionState assigned =
        putCacheLocked(position, key, std::move(bytes), timestampSeconds);
    cache[key].queuedSeq = assigned.seq;
    ++inFlightPerKey[key];
    pendingWrites.push_back(
        {position, key, assigned.version, assigned.seq, maxAutoRetries});
    cv.notify_one();
  }

  bool flushPending() {
    std::unique_lock lock(mutex);
    cv.wait(lock, [this] {
      return pendingWrites.empty() && activeWrites == 0;
    });
    return failures.empty();
  }

  bool hasFailedWrites() const {
    std::lock_guard lock(mutex);
    return !failures.empty();
  }

  std::vector<AsyncChunkWriteFailure> failedWrites() const {
    std::vector<AsyncChunkWriteFailure> out;
    {
      std::lock_guard lock(mutex);
      out.reserve(failures.size());
      for (const auto &[_, f] : failures)
        out.push_back(f.info);
    }
    std::sort(out.begin(), out.end(),
              [](const AsyncChunkWriteFailure &a,
                 const AsyncChunkWriteFailure &b) {
                return a.position.x != b.position.x
                           ? a.position.x < b.position.x
                           : a.position.z < b.position.z;
              });
    return out;
  }

  std::size_t retryFailed() {
    std::lock_guard lock(mutex);
    if (stopping)
      return 0;
    std::size_t retried = 0;
    for (const auto &[key, failure] : failures) {
      auto it = cache.find(key);
      if (it == cache.end() || it->second.seq != failure.seq ||
          it->second.flushed || it->second.queuedSeq == it->second.seq)
        continue;
      it->second.queuedSeq = it->second.seq;
      it->second.failed = false;
      ++inFlightPerKey[key];
      pendingWrites.push_back({it->second.position, key, it->second.version,
                               it->second.seq, maxAutoRetries});
      ++retried;
    }
    if (retried > 0)
      cv.notify_all();
    return retried;
  }

  void runWriter() {
    for (;;) {
      PendingWrite item;
      {
        std::unique_lock lock(mutex);
        cv.wait(lock, [this] {
          return stopping || !pendingWrites.empty();
        });
        if (pendingWrites.empty() && stopping)
          break;
        item = pendingWrites.front();
        pendingWrites.pop_front();
        if (auto it = cache.find(item.key);
            it != cache.end() && it->second.queuedSeq == item.seq) {
          it->second.queuedSeq = 0;
        }
        ++activeWrites;
      }

      bool requeued = false;
      {
        std::lock_guard ioLock(writeMutexFor(item.key));
        std::vector<std::uint8_t> localBytes;
        int localTs = 0;
        bool shouldWrite = false;
        {
          std::lock_guard lock(mutex);
          auto it = cache.find(item.key);
          if (it != cache.end() && it->second.seq == item.seq) {
            localBytes = it->second.bytes;
            localTs = it->second.timestampSeconds;
            shouldWrite = true;
          }
        }
        if (shouldWrite) {
          bool wrote = false;
          std::string detail;
          try {
            StoreWriteResult result =
                inner->writeChunk(item.position, localBytes, localTs);
            wrote = result.wrote;
            detail = std::move(result.detail);
          } catch (const std::exception &error) {
            wrote = false;
            detail = error.what();
          } catch (...) {
            wrote = false;
            detail = "unknown exception during async chunk write";
          }
          {
            std::lock_guard lock(mutex);
            const auto vit = latestVersions.find(item.key);
            const bool isLatest =
                vit == latestVersions.end() || item.seq >= vit->second.seq;
            if (!wrote && isLatest && item.autoRetriesRemaining > 0 &&
                !stopping) {
              auto it = cache.find(item.key);
              if (it != cache.end() && it->second.seq == item.seq &&
                  it->second.queuedSeq != item.seq) {
                it->second.queuedSeq = item.seq;
                requeued = true;
                pendingWrites.push_back(
                    {item.position, item.key, item.version, item.seq,
                     item.autoRetriesRemaining - 1});
                cv.notify_one();
              } else {
                markWriteOutcomeLocked(item.key, item.position, item.version,
                                       item.seq, false, detail);
              }
            } else {
              markWriteOutcomeLocked(item.key, item.position, item.version,
                                     item.seq, wrote, detail);
            }
          }
        }
      }

      {
        std::lock_guard lock(mutex);
        if (!requeued)
          releaseInFlightLocked(item.key);
        --activeWrites;
        cv.notify_all();
      }
    }
  }

  std::size_t latestVersionCountForTest() const {
    std::lock_guard lock(mutex);
    return latestVersions.size();
  }

  std::size_t flushedQueueSizeForTest() const {
    std::lock_guard lock(mutex);
    return flushedList.size();
  }

  std::size_t cachedEntryCountForTest() const {
    std::lock_guard lock(mutex);
    return cache.size();
  }

  std::shared_ptr<RawChunkStore> inner;
  bool innerConcurrent = false;
  std::size_t retainedChunks = kDefaultRetainedChunks;
  std::size_t maxAutoRetries = 0;
  std::mutex ioMutex;
  std::array<std::mutex, 64> writeStripes;
  mutable std::mutex mutex;
  std::condition_variable cv;
  std::uint64_t nextWriteSeq = 0;
  FlatHashMap<std::uint64_t, KeyVersionState> latestVersions;
  FlatHashMap<std::uint64_t, std::size_t> inFlightPerKey;
  FlatHashMap<std::uint64_t, CacheEntry> cache;
  FlatHashMap<std::uint64_t, FailureEntry> failures;
  std::list<std::uint64_t> flushedList;
  std::size_t flushedCount = 0;
  std::deque<PendingWrite> pendingWrites;
  std::size_t activeWrites = 0;
  bool stopping = false;
  std::thread worker;
};

SerializedChunkStore::SerializedChunkStore(
    std::shared_ptr<RawChunkStore> inner, std::size_t retainedChunks,
    std::size_t maxAutoRetries)
    : impl_(std::make_unique<Impl>(std::move(inner), retainedChunks,
                                   maxAutoRetries)) {}

SerializedChunkStore::~SerializedChunkStore() = default;

StoreReadResult SerializedChunkStore::readChunk(
    const ChunkTicketPos &position) {
  return impl_->readChunk(position);
}

StoreWriteResult SerializedChunkStore::writeChunk(
    const ChunkTicketPos &position, std::span<const std::uint8_t> bytes,
    int timestampSeconds) {
  return impl_->writeChunk(position, bytes, timestampSeconds);
}

void SerializedChunkStore::writeChunkAsync(const ChunkTicketPos &position,
                                           std::vector<std::uint8_t> bytes,
                                           int timestampSeconds) {
  impl_->writeChunkAsync(position, std::move(bytes), timestampSeconds);
}

bool SerializedChunkStore::flushPending() { return impl_->flushPending(); }

bool SerializedChunkStore::hasFailedWrites() const {
  return impl_->hasFailedWrites();
}

std::vector<AsyncChunkWriteFailure>
SerializedChunkStore::failedWrites() const {
  return impl_->failedWrites();
}

std::size_t SerializedChunkStore::retryFailed() {
  return impl_->retryFailed();
}

bool SerializedChunkStore::supportsConcurrentAccess() const noexcept {
  return impl_->innerConcurrent;
}

bool SerializedChunkStore::syncAll(std::string *errorOut) {
  if (!impl_ || !impl_->inner)
    return true;
  return impl_->inner->syncAll(errorOut);
}

std::size_t SerializedChunkStore::latestVersionCountForTest() const {
  return impl_->latestVersionCountForTest();
}

std::size_t SerializedChunkStore::flushedQueueSizeForTest() const {
  return impl_->flushedQueueSizeForTest();
}

std::size_t SerializedChunkStore::cachedEntryCountForTest() const {
  return impl_->cachedEntryCountForTest();
}

RegionEntityStore::RegionEntityStore(std::filesystem::path entityDirectory)
    : entityDirectory_(std::move(entityDirectory)),
      cache_(std::make_unique<region::RegionFileCache>(entityDirectory_)) {}

RegionEntityStore::~RegionEntityStore() = default;

StoreReadResult RegionEntityStore::readEntities(
    const ChunkTicketPos &position) {
  try {
    region::ReadResult raw = cache_->readChunk(position.x, position.z);
    StoreReadResult result;
    result.status =
        raw.status == region::ReadStatus::Found
            ? StoreReadStatus::Found
            : raw.status == region::ReadStatus::Missing
                  ? StoreReadStatus::Missing
                  : raw.status == region::ReadStatus::Unsupported
                        ? StoreReadStatus::Unsupported
                        : StoreReadStatus::Corrupt;
    result.nbt = std::move(raw.nbt);
    result.detail = std::move(raw.detail);
    return result;
  } catch (const std::exception &error) {
    return {StoreReadStatus::Io, {}, error.what()};
  }
}

StoreWriteResult RegionEntityStore::writeEntities(
    const ChunkTicketPos &position, std::span<const std::uint8_t> bytes,
    int timestampSeconds) {
  try {
    region::WriteResult raw =
        cache_->writeChunk(position.x, position.z, bytes, timestampSeconds);
    return {raw.wrote, raw.cleanupPending,
            raw.cleanupPending ? raw.warning : std::string{}};
  } catch (const std::exception &error) {
    return {false, false, error.what()};
  }
}

bool RegionEntityStore::syncAll(std::string *errorOut) {
  if (!cache_)
    return true;
  return cache_->syncAll(errorOut);
}

class ChunkLifecycleController::Impl {
private:
  struct WorkerLedgerSample {
    std::size_t epochs = 0;
    std::size_t written = 0;
    std::size_t templates = 0;
    std::size_t entityTemplates = 0;
  };
  struct Entry {
    ChunkLifecycleStatus status;
    bool resident = false;
    bool evictAfterSave = false;
    std::size_t inFlightSaves = 0;
    std::uint64_t lastAcceptedSnapshotVersion = 0;
    std::uint64_t workerWrittenVersion = 0;
  };

public:
  Impl(std::shared_ptr<RawChunkStore> store,
       std::shared_ptr<RawEntityStore> entityStore,
       std::shared_ptr<RawChunkStore> poiStore,
       int minSectionY,
       int maxSectionYInclusive,
       ChunkResidentCallbacks callbacks,
       std::optional<ChunkJournalConfig> journalConfig = std::nullopt)
      : store_(std::move(store)), entityStore_(std::move(entityStore)),
        poiStore_(std::move(poiStore)), minSectionY_(minSectionY),
        maxSectionYInclusive_(maxSectionYInclusive),
        callbacks_(std::move(callbacks)),
        journalConfig_(std::move(journalConfig)),
        hasGenerator_(static_cast<bool>(callbacks_.requestGeneration)) {
    if (!store_)
      throw std::invalid_argument("chunk lifecycle requires a raw store");
    const bool allConcurrent =
        store_->supportsConcurrentAccess() &&
        (!entityStore_ || entityStore_->supportsConcurrentAccess()) &&
        (!poiStore_ || poiStore_->supportsConcurrentAccess());
    std::size_t workerCount = 1;
    if (allConcurrent) {
      const unsigned hc = std::thread::hardware_concurrency();
      workerCount = std::clamp<std::size_t>(hc / 4u, 2u, 6u);
    }
    workers_.reserve(workerCount);
    for (std::size_t i = 0; i < workerCount; ++i)
      workers_.emplace_back([this] { runWorker(); });
  }

  ~Impl() { (void)close(); }

  bool updateDemand(const ChunkTicketPos &position, int loadingLevel) {
    if (!accepting())
      return false;
    const bool newDemand = loadingLevel <= ticket_levels::FullChunkLevel;
    auto found = entries_.find(position);
    if (found == entries_.end()) {
      if (!newDemand)
        return true;
      Entry &entry = entries_[position];
      entry.status.demandLevel = loadingLevel;
      entry.status.demand = true;
      return beginRead(position, entry);
    }
    Entry &entry = found->second;
    const bool oldDemand = entry.status.demand;
    entry.status.demandLevel = loadingLevel;
    entry.status.demand = newDemand;
    if (oldDemand == newDemand)
      return true;
    if (newDemand) {
      entry.evictAfterSave = false;
      if (!entry.resident &&
          (entry.status.state == ChunkResidencyState::Failed ||
           entry.status.state == ChunkResidencyState::Missing))
        return beginRead(position, entry);
      if (entry.resident) {
        if (entry.status.state != ChunkResidencyState::Saving)
          entry.status.state = ChunkResidencyState::Resident;
        return true;
      }
      if (entry.status.state == ChunkResidencyState::Reading)
        return true;
      return beginRead(position, entry);
    }

    if (!entry.resident && entry.inFlightSaves == 0 &&
        (entry.status.state == ChunkResidencyState::Failed ||
         entry.status.state == ChunkResidencyState::Missing ||
         entry.status.state == ChunkResidencyState::Absent)) {
      enqueue(Command::drop(position, entry.status.epoch));
      entries_.erase(found);
      return true;
    }
    if (entry.status.state == ChunkResidencyState::Reading) {
      const std::uint64_t invalidEpoch = ++nextEpoch_;
      entry.status.epoch = invalidEpoch;
      entry.status.state = ChunkResidencyState::Absent;
      entry.status.failure = ChunkLoadFailure::None;
      entry.status.detail.clear();
      enqueue(Command::invalidate(position, invalidEpoch));
      enqueue(Command::drop(position, invalidEpoch));
      pendingGenerated_.erase(position);
      entries_.erase(found);
      return true;
    }
    if (entry.status.state == ChunkResidencyState::Saving) {
      entry.evictAfterSave = true;
      return true;
    }
    if (entry.resident) {
      entry.evictAfterSave = true;
      entry.status.state = ChunkResidencyState::EvictPending;
      attemptEvict(position, entry);
    }
    return true;
  }

  bool applyLoadingChanges(std::span<const ChunkLevelChange> changes) {
    bool accepted = true;
    for (const ChunkLevelChange &change : changes)
      accepted = updateDemand(change.position, change.newLevel) && accepted;
    return accepted;
  }

  bool markDirty(const ChunkTicketPos &position, std::uint64_t version) {
    auto found = entries_.find(position);
    if (found == entries_.end() || !found->second.resident ||
        !accepting())
      return false;
    Entry &entry = found->second;
    entry.status.dirtyVersion =
        std::max(entry.status.dirtyVersion, version);
    if (!entry.status.demand &&
        entry.status.state == ChunkResidencyState::EvictPending)
      entry.status.state = ChunkResidencyState::Resident;
    return true;
  }

  bool acceptSnapshotVersion(Entry &entry,
                             std::uint64_t snapshotVersion) {
    if (snapshotVersion == 0 ||
        snapshotVersion < entry.lastAcceptedSnapshotVersion ||
        snapshotVersion <= entry.workerWrittenVersion ||
        (snapshotVersion == entry.lastAcceptedSnapshotVersion &&
         entry.inFlightSaves != 0))
      return false;
    entry.lastAcceptedSnapshotVersion = snapshotVersion;
    return true;
  }

  bool requestSave(const ChunkTicketPos &position,
                   std::uint64_t snapshotVersion,
                   std::vector<terrain::BlockEdit> edits) {
    // Expanded BlockEdit input remains fixture compatibility only. Normalize
    // it into the same ordered, deduplicated compact representation used by
    // WorldChunkManager's production path.
    std::map<std::uint32_t, BlockState::Id> cells;
    for (const terrain::BlockEdit &edit : edits) {
      const auto compact = terrain::compactEdit(edit);
      cells[terrain::compactCellKey(compact)] = compact.stateId;
    }
    std::vector<terrain::CompactBlockEdit> compact;
    compact.reserve(cells.size());
    for (const auto &[cell, stateId] : cells) {
      const auto sectionBits = static_cast<std::uint8_t>(cell >> 12);
      compact.push_back({std::bit_cast<std::int8_t>(sectionBits),
                         static_cast<std::uint16_t>(cell & 0xfff), stateId});
    }
    ChunkSavePayload payload;
    if (!compact.empty())
      payload.edits =
          std::make_shared<const std::vector<terrain::CompactBlockEdit>>(
              std::move(compact));
    return requestSavePayload(position, snapshotVersion, std::move(payload));
  }

  bool requestSavePayload(const ChunkTicketPos &position,
                          std::uint64_t snapshotVersion,
                          ChunkSavePayload payload) {
    auto found = entries_.find(position);
    if (found == entries_.end() || !found->second.resident ||
        !accepting())
      return false;
    Entry &entry = found->second;
    if (!acceptSnapshotVersion(entry, snapshotVersion))
      return false;
    entry.status.dirtyVersion =
        std::max(entry.status.dirtyVersion, snapshotVersion);
    Command command = Command::save(position, entry.status.epoch,
                                    snapshotVersion, false);
    command.edits = std::move(payload.edits);
    command.ticks = std::move(payload.ticks);
    command.movingPistons = std::move(payload.movingPistons);
    command.blockEntities = std::move(payload.blockEntities);
    command.entityRecords = std::move(payload.entityRecords);
    command.light = std::move(payload.light);
    command.poiBytes = std::move(payload.poiBytes);
    command.inhabitedTime = payload.inhabitedTime;
    command.postProcessing = std::move(payload.postProcessing);
    command.blendingData = std::move(payload.blendingData);
    command.heightmaps = std::move(payload.heightmaps);
    command.directTerrain = std::move(payload.directTerrain);
    command.writeTerrain = payload.writeTerrain;
    if (!enqueue(std::move(command)))
      return false;
    ++entry.inFlightSaves;
    entry.status.state = ChunkResidencyState::Saving;
    entry.status.detail.clear();
    if (!entry.status.demand)
      entry.evictAfterSave = true;
    return true;
  }

  bool requestSaveOwnedRoot(const ChunkTicketPos &position,
                            std::uint64_t snapshotVersion,
                            nbt::RootTag &&root) {
    auto found = entries_.find(position);
    if (found == entries_.end() || !found->second.resident ||
        !accepting())
      return false;
    Entry &entry = found->second;
    if (!acceptSnapshotVersion(entry, snapshotVersion))
      return false;
    entry.status.dirtyVersion =
        std::max(entry.status.dirtyVersion, snapshotVersion);
    Command command = Command::save(position, entry.status.epoch,
                                    snapshotVersion, true);
    command.root.emplace(std::move(root));
    if (!enqueue(std::move(command)))
      return false;
    ++entry.inFlightSaves;
    entry.status.state = ChunkResidencyState::Saving;
    entry.status.detail.clear();
    if (!entry.status.demand)
      entry.evictAfterSave = true;
    return true;
  }

  bool completeGeneratedChunk(const ChunkTicketPos &position,
                              std::uint64_t epoch,
                              LifecycleLoadedChunk &&loaded,
                              nbt::RootTag &&root) {
    auto found = entries_.find(position);
    if (found == entries_.end() || found->second.status.epoch != epoch ||
        found->second.status.state != ChunkResidencyState::Reading ||
        !found->second.status.demand || !accepting())
      return false;
    PendingGenerated pending;
    pending.epoch = epoch;
    pending.loaded = std::move(loaded);
    pendingGenerated_[position] = std::move(pending);
    Command command = Command::installGenerated(position, epoch);
    command.root.emplace(std::move(root));
    if (!enqueue(std::move(command))) {
      pendingGenerated_.erase(position);
      return false;
    }
    return true;
  }

  bool completeGeneratedChunkDirect(const ChunkTicketPos &position,
                                    std::uint64_t epoch,
                                    LifecycleLoadedChunk &&loaded) {
    auto found = entries_.find(position);
    if (found == entries_.end() || found->second.status.epoch != epoch ||
        found->second.status.state != ChunkResidencyState::Reading ||
        !found->second.status.demand || !accepting())
      return false;
    PendingGenerated pending;
    pending.epoch = epoch;
    pending.loaded = std::move(loaded);
    pendingGenerated_[position] = std::move(pending);
    Command command = Command::installGenerated(position, epoch);
    command.directMode = true;
    if (!enqueue(std::move(command))) {
      pendingGenerated_.erase(position);
      return false;
    }
    return true;
  }

  void failGeneratedChunk(const ChunkTicketPos &position,
                          std::uint64_t epoch, std::string detail) {
    auto found = entries_.find(position);
    if (found == entries_.end() || found->second.status.epoch != epoch ||
        found->second.status.state != ChunkResidencyState::Reading ||
        !found->second.status.demand)
      return;
    pendingGenerated_.erase(position);
    if (detail.empty())
      detail = "world generation failed";
    handleLoadFailure(position, found->second, ChunkLoadFailure::Corrupt,
                      std::move(detail));
  }

  bool retryEviction(const ChunkTicketPos &position) {
    auto found = entries_.find(position);
    if (found == entries_.end() ||
        found->second.status.state != ChunkResidencyState::EvictPending)
      return false;
    return attemptEvict(position, found->second);
  }

  std::size_t drain() {
    std::deque<Result> completed;
    {
      std::lock_guard lock(resultsMutex_);
      completed.swap(results_);
    }
    std::size_t processed = 0;
    for (Result &result : completed) {
      ++processed;
      auto found = entries_.find(result.position);
      if (found == entries_.end() ||
          found->second.status.epoch != result.epoch) {
        if (result.kind == ResultKind::LoadReady ||
            result.kind == ResultKind::LoadFailed ||
            result.kind == ResultKind::GenerationReady)
          enqueue(Command::drop(result.position, result.epoch));
        if (result.kind == ResultKind::GenerationReady ||
            result.kind == ResultKind::GenerationFailed) {
          auto pending = pendingGenerated_.find(result.position);
          if (pending != pendingGenerated_.end() &&
              pending->second.epoch == result.epoch)
            pendingGenerated_.erase(pending);
        }
        continue;
      }
      Entry &entry = found->second;
      if (result.kind == ResultKind::LoadReady) {
        handleLoadReady(result.position, entry, std::move(result.loaded));
      } else if (result.kind == ResultKind::LoadFailed) {
        handleLoadFailure(result.position, entry, result.failure,
                          std::move(result.detail));
      } else if (result.kind == ResultKind::GenerationNeeded) {
        bool started = false;
        try {
          started = callbacks_.requestGeneration &&
                    callbacks_.requestGeneration(result.position,
                                                 result.epoch,
                                                 entry.status.demandLevel);
        } catch (...) {
          started = false;
        }
        if (!started)
          handleLoadFailure(result.position, entry, ChunkLoadFailure::Missing,
                            std::move(result.detail));
      } else if (result.kind == ResultKind::GenerationReady) {
        auto pending = pendingGenerated_.find(result.position);
        if (pending != pendingGenerated_.end() &&
            pending->second.epoch == result.epoch) {
          LifecycleLoadedChunk loaded = std::move(pending->second.loaded);
          pendingGenerated_.erase(pending);
          handleLoadReady(result.position, entry, std::move(loaded));
        } else {
          handleLoadFailure(result.position, entry, ChunkLoadFailure::Io,
                            "generated chunk payload is missing");
        }
      } else if (result.kind == ResultKind::GenerationFailed) {
        pendingGenerated_.erase(result.position);
        handleLoadFailure(result.position, entry, result.failure,
                          std::move(result.detail));
      } else if (result.kind == ResultKind::SaveDone) {
        handleSaveResult(result.position, entry, result);
      }
      if (result.kind == ResultKind::DropDone) {
        auto current = entries_.find(result.position);
        if (current != entries_.end() &&
            current->second.status.epoch == result.epoch &&
            !current->second.status.demand &&
            !current->second.resident && current->second.inFlightSaves == 0) {
          pendingGenerated_.erase(result.position);
          entries_.erase(current);
          maybeShrinkEmptyMap(entries_);
          maybeShrinkEmptyMap(pendingGenerated_);
        }
      }
    }
    return processed;
  }

  std::optional<ChunkLifecycleStatus>
  status(const ChunkTicketPos &position) const {
    auto found = entries_.find(position);
    if (found == entries_.end())
      return ChunkLifecycleStatus{};
    return found->second.status;
  }

  bool accepting() const {
    std::lock_guard lock(commandMutex_);
    return !stopping_;
  }

  std::size_t activeEntryCountForTest() const { return entries_.size(); }
  std::size_t workerLedgerCountForTest() {
    const WorkerLedgerSample sample = sampleWorkerLedger();
    return sample.epochs + sample.written;
  }
  std::size_t templateCountForTest() {
    const WorkerLedgerSample sample = sampleWorkerLedger();
    return sample.templates + sample.entityTemplates;
  }
  ChunkLifecycleController::MemoryBreakdown memoryBreakdownForTest() {
    {
      std::unique_lock lock(commandMutex_);
      idleCv_.wait(lock, [this] {
        return coordMailboxes_.empty() && activeCoords_.empty();
      });
    }
    ChunkLifecycleController::MemoryBreakdown out;
    out.activeEntryCount = entries_.size();
    std::lock_guard lock(ledgerMutex_);
    out.workerLedgerCount =
        workerEpochs_.size() + workerWrittenVersions_.size();
    out.templateCount = templates_.size();
    for (const auto &[pos, tmpl] : templates_) {
      (void)pos;
      out.templateCompressedBytes += tmpl.compressed.lz4Data.capacity();
      out.templateOriginalBytes += tmpl.compressed.rawSize;
    }
    out.entityTemplateCount = entityTemplates_.size();
    for (const auto &[pos, tmpl] : entityTemplates_) {
      (void)pos;
      out.entityTemplateCompressedBytes += tmpl.compressed.lz4Data.capacity();
    }
    return out;
  }
  std::size_t ioWorkerCountForTest() const noexcept { return workers_.size(); }

  bool close(std::string *syncErrorOut = nullptr) {
    {
      std::lock_guard lock(commandMutex_);
      if (stopping_) {
        if (syncErrorOut && !lastSyncError_.empty())
          *syncErrorOut = lastSyncError_;
        return lastSyncError_.empty();
      }
      stopping_ = true;
    }
    commandReady_.notify_all();
    for (std::thread &worker : workers_) {
      if (worker.joinable())
        worker.join();
    }
    std::string combinedError;
    auto appendSyncError = [&](const char *label, const std::string &err) {
      if (!combinedError.empty())
        combinedError += "; ";
      combinedError += label;
      combinedError += ": ";
      combinedError += err.empty() ? "syncAll failed" : err;
    };
    if (store_) {
      std::string err;
      if (!store_->syncAll(&err))
        appendSyncError("terrain store", err);
    }
    if (entityStore_) {
      std::string err;
      if (!entityStore_->syncAll(&err))
        appendSyncError("entity store", err);
    }
    if (poiStore_) {
      std::string err;
      if (!poiStore_->syncAll(&err))
        appendSyncError("poi store", err);
    }
    {
      std::lock_guard lock(commandMutex_);
      lastSyncError_ = combinedError;
    }
    if (syncErrorOut && !combinedError.empty())
      *syncErrorOut = combinedError;
    // No worker remains to consume DropTemplate. Release its owned roots and
    // version bookkeeping now; main-side status remains available for cleanup.
    {
      std::lock_guard lock(ledgerMutex_);
      templates_.clear();
      templates_.rehash(0);
      entityTemplates_.clear();
      entityTemplates_.rehash(0);
      workerEpochs_.clear();
      workerEpochs_.rehash(0);
      workerWrittenVersions_.clear();
      workerWrittenVersions_.rehash(0);
    }
    pendingGenerated_.clear();
    pendingGenerated_.rehash(0);
    return combinedError.empty();
  }

  std::string lastSyncError() const {
    std::lock_guard lock(commandMutex_);
    return lastSyncError_;
  }

private:
  enum class CommandKind {
    Load,
    Save,
    Invalidate,
    DropTemplate,
    LedgerSample,
    InstallGenerated,
  };
  enum class ResultKind {
    LoadReady,
    LoadFailed,
    SaveDone,
    DropDone,
    // 磁盘上没有该区块：主线程决定是否交给世界生成。
    GenerationNeeded,
    // I/O worker 已持有生成模板，可以安装。
    GenerationReady,
    GenerationFailed,
  };

  struct Command {
    CommandKind kind = CommandKind::Load;
    ChunkTicketPos position;
    std::uint64_t epoch = 0;
    std::uint64_t dirtyVersion = 0;
    bool ownsRoot = false;
    bool directMode = false;
    std::optional<nbt::RootTag> root;
    ChunkEditPatch edits;
    std::optional<ChunkTickSaveData> ticks;
    std::optional<std::vector<terrain::MovingPistonEntity>> movingPistons;
    std::optional<std::vector<nbt::Tag>> blockEntities;
    std::optional<std::vector<entity_codec::EntityRecord>> entityRecords;
    std::optional<terrain::ChunkLightPatch> light;
    std::optional<std::vector<std::uint8_t>> poiBytes;
    std::optional<std::int64_t> inhabitedTime;
    std::optional<std::vector<std::vector<std::int16_t>>> postProcessing;
    std::optional<worldgen::BlendingData> blendingData;
    std::optional<std::vector<std::pair<std::string, std::vector<std::uint64_t>>>>
        heightmaps;
    std::shared_ptr<const DirectChunkTerrainSnapshot> directTerrain;
    bool writeTerrain = true;

    static Command load(const ChunkTicketPos &position, std::uint64_t epoch) {
      Command result;
      result.kind = CommandKind::Load;
      result.position = position;
      result.epoch = epoch;
      return result;
    }
    static Command save(const ChunkTicketPos &position, std::uint64_t epoch,
                        std::uint64_t dirtyVersion, bool ownsRoot) {
      Command result;
      result.kind = CommandKind::Save;
      result.position = position;
      result.epoch = epoch;
      result.dirtyVersion = dirtyVersion;
      result.ownsRoot = ownsRoot;
      return result;
    }
    static Command invalidate(const ChunkTicketPos &position,
                              std::uint64_t epoch) {
      Command result;
      result.kind = CommandKind::Invalidate;
      result.position = position;
      result.epoch = epoch;
      return result;
    }
    static Command drop(const ChunkTicketPos &position, std::uint64_t epoch) {
      Command result;
      result.kind = CommandKind::DropTemplate;
      result.position = position;
      result.epoch = epoch;
      return result;
    }
    static Command ledgerSample() {
      Command result;
      result.kind = CommandKind::LedgerSample;
      return result;
    }
    static Command installGenerated(const ChunkTicketPos &position,
                                    std::uint64_t epoch) {
      Command result;
      result.kind = CommandKind::InstallGenerated;
      result.position = position;
      result.epoch = epoch;
      return result;
    }
  };

  struct Result {
    ResultKind kind = ResultKind::LoadFailed;
    ChunkTicketPos position;
    std::uint64_t epoch = 0;
    LifecycleLoadedChunk loaded;
    ChunkLoadFailure failure = ChunkLoadFailure::None;
    bool saveSuccess = false;
    std::uint64_t dirtyVersion = 0;
    bool cleanupPending = false;
    std::string detail;
  };

  struct WorkerTemplate {
    std::uint64_t epoch = 0;
    CompressedNbtBlob compressed;
  };

  struct WorkerEntityTemplate {
    std::uint64_t epoch = 0;
    CompressedNbtBlob compressed;
  };

  // 生成线程已产出、等待 worker 装好模板后由主线程安装的载荷。只在主线程访问。
  struct PendingGenerated {
    std::uint64_t epoch = 0;
    LifecycleLoadedChunk loaded;
  };

  bool beginRead(const ChunkTicketPos &position, Entry &entry) {
    const std::uint64_t nextEpoch = ++nextEpoch_;
    const int demandLevel = entry.status.demandLevel;
    entry.status = {};
    entry.status.epoch = nextEpoch;
    entry.status.demandLevel = demandLevel;
    entry.status.demand = true;
    entry.status.state = ChunkResidencyState::Reading;
    entry.resident = false;
    entry.evictAfterSave = false;
    entry.inFlightSaves = 0;
    entry.lastAcceptedSnapshotVersion = 0;
    entry.workerWrittenVersion = 0;
    if (!enqueue(Command::load(position, nextEpoch))) {
      entry.status.state = ChunkResidencyState::Failed;
      entry.status.failure = ChunkLoadFailure::Io;
      entry.status.detail = "controller closed before load submission";
      return false;
    }
    return true;
  }

  bool enqueue(Command command) {
    {
      std::lock_guard lock(commandMutex_);
      if (stopping_)
        return false;
      const ChunkTicketPos pos = command.position;
      auto &q = coordMailboxes_[pos];
      const bool wasEmpty = q.empty();
      q.push_back(std::move(command));
      if (wasEmpty && !activeCoords_.contains(pos)) {
        if (q.front().kind == CommandKind::Save)
          readySaveCoords_.push_back(pos);
        else
          readyReadCoords_.push_back(pos);
      }
    }
    commandReady_.notify_one();
    return true;
  }

  void releaseCoordsLocked(std::span<const ChunkTicketPos> positions) {
    bool woke = false;
    for (const ChunkTicketPos &pos : positions) {
      activeCoords_.erase(pos);
      auto it = coordMailboxes_.find(pos);
      if (it != coordMailboxes_.end()) {
        if (it->second.empty()) {
          coordMailboxes_.erase(it);
        } else {
          if (it->second.front().kind == CommandKind::Save)
            readySaveCoords_.push_back(pos);
          else
            readyReadCoords_.push_back(pos);
          woke = true;
        }
      }
    }
    maybeShrinkEmptyMap(coordMailboxes_);
    maybeShrinkEmptyMap(activeCoords_);
    if (coordMailboxes_.empty() && activeCoords_.empty()) {
      idleCv_.notify_all();
      if (stopping_)
        commandReady_.notify_all();
    } else if (woke) {
      if (positions.size() > 1)
        commandReady_.notify_all();
      else
        commandReady_.notify_one();
    }
  }

  void post(Result result) {
    std::lock_guard lock(resultsMutex_);
    results_.push_back(std::move(result));
  }

  WorkerLedgerSample sampleWorkerLedger() {
    {
      std::unique_lock lock(commandMutex_);
      idleCv_.wait(lock, [this] {
        return coordMailboxes_.empty() && activeCoords_.empty();
      });
    }
    std::lock_guard lock(ledgerMutex_);
    WorkerLedgerSample sample;
    sample.epochs = workerEpochs_.size();
    sample.written = workerWrittenVersions_.size();
    sample.templates = templates_.size();
    sample.entityTemplates = entityTemplates_.size();
    return sample;
  }

  bool advanceEpochLocked(const ChunkTicketPos &position, std::uint64_t epoch,
                          bool createIfMissing) {
    auto found = workerEpochs_.find(position);
    if (found == workerEpochs_.end()) {
      if (!createIfMissing)
        return false;
      workerEpochs_.emplace(position, epoch);
      return true;
    }
    if (epoch < found->second)
      return false;
    found->second = epoch;
    return true;
  }

  void runWorker() {
    for (;;) {
      Command command;
      std::vector<Command> saveBatch;
      bool hasSingle = false;
      {
        std::unique_lock lock(commandMutex_);
        commandReady_.wait(lock, [this] {
          return !readyReadCoords_.empty() || !readySaveCoords_.empty() ||
                 (stopping_ && coordMailboxes_.empty() &&
                  activeCoords_.empty());
        });
        if (!readyReadCoords_.empty()) {
          const ChunkTicketPos pos = readyReadCoords_.front();
          readyReadCoords_.pop_front();
          auto it = coordMailboxes_.find(pos);
          if (it == coordMailboxes_.end() || it->second.empty() ||
              activeCoords_.contains(pos))
            continue;
          command = std::move(it->second.front());
          it->second.pop_front();
          if (it->second.empty())
            coordMailboxes_.erase(it);
          activeCoords_.insert(pos);
          hasSingle = true;
        } else if (!readySaveCoords_.empty()) {
          if (journalConfig_.has_value()) {
            constexpr std::size_t kMaxJournalBatchSize = 64;
            while (!readySaveCoords_.empty() &&
                   saveBatch.size() < kMaxJournalBatchSize) {
              const ChunkTicketPos pos = readySaveCoords_.front();
              readySaveCoords_.pop_front();
              auto it = coordMailboxes_.find(pos);
              if (it == coordMailboxes_.end() || it->second.empty() ||
                  activeCoords_.contains(pos))
                continue;
              if (it->second.front().kind != CommandKind::Save) {
                readyReadCoords_.push_back(pos);
                continue;
              }
              saveBatch.push_back(std::move(it->second.front()));
              it->second.pop_front();
              if (it->second.empty())
                coordMailboxes_.erase(it);
              activeCoords_.insert(pos);
            }
            if (saveBatch.empty())
              continue;
          } else {
            const ChunkTicketPos pos = readySaveCoords_.front();
            readySaveCoords_.pop_front();
            auto it = coordMailboxes_.find(pos);
            if (it == coordMailboxes_.end() || it->second.empty() ||
                activeCoords_.contains(pos))
              continue;
            command = std::move(it->second.front());
            it->second.pop_front();
            if (it->second.empty())
              coordMailboxes_.erase(it);
            activeCoords_.insert(pos);
            hasSingle = true;
          }
        } else if (stopping_ && coordMailboxes_.empty() &&
                   activeCoords_.empty()) {
          return;
        } else {
          continue;
        }
      }
      if (!saveBatch.empty()) {
        std::vector<ChunkTicketPos> batchPositions;
        batchPositions.reserve(saveBatch.size());
        for (const auto &c : saveBatch)
          batchPositions.push_back(c.position);
        processSaveBatch(std::move(saveBatch));
        std::lock_guard lock(commandMutex_);
        releaseCoordsLocked(batchPositions);
      } else if (hasSingle) {
        const ChunkTicketPos pos = command.position;
        process(std::move(command));
        std::lock_guard lock(commandMutex_);
        releaseCoordsLocked(std::span<const ChunkTicketPos>(&pos, 1));
      }
    }
  }

  void process(Command command) {
    if (command.kind == CommandKind::LedgerSample)
      return;
    if (command.kind == CommandKind::Invalidate) {
      std::lock_guard lock(ledgerMutex_);
      auto latest = workerEpochs_.find(command.position);
      if (latest != workerEpochs_.end() &&
          command.epoch >= latest->second)
        latest->second = command.epoch;
      // An invalidation is an old-generation control. It must not create a
      // worker ledger for an already retired coordinate.
      auto found = templates_.find(command.position);
      if (found != templates_.end() &&
          found->second.epoch < command.epoch)
        templates_.erase(found);
      auto entities = entityTemplates_.find(command.position);
      if (entities != entityTemplates_.end() &&
          entities->second.epoch < command.epoch)
        entityTemplates_.erase(entities);
      return;
    }
    if (command.kind == CommandKind::DropTemplate) {
      {
        std::lock_guard lock(ledgerMutex_);
        auto found = templates_.find(command.position);
        if (found != templates_.end() &&
            found->second.epoch == command.epoch)
          templates_.erase(found);
        auto entities = entityTemplates_.find(command.position);
        if (entities != entityTemplates_.end() &&
            entities->second.epoch == command.epoch)
          entityTemplates_.erase(entities);
        auto epoch = workerEpochs_.find(command.position);
        if (epoch != workerEpochs_.end() &&
            epoch->second == command.epoch)
          workerEpochs_.erase(epoch);
        auto written = workerWrittenVersions_.find(command.position);
        // An invalidation drop owns the just-retired generation; it may remove
        // the version written by that generation even though the written token
        // was recorded before the invalidation epoch was allocated.
        if (written != workerWrittenVersions_.end() &&
            written->second.first <= command.epoch)
          workerWrittenVersions_.erase(written);
        maybeShrinkEmptyMap(templates_);
        maybeShrinkEmptyMap(entityTemplates_);
        maybeShrinkEmptyMap(workerEpochs_);
        maybeShrinkEmptyMap(workerWrittenVersions_);
      }
      Result result;
      result.kind = ResultKind::DropDone;
      result.position = command.position;
      result.epoch = command.epoch;
      post(std::move(result));
      return;
    }
    if (command.kind == CommandKind::Load) {
      processLoad(std::move(command));
      return;
    }
    if (command.kind == CommandKind::InstallGenerated) {
      processInstallGenerated(std::move(command));
      return;
    }
    processSave(std::move(command));
  }

  void processLoad(Command command) {
    {
      std::lock_guard lock(ledgerMutex_);
      auto previous = workerEpochs_.find(command.position);
      if (previous != workerEpochs_.end() && previous->second > command.epoch)
        return;
      // A load at this coordinate starts a fresh worker lifecycle. Remove the
      // previous generation's template/version before the read can complete.
      if (previous != workerEpochs_.end() && previous->second < command.epoch) {
        templates_.erase(command.position);
        entityTemplates_.erase(command.position);
        workerWrittenVersions_.erase(command.position);
      }
      workerEpochs_[command.position] = command.epoch;
      workerWrittenVersions_[command.position] = {command.epoch, 0};
    }
    StoreReadResult raw;
    try {
      raw = store_->readChunk(command.position);
    } catch (const std::exception &error) {
      Result result;
      result.kind = ResultKind::LoadFailed;
      result.position = command.position;
      result.epoch = command.epoch;
      result.failure = ChunkLoadFailure::Io;
      result.detail = error.what();
      post(std::move(result));
      return;
    }
    if (raw.status != StoreReadStatus::Found) {
      Result result;
      result.position = command.position;
      result.epoch = command.epoch;
      if (raw.status == StoreReadStatus::Missing) {
        // 缺失区块按 26.1 语义交给世界生成：主线程在 drain() 中决定是否有生成器，
        // 没有生成器时仍走原来的 Missing 失败路径。
        result.kind = ResultKind::GenerationNeeded;
        result.detail = std::move(raw.detail);
      } else {
        result.kind = ResultKind::LoadFailed;
        result.failure = mapReadFailure(raw.status);
        result.detail = std::move(raw.detail);
      }
      post(std::move(result));
      return;
    }
    terrain::DecodeOptions decodeOptions;
    // 世界生成会产出已注册但尚未实现模拟的方块；受管加载必须能读回自己写出的区块。
    // 未注册名称/损坏调色板仍由解码器拒绝。
    decodeOptions.allowUnimplementedBlocks = true;
    terrain::DecodedChunk decoded =
        terrain::decodeChunkNbt(raw.nbt, decodeOptions);
    if (decoded.status == terrain::DecodeStatus::Ok &&
        (decoded.chunkX != command.position.x ||
         decoded.chunkZ != command.position.z)) {
      Result result;
      result.kind = ResultKind::LoadFailed;
      result.position = command.position;
      result.epoch = command.epoch;
      result.failure = ChunkLoadFailure::Corrupt;
      result.detail = "chunk NBT coordinates do not match requested slot";
      post(std::move(result));
      return;
    }
    if (decoded.status != terrain::DecodeStatus::Ok) {
      if (decoded.status == terrain::DecodeStatus::Unsupported &&
          hasGenerator_) {
        terrain::DecodeOptions partialOptions = decodeOptions;
        partialOptions.requireFullStatus = false;
        terrain::DecodedChunk partial =
            terrain::decodeChunkNbt(raw.nbt, partialOptions);
        if (partial.status == terrain::DecodeStatus::Ok &&
            partial.chunkX == command.position.x &&
            partial.chunkZ == command.position.z &&
            partial.statusName != "minecraft:full") {
          Result result;
          result.kind = ResultKind::GenerationNeeded;
          result.position = command.position;
          result.epoch = command.epoch;
          post(std::move(result));
          return;
        }
      }
      Result result;
      result.kind = ResultKind::LoadFailed;
      result.position = command.position;
      result.epoch = command.epoch;
      result.failure =
          decoded.status == terrain::DecodeStatus::Missing
              ? ChunkLoadFailure::Missing
              : decoded.status == terrain::DecodeStatus::Unsupported
                    ? ChunkLoadFailure::Unsupported
                    : ChunkLoadFailure::Corrupt;
      result.detail = std::move(decoded.detail);
      post(std::move(result));
      return;
    }

    std::vector<entity_codec::EntityRecord> entityRecords;
    bool entitySlotPresent = false;
    if (entityStore_) {
      StoreReadResult entities;
      try {
        entities = entityStore_->readEntities(command.position);
      } catch (const std::exception &error) {
        Result result;
        result.kind = ResultKind::LoadFailed;
        result.position = command.position;
        result.epoch = command.epoch;
        result.failure = ChunkLoadFailure::Io;
        result.detail = error.what();
        post(std::move(result));
        return;
      }
      if (entities.status == StoreReadStatus::Found) {
        entity_codec::DecodedEntityChunk decodedEntities =
            entity_codec::decodeEntityChunk(entities.nbt);
        if (decodedEntities.status != entity_codec::DecodeStatus::Ok ||
            decodedEntities.chunkX != command.position.x ||
            decodedEntities.chunkZ != command.position.z) {
          Result result;
          result.kind = ResultKind::LoadFailed;
          result.position = command.position;
          result.epoch = command.epoch;
          result.failure =
              decodedEntities.status == entity_codec::DecodeStatus::Unsupported
                  ? ChunkLoadFailure::Unsupported
                  : ChunkLoadFailure::Corrupt;
          result.detail = decodedEntities.status ==
                                  entity_codec::DecodeStatus::Ok
                              ? "entity chunk Position does not match slot"
                              : decodedEntities.detail;
          post(std::move(result));
          return;
        }
        CompressedNbtBlob compressedEntities = compressNbtBytes(entities.nbt);
        {
          std::lock_guard lock(ledgerMutex_);
          entityTemplates_[command.position] =
              WorkerEntityTemplate{command.epoch, std::move(compressedEntities)};
        }
        entityRecords = std::move(decodedEntities.records);
        entitySlotPresent = true;
      } else if (entities.status != StoreReadStatus::Missing) {
        Result result;
        result.kind = ResultKind::LoadFailed;
        result.position = command.position;
        result.epoch = command.epoch;
        result.failure = mapReadFailure(entities.status);
        result.detail = std::move(entities.detail);
        post(std::move(result));
        return;
      }
    }
    std::optional<DecodedPoiChunk> poiData;
    bool poiSlotPresent = false;
    if (poiStore_) {
      StoreReadResult poiRaw;
      try {
        poiRaw = poiStore_->readChunk(command.position);
      } catch (const std::exception &) {
        poiRaw.status = StoreReadStatus::Io;
      }
      if (poiRaw.status == StoreReadStatus::Found) {
        poiSlotPresent = true;
        DecodedPoiChunk decodedPoi =
            decodePoiChunk(poiRaw.nbt, minSectionY_, maxSectionYInclusive_);
        if (decodedPoi.status == DecodedPoiChunk::Status::Ok)
          poiData = std::move(decodedPoi);
      }
    }
    CompressedNbtBlob compressedTerrain = compressNbtBytes(raw.nbt);
    {
      std::lock_guard lock(ledgerMutex_);
      templates_[command.position] =
          WorkerTemplate{command.epoch, std::move(compressedTerrain)};
    }
    Result result;
    result.kind = ResultKind::LoadReady;
    result.position = command.position;
    result.epoch = command.epoch;
    result.loaded.position = command.position;
    result.loaded.epoch = command.epoch;
    if (entityStore_) {
      result.loaded.entityData = EntityChunkDataResult{
          entityRecords.empty() ? EntityChunkDataResult::Status::Empty
                                : EntityChunkDataResult::Status::NonEmpty,
          {}};
    } else {
      result.loaded.entityData = std::move(raw.entityData);
    }
    result.loaded.chunkX = decoded.chunkX;
    result.loaded.chunkZ = decoded.chunkZ;
    result.loaded.statusName = std::move(decoded.statusName);
    result.loaded.inhabitedTime = decoded.inhabitedTime;
    result.loaded.isLightOn = decoded.isLightOn;
    result.loaded.sections = std::move(decoded.sections);
    result.loaded.postProcessing = std::move(decoded.postProcessing);
    result.loaded.heightmaps = std::move(decoded.heightmaps);
    result.loaded.blockTicks = std::move(decoded.blockTicks);
    result.loaded.fluidTicks = std::move(decoded.fluidTicks);
    result.loaded.movingPistons = std::move(decoded.movingPistons);
    result.loaded.blockEntities = std::move(decoded.blockEntities);
    result.loaded.hasUnsupportedBlockEntities =
        decoded.hasUnsupportedBlockEntities;
    result.loaded.blockEntityError = std::move(decoded.blockEntityError);
    result.loaded.entityRecords = std::move(entityRecords);
    result.loaded.entitySlotPresent = entitySlotPresent;
    result.loaded.poiData = std::move(poiData);
    result.loaded.poiSlotPresent = poiSlotPresent;
    result.loaded.entities = std::move(decoded.entities);
    result.loaded.structuresTag = std::move(decoded.structuresTag);
    result.loaded.blendingDataTag = std::move(decoded.blendingDataTag);
    post(std::move(result));
  }

  // 校验世界生成交付的完整 NBT 模板并交给 worker 持有：后续增量保存直接在该模板上打补丁。
  // 当 `command.directMode == true` 时不持有任何 NBT 模板（常驻 0 B），后续由
  // `ChunkSavePayload::directTerrain` 按需即时编码落盘。
  void processInstallGenerated(Command command) {
    {
      std::lock_guard lock(ledgerMutex_);
      if (!advanceEpochLocked(command.position, command.epoch, false))
        return;
      if (command.directMode)
        templates_.erase(command.position);
    }
    if (command.directMode) {
      Result result;
      result.kind = ResultKind::GenerationReady;
      result.position = command.position;
      result.epoch = command.epoch;
      post(std::move(result));
      return;
    }
    std::string error;
    if (!command.root ||
        !rootMatchesPosition(*command.root, command.position, error) ||
        !terrain::validateChunkRootForSave(*command.root, error,
                                           /*allowRegisteredUnsupported=*/true)) {
      Result result;
      result.kind = ResultKind::GenerationFailed;
      result.position = command.position;
      result.epoch = command.epoch;
      result.failure = ChunkLoadFailure::Corrupt;
      result.detail =
          error.empty() ? "generated chunk has no NBT template" : error;
      post(std::move(result));
      return;
    }
    CompressedNbtBlob compressedRoot = compressRootTag(*command.root);
    {
      std::lock_guard lock(ledgerMutex_);
      templates_[command.position] =
          WorkerTemplate{command.epoch, std::move(compressedRoot)};
    }
    Result result;
    result.kind = ResultKind::GenerationReady;
    result.position = command.position;
    result.epoch = command.epoch;
    post(std::move(result));
  }

  struct PreparedSave {
    Command command;
    int timestamp = 0;
    std::optional<std::vector<std::uint8_t>> terrainBytes;
    std::optional<std::vector<std::uint8_t>> entityBytes;
  };

  bool prepareSaveCommand(Command command, PreparedSave &prepared) {
    std::optional<CompressedNbtBlob> cachedTerrainBlob;
    std::optional<CompressedNbtBlob> cachedEntityBlob;
    {
      std::lock_guard lock(ledgerMutex_);
      if (!advanceEpochLocked(command.position, command.epoch, false))
        return false;
      auto writtenEntry = workerWrittenVersions_.find(command.position);
      if (writtenEntry == workerWrittenVersions_.end() ||
          writtenEntry->second.first != command.epoch) {
        Result result;
        result.kind = ResultKind::SaveDone;
        result.position = command.position;
        result.epoch = command.epoch;
        result.dirtyVersion = command.dirtyVersion;
        result.detail = "save command belongs to a retired worker lifecycle";
        post(std::move(result));
        return false;
      }
      const std::uint64_t writtenVersion = writtenEntry->second.second;
      if (command.dirtyVersion == 0 ||
          (writtenVersion != 0 &&
           command.dirtyVersion <= writtenVersion)) {
        Result result;
        result.kind = ResultKind::SaveDone;
        result.position = command.position;
        result.epoch = command.epoch;
        result.dirtyVersion = command.dirtyVersion;
        result.detail = "save snapshot version would regress the worker root";
        post(std::move(result));
        return false;
      }
      if (command.writeTerrain && !command.directTerrain && !command.root) {
        auto found = templates_.find(command.position);
        if (found == templates_.end() ||
            found->second.epoch != command.epoch) {
          Result result;
          result.kind = ResultKind::SaveDone;
          result.position = command.position;
          result.epoch = command.epoch;
          result.dirtyVersion = command.dirtyVersion;
          result.detail = "no matching worker-owned NBT template";
          post(std::move(result));
          return false;
        }
        cachedTerrainBlob = found->second.compressed;
      }
      if (command.writeTerrain && command.entityRecords && entityStore_) {
        auto existingEntity = entityTemplates_.find(command.position);
        if (existingEntity != entityTemplates_.end() &&
            existingEntity->second.epoch == command.epoch) {
          cachedEntityBlob = existingEntity->second.compressed;
        }
      }
    }

    std::optional<std::vector<std::uint8_t>> terrainBytes;
    std::optional<std::vector<std::uint8_t>> entityBytes;
    try {
      const int timestamp = static_cast<int>(std::time(nullptr));
      if (command.writeTerrain) {
        nbt::RootTag workingRoot;
        bool persistTemplate = false;
        if (command.directTerrain) {
          workingRoot = encodeDirectChunkToNbt(*command.directTerrain);
        } else if (command.root) {
          std::string validationError;
          if (!rootMatchesPosition(*command.root, command.position,
                                   validationError) ||
              !terrain::validateChunkRootForSave(*command.root,
                                                 validationError)) {
            Result result;
            result.kind = ResultKind::SaveDone;
            result.position = command.position;
            result.epoch = command.epoch;
            result.dirtyVersion = command.dirtyVersion;
            result.detail = std::move(validationError);
            post(std::move(result));
            return false;
          }
          workingRoot = std::move(*command.root);
          persistTemplate = true;
        } else {
          workingRoot = decompressRootTag(*cachedTerrainBlob);
          persistTemplate = true;
        }

        std::string rootError;
        if (!rootMatchesPosition(workingRoot, command.position, rootError)) {
          Result result;
          result.kind = ResultKind::SaveDone;
          result.position = command.position;
          result.epoch = command.epoch;
          result.dirtyVersion = command.dirtyVersion;
          result.detail = std::move(rootError);
          post(std::move(result));
          return false;
        }

        if (!command.directTerrain && command.edits &&
            !command.edits->empty()) {
          terrain::PatchResult patch =
              terrain::patchBlockStatesCompact(workingRoot, *command.edits);
          if (!patch.edited && !patch.error.empty()) {
            Result result;
            result.kind = ResultKind::SaveDone;
            result.position = command.position;
            result.epoch = command.epoch;
            result.dirtyVersion = command.dirtyVersion;
            result.detail = std::move(patch.error);
            post(std::move(result));
            return false;
          }
        }
        if (command.blockEntities) {
          std::string blockEntityError;
          if (!terrain::patchBlockEntities(workingRoot, *command.blockEntities,
                                           blockEntityError)) {
            Result result;
            result.kind = ResultKind::SaveDone;
            result.position = command.position;
            result.epoch = command.epoch;
            result.dirtyVersion = command.dirtyVersion;
            result.detail = std::move(blockEntityError);
            post(std::move(result));
            return false;
          }
        } else if (command.movingPistons) {
          std::string blockEntityError;
          if (!terrain::patchMovingPistonEntities(
                  workingRoot, *command.movingPistons, blockEntityError)) {
            Result result;
            result.kind = ResultKind::SaveDone;
            result.position = command.position;
            result.epoch = command.epoch;
            result.dirtyVersion = command.dirtyVersion;
            result.detail = std::move(blockEntityError);
            post(std::move(result));
            return false;
          }
        }
        if (command.ticks) {
          std::string tickError;
          if (!terrain::patchChunkTicks(workingRoot, command.ticks->ticks,
                                        tickError)) {
            Result result;
            result.kind = ResultKind::SaveDone;
            result.position = command.position;
            result.epoch = command.epoch;
            result.dirtyVersion = command.dirtyVersion;
            result.detail = std::move(tickError);
            post(std::move(result));
            return false;
          }
        }
        if (command.light) {
          std::string lightError;
          if (!terrain::patchChunkLight(workingRoot, *command.light,
                                        lightError)) {
            Result result;
            result.kind = ResultKind::SaveDone;
            result.position = command.position;
            result.epoch = command.epoch;
            result.dirtyVersion = command.dirtyVersion;
            result.detail = std::move(lightError);
            post(std::move(result));
            return false;
          }
        }

        std::optional<CompressedNbtBlob> updatedEntityBlob;
        if (command.entityRecords && entityStore_) {
          nbt::RootTag entityRoot =
              cachedEntityBlob
                  ? decompressRootTag(*cachedEntityBlob)
                  : entity_codec::emptyEntityRoot(command.position.x,
                                                  command.position.z);
          std::string entityError;
          if (!entity_codec::patchEntitySequence(entityRoot,
                                                 *command.entityRecords,
                                                 entityError)) {
            Result result;
            result.kind = ResultKind::SaveDone;
            result.position = command.position;
            result.epoch = command.epoch;
            result.dirtyVersion = command.dirtyVersion;
            result.detail = std::move(entityError);
            post(std::move(result));
            return false;
          }
          entityBytes = entity_codec::encodeEntityChunk(entityRoot);
          updatedEntityBlob = compressNbtBytes(*entityBytes);
        }

        if (command.inhabitedTime.has_value()) {
          workingRoot.value.put("InhabitedTime",
                                nbt::Tag::makeLong(*command.inhabitedTime));
        }
        if (command.blendingData.has_value()) {
          workingRoot.value.put(
              "blending_data",
              worldgen::encodeBlendingDataTag(*command.blendingData));
        }
        if (!command.directTerrain && command.heightmaps.has_value()) {
          nbt::Tag hmTag = nbt::Tag::makeCompound();
          for (const auto &[key, words] : *command.heightmaps) {
            std::vector<std::int64_t> longs;
            longs.reserve(words.size());
            for (std::uint64_t w : words)
              longs.push_back(static_cast<std::int64_t>(w));
            hmTag.put(key, nbt::Tag::makeLongArray(std::move(longs)));
          }
          workingRoot.value.put("Heightmaps", std::move(hmTag));
        }
        if (command.postProcessing.has_value()) {
          std::string postProcError;
          if (!terrain::patchChunkPostProcessing(
                  workingRoot, *command.postProcessing, postProcError)) {
            Result result;
            result.kind = ResultKind::SaveDone;
            result.position = command.position;
            result.epoch = command.epoch;
            result.dirtyVersion = command.dirtyVersion;
            result.detail = std::move(postProcError);
            post(std::move(result));
            return false;
          }
        }

        terrainBytes = terrain::encodeChunkNbt(workingRoot);
        std::optional<CompressedNbtBlob> updatedTerrainBlob;
        if (persistTemplate)
          updatedTerrainBlob = compressNbtBytes(*terrainBytes);

        if (updatedTerrainBlob || updatedEntityBlob) {
          std::lock_guard lock(ledgerMutex_);
          if (updatedTerrainBlob) {
            templates_[command.position] =
                WorkerTemplate{command.epoch, std::move(*updatedTerrainBlob)};
          }
          if (updatedEntityBlob) {
            entityTemplates_[command.position] = WorkerEntityTemplate{
                command.epoch, std::move(*updatedEntityBlob)};
          }
        }
      }

      prepared.command = std::move(command);
      prepared.timestamp = timestamp;
      prepared.terrainBytes = std::move(terrainBytes);
      prepared.entityBytes = std::move(entityBytes);
      return true;
    } catch (const std::exception &error) {
      Result result;
      result.kind = ResultKind::SaveDone;
      result.position = command.position;
      result.epoch = command.epoch;
      result.dirtyVersion = command.dirtyVersion;
      result.detail = error.what();
      post(std::move(result));
      return false;
    }
  }

  void processSave(Command command) {
    PreparedSave prepared;
    if (!prepareSaveCommand(std::move(command), prepared))
      return;

    StoreWriteResult write;
    try {
      if (prepared.terrainBytes) {
        write = store_->writeChunk(prepared.command.position,
                                   *prepared.terrainBytes, prepared.timestamp);
        if (write.wrote && prepared.entityBytes) {
          StoreWriteResult entityWrite = entityStore_->writeEntities(
              prepared.command.position, *prepared.entityBytes,
              prepared.timestamp);
          write.cleanupPending =
              write.cleanupPending || entityWrite.cleanupPending;
          if (!entityWrite.wrote) {
            write.wrote = false;
            write.detail = entityWrite.detail.empty()
                               ? "entity region write failed"
                               : std::move(entityWrite.detail);
          }
        }
      } else {
        write.wrote = true;
      }
      if (write.wrote && prepared.command.poiBytes && poiStore_) {
        StoreWriteResult poiWrite = poiStore_->writeChunk(
            prepared.command.position, *prepared.command.poiBytes,
            prepared.timestamp);
        write.cleanupPending =
            write.cleanupPending || poiWrite.cleanupPending;
        if (!poiWrite.wrote) {
          write.wrote = false;
          write.detail = poiWrite.detail.empty()
                             ? "poi region write failed"
                             : std::move(poiWrite.detail);
        }
      }
    } catch (const std::exception &error) {
      Result result;
      result.kind = ResultKind::SaveDone;
      result.position = prepared.command.position;
      result.epoch = prepared.command.epoch;
      result.dirtyVersion = prepared.command.dirtyVersion;
      result.detail = error.what();
      post(std::move(result));
      return;
    }
    Result result;
    result.kind = ResultKind::SaveDone;
    result.position = prepared.command.position;
    result.epoch = prepared.command.epoch;
    result.dirtyVersion = prepared.command.dirtyVersion;
    result.saveSuccess = write.wrote;
    result.cleanupPending = write.cleanupPending;
    result.detail = std::move(write.detail);
    if (write.wrote) {
      std::lock_guard lock(ledgerMutex_);
      auto written = workerWrittenVersions_.find(prepared.command.position);
      if (written != workerWrittenVersions_.end() &&
          written->second.first == prepared.command.epoch)
        written->second.second =
            std::max(written->second.second, prepared.command.dirtyVersion);
    }
    post(std::move(result));
  }

  void processSaveBatch(std::vector<Command> commands) {
    std::vector<PreparedSave> batch;
    batch.reserve(commands.size());
    for (auto &cmd : commands) {
      PreparedSave prepared;
      if (prepareSaveCommand(std::move(cmd), prepared))
        batch.push_back(std::move(prepared));
    }
    if (batch.empty())
      return;

    AtomicJournal journal(journalConfig_->worldDir);
    for (const auto &item : batch) {
      if (item.terrainBytes) {
        journal.stageRegionChunk(journalConfig_->regionSubDir,
                                 item.command.position.x,
                                 item.command.position.z, *item.terrainBytes,
                                 item.timestamp);
        if (item.entityBytes && journalConfig_->journalEntities) {
          journal.stageRegionChunk(journalConfig_->entitySubDir,
                                   item.command.position.x,
                                   item.command.position.z, *item.entityBytes,
                                   item.timestamp);
        }
      }
      if (item.command.poiBytes && poiStore_ && journalConfig_->journalPoi) {
        journal.stageRegionChunk(journalConfig_->poiSubDir,
                                 item.command.position.x,
                                 item.command.position.z,
                                 *item.command.poiBytes, item.timestamp);
      }
    }

    std::vector<bool> cleanupPending(batch.size(), false);
    auto findBatchIndex =
        [&](const ChunkTicketPos &pos) -> std::optional<std::size_t> {
      for (std::size_t i = 0; i < batch.size(); ++i) {
        if (batch[i].command.position == pos)
          return i;
      }
      return std::nullopt;
    };

    try {
      if (!journal.empty()) {
        AtomicJournalCommitOptions opts;
        opts.chunkWriter = [&](const AtomicJournalChunkEntry &entry,
                               std::string &errorOut) -> bool {
          const ChunkTicketPos pos{entry.chunkX, entry.chunkZ};
          StoreWriteResult wr;
          if (entry.relativeRegionDir == journalConfig_->regionSubDir) {
            wr = store_->writeChunk(pos, entry.nbtBytes, entry.timestampSeconds);
          } else if (entry.relativeRegionDir == journalConfig_->entitySubDir &&
                     entityStore_) {
            wr = entityStore_->writeEntities(pos, entry.nbtBytes,
                                             entry.timestampSeconds);
          } else if (entry.relativeRegionDir == journalConfig_->poiSubDir &&
                     poiStore_) {
            wr = poiStore_->writeChunk(pos, entry.nbtBytes,
                                       entry.timestampSeconds);
          } else {
            errorOut = "unexpected WAL region subdirectory";
            return false;
          }
          if (auto idx = findBatchIndex(pos); idx && wr.cleanupPending)
            cleanupPending[*idx] = true;
          if (!wr.wrote) {
            errorOut = wr.detail.empty() ? "region write failed" : wr.detail;
            return false;
          }
          return true;
        };
        (void)journal.commit(opts);
      }

      for (std::size_t i = 0; i < batch.size(); ++i) {
        const auto &item = batch[i];
        StoreWriteResult extra;
        extra.wrote = true;
        if (item.terrainBytes && item.entityBytes && entityStore_ &&
            !journalConfig_->journalEntities) {
          extra = entityStore_->writeEntities(
              item.command.position, *item.entityBytes, item.timestamp);
          cleanupPending[i] = cleanupPending[i] || extra.cleanupPending;
        }
        if (extra.wrote && item.command.poiBytes && poiStore_ &&
            !journalConfig_->journalPoi) {
          extra = poiStore_->writeChunk(item.command.position,
                                        *item.command.poiBytes, item.timestamp);
          cleanupPending[i] = cleanupPending[i] || extra.cleanupPending;
        }

        Result result;
        result.kind = ResultKind::SaveDone;
        result.position = item.command.position;
        result.epoch = item.command.epoch;
        result.dirtyVersion = item.command.dirtyVersion;
        result.saveSuccess = extra.wrote;
        result.cleanupPending = cleanupPending[i];
        result.detail = std::move(extra.detail);
        if (extra.wrote) {
          std::lock_guard lock(ledgerMutex_);
          auto written = workerWrittenVersions_.find(item.command.position);
          if (written != workerWrittenVersions_.end() &&
              written->second.first == item.command.epoch) {
            written->second.second =
                std::max(written->second.second, item.command.dirtyVersion);
          }
        }
        post(std::move(result));
      }
    } catch (const std::exception &error) {
      for (const auto &item : batch) {
        Result result;
        result.kind = ResultKind::SaveDone;
        result.position = item.command.position;
        result.epoch = item.command.epoch;
        result.dirtyVersion = item.command.dirtyVersion;
        result.saveSuccess = false;
        result.detail = error.what();
        post(std::move(result));
      }
    }
  }

  void handleLoadReady(const ChunkTicketPos &position, Entry &entry,
                       LifecycleLoadedChunk &&loaded) {
    if (entry.status.state != ChunkResidencyState::Reading ||
        !entry.status.demand) {
      enqueue(Command::drop(position, entry.status.epoch));
      entries_.erase(position);
      return;
    }
    entry.resident = true;
    bool installed = false;
    try {
      installed = callbacks_.install &&
                  callbacks_.install(std::move(loaded));
    } catch (const std::exception &error) {
      entry.status.detail = error.what();
    }
    if (!installed) {
      entry.resident = false;
      entry.status.dirtyVersion = 0;
      entry.status.state = ChunkResidencyState::Failed;
      entry.status.failure = ChunkLoadFailure::InstallRejected;
      if (entry.status.detail.empty())
        entry.status.detail = "resident install callback rejected chunk";
      enqueue(Command::drop(position, entry.status.epoch));
      return;
    }
    entry.status.state = ChunkResidencyState::Resident;
    entry.status.failure = ChunkLoadFailure::None;
    entry.status.detail.clear();
  }

  void handleLoadFailure(const ChunkTicketPos &position, Entry &entry,
                         ChunkLoadFailure failure, std::string detail) {
    pendingGenerated_.erase(position);
    entry.resident = false;
    entry.status.failure = failure;
    entry.status.detail = std::move(detail);
    entry.status.state = failure == ChunkLoadFailure::Missing
                             ? ChunkResidencyState::Missing
                             : ChunkResidencyState::Failed;
    enqueue(Command::drop(position, entry.status.epoch));
    // Keep the failed generation visible while demand remains so callers can
    // diagnose it; a later no-demand update retires it through updateDemand.
  }

  void handleSaveResult(const ChunkTicketPos &position, Entry &entry,
                        const Result &result) {
    if (entry.inFlightSaves != 0)
      --entry.inFlightSaves;
    if (result.saveSuccess) {
      entry.status.savedDirtyVersion =
          std::max(entry.status.savedDirtyVersion, result.dirtyVersion);
      entry.workerWrittenVersion =
          std::max(entry.workerWrittenVersion, result.dirtyVersion);
      entry.status.failure = ChunkLoadFailure::None;
      entry.status.detail = result.detail;
      if (entry.status.dirtyVersion > entry.status.savedDirtyVersion) {
        entry.status.state = entry.inFlightSaves == 0
                                 ? ChunkResidencyState::Resident
                                 : ChunkResidencyState::Saving;
        return;
      }
      if (entry.inFlightSaves != 0) {
        entry.status.state = ChunkResidencyState::Saving;
        return;
      }
      if (entry.evictAfterSave && !entry.status.demand) {
        entry.status.state = ChunkResidencyState::EvictPending;
        attemptEvict(position, entry);
      } else {
        entry.status.state = ChunkResidencyState::Resident;
      }
      return;
    }

    entry.status.failure = ChunkLoadFailure::Io;
    entry.status.detail = result.detail.empty() ? "chunk save failed"
                                                : result.detail;
    entry.status.state = entry.inFlightSaves == 0
                             ? ChunkResidencyState::Resident
                             : ChunkResidencyState::Saving;
  }

  bool attemptEvict(const ChunkTicketPos &position, Entry &entry) {
    if (!entry.resident || entry.status.demand ||
        entry.status.dirtyVersion > entry.status.savedDirtyVersion ||
        entry.inFlightSaves != 0)
      return false;
    entry.status.state = ChunkResidencyState::EvictPending;
    bool evicted = false;
    try {
      evicted = callbacks_.evict &&
                callbacks_.evict(position, entry.status.epoch);
    } catch (const std::exception &error) {
      entry.status.detail = error.what();
    }
    if (!evicted) {
      if (entry.status.detail.empty())
        entry.status.detail = "resident evict callback declined";
      return false;
    }
    const std::uint64_t epoch = entry.status.epoch;
    entry.resident = false;
    entry.evictAfterSave = false;
    entry.status.state = ChunkResidencyState::Absent;
    entry.status.failure = ChunkLoadFailure::None;
    entry.status.detail.clear();
    enqueue(Command::drop(position, epoch));
    // Keep the clean tombstone until the worker has consumed DropTemplate.
    // In-flight save acknowledgements remain attributable to this generation;
    // drain erases it once the drop result is observed.
    return true;
  }

  std::shared_ptr<RawChunkStore> store_;
  std::shared_ptr<RawEntityStore> entityStore_;
  std::shared_ptr<RawChunkStore> poiStore_;
  int minSectionY_ = -4;
  int maxSectionYInclusive_ = 19;
  ChunkResidentCallbacks callbacks_;
  std::optional<ChunkJournalConfig> journalConfig_;

  mutable std::mutex commandMutex_;
  std::condition_variable commandReady_;
  std::condition_variable idleCv_;
  phmap::flat_hash_map<ChunkTicketPos, std::deque<Command>, ChunkTicketPosHash>
      coordMailboxes_;
  std::deque<ChunkTicketPos> readyReadCoords_;
  std::deque<ChunkTicketPos> readySaveCoords_;
  phmap::flat_hash_set<ChunkTicketPos, ChunkTicketPosHash> activeCoords_;
  bool stopping_ = false;
  std::string lastSyncError_;
  std::vector<std::thread> workers_;

  std::mutex resultsMutex_;
  std::deque<Result> results_;

  std::mutex ledgerMutex_;
  phmap::flat_hash_map<ChunkTicketPos, Entry, ChunkTicketPosHash> entries_;
  phmap::flat_hash_map<ChunkTicketPos, WorkerTemplate, ChunkTicketPosHash>
      templates_;
  phmap::flat_hash_map<ChunkTicketPos, WorkerEntityTemplate, ChunkTicketPosHash>
      entityTemplates_;
  phmap::flat_hash_map<ChunkTicketPos, PendingGenerated, ChunkTicketPosHash>
      pendingGenerated_;
  phmap::flat_hash_map<ChunkTicketPos, std::uint64_t, ChunkTicketPosHash>
      workerEpochs_;
  // Version is paired with the worker lifecycle epoch; a late save cannot
  // make a newer same-coordinate generation look written.
  phmap::flat_hash_map<ChunkTicketPos, std::pair<std::uint64_t, std::uint64_t>,
                       ChunkTicketPosHash>
      workerWrittenVersions_;
  std::uint64_t nextEpoch_ = 0;
  bool hasGenerator_ = false;
};

ChunkLifecycleController::ChunkLifecycleController(
    std::filesystem::path regionDirectory, ChunkResidentCallbacks callbacks,
    int minSectionY, int maxSectionYInclusive) {
  const auto worldDir = regionDirectory.parent_path();
  const auto entityDirectory = worldDir / "entities";
  const auto poiDirectory = worldDir / "poi";
  if (!worldDir.empty())
    (void)AtomicJournal::recover(worldDir);
  // 对齐原版 26.1 RegionFileStorage：启动仍先做 AtomicJournal 崩溃恢复，日常区块落盘走
  // 多线程 RegionFileCache 按 region 并发直写（单块写时复制扇区安全）并在 close() 统一 syncAll()，
  // 避免每 64 块被单把 journalWorldMutex + 十余次 fsync 串行卡死；需逐批 WAL 时可显式传入 ChunkJournalConfig。
  impl_ = std::make_unique<Impl>(
      std::make_shared<RegionFileStore>(std::move(regionDirectory)),
      std::make_shared<RegionEntityStore>(entityDirectory),
      std::make_shared<RegionFileStore>(poiDirectory),
      minSectionY, maxSectionYInclusive,
      std::move(callbacks), std::nullopt);
}

ChunkLifecycleController::ChunkLifecycleController(
    std::shared_ptr<RawChunkStore> store, ChunkResidentCallbacks callbacks,
    std::shared_ptr<RawEntityStore> entityStore,
    std::shared_ptr<RawChunkStore> poiStore,
    int minSectionY, int maxSectionYInclusive,
    std::optional<ChunkJournalConfig> journalConfig)
    : impl_(std::make_unique<Impl>(std::move(store), std::move(entityStore),
                                   std::move(poiStore), minSectionY,
                                   maxSectionYInclusive,
                                   std::move(callbacks),
                                   std::move(journalConfig))) {}

ChunkLifecycleController::~ChunkLifecycleController() = default;

bool ChunkLifecycleController::updateDemand(const ChunkTicketPos &position,
                                            int loadingLevel) {
  return impl_->updateDemand(position, loadingLevel);
}

bool ChunkLifecycleController::applyLoadingChanges(
    std::span<const ChunkLevelChange> changes) {
  return impl_->applyLoadingChanges(changes);
}

bool ChunkLifecycleController::markDirty(const ChunkTicketPos &position,
                                         std::uint64_t version) {
  return impl_->markDirty(position, version);
}

bool ChunkLifecycleController::requestSave(
    const ChunkTicketPos &position, std::uint64_t snapshotVersion,
    std::vector<terrain::BlockEdit> edits) {
  return impl_->requestSave(position, snapshotVersion, std::move(edits));
}

bool ChunkLifecycleController::requestSavePayload(
    const ChunkTicketPos &position, std::uint64_t snapshotVersion,
    ChunkSavePayload payload) {
  return impl_->requestSavePayload(position, snapshotVersion,
                                   std::move(payload));
}

bool ChunkLifecycleController::requestSaveOwnedRoot(
    const ChunkTicketPos &position, std::uint64_t snapshotVersion,
    nbt::RootTag &&root) {
  return impl_->requestSaveOwnedRoot(position, snapshotVersion,
                                     std::move(root));
}

bool ChunkLifecycleController::completeGeneratedChunk(
    const ChunkTicketPos &position, std::uint64_t epoch,
    LifecycleLoadedChunk &&loaded, nbt::RootTag &&root) {
  return impl_->completeGeneratedChunk(position, epoch, std::move(loaded),
                                       std::move(root));
}

bool ChunkLifecycleController::completeGeneratedChunkDirect(
    const ChunkTicketPos &position, std::uint64_t epoch,
    LifecycleLoadedChunk &&loaded) {
  return impl_->completeGeneratedChunkDirect(position, epoch,
                                             std::move(loaded));
}

void ChunkLifecycleController::failGeneratedChunk(
    const ChunkTicketPos &position, std::uint64_t epoch,
    std::string detail) {
  impl_->failGeneratedChunk(position, epoch, std::move(detail));
}

bool ChunkLifecycleController::retryEviction(
    const ChunkTicketPos &position) {
  return impl_->retryEviction(position);
}

std::size_t ChunkLifecycleController::drain() { return impl_->drain(); }

std::optional<ChunkLifecycleStatus>
ChunkLifecycleController::status(const ChunkTicketPos &position) const {
  return impl_->status(position);
}

std::size_t ChunkLifecycleController::activeEntryCountForTest() const {
  return impl_->activeEntryCountForTest();
}
std::size_t ChunkLifecycleController::workerLedgerCountForTest() {
  return impl_->workerLedgerCountForTest();
}
std::size_t ChunkLifecycleController::templateCountForTest() {
  return impl_->templateCountForTest();
}
ChunkLifecycleController::MemoryBreakdown
ChunkLifecycleController::memoryBreakdownForTest() {
  return impl_->memoryBreakdownForTest();
}
std::size_t ChunkLifecycleController::ioWorkerCountForTest() const {
  return impl_->ioWorkerCountForTest();
}

bool ChunkLifecycleController::accepting() const {
  return impl_->accepting();
}

bool ChunkLifecycleController::close(std::string *syncErrorOut) {
  return impl_->close(syncErrorOut);
}

std::string ChunkLifecycleController::lastSyncError() const {
  return impl_->lastSyncError();
}

} // namespace tuff
