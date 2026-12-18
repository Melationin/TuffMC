#include "world/light/service_impl.hpp"

#include <cstdio>
#include <cstdlib>

#include <algorithm>
#include <bit>
#include <exception>
#include <limits>
#include <map>
#include <shared_mutex>
#include <stdexcept>
#include <utility>

#include "world/light/block_light_engine.hpp"

#include "tuff/world/chunk/chunk_section.hpp"

namespace tuff {

using light_internal::applyThreadAffinity;
using light_internal::chunkKey;
using light_internal::currentThreadCpuMs;
using light_internal::emptyLightProperties;
using light_internal::GeometryInput;
using light_internal::GrowableSpscRing;
using light_internal::LayerOutcome;
using light_internal::LayerResult;
using light_internal::LayerWorkspace;
using light_internal::LightEngineHost;
using light_internal::LightPos;
using light_internal::PendingChunk;
using light_internal::PreparedBatch;
using light_internal::WorkingChunk;

namespace {
std::uint64_t nextLightServiceInstanceId() noexcept {
  static std::atomic<std::uint64_t> nextId{1};
  return nextId.fetch_add(1, std::memory_order_relaxed);
}
} // namespace

LightService::Impl::Impl(int minSection, int sectionCount,
                         LightWorkerOptions workerOptions)
    : serviceInstanceId(nextLightServiceInstanceId()),
      minBlockSectionY(minSection), blockSectionCount(sectionCount),
      options(workerOptions), paused(workerOptions.startPausedForTesting) {
  if (sectionCount <= 0)
    throw std::invalid_argument("light service needs block sections");
  if (options.batchSize == 0 || options.maxQueuedCommands == 0)
    throw std::invalid_argument("light worker limits must be positive");
  if (options.batchWindowMs < 0)
    throw std::invalid_argument("light batch window must be non-negative");
  if (options.cellQueueCapacity != 0 && options.cellQueueCapacity < 2)
    throw std::invalid_argument("light cell queue capacity must be at least two");
  const std::size_t geometryCapacity =
      options.cellQueueCapacity != 0
          ? options.cellQueueCapacity
          : std::max<std::size_t>(2, options.geometryQueueBytes /
                                         sizeof(GeometryInput));
  inputQueue =
      std::make_unique<GrowableSpscRing<GeometryInput>>(geometryCapacity);
  resultQueue = std::make_unique<GrowableSpscRing<LayerResult>>(
      std::max<std::size_t>(2, options.resultQueueBytes / sizeof(LayerResult)));
  opticalTable = defaultLightOpticalTable();
  refreshScratchMetrics();
  worker = std::thread([this] { run(); });
#if defined(_WIN32) || defined(__linux__)
  const auto affinity =
      applyThreadAffinity(worker.native_handle(), options.workerAffinityMask);
  statsWorkerAffinity.store(affinity.mask, std::memory_order_relaxed);
  statsWorkerAffinityError.store(affinity.error, std::memory_order_relaxed);
  statsBlockWorkerAffinity.store(affinity.mask, std::memory_order_relaxed);
  statsBlockWorkerAffinityError.store(affinity.error,
                                      std::memory_order_relaxed);
#endif
}

LightService::Impl::~Impl() { close(); }

void LightService::Impl::enqueueControlLocked(PendingChunk state,
                                              bool immediate) {
  ++sharedChunks[state.key].queuedControls;
  controlQueue.push_back(std::move(state));
  ++statsSubmitted;
  if (immediate) {
    immediateBatchRequested.store(true, std::memory_order_release);
    if (options.batchWindowMs > 0)
      wake.notify_all();
  }
  signalWorkerLocked(true);
}

std::uint64_t LightService::Impl::submitChunk(LightChunkInput input) {
  return enqueueChunkLight(std::move(input), {});
}

std::uint64_t
LightService::Impl::enqueueChunkLight(LightChunkInput input,
                                      LightCompletionCallback onComplete,
                                      std::uint64_t *outEpoch) {
  if (outEpoch)
    *outEpoch = 0;
  if (!validInput(input)) {
    ++statsRejected;
    if (onComplete)
      onComplete(LightCompletionResult{});
    return 0;
  }
  const auto key = chunkKey(input.chunkX, input.chunkZ);
  bool accepted = false;
  std::uint64_t generation = 0;
  std::uint64_t assignedEpoch = 0;
  {
    // 严格锁序：latestMutex -> mutex -> sequenceMutex。
    std::unique_lock llock(latestMutex);
    std::lock_guard lock(mutex);
    if (!accepting) {
      ++statsRejected;
    } else {
      auto &shared = sharedChunks[key];
      const bool newLifetime =
          !shared.hasVersion || shared.version.inactive ||
          shared.version.requestRevision == 0;
      shared.hasVersion = true;
      auto &active = shared.version;
      if (newLifetime) {
        active.epoch = ++nextLifecycleEpoch;
        active.requestRevision = 0;
        latestChunks.erase(key);
        shared.settledBlock.reset();
        shared.settledSky.reset();
      }
      assignedEpoch = active.epoch;
      ++active.requestRevision;
      active.inactive = false;
      active.persistedBlockRevision = 0;
      active.persistedSkyRevision = 0;
      PendingChunk state;
      state.key = key;
      state.lifecycleEpoch = active.epoch;
      state.revision = active.requestRevision;
      state.load = std::make_unique<LightChunkInput>(std::move(input));
      bool immediate = false;
      {
        std::lock_guard seqLock(sequenceMutex);
        generation = nextRequestGeneration();
        active.submittedGeneration = generation;
        state.generation = generation;
        state.inputSequence = generation;
        if (onComplete) {
          completionWaiters[key].push_back(
              CompletionWaiter{key, active.epoch, generation,
                               std::move(onComplete)});
        }
        immediate = completionWaiters.contains(key);
        ++shared.queuedControls;
        controlQueue.push_back(std::move(state));
        ++statsSubmitted;
      }
      if (immediate) {
        immediateBatchRequested.store(true, std::memory_order_release);
        if (options.batchWindowMs > 0)
          wake.notify_all();
      }
      signalWorkerLocked(true);
      accepted = true;
    }
  }
  if (accepted && outEpoch)
    *outEpoch = assignedEpoch;
  if (!accepted && onComplete)
    onComplete(LightCompletionResult{});
  return accepted ? generation : 0;
}

std::future<LightService::LightCompletionResult>
LightService::Impl::lightChunkAsync(LightChunkInput input) {
  auto promise = std::make_shared<std::promise<LightCompletionResult>>();
  auto future = promise->get_future();
  (void)enqueueChunkLight(
      std::move(input),
      [promise = std::move(promise)](LightCompletionResult result) mutable {
        promise->set_value(std::move(result));
      });
  return future;
}

std::uint64_t LightService::Impl::nextRequestGeneration() {
  return nextGeneration.fetch_add(1, std::memory_order_acq_rel) + 1;
}

std::uint64_t LightService::Impl::chunkEpoch(int chunkX, int chunkZ) const {
  std::lock_guard lock(mutex);
  const auto it = sharedChunks.find(chunkKey(chunkX, chunkZ));
  if (it == sharedChunks.end() || !it->second.hasVersion ||
      it->second.version.inactive)
    return 0;
  return it->second.version.epoch;
}

std::uint64_t
LightService::Impl::chunkSubmittedGeneration(int chunkX, int chunkZ) const {
  std::lock_guard lock(mutex);
  const auto it = sharedChunks.find(chunkKey(chunkX, chunkZ));
  if (it == sharedChunks.end() || !it->second.hasVersion ||
      it->second.version.inactive)
    return 0;
  return it->second.version.submittedGeneration;
}

void LightService::Impl::loadGeometry(std::uint64_t key, LightChunkInput &input,
                                      std::uint64_t lifecycleEpoch) {
  auto &wc = workerChunks[key];
  wc.batchMetaEpoch = 0;
  if (!wc.geometryReady) {
    wc.geometryReady = true;
    justBecameReady.push_back(key);
  }
  // 只有直读一种来源：句柄（独立单测/基准）或 World 回调。
  wc.direct = light_internal::DirectChunkMeta{
      input.chunkX, input.chunkZ, lifecycleEpoch, std::move(input.chunkHandle)};
  wc.hasDirect = true;
}

std::optional<LightSectionView>
LightService::Impl::readDirectSection(std::uint64_t key, int sectionY) const {
  if (sectionY < minBlockSectionY ||
      sectionY >= minBlockSectionY + blockSectionCount)
    return std::nullopt;
  const auto metaIt = workerChunks.find(key);
  if (metaIt == workerChunks.end() || !metaIt->second.hasDirect)
    return std::nullopt;
  const auto &meta = metaIt->second.direct;
  // 句柄在晋升后会被标记 invalidated；此时必须改用 World/ChunkMap 直读，否则
  // 重定向命令生效前的窗口会读到空几何。ChunkMap 读区段持 holder 锁，会与晋升
  // 互斥，因此这个回退对“晋升进行中”的窗口也是安全的。
  if (meta.chunk && !meta.chunk->isInvalidated())
    return light_internal::sectionViewOfLiveChunk(
        *meta.chunk, sectionY, minBlockSectionY, blockSectionCount);
  if (!options.directWorld.context)
    return std::nullopt;
  return options.directWorld.readSection(
      options.directWorld.context, meta.chunkX, meta.chunkZ, sectionY);
}

LightService::Impl::SectionMetaSummary
LightService::Impl::sectionMetaSummary(const LightSectionView &view) const {
  if (view.bits == 0) {
    const auto &props = opticalClass(classForState(view.single)).properties;
    return {view.empty, static_cast<std::uint16_t>(
                             props.supported ? 0 : kLightVolume)};
  }
  bool anyUnsupported = view.isDirect();
  for (BlockState::Id sid : view.palette) {
    if (!opticalClass(classForState(sid)).properties.supported) {
      anyUnsupported = true;
      break;
    }
  }
  std::uint16_t unknown = 0;
  if (anyUnsupported) {
    for (std::size_t i = 0; i < static_cast<std::size_t>(kLightVolume); ++i) {
      if (!opticalClass(classForState(view.atomicStateAt(i)))
               .properties.supported)
        ++unknown;
    }
  }
  return {view.empty, unknown};
}

LightService::Impl::SectionMetaSummary
LightService::Impl::sectionMetaSummary(std::uint64_t key, int sectionY) const {
  const auto view = readDirectSection(key, sectionY);
  if (!view)
    return {};
  return sectionMetaSummary(*view);
}

void LightService::Impl::fillChunkMetaCache(
    std::uint64_t key, std::vector<SectionMetaSummary> &out) const {
  out.resize(static_cast<std::size_t>(blockSectionCount));
  const auto metaIt = workerChunks.find(key);
  if (metaIt == workerChunks.end() || !metaIt->second.hasDirect) {
    std::fill(out.begin(), out.end(), SectionMetaSummary{true, 0});
    return;
  }
  const auto &meta = metaIt->second.direct;
  if (meta.chunk && !meta.chunk->isInvalidated()) {
    const BaseChunk &chunk = *meta.chunk;
    std::shared_lock<std::shared_mutex> lock;
    if (chunk.resizeMutex != nullptr)
      lock = std::shared_lock<std::shared_mutex>(*chunk.resizeMutex);
    if (!chunk.isInvalidated()) {
      for (int i = 0; i < blockSectionCount; ++i) {
        const LightSectionView view = light_internal::sectionViewOfLiveChunk(
            chunk, minBlockSectionY + i, minBlockSectionY, blockSectionCount);
        out[static_cast<std::size_t>(i)] = sectionMetaSummary(view);
      }
      return;
    }
  }
  if (!options.directWorld.context) {
    std::fill(out.begin(), out.end(), SectionMetaSummary{true, 0});
    return;
  }
  for (int i = 0; i < blockSectionCount; ++i) {
    const LightSectionView view = options.directWorld.readSection(
        options.directWorld.context, meta.chunkX, meta.chunkZ,
        minBlockSectionY + i);
    out[static_cast<std::size_t>(i)] = sectionMetaSummary(view);
  }
}

LightService::Impl::SectionMetaSummary
LightService::Impl::cachedSectionMetaSummary(std::uint64_t key,
                                             int sectionY) const {
  const int index = sectionY - minBlockSectionY;
  if (index < 0 || index >= blockSectionCount)
    return {};
  const auto it = workerChunks.find(key);
  if (it == workerChunks.end() || !it->second.hasDirect)
    return SectionMetaSummary{true, 0};
  const auto &wc = it->second;
  if (wc.batchMetaEpoch != batchMetaEpoch_) {
    fillChunkMetaCache(key, wc.batchMetaSections);
    wc.batchMetaEpoch = batchMetaEpoch_;
  }
  return wc.batchMetaSections[static_cast<std::size_t>(index)];
}

const std::shared_ptr<LightChunkSnapshot> &
LightService::Impl::storedLayerSnapshot(LightLayer layer,
                                        std::uint64_t key) const {
  static const std::shared_ptr<LightChunkSnapshot> empty;
  const auto found = workerChunks.find(key);
  if (found == workerChunks.end())
    return empty;
  return layer == LightLayer::Block ? found->second.lastReadyBlock
                                    : found->second.lastReadySky;
}

std::shared_ptr<LightChunkSnapshot> LightService::Impl::makeRawLayerShell(
    std::uint64_t key, int chunkX, int chunkZ, std::uint64_t generation,
    std::uint64_t epoch) const {
  auto snapshot = std::make_shared<LightChunkSnapshot>();
  snapshot->chunkX = chunkX;
  snapshot->chunkZ = chunkZ;
  snapshot->minBlockSectionY = minBlockSectionY;
  snapshot->blockSectionCount = blockSectionCount;
  snapshot->skyLightEnabled = options.hasSkyLight;
  snapshot->generation = generation;
  snapshot->lifecycleEpoch = epoch;
  snapshot->revision = 0;
  snapshot->sections.reserve(
      static_cast<std::size_t>(blockSectionCount + 2));
  for (int sectionY = minBlockSectionY - 1;
       sectionY <= minBlockSectionY + blockSectionCount; ++sectionY) {
    const SectionMetaSummary summary =
        cachedSectionMetaSummary(key, sectionY);
    snapshot->sections.push_back(std::make_shared<LightSectionSnapshot>(
        sectionY, summary.empty, std::array<LightLayerRef, kLightLayerCount>{},
        summary.unknown));
  }
  return snapshot;
}

namespace {

LightLayerRef layerRefFromNibbles(const std::array<std::uint8_t, 2048> &bytes) {
  const std::uint8_t firstLow = static_cast<std::uint8_t>(bytes[0] & 0x0Fu);
  const std::uint8_t paired =
      static_cast<std::uint8_t>(firstLow | (firstLow << 4));
  bool uniform = true;
  for (std::uint8_t b : bytes) {
    if (b != paired) {
      uniform = false;
      break;
    }
  }
  if (uniform)
    return LightLayerRef(LightLayerSnapshot::uniform(firstLow));
  auto page = std::make_shared<LightLayerSnapshot::PackedPage>();
  for (std::size_t i = 0; i < bytes.size(); ++i)
    page->bytes[i].store(bytes[i], std::memory_order_relaxed);
  return LightLayerRef(std::move(page));
}

LightLayerRef layerRefFromCompact(const CompactLightLayer &layer) {
  if (layer.isUniform())
    return LightLayerRef(LightLayerSnapshot::uniform(layer.uniformValue()));
  const auto *bytes = layer.packedPtr();
  if (!bytes)
    return LightLayerRef(LightLayerSnapshot::uniform(0));
  return layerRefFromNibbles(*bytes);
}

} // namespace

void LightService::Impl::applyPersistedChunkLight(
    std::uint64_t key, const PersistedChunkLight &persisted,
    std::uint64_t generation, std::uint64_t epoch,
    std::shared_ptr<LightChunkSnapshot> &blockShell,
    std::shared_ptr<LightChunkSnapshot> &skyShell) const {
  const int minLightY = minBlockSectionY - 1;
  const int maxLightY = minBlockSectionY + blockSectionCount;
  const std::size_t count = static_cast<std::size_t>(blockSectionCount + 2);
  std::vector<const PersistedLightSection *> byIndex(count, nullptr);
  for (const PersistedLightSection &sec : persisted.sections) {
    if (sec.sectionY >= minLightY && sec.sectionY <= maxLightY)
      byIndex[static_cast<std::size_t>(sec.sectionY - minLightY)] = &sec;
  }

  int chunkX = 0;
  int chunkZ = 0;
  if (const auto dirIt = workerChunks.find(key);
      dirIt != workerChunks.end() && dirIt->second.hasDirect) {
    chunkX = dirIt->second.direct.chunkX;
    chunkZ = dirIt->second.direct.chunkZ;
  } else {
    return;
  }

  blockShell = makeRawLayerShell(key, chunkX, chunkZ, generation, epoch);
  if (options.hasSkyLight)
    skyShell = makeRawLayerShell(key, chunkX, chunkZ, generation, epoch);

  auto sectionNonEmptyInChunk = [&](int secY) {
    if (const auto view = readDirectSection(key, secY))
      return !view->empty;
    return false;
  };

  for (std::size_t i = 0; i < count; ++i) {
    const int sectionY = minLightY + static_cast<int>(i);
    const PersistedLightSection *psec = byIndex[i];
    if (psec && psec->blockLight) {
      auto &slot = blockShell->sections[i];
      if (slot.use_count() > 1)
        slot = std::make_shared<LightSectionSnapshot>(*slot);
      auto *mutableSec = const_cast<LightSectionSnapshot *>(slot.get());
      mutableSec->layers[static_cast<std::size_t>(LightLayer::Block)] =
          layerRefFromCompact(psec->blockLight);
    }
    if (options.hasSkyLight && skyShell) {
      std::optional<LightLayerRef> skyRef;
      if (psec && psec->skyLight) {
        skyRef = layerRefFromCompact(psec->skyLight);
      } else if (sectionNonEmptyInChunk(sectionY - 1) ||
                 sectionNonEmptyInChunk(sectionY) ||
                 sectionNonEmptyInChunk(sectionY + 1)) {
        // Omitted SkyLight inside an eligible section with blocks encodes
        // Vanilla DataLayer.isEmpty() (all zeroes), not Missing/inherit-15.
        skyRef = LightLayerRef(LightLayerSnapshot::uniform(0));
      }
      if (skyRef) {
        auto &slot = skyShell->sections[i];
        if (slot.use_count() > 1)
          slot = std::make_shared<LightSectionSnapshot>(*slot);
        auto *mutableSec = const_cast<LightSectionSnapshot *>(slot.get());
        mutableSec->layers[static_cast<std::size_t>(LightLayer::Sky)] = *skyRef;
      }
    }
  }
}

void LightService::Impl::syncRawLayerGeometry(
    std::shared_ptr<LightChunkSnapshot> &snapshot, std::uint64_t key) const {
  if (!snapshot)
    return;
  for (std::size_t i = 0; i < snapshot->sections.size(); ++i) {
    const auto &cur = snapshot->sections[i];
    if (!cur)
      continue;
    const bool inBlockRange =
        cur->sectionY >= snapshot->minBlockSectionY &&
        cur->sectionY <
            snapshot->minBlockSectionY + snapshot->blockSectionCount;
    const SectionMetaSummary summary =
        inBlockRange ? cachedSectionMetaSummary(key, cur->sectionY)
                     : SectionMetaSummary{};
    const bool targetEmpty = summary.empty;
    const std::uint16_t targetUnknown = summary.unknown;
    if (cur->empty == targetEmpty && cur->unsupportedCells == targetUnknown)
      continue;
    light_internal::mutableLayerSnapshot(snapshot);
    auto &slot = snapshot->sections[i];
    if (slot.use_count() > 1)
      slot = std::make_shared<LightSectionSnapshot>(*slot);
    auto *mutableSec = const_cast<LightSectionSnapshot *>(slot.get());
    mutableSec->empty = targetEmpty;
    mutableSec->unsupportedCells = targetUnknown;
  }
}

void LightService::Impl::notifyWorkerSleeping() {
  std::atomic_thread_fence(std::memory_order_seq_cst);
  if (workerSleeping.load(std::memory_order_relaxed)) {
    wakeSequence.fetch_add(1, std::memory_order_release);
    wakeSequence.notify_one();
  }
}

void LightService::Impl::signalWorkerLocked(bool batchWindow) {
  notifyWorkerSleeping();
  if (batchWindow)
    wake.notify_all();
}

bool LightService::Impl::applyOwnedCellLocked(std::uint64_t sequence,
                                              const LightCellUpdate &update) {
  const int sectionY = update.y >> 4;
  if (!validSection(sectionY)) {
    ++statsRejected;
    return false;
  }
  const auto key = chunkKey(update.x >> 4, update.z >> 4);
  auto active = sharedChunks.find(key);
  if (active == sharedChunks.end() || !active->second.hasWorkerVersion ||
      active->second.workerVersion.inactive) {
    ++statsRejected;
    return false;
  }
  auto stateIt = pending.find(key);
  if (stateIt == pending.end())
    stateIt = pending.emplace(key, PendingChunk{}).first;
  PendingChunk &state = stateIt->second;
  state.key = key;
  if (sequence <= state.inputSequence)
    return true;
  state.generation = sequence;
  state.lifecycleEpoch = active->second.workerVersion.epoch;
  state.revision = ++active->second.workerVersion.requestRevision;
  const std::uint16_t localIndex =
      static_cast<std::uint16_t>(lightIndex(update.x, update.y, update.z));
  auto &owned = state.ownedCells[changeSlot(sectionY, localIndex)];
  if (sequence > owned.sequence)
    owned = {sequence, update.state};
  notePendingLocked();
  return true;
}

bool LightService::Impl::unloadChunk(int chunkX, int chunkZ) {
  return unloadChunkInternal(chunkX, chunkZ, std::nullopt, 0);
}

bool LightService::Impl::unloadChunkIfEpoch(
    int chunkX, int chunkZ, std::uint64_t expectedEpoch,
    std::uint64_t expectedMaxGeneration) {
  if (expectedEpoch == 0)
    return false;
  return unloadChunkInternal(chunkX, chunkZ, expectedEpoch,
                             expectedMaxGeneration);
}

bool LightService::Impl::unloadChunkInternal(
    int chunkX, int chunkZ, std::optional<std::uint64_t> expectedEpoch,
    std::uint64_t expectedMaxGeneration) {
  const auto key = chunkKey(chunkX, chunkZ);
  std::vector<CompletionWaiter> cancelledWaiters;
  {
    // 严格锁序：latestMutex -> mutex -> sequenceMutex。
    std::unique_lock llock(latestMutex);
    std::lock_guard lock(mutex);
    auto active = sharedChunks.find(key);
    if (!accepting || active == sharedChunks.end() ||
        !active->second.hasVersion || active->second.version.inactive) {
      if (!expectedEpoch.has_value())
        ++statsRejected;
      return false;
    }
    if (expectedEpoch.has_value() &&
        active->second.version.epoch != *expectedEpoch)
      return false;
    if (expectedMaxGeneration != 0 &&
        active->second.version.submittedGeneration > expectedMaxGeneration)
      return false;
    const std::uint64_t unloadEpoch = ++nextLifecycleEpoch;
    latestChunks.erase(key);
    active->second.settledBlock.reset();
    active->second.settledSky.reset();
    active->second.version = {};
    active->second.hasVersion = false;
    if (auto cwIt = completionWaiters.find(key);
        cwIt != completionWaiters.end()) {
      cancelledWaiters = std::move(cwIt->second);
      completionWaiters.erase(cwIt);
    }
    PendingChunk state;
    state.key = key;
    state.lifecycleEpoch = unloadEpoch;
    state.unload = true;
    {
      std::lock_guard seqLock(sequenceMutex);
      state.generation = nextRequestGeneration();
      ++active->second.queuedControls;
      controlQueue.push_back(std::move(state));
      ++statsSubmitted;
    }
    auto shrinkMap = [](auto &m) {
      if (m.empty()) {
        if (m.bucket_count() > 64)
          m.rehash(0);
      } else if (m.bucket_count() > 256 && m.bucket_count() > m.size() * 8) {
        m.rehash(m.size() * 2);
      }
    };
    shrinkMap(latestChunks);
    shrinkMap(completionWaiters);
    signalWorkerLocked(true);
  }
  for (auto &w : cancelledWaiters) {
    if (w.callback)
      w.callback(LightCompletionResult{false, false, w.epoch,
                                       w.targetGeneration, nullptr, nullptr});
  }
  return true;
}

void LightService::Impl::mergeChangedSections(
    std::vector<LightChunkSnapshot::LayerChange> &dest,
    const std::vector<LightChunkSnapshot::LayerChange> &extra) {
  dest.insert(dest.end(), extra.begin(), extra.end());
  std::sort(dest.begin(), dest.end(), [](const auto &a, const auto &b) {
    return a.sectionY < b.sectionY;
  });
  std::size_t write = 0;
  for (std::size_t i = 0; i < dest.size(); ++i) {
    if (write > 0 && dest[write - 1].sectionY == dest[i].sectionY) {
      dest[write - 1].sky |= dest[i].sky;
      dest[write - 1].block |= dest[i].block;
    } else {
      if (write != i)
        dest[write] = dest[i];
      ++write;
    }
  }
  dest.resize(write);
}

void LightService::Impl::drainPublished() {
  std::vector<std::shared_ptr<const LightChunkSnapshot>> callbacks;
  std::function<void(std::shared_ptr<const LightChunkSnapshot>)> callback;
  {
    // 生成阶段有多个线程会并发排空；结果队列是单消费者，这里串行化。
    // 严格在离开 `drainMutex` 之后再派发 `publishCallback`，避免回调重入 `drainPublished()` 自锁。
    std::lock_guard<std::mutex> drainLock(drainMutex);
    if (resultQueue->empty())
      return;
    std::vector<LayerResult> coalesced;
    phmap::flat_hash_map<DrainResultKey, std::size_t, DrainResultKeyHash>
        latestResult;
    LayerResult incoming;
    while (resultQueue->pop(incoming)) {
      if (!incoming.snapshot) {
        coalesced.push_back(std::move(incoming));
        continue;
      }
      const DrainResultKey identity{incoming.layer, incoming.key,
                                    incoming.snapshot->lifecycleEpoch};
      const auto [it, inserted] =
          latestResult.emplace(identity, coalesced.size());
      if (inserted) {
        coalesced.push_back(std::move(incoming));
        continue;
      }
      LayerResult &current = coalesced[it->second];
      auto mergedChanges = current.snapshot->changedSections;
      mergeChangedSections(mergedChanges, incoming.snapshot->changedSections);
      incoming.snapshot->changedSections = std::move(mergedChanges);
      if (incoming.snapshot->deltaBaseRevision == current.snapshot->revision)
        incoming.snapshot->deltaBaseRevision =
            current.snapshot->deltaBaseRevision;
      current = std::move(incoming);
    }
    if (coalesced.empty())
      return;

    // 严格锁序：drainMutex -> latestMutex -> mutex。
    std::unique_lock llock(latestMutex);
    std::lock_guard lock(mutex);
    callback = publishCallback;
    const bool hasCallback = static_cast<bool>(callback);
    for (LayerResult &item : coalesced) {
      if (!item.snapshot) {
        ++statsStale;
        continue;
      }
      const auto active = sharedChunks.find(item.key);
      if (active == sharedChunks.end() || !active->second.hasVersion ||
          active->second.version.inactive ||
          active->second.version.epoch != item.snapshot->lifecycleEpoch) {
        ++statsStale;
        continue;
      }
      auto &slot = item.layer == LightLayer::Block
                       ? latestChunks[item.key].block
                       : latestChunks[item.key].sky;
      if (slot && slot->revision > item.snapshot->revision) {
        ++statsStale;
        continue;
      }
      slot = item.snapshot;
      for (const auto &change : item.snapshot->changedSections) {
        statsReceivedBlockSections.fetch_add(change.block ? 1 : 0,
                                             std::memory_order_relaxed);
        statsReceivedSkySections.fetch_add(change.sky ? 1 : 0,
                                           std::memory_order_relaxed);
      }
      if (hasCallback)
        callbacks.push_back(std::move(item.snapshot));
    }
  }
  if (callback)
    for (const auto &snapshot : callbacks)
      callback(snapshot);
}

std::shared_ptr<const LightChunkSnapshot>
LightService::Impl::latestLayerChunk(LightLayer layer, int x, int z) const {
  std::shared_lock llock(latestMutex);
  const auto found = latestChunks.find(chunkKey(x, z));
  if (found == latestChunks.end())
    return nullptr;
  return layer == LightLayer::Block ? found->second.block : found->second.sky;
}

std::optional<std::array<int, 256>>
LightService::Impl::skyColumnSourcesForTesting(int x, int z) const {
  std::lock_guard lock(mutex);
  if (busy || !pending.empty() || !ringEmpty())
    return std::nullopt;
  const auto found = skyColumnSources.find(chunkKey(x, z));
  if (found == skyColumnSources.end())
    return std::nullopt;
  std::array<int, 256> out{};
  for (std::size_t i = 0; i < 256; ++i)
    out[i] = static_cast<int>(found->second[i]);
  return out;
}

std::optional<BlockLightProperties>
LightService::Impl::opticalPropertiesForTesting(int x, int y, int z) const {
  std::lock_guard lock(mutex);
  if (busy || !pending.empty() || !ringEmpty())
    return std::nullopt;
  const std::uint64_t key = chunkKey(x >> 4, z >> 4);
  if (const auto view = readDirectSection(key, y >> 4))
    return opticalClass(classForState(view->atomicStateAt(lightIndex(x, y, z))))
        .properties;
  return std::nullopt;
}

void LightService::Impl::setPublishCallback(
    std::function<void(std::shared_ptr<const LightChunkSnapshot>)> callback) {
  std::lock_guard lock(mutex);
  publishCallback = std::move(callback);
}

LightService::Stats LightService::Impl::stats() const {
  Stats result;
  result.workerCount = 1;
  result.submitted = statsSubmitted.load(std::memory_order_relaxed);
  result.rejected = statsRejected.load(std::memory_order_relaxed);
  result.processedBatches = statsBatches.load(std::memory_order_relaxed);
  result.processedBlockChanges = statsChanges.load(std::memory_order_relaxed);
  result.droppedGeometryTasks =
      statsDroppedGeometry.load(std::memory_order_relaxed);
  result.published = statsPublished.load(std::memory_order_relaxed);
  result.stalePublications = statsStale.load(std::memory_order_relaxed);
  result.queueHighWater = statsHighWater.load(std::memory_order_relaxed);
  result.lightQueueEntries =
      statsLightQueueEntries.load(std::memory_order_relaxed);
  result.skySectionChanges = statsSkyChanges.load(std::memory_order_relaxed);
  result.blockSectionChanges =
      statsBlockChanges.load(std::memory_order_relaxed);
  result.receivedSkySections =
      statsReceivedSkySections.load(std::memory_order_relaxed);
  result.receivedBlockSections =
      statsReceivedBlockSections.load(std::memory_order_relaxed);
  result.unloadedNeighborSkips =
      statsUnloadedNeighborSkips.load(std::memory_order_relaxed);
  result.workerCpuMs = statsWorkerCpuMs.load(std::memory_order_relaxed);
  result.blockWorkerCpuMs =
      statsBlockWorkerCpuMs.load(std::memory_order_relaxed);
  result.skyWorkerCpuMs = statsSkyWorkerCpuMs.load(std::memory_order_relaxed);
  result.workerAffinityMask =
      statsWorkerAffinity.load(std::memory_order_relaxed);
  result.workerAffinityRequested =
      static_cast<std::uint64_t>(options.workerAffinityMask);
  result.workerAffinityError =
      statsWorkerAffinityError.load(std::memory_order_relaxed);
  result.blockWorkerAffinityRequested =
      static_cast<std::uint64_t>(options.workerAffinityMask);
  result.blockWorkerAffinityMask =
      statsBlockWorkerAffinity.load(std::memory_order_relaxed);
  result.blockWorkerAffinityError =
      statsBlockWorkerAffinityError.load(std::memory_order_relaxed);
  result.skyWorkerAffinityRequested =
      static_cast<std::uint64_t>(options.workerAffinityMask);
  result.skyWorkerAffinityMask =
      statsWorkerAffinity.load(std::memory_order_relaxed);
  result.skyWorkerAffinityError =
      statsWorkerAffinityError.load(std::memory_order_relaxed);
  std::lock_guard lock(mutex);
  result.pendingChunks = pendingChunkCountLocked();
  result.pendingPublications = resultQueue->size();
  return result;
}

void LightService::Impl::resetMeasurementStats() {
  statsSubmitted.store(0, std::memory_order_relaxed);
  statsRejected.store(0, std::memory_order_relaxed);
  statsDroppedGeometry.store(0, std::memory_order_relaxed);
  statsBatches.store(0, std::memory_order_relaxed);
  statsChanges.store(0, std::memory_order_relaxed);
  statsPublished.store(0, std::memory_order_relaxed);
  statsStale.store(0, std::memory_order_relaxed);
  statsHighWater.store(0, std::memory_order_relaxed);
  statsLightQueueEntries.store(0, std::memory_order_relaxed);
  statsSkyChanges.store(0, std::memory_order_relaxed);
  statsBlockChanges.store(0, std::memory_order_relaxed);
  statsReceivedSkySections.store(0, std::memory_order_relaxed);
  statsReceivedBlockSections.store(0, std::memory_order_relaxed);
  statsUnloadedNeighborSkips.store(0, std::memory_order_relaxed);
}

std::string LightService::Impl::workerError() const {
  std::lock_guard lock(mutex);
  return error;
}

bool LightService::Impl::flushAndWait(std::chrono::milliseconds timeout) {
  std::unique_lock lock(mutex);
  if (workerId == std::this_thread::get_id())
    return false;
  const bool wasFlushRequested = flushRequested;
  flushRequested = true;
  signalWorkerLocked(true);
  auto done = [&] {
    return closing || (!busy && !compacting &&
                       !compactRequested.load(std::memory_order_acquire) &&
                       pending.empty() && needsUpdate.empty() &&
                       orderedInputEmptyLocked());
  };
  bool reached = true;
  if (timeout.count() > 0)
    reached = idle.wait_for(lock, timeout, done);
  else
    idle.wait(lock, done);
  flushRequested = wasFlushRequested;
  return reached && error.empty() && !closing;
}

bool LightService::Impl::waitForChunk(int chunkX, int chunkZ,
                                      std::uint64_t generation,
                                      std::chrono::milliseconds timeout) {
  std::unique_lock lock(mutex);
  if (workerId == std::this_thread::get_id())
    return false;
  if (generation == 0)
    return true;
  const std::uint64_t key = chunkKey(chunkX, chunkZ);
  const bool wasFlushRequested = flushRequested;
  // 跳过 30ms 合批窗口，让本区块的工作尽快进入传播。
  flushRequested = true;
  signalWorkerLocked(true);
  auto done = [&] {
    if (closing)
      return true;
    if (!orderedInputEmptyLocked())
      return false;
    const auto found = sharedChunks.find(key);
    if (found != sharedChunks.end() && found->second.hasProcessed &&
        found->second.processedGeneration >= generation)
      return true;
    // 已卸载且已排空所有输入与在途批次的坐标不再留在 processedGeneration 中，直接返回避免挂死。
    const bool hasWorkerVer =
        found != sharedChunks.end() && found->second.hasWorkerVersion;
    return !hasWorkerVer && !pending.contains(key) && !busy;
  };
  bool reached = true;
  if (timeout.count() > 0)
    reached = idle.wait_for(lock, timeout, done);
  else
    idle.wait(lock, done);
  flushRequested = wasFlushRequested;
  return reached && error.empty() && !closing;
}

// 8 邻域几何是否都已注册；未就绪时推迟本区块，避免在缺少邻区块几何的拓扑上
// 传播并把结果发布出去（原版 LightEngine.checkEdge 的延迟语义）。
bool LightService::Impl::neighborsReadyFor(std::uint64_t key) const {
  const int chunkX = static_cast<int>(static_cast<std::int32_t>(key >> 32));
  const int chunkZ = static_cast<int>(static_cast<std::int32_t>(key & 0xFFFFFFFFu));
  for (int dz = -1; dz <= 1; ++dz) {
    for (int dx = -1; dx <= 1; ++dx) {
      const auto it = workerChunks.find(chunkKey(chunkX + dx, chunkZ + dz));
      if (it == workerChunks.end() || !it->second.geometryReady)
        return false;
    }
  }
  return true;
}

// 收敛判据：本区块提交的输入都处理过，且它自己不在待处理集合里。
// 注意这允许之后邻居到达时再更新本区块的光照数据（原版语义：光照是可变数据）。
bool LightService::Impl::isChunkSettled(int chunkX, int chunkZ) const {
  std::lock_guard lock(mutex);
  const std::uint64_t key = chunkKey(chunkX, chunkZ);
  const auto it = sharedChunks.find(key);
  if (it == sharedChunks.end() || !it->second.hasVersion ||
      it->second.version.inactive)
    return false;
  if (!it->second.hasProcessed ||
      it->second.processedGeneration < it->second.version.submittedGeneration)
    return false;
  return !pending.contains(key) && !needsUpdate.contains(key);
}

bool LightService::Impl::needsTaskQueueCompact() const noexcept {
  return scratchCompactable.load(std::memory_order_acquire);
}

std::size_t LightService::Impl::scratchTaskQueueBytesForTesting() const noexcept {
  return scratchQueueBytes.load(std::memory_order_acquire);
}

LightService::MemoryBreakdown
LightService::Impl::memoryBreakdownForTesting() const {
  std::shared_lock llock(latestMutex);
  std::lock_guard lock(mutex);
  LightService::MemoryBreakdown out;
  for (const auto &[k, entry] : latestChunks) {
    (void)k;
    if (entry.block)
      ++out.latestBlockChunks;
    if (entry.sky)
      ++out.latestSkyChunks;
  }
  for (const auto &[k, wc] : workerChunks) {
    (void)k;
    if (wc.lastReadyBlock)
      ++out.workerBlockChunks;
    if (wc.lastReadySky)
      ++out.workerSkyChunks;
    if (wc.hasDirect)
      ++out.directChunkCount;
  }
  out.scratchBytes = scratchQueueBytes.load(std::memory_order_acquire);

  phmap::flat_hash_set<const void *> seenSnaps;
  phmap::flat_hash_set<const void *> seenSections;
  phmap::flat_hash_set<const void *> seenBlockPages;
  phmap::flat_hash_set<const void *> seenSkyPages;
  auto visitSnap = [&](const std::shared_ptr<LightChunkSnapshot> &snap) {
    if (!snap)
      return;
    if (!seenSnaps.insert(snap.get()).second)
      return;
    ++out.uniqueSnapshots;
    out.snapshotShellBytes +=
        sizeof(LightChunkSnapshot) + 32 +
        snap->sections.capacity() *
            sizeof(std::shared_ptr<const LightSectionSnapshot>) +
        snap->changedSections.capacity() *
            sizeof(LightChunkSnapshot::LayerChange);
    for (const auto &sec : snap->sections) {
      if (!sec)
        continue;
      if (!seenSections.insert(sec.get()).second)
        continue;
      ++out.uniqueSections;
      out.snapshotShellBytes += sizeof(LightSectionSnapshot) + 32;
      const auto &bLayer = sec->layers[static_cast<std::size_t>(LightLayer::Block)];
      if (bLayer.isMixed()) {
        if (const auto page = bLayer.shared()) {
          if (seenBlockPages.insert(page.get()).second) {
            ++out.uniqueBlockPages;
            out.packedBlockPageBytes += sizeof(LightLayerSnapshot::PackedPage) + 32;
          }
        }
      }
      const auto &sLayer = sec->layers[static_cast<std::size_t>(LightLayer::Sky)];
      if (sLayer.isMixed()) {
        if (const auto page = sLayer.shared()) {
          if (seenSkyPages.insert(page.get()).second) {
            ++out.uniqueSkyPages;
            out.packedSkyPageBytes += sizeof(LightLayerSnapshot::PackedPage) + 32;
          }
        }
      }
    }
  };
  for (const auto &[k, entry] : latestChunks) {
    (void)k;
    visitSnap(entry.block);
    visitSnap(entry.sky);
  }
  for (const auto &[k, wc] : workerChunks) {
    (void)k;
    visitSnap(wc.lastReadyBlock);
    visitSnap(wc.lastReadySky);
  }

  out.skyColumnSourceBytes =
      skyColumnSources.bucket_count() *
      (sizeof(std::uint64_t) + sizeof(light_internal::SkyColumnSources) + 1);
  auto mapBytes = [](const auto &m) -> std::size_t {
    using V = typename std::decay_t<decltype(m)>::value_type;
    return m.bucket_count() * (sizeof(V) + 1);
  };
  out.mapOverheadBytes =
      mapBytes(latestChunks) + mapBytes(sharedChunks) + mapBytes(workerChunks);
  for (const auto &[k, wc] : workerChunks) {
    (void)k;
    out.mapOverheadBytes +=
        wc.batchMetaSections.capacity() * sizeof(SectionMetaSummary);
  }
  return out;
}

bool LightService::Impl::requestTaskQueueCompact(
    CleanupExecutionGate::Lease lease) {
  std::lock_guard lock(mutex);
  if (closing || !accepting)
    return false;
  if (compactRequested.load(std::memory_order_acquire))
    return false;
  if (!scratchCompactable.load(std::memory_order_acquire))
    return false;
  compactLease = std::move(lease);
  compactRequested.store(true, std::memory_order_release);
  signalWorkerLocked(true);
  return true;
}

bool LightService::Impl::hasPendingForChunkLocked(std::uint64_t key) const {
  if (busyKeys.contains(key) || !ringEmpty())
    return true;
  const int chunkX = static_cast<int>(static_cast<std::int32_t>(key >> 32));
  const int chunkZ = static_cast<int>(static_cast<std::uint32_t>(key));
  for (int dx = -1; dx <= 1; ++dx) {
    for (int dz = -1; dz <= 1; ++dz) {
      const std::uint64_t nKey = chunkKey(chunkX + dx, chunkZ + dz);
      const auto sIt = sharedChunks.find(nKey);
      if (pending.contains(nKey) || needsUpdate.contains(nKey) ||
          (sIt != sharedChunks.end() && sIt->second.queuedControls > 0)) {
        return true;
      }
    }
  }
  return false;
}

LightService::EvictionLightSnapshot
LightService::Impl::evictionSnapshotForEpoch(
    int chunkX, int chunkZ, std::uint64_t expectedEpoch) const {
  EvictionLightSnapshot out;
  if (expectedEpoch == 0)
    return out;
  const std::uint64_t key = chunkKey(chunkX, chunkZ);
  std::lock_guard lock(mutex);
  const auto active = sharedChunks.find(key);
  if (active == sharedChunks.end() || !active->second.hasVersion ||
      active->second.version.inactive ||
      active->second.version.epoch != expectedEpoch) {
    return out;
  }
  if (hasPendingForChunkLocked(key))
    return out;
  const auto &entry = active->second;
  if (!entry.hasProcessed ||
      entry.processedGeneration < entry.version.submittedGeneration) {
    return out;
  }
  // 若任意正交邻居仍有已提交但尚未处理完的光照请求，本区块边界光可能马上被改写，不能以旧快照标为已收敛。
  static constexpr std::pair<int, int> kCardinals[4] = {
      {0, -1}, {0, 1}, {-1, 0}, {1, 0}};
  for (const auto &[dx, dz] : kCardinals) {
    const std::uint64_t nKey = chunkKey(chunkX + dx, chunkZ + dz);
    const auto nIt = sharedChunks.find(nKey);
    if (nIt == sharedChunks.end() || !nIt->second.hasVersion ||
        nIt->second.version.inactive)
      continue;
    if (!nIt->second.hasProcessed ||
        nIt->second.processedGeneration <
            nIt->second.version.submittedGeneration) {
      return out;
    }
  }
  if (!entry.settledBlock ||
      entry.settledBlock->lifecycleEpoch != expectedEpoch ||
      entry.settledBlock->generation < entry.version.submittedGeneration) {
    return out;
  }
  std::shared_ptr<const LightChunkSnapshot> skySnap;
  if (options.hasSkyLight) {
    if (!entry.settledSky ||
        entry.settledSky->lifecycleEpoch != expectedEpoch ||
        entry.settledSky->generation < entry.version.submittedGeneration) {
      return out;
    }
    skySnap = entry.settledSky;
  }
  out.settled = error.empty();
  out.complete = out.settled && entry.settledBlock->blockLightComplete &&
                 (!options.hasSkyLight || skySnap->skyLightComplete);
  out.block = entry.settledBlock;
  out.sky = std::move(skySnap);
  return out;
}

LightService::ChunkStatus LightService::Impl::chunkStatus(int chunkX,
                                                          int chunkZ) const {
  ChunkStatus status;
  const std::uint64_t key = chunkKey(chunkX, chunkZ);
  // 严格锁序：latestMutex -> mutex。
  std::shared_lock llock(latestMutex);
  std::lock_guard lock(mutex);
  const auto active = sharedChunks.find(key);
  if (active == sharedChunks.end() || !active->second.hasVersion ||
      active->second.version.inactive)
    return status;

  static constexpr std::pair<int, int> kCardinals[4] = {
      {0, -1}, {0, 1}, {-1, 0}, {1, 0}};
  for (int i = 0; i < 4; ++i) {
    const auto nIt =
        sharedChunks.find(chunkKey(chunkX + kCardinals[i].first,
                                   chunkZ + kCardinals[i].second));
    if (nIt == sharedChunks.end() || !nIt->second.hasVersion ||
        nIt->second.version.inactive)
      status.unloadedNeighborMask |= static_cast<std::uint8_t>(1u << i);
  }

  const auto &shared = active->second;
  status.loaded = true;
  status.lifecycleEpoch = shared.version.epoch;
  status.submittedGeneration = shared.version.submittedGeneration;
  status.persistedBlockRevision = shared.version.persistedBlockRevision;
  status.persistedSkyRevision = shared.version.persistedSkyRevision;

  const auto lIt = latestChunks.find(key);
  const auto &latestBlk =
      lIt != latestChunks.end() ? lIt->second.block : nullptr;
  const auto &latestSk =
      lIt != latestChunks.end() ? lIt->second.sky : nullptr;
  if (latestBlk && latestBlk->lifecycleEpoch == status.lifecycleEpoch) {
    status.blockComplete = latestBlk->blockLightComplete;
    status.publishedBlockGeneration = latestBlk->generation;
  }
  if (options.hasSkyLight) {
    if (latestSk && latestSk->lifecycleEpoch == status.lifecycleEpoch) {
      status.skyComplete = latestSk->skyLightComplete;
      status.publishedSkyGeneration = latestSk->generation;
    }
  } else {
    status.skyComplete = true;
  }

  const bool missingGeneration =
      status.publishedBlockGeneration < status.submittedGeneration ||
      (options.hasSkyLight &&
       status.publishedSkyGeneration < status.submittedGeneration);
  bool undrainedPublication = false;
  if (shared.settledBlock &&
      shared.settledBlock->lifecycleEpoch == status.lifecycleEpoch) {
    if (!latestBlk || latestBlk->lifecycleEpoch != status.lifecycleEpoch ||
        latestBlk->revision < shared.settledBlock->revision) {
      undrainedPublication = true;
    }
  }
  if (!undrainedPublication && options.hasSkyLight) {
    if (shared.settledSky &&
        shared.settledSky->lifecycleEpoch == status.lifecycleEpoch) {
      if (!latestSk || latestSk->lifecycleEpoch != status.lifecycleEpoch ||
          latestSk->revision < shared.settledSky->revision) {
        undrainedPublication = true;
      }
    }
  }
  bool workerPending = false;
  status.needsUpdate = needsUpdate.contains(key);
  if (!missingGeneration) {
    workerPending = undrainedPublication || hasPendingForChunkLocked(key);
  }
  status.pending = missingGeneration || workerPending || status.needsUpdate;
  status.complete =
      !status.pending && status.blockComplete && status.skyComplete &&
      error.empty();
  return status;
}

bool LightService::Impl::waitIdleForTesting() {
  std::unique_lock lock(mutex);
  flushRequested = true;
  signalWorkerLocked(true);
  idle.wait(lock, [&] {
    return !busy && !compacting &&
           !compactRequested.load(std::memory_order_acquire) &&
           pending.empty() && needsUpdate.empty() && orderedInputEmptyLocked();
  });
  flushRequested = false;
  return error.empty();
}

bool LightService::Impl::waitWorkerSleepingForTesting() {
  std::unique_lock lock(mutex);
  sleepState.wait(lock, [&] {
    return workerSleeping.load(std::memory_order_acquire) || closing;
  });
  return workerSleeping.load(std::memory_order_acquire) && !closing;
}

void LightService::Impl::resumeForTesting() {
  std::lock_guard lock(mutex);
  paused = false;
  signalWorkerLocked(true);
}

void LightService::Impl::pauseForTesting() {
  std::lock_guard lock(mutex);
  paused = true;
}

bool LightService::Impl::processChunkBatchForTesting(int chunkX, int chunkZ) {
  const auto key = chunkKey(chunkX, chunkZ);
  std::unique_lock lock(mutex);
  if (!paused || busy || closing || forcedChunk)
    return false;
  drainCellChangesLocked();
  if (!pending.contains(key))
    return false;
  const auto before = statsBatches.load(std::memory_order_relaxed);
  forcedChunk = key;
  pauseAfterBatch = true;
  paused = false;
  signalWorkerLocked(true);
  batchDone.wait(lock, [&] {
    return statsBatches.load(std::memory_order_relaxed) > before || closing;
  });
  return error.empty() &&
         statsBatches.load(std::memory_order_relaxed) > before;
}

void LightService::Impl::close() {
  std::thread selected;
  {
    std::lock_guard lock(mutex);
    if (!accepting && !worker.joinable())
      return;
    {
      std::lock_guard seqLock(sequenceMutex);
      acceptingCells.store(false, std::memory_order_release);
      accepting = false;
      closing = true;
    }
    signalWorkerLocked(true);
    idle.notify_all();
    if (workerId == std::this_thread::get_id())
      return;
    selected = std::move(worker);
  }
  if (selected.joinable())
    selected.join();
  std::vector<CompletionWaiter> leftover;
  {
    std::lock_guard lock(mutex);
    compactRequested.store(false, std::memory_order_relaxed);
    compactLease.release();
    for (auto &[k, list] : completionWaiters) {
      (void)k;
      for (auto &w : list)
        leftover.push_back(std::move(w));
    }
    completionWaiters.clear();
  }
  for (auto &w : leftover) {
    if (w.callback)
      w.callback(LightCompletionResult{false, false, w.epoch,
                                       w.targetGeneration, nullptr, nullptr});
  }
}

bool LightService::Impl::validSection(int sectionY) const {
  return sectionY >= minBlockSectionY &&
         sectionY < minBlockSectionY + blockSectionCount;
}

bool LightService::Impl::validInput(const LightChunkInput &input) const {
  if (input.minBlockSectionY != minBlockSectionY ||
      input.blockSectionCount != blockSectionCount)
    return false;
  // 句柄直读不依赖 World 回调；没有句柄时必须配置 World 直读源。
  if (!input.chunkHandle &&
      (!options.directWorld.context || !options.directWorld.readSection))
    return false;
  if (input.persistedLight) {
    phmap::flat_hash_set<int> seenYs;
    const int minLightY = input.minLightSectionY();
    const int maxLightY = input.minBlockSectionY + input.blockSectionCount;
    for (const PersistedLightSection &sec : input.persistedLight->sections) {
      if (sec.sectionY < minLightY || sec.sectionY > maxLightY ||
          !seenYs.insert(sec.sectionY).second)
        return false;
    }
  }
  return true;
}

void LightService::Impl::pushCellInput(std::uint64_t sequence,
                                       LightCellUpdate update) {
  GeometryInput input{sequence, update};
  try {
    if (!inputQueue->push(std::move(input)))
      ++statsDroppedGeometry;
  } catch (const std::bad_alloc &) {
    ++statsDroppedGeometry;
  }
}

std::uint64_t LightService::Impl::reportBlockCell(LightCellUpdate update) {
  std::uint64_t sequence = 0;
  {
    std::lock_guard seqLock(sequenceMutex);
    if (!acceptingCells.load(std::memory_order_acquire)) {
      ++statsRejected;
      return 0;
    }
    sequence = nextRequestGeneration();
    pushCellInput(sequence, update);
  }
  notifyWorkerSleeping();
  return sequence;
}

std::uint64_t LightService::Impl::reportBlockCells(
    std::span<const LightCellUpdate> updates) {
  if (updates.empty())
    return 0;
  std::uint64_t sequence = 0;
  {
    std::lock_guard seqLock(sequenceMutex);
    if (!acceptingCells.load(std::memory_order_acquire)) {
      statsRejected.fetch_add(updates.size(), std::memory_order_relaxed);
      return 0;
    }
    sequence =
        nextGeneration.fetch_add(updates.size(), std::memory_order_acq_rel);
    for (const LightCellUpdate &update : updates)
      pushCellInput(++sequence, update);
  }
  notifyWorkerSleeping();
  return sequence;
}

bool LightService::Impl::ringEmpty() const { return inputQueue->empty(); }

bool LightService::Impl::orderedInputEmptyLocked() const {
  return controlQueue.empty() && ringEmpty();
}

void LightService::Impl::applyOrderedControlLocked(PendingChunk control) {
  if (control.unload) {
    if (auto it = sharedChunks.find(control.key); it != sharedChunks.end()) {
      it->second.hasWorkerVersion = false;
      it->second.workerVersion = {};
      if (it->second.empty())
        sharedChunks.erase(it);
    }
  } else {
    auto &shared = sharedChunks[control.key];
    shared.hasWorkerVersion = true;
    shared.workerVersion = {control.lifecycleEpoch, control.revision,
                            control.generation, false};
  }
  if (control.load || control.unload) {
    auto &state = pending[control.key];
    if (control.load && control.load->persistedLight &&
        state.lifecycleEpoch == control.lifecycleEpoch) {
      control.ownedCells = std::move(state.ownedCells);
    }
    state = std::move(control);
    return;
  }
  auto inserted = pending.try_emplace(control.key, PendingChunk{});
  PendingChunk &state = inserted.first->second;
  if (control.generation <= state.inputSequence)
    return;
  state.key = control.key;
  state.generation = control.generation;
  state.lifecycleEpoch = control.lifecycleEpoch;
  state.revision = control.revision;
  for (const auto &[slot, owned] : control.ownedCells) {
    auto &current = state.ownedCells[slot];
    if (owned.sequence > current.sequence)
      current = owned;
  }
}

void LightService::Impl::drainCellChangesLocked() {
  const std::size_t initialGeometry = inputQueue->size();
  const std::size_t initialControls = controlQueue.size();
  const std::size_t maximum = initialGeometry + initialControls;
  for (std::size_t round = 0; round < maximum; ++round) {
    const GeometryInput *geometry = inputQueue->front();
    const PendingChunk *control =
        controlQueue.empty() ? nullptr : &controlQueue.front();
    if (!geometry && !control)
      break;
    bool takeControl =
        control && (!geometry || control->generation < geometry->sequence);
    if (takeControl) {
      geometry = inputQueue->front();
      if (geometry && geometry->sequence < control->generation)
        takeControl = false;
    }
    if (takeControl) {
      PendingChunk state = std::move(controlQueue.front());
      controlQueue.pop_front();
      if (auto qIt = sharedChunks.find(state.key);
          qIt != sharedChunks.end()) {
        if (qIt->second.queuedControls > 0)
          --qIt->second.queuedControls;
        if (qIt->second.empty())
          sharedChunks.erase(qIt);
      }
      applyOrderedControlLocked(std::move(state));
      noteHighWaterLocked();
    } else {
      GeometryInput input;
      if (!inputQueue->pop(input))
        break;
      (void)applyOwnedCellLocked(input.sequence, input.update);
    }
  }
}

void LightService::Impl::notePendingLocked() {
  ++statsSubmitted;
  noteHighWaterLocked();
}

std::size_t LightService::Impl::pendingChunkCountLocked() const {
  return pending.size() + controlQueue.size() + busyChunks;
}

void LightService::Impl::noteHighWaterLocked() {
  const auto current = pendingChunkCountLocked();
  auto previous = statsHighWater.load(std::memory_order_relaxed);
  if (current <= previous)
    return;
  while (!statsHighWater.compare_exchange_weak(previous, current,
                                               std::memory_order_relaxed)) {
    if (current <= previous)
      return;
  }
}

void LightService::Impl::awaitWork(std::unique_lock<std::mutex> &lock) {
  for (;;) {
    if (closing ||
        (!paused && (!pending.empty() || !needsUpdate.empty() ||
                     !orderedInputEmptyLocked() ||
                     compactRequested.load(std::memory_order_acquire))))
      return;
    workerSleeping.store(true, std::memory_order_relaxed);
    std::atomic_thread_fence(std::memory_order_seq_cst);
    sleepState.notify_all();
    const auto observed = wakeSequence.load(std::memory_order_acquire);
    if (closing ||
        (!paused && (!pending.empty() || !needsUpdate.empty() ||
                     !orderedInputEmptyLocked() ||
                     compactRequested.load(std::memory_order_acquire)))) {
      workerSleeping.store(false, std::memory_order_release);
      return;
    }
    lock.unlock();
    wakeSequence.wait(observed, std::memory_order_acquire);
    lock.lock();
    workerSleeping.store(false, std::memory_order_release);
    nextBatchCollectAt = {};
  }
}

void LightService::Impl::run() {
  const double workerCpuStart = currentThreadCpuMs();
  std::unique_lock lock(mutex);
  workerId = std::this_thread::get_id();
  for (;;) {
    awaitWork(lock);
    if (closing && pending.empty() && orderedInputEmptyLocked())
      break;
    if (paused && !closing)
      continue;
    if (!options.deferUntilNeighborsReady && pending.empty() &&
        orderedInputEmptyLocked() &&
        compactRequested.exchange(false, std::memory_order_acq_rel)) {
      compacting = true;
      auto lease = std::move(compactLease);
      lock.unlock();
      compactScratchTaskQueues();
      lease.release();
      lock.lock();
      compacting = false;
      idle.notify_all();
      if (closing && pending.empty() && orderedInputEmptyLocked())
        break;
      continue;
    }
    if (options.batchWindowMs > 0 && !closing && !flushRequested &&
        !forcedChunk &&
        !immediateBatchRequested.load(std::memory_order_acquire)) {
      const auto window = std::chrono::milliseconds(options.batchWindowMs);
      const auto now = std::chrono::steady_clock::now();
      if (nextBatchCollectAt == std::chrono::steady_clock::time_point{})
        nextBatchCollectAt = now + window;
      if (now < nextBatchCollectAt) {
        wake.wait_until(lock, nextBatchCollectAt, [&] {
          return closing || paused || flushRequested || forcedChunk ||
                 immediateBatchRequested.load(std::memory_order_acquire);
        });
        if (closing && pending.empty() && orderedInputEmptyLocked())
          break;
        if (paused && !closing)
          continue;
      }
    }
    immediateBatchRequested.store(false, std::memory_order_release);
    if (options.batchWindowMs > 0)
      nextBatchCollectAt = std::chrono::steady_clock::now() +
                           std::chrono::milliseconds(options.batchWindowMs);
    drainCellChangesLocked();

    std::vector<PendingChunk> batch;
    if (forcedChunk) {
      const auto selected = pending.find(*forcedChunk);
      forcedChunk.reset();
      if (selected != pending.end()) {
        batch.push_back(std::move(selected->second));
        pending.erase(selected);
      }
    } else {
      const std::size_t count = std::min(
          {options.batchSize, options.maxQueuedCommands, pending.size()});
      batch.reserve(count);
      if (!options.deferUntilNeighborsReady) {
        for (std::size_t i = 0; i < count; ++i) {
          auto it = pending.begin();
          batch.push_back(std::move(it->second));
          pending.erase(it);
        }
      } else
      // checkEdge 的等价物：邻区块几何未就绪时先推迟本区块（最多推迟若干轮，
      // 避免世界边界上永远凑不齐 8 邻域而饿死），等邻居就绪后再传播。
      for (auto it = pending.begin();
           it != pending.end() && batch.size() < count;) {
        PendingChunk &candidate = it->second;
        const bool bringsGeometry = static_cast<bool>(candidate.load);
        if (!bringsGeometry && !neighborsReadyFor(candidate.key) &&
            ++workerChunks[candidate.key].neighborDeferrals < 4) {
          ++it;
          continue;
        }
        if (auto wIt = workerChunks.find(candidate.key);
            wIt != workerChunks.end()) {
          wIt->second.neighborDeferrals = 0;
          if (wIt->second.empty())
            workerChunks.erase(wIt);
        }
        batch.push_back(std::move(candidate));
        it = pending.erase(it);
      }
      if (batch.empty() && !pending.empty()) {
        // 所有待处理区块都被邻居阻塞：退化为处理队首，保证有进展。
        auto it = pending.begin();
        batch.push_back(std::move(it->second));
        pending.erase(it);
      }
    }
    // “未计算”的第二种来源：邻居边界变脏。它们不是命令而是状态位，在这里
    // 物化成只带 key 的触发；因此绝不会覆盖同区块已排队的 load/cell 命令。
    for (auto it = needsUpdate.begin();
         it != needsUpdate.end() && batch.size() < options.maxQueuedCommands;) {
      const std::uint64_t key = *it;
      const auto sIt = sharedChunks.find(key);
      if (sIt == sharedChunks.end() || !sIt->second.hasWorkerVersion ||
          sIt->second.workerVersion.inactive) {
        it = needsUpdate.erase(it);
        continue;
      }
      PendingChunk trigger;
      trigger.key = key;
      {
        std::lock_guard seqLock(sequenceMutex);
        trigger.generation = nextRequestGeneration();
      }
      trigger.inputSequence = trigger.generation;
      trigger.lifecycleEpoch = sIt->second.workerVersion.epoch;
      trigger.revision = sIt->second.workerVersion.requestRevision;
      batch.push_back(std::move(trigger));
      it = needsUpdate.erase(it);
    }

    busy = true;
    busyChunks = batch.size();
    busyKeys.clear();
    busyMinGeneration = std::numeric_limits<std::uint64_t>::max();
    for (const PendingChunk &command : batch) {
      busyMinGeneration = std::min(busyMinGeneration, command.generation);
      const int cx =
          static_cast<int>(static_cast<std::int32_t>(command.key >> 32));
      const int cz =
          static_cast<int>(static_cast<std::uint32_t>(command.key));
      for (int dx = -1; dx <= 1; ++dx)
        for (int dz = -1; dz <= 1; ++dz)
          busyKeys.insert(chunkKey(cx + dx, cz + dz));
    }
    if (batch.empty())
      busyMinGeneration = 0;
    lock.unlock();

    PreparedBatch summary;
    try {
      summary = processBatch(batch);
    } catch (const std::exception &failure) {
      lock.lock();
      error = failure.what();
      lock.unlock();
    } catch (...) {
      lock.lock();
      error = "unknown light worker failure";
      lock.unlock();
    }

    lock.lock();
    busy = false;
    busyChunks = 0;
    busyMinGeneration = 0;
    busyKeys.clear();
    for (auto &[k, snap] : batchPublishedBlock) {
      auto sIt = sharedChunks.find(k);
      if (sIt != sharedChunks.end() && sIt->second.hasVersion &&
          !sIt->second.version.inactive && snap &&
          sIt->second.version.epoch == snap->lifecycleEpoch) {
        const auto wIt = workerChunks.find(k);
        if (wIt != workerChunks.end() && wIt->second.persistedLight)
          sIt->second.version.persistedBlockRevision = snap->revision;
        sIt->second.settledBlock = std::move(snap);
      }
    }
    batchPublishedBlock.clear();
    for (auto &[k, snap] : batchPublishedSky) {
      auto sIt = sharedChunks.find(k);
      if (sIt != sharedChunks.end() && sIt->second.hasVersion &&
          !sIt->second.version.inactive && snap &&
          sIt->second.version.epoch == snap->lifecycleEpoch) {
        const auto wIt = workerChunks.find(k);
        if (wIt != workerChunks.end() && wIt->second.persistedLight)
          sIt->second.version.persistedSkyRevision = snap->revision;
        sIt->second.settledSky = std::move(snap);
      }
    }
    batchPublishedSky.clear();
    for (const PendingChunk &command : batch) {
      if (command.unload) {
        auto sIt = sharedChunks.find(command.key);
        if (sIt != sharedChunks.end() && !pending.contains(command.key) &&
            !sIt->second.hasWorkerVersion) {
          sIt->second.hasProcessed = false;
          sIt->second.processedGeneration = 0;
          if (sIt->second.empty())
            sharedChunks.erase(sIt);
        }
        continue;
      }
      auto &shared = sharedChunks[command.key];
      shared.hasProcessed = true;
      shared.processedGeneration =
          std::max(shared.processedGeneration, command.generation);
    }
    // 本批处理过的区块边界已经新鲜，清掉旧的 needsUpdate。
    for (std::uint64_t key : summary.touched)
      needsUpdate.erase(key);
    for (std::uint64_t key : summary.removed) {
      needsUpdate.erase(key);
      auto sIt = sharedChunks.find(key);
      if (sIt != sharedChunks.end() && !pending.contains(key) &&
          !sIt->second.hasWorkerVersion) {
        sIt->second.hasProcessed = false;
        sIt->second.processedGeneration = 0;
        if (!sIt->second.hasVersion || sIt->second.version.inactive) {
          sIt->second.settledBlock.reset();
          sIt->second.settledSky.reset();
        }
        if (sIt->second.empty())
          sharedChunks.erase(sIt);
      }
    }
    if (!summary.removed.empty()) {
      auto shrinkLocked = [](auto &m) {
        if (m.empty()) {
          if (m.bucket_count() > 64)
            m.rehash(0);
        } else if (m.bucket_count() > 256 && m.bucket_count() > m.size() * 8) {
          m.rehash(m.size() * 2);
        }
      };
      shrinkLocked(sharedChunks);
      shrinkLocked(pending);
      shrinkLocked(needsUpdate);
    }
    // 持久化区块被传播改脏后，为相邻仍停留在 persistedLight 状态的已加载邻居安排一次边界重播，
    // 确保同批加载（非持久化 A + 持久化 C 与持久化 B 相邻）在同一次 flush 内完成边界传播。
    for (std::uint64_t neighborKey : persistedReseedNeighbors) {
      if (summary.removed.contains(neighborKey))
        continue;
      const auto sIt = sharedChunks.find(neighborKey);
      if (sIt != sharedChunks.end() && sIt->second.hasWorkerVersion &&
          !sIt->second.workerVersion.inactive)
        needsUpdate.insert(neighborKey);
    }
    persistedReseedNeighbors.clear();
    // checkEdge 的等价物：几何新就绪的区块会让已处理过的邻居多出一条边界光。
    // 这里只置“未计算”位，不再往 pending 塞命令——状态不会被后来的命令覆盖，
    // 下一次切批时由本函数统一物化成触发。
    if (options.deferUntilNeighborsReady && options.borderTriggers) {
      for (std::uint64_t readyKey : justBecameReady) {
        const int cx =
            static_cast<int>(static_cast<std::int32_t>(readyKey >> 32));
        const int cz =
            static_cast<int>(static_cast<std::int32_t>(readyKey & 0xFFFFFFFFu));
        for (int dz = -1; dz <= 1; ++dz) {
          for (int dx = -1; dx <= 1; ++dx) {
            if (dx == 0 && dz == 0)
              continue;
            const std::uint64_t neighborKey = chunkKey(cx + dx, cz + dz);
            const auto wIt = workerChunks.find(neighborKey);
            if (wIt == workerChunks.end() || !wIt->second.geometryReady)
              continue;
            const auto sIt = sharedChunks.find(neighborKey);
            if (sIt == sharedChunks.end() || !sIt->second.hasProcessed ||
                !sIt->second.hasWorkerVersion ||
                sIt->second.workerVersion.inactive)
              continue;
            needsUpdate.insert(neighborKey);
          }
        }
      }
    }
    justBecameReady.clear();
    ++statsBatches;
    statsWorkerCpuMs.store(currentThreadCpuMs() - workerCpuStart,
                           std::memory_order_relaxed);
    if (compactRequested.exchange(false, std::memory_order_acq_rel)) {
      compacting = true;
      auto lease = std::move(compactLease);
      lock.unlock();
      compactScratchTaskQueues();
      lease.release();
      lock.lock();
      compacting = false;
    }
    if (pauseAfterBatch) {
      pauseAfterBatch = false;
      paused = true;
    }
    // 收集本批已收敛（或已卸载/失效）的异步算光完成回调，在锁外执行避免任何锁序冲突。
    std::vector<std::pair<LightCompletionCallback, LightCompletionResult>>
        readyCallbacks;
    if (!completionWaiters.empty()) {
      for (const PendingChunk &command : batch) {
        auto cwIt = completionWaiters.find(command.key);
        if (cwIt == completionWaiters.end())
          continue;
        auto &list = cwIt->second;
        const auto sIt = sharedChunks.find(command.key);
        const bool latestActive = sIt != sharedChunks.end() &&
                                  sIt->second.hasVersion &&
                                  !sIt->second.version.inactive;
        const bool activeNow = sIt != sharedChunks.end() &&
                               sIt->second.hasWorkerVersion &&
                               !sIt->second.workerVersion.inactive;
        const std::uint64_t procGen =
            (sIt != sharedChunks.end() && sIt->second.hasProcessed)
                ? sIt->second.processedGeneration
                : 0;
        const auto wIt = workerChunks.find(command.key);
        const std::shared_ptr<const LightChunkSnapshot> blkSnap =
            wIt != workerChunks.end() ? wIt->second.lastReadyBlock : nullptr;
        const std::shared_ptr<const LightChunkSnapshot> skySnap =
            wIt != workerChunks.end() ? wIt->second.lastReadySky : nullptr;
        std::size_t keep = 0;
        for (std::size_t i = 0; i < list.size(); ++i) {
          CompletionWaiter &w = list[i];
          if (!latestActive || w.epoch != sIt->second.version.epoch) {
            if (w.callback) {
              readyCallbacks.emplace_back(
                  std::move(w.callback),
                  LightCompletionResult{false, false, w.epoch,
                                        w.targetGeneration, nullptr, nullptr});
            }
          } else if (activeNow && w.epoch == sIt->second.workerVersion.epoch &&
                     procGen >= w.targetGeneration) {
            if (w.callback) {
              const bool blkMatched =
                  blkSnap && blkSnap->lifecycleEpoch == w.epoch &&
                  blkSnap->generation >= w.targetGeneration;
              const bool skyMatched =
                  !options.hasSkyLight ||
                  (skySnap && skySnap->lifecycleEpoch == w.epoch &&
                   skySnap->generation >= w.targetGeneration);
              const bool ok = error.empty() && blkMatched && skyMatched;
              const bool complete =
                  ok && blkSnap->blockLightComplete &&
                  (!options.hasSkyLight || skySnap->skyLightComplete);
              readyCallbacks.emplace_back(
                  std::move(w.callback),
                  LightCompletionResult{ok, complete, w.epoch,
                                        w.targetGeneration,
                                        ok ? blkSnap : nullptr,
                                        ok ? skySnap : nullptr});
            }
          } else {
            if (keep != i)
              list[keep] = std::move(w);
            ++keep;
          }
        }
        if (keep == 0)
          completionWaiters.erase(cwIt);
        else
          list.resize(keep);
      }
    }
    idle.notify_all();
    batchDone.notify_all();
    if (!readyCallbacks.empty()) {
      lock.unlock();
      for (auto &[cb, res] : readyCallbacks) {
        try {
          cb(std::move(res));
        } catch (...) {
        }
      }
      lock.lock();
    }
    if (closing && pending.empty() && orderedInputEmptyLocked())
      break;
  }
  compactRequested.store(false, std::memory_order_relaxed);
  compactLease.release();
  workerId = {};
}

PreparedBatch
LightService::Impl::prepareBatch(std::vector<PendingChunk> &batch) {
  PreparedBatch prepared;
  const auto touchKey = [&](std::uint64_t key, bool dirty) {
    prepared.touched.insert(key);
    if (dirty)
      prepared.dirty.insert(key);
  };

  const auto applyCells = [&](std::uint64_t key, int chunkX, int chunkZ,
                              const PendingChunk &command) {
    bool anyDirty = false;
    auto wIt = workerChunks.find(key);
    if (wIt == workerChunks.end() || !wIt->second.hasDirect)
      return false;
    if (!command.ownedCells.empty())
      wIt->second.batchMetaEpoch = 0;
    // 直读模式不维护几何副本：单元格变化一律按脏点送给传播器，由它去读实时状态。
    for (const auto &[slot, value] : command.ownedCells) {
      (void)value;
      const int sectionY =
          static_cast<int>(std::bit_cast<std::int32_t>(slot) >> 12);
      const std::uint16_t localIndex =
          static_cast<std::uint16_t>(slot & 0xFFFu);
      ++statsChanges;
      anyDirty = true;
      prepared.changedPositions.push_back(
          {chunkX * 16 + static_cast<int>(localIndex & 15),
           sectionY * 16 + static_cast<int>((localIndex >> 8) & 15),
           chunkZ * 16 + static_cast<int>((localIndex >> 4) & 15)});
    }
    return anyDirty;
  };

  for (PendingChunk &command : batch) {
    const auto key = command.key;
    prepared.maxGeneration =
        std::max(prepared.maxGeneration, command.generation);
    if (command.unload) {
      prepared.removed.insert(key);
      if (auto wIt = workerChunks.find(key); wIt != workerChunks.end()) {
        wIt->second.geometryReady = false;
        wIt->second.neighborDeferrals = 0;
        wIt->second.persistedLight = false;
      }
      prepared.loaded.erase(key);
      prepared.replaced.erase(key);
      prepared.touched.erase(key);
      prepared.dirty.erase(key);
      continue;
    }

    if (command.load) {
      prepared.removed.erase(key);
      const auto existingIt = workerChunks.find(key);
      const bool hasExistingDirect =
          existingIt != workerChunks.end() && existingIt->second.hasDirect;
      const auto &oldLayer = existingIt != workerChunks.end()
                                 ? existingIt->second.lastReadyBlock
                                 : std::shared_ptr<LightChunkSnapshot>{};
      const std::uint64_t existingEpoch =
          hasExistingDirect ? existingIt->second.direct.lifecycleEpoch
                            : (oldLayer ? oldLayer->lifecycleEpoch : 0);
      const bool hasExisting = hasExistingDirect || static_cast<bool>(oldLayer);
      const bool replacedEpoch =
          hasExisting && existingEpoch != command.lifecycleEpoch;
      const bool sameEpoch = hasExisting && !replacedEpoch;
      loadGeometry(key, *command.load, command.lifecycleEpoch);
      auto &wc = workerChunks[key];
      if (replacedEpoch || sameEpoch) {
        // 直读模式没有旧几何可以逐格 diff：重置快照让这次输入重新播种。
        wc.lastReadyBlock.reset();
        wc.lastReadySky.reset();
        wc.protocolBaseBlock = {};
        wc.protocolBaseSky = {};
        skyColumnSources.erase(key);
        prepared.replaced.insert(key);
      }
      auto &blockShell = wc.lastReadyBlock;
      const bool usePersisted =
          command.load->persistedLight &&
          command.load->persistedLight->isLightOn &&
          command.ownedCells.empty() &&
          (!sameEpoch || !blockShell);
      if (usePersisted) {
        auto &skyShell = wc.lastReadySky;
        applyPersistedChunkLight(key, *command.load->persistedLight,
                                 command.generation, command.lifecycleEpoch,
                                 blockShell, skyShell);
        if (!options.hasSkyLight)
          wc.lastReadySky.reset();
        prepared.persistedLoaded.insert(key);
        wc.persistedLight = true;
      } else {
        wc.persistedLight = false;
        if (!blockShell || replacedEpoch)
          blockShell = makeRawLayerShell(
              key, command.load->chunkX, command.load->chunkZ,
              command.generation, command.lifecycleEpoch);
        else
          syncRawLayerGeometry(blockShell, key);
        if (options.hasSkyLight) {
          auto &skyShell = wc.lastReadySky;
          if (!skyShell || replacedEpoch)
            skyShell = makeRawLayerShell(
                key, command.load->chunkX, command.load->chunkZ,
                command.generation, command.lifecycleEpoch);
          else
            syncRawLayerGeometry(skyShell, key);
        } else {
          wc.lastReadySky.reset();
        }
      }
      prepared.loaded.insert(key);
      touchKey(key, true);
      if (!command.ownedCells.empty()) {
        if (applyCells(key, command.load->chunkX, command.load->chunkZ,
                       command))
          markPersistedChunkModified(key, prepared.removed);
      }
      continue;
    }

    int chunkX = 0;
    int chunkZ = 0;
    if (const auto dirIt = workerChunks.find(key);
        dirIt != workerChunks.end() && dirIt->second.hasDirect) {
      chunkX = dirIt->second.direct.chunkX;
      chunkZ = dirIt->second.direct.chunkZ;
    } else {
      continue;
    }
    const bool changed = applyCells(key, chunkX, chunkZ, command);
    if (changed) {
      touchKey(key, true);
    } else if (command.ownedCells.empty()) {
      // 纯触发：邻居边界发生了变化，只把边界光重新拉一次；没有实际改动就不算脏。
      touchKey(key, false);
    }
    if (changed)
      markPersistedChunkModified(key, prepared.removed);
  }

  const auto markAffected = [&](std::uint64_t key) {
    prepared.affected.insert(key);
    const int x = static_cast<int>(static_cast<std::int32_t>(key >> 32));
    const int z = static_cast<int>(static_cast<std::uint32_t>(key));
    for (int dx = -1; dx <= 1; ++dx)
      for (int dz = -1; dz <= 1; ++dz)
        prepared.affected.insert(chunkKey(x + dx, z + dz));
  };
  for (std::uint64_t key : prepared.touched)
    markAffected(key);
  return prepared;
}

LayerWorkspace LightService::Impl::layerWorkspace(const PreparedBatch &prepared,
                                                  LightLayer layer) {
  LayerWorkspace result;
  result.removed = prepared.removed;
  const auto addWorking = [&](std::uint64_t key, bool isLoaded, bool isDirty) {
    if (prepared.removed.contains(key))
      return;
    auto it = workerChunks.find(key);
    if (it == workerChunks.end())
      return;
    auto &ownView = layer == LightLayer::Block ? it->second.lastReadyBlock
                                               : it->second.lastReadySky;
    if (!ownView)
      return;
    syncRawLayerGeometry(ownView, key);
    WorkingChunk chunk;
    chunk.key = key;
    chunk.lifecycleEpoch = ownView->lifecycleEpoch;
    chunk.chunkX = ownView->chunkX;
    chunk.chunkZ = ownView->chunkZ;
    chunk.snapshot = ownView;
    chunk.inPlace = true;
    chunk.dirty = isDirty;
    if (isLoaded) {
      for (int sectionY = ownView->minLightSectionY();
           sectionY <= ownView->minBlockSectionY + ownView->blockSectionCount;
           ++sectionY)
        chunk.dirtySections.push_back(sectionY);
    }
    result.chunks.emplace(key, std::move(chunk));
  };
  for (std::uint64_t key : prepared.touched)
    addWorking(key, prepared.loaded.contains(key),
               prepared.dirty.contains(key));
  return result;
}

std::uint8_t LightService::Impl::persistedBoundaryMask(
    std::uint64_t key,
    const light_internal::FlatSet<std::uint64_t, light_internal::UInt64Hash>
        &removed,
    LightLayer layer) const {
  const int chunkX = static_cast<int>(static_cast<std::int32_t>(key >> 32));
  const int chunkZ = static_cast<int>(static_cast<std::uint32_t>(key));
  std::uint8_t mask = 0;
  for (int direction = 2; direction < 6; ++direction) {
    const LightPos delta = light_internal::kDirectionOffsets[direction];
    const std::uint64_t neighborKey =
        chunkKey(chunkX + delta.x, chunkZ + delta.z);
    if (removed.contains(neighborKey))
      continue;
    const auto it = workerChunks.find(neighborKey);
    if (it == workerChunks.end() || it->second.persistedLight)
      continue;
    const bool hasLayer = layer == LightLayer::Block
                              ? static_cast<bool>(it->second.lastReadyBlock)
                              : static_cast<bool>(it->second.lastReadySky);
    if (hasLayer)
      mask |= static_cast<std::uint8_t>(1u << direction);
  }
  return mask;
}

LayerOutcome LightService::Impl::executeBlockLayer(
    const PreparedBatch &prepared) {
  const double cpuStart = currentThreadCpuMs();
  if (options.beforeLayerForTesting)
    options.beforeLayerForTesting(LightLayer::Block);
  LayerOutcome result;
  result.layers = layerWorkspace(prepared, LightLayer::Block);
  std::uint64_t queueEntries = 0;
  std::uint64_t unloadedSkips = 0;
  LightEngineHost host{minBlockSectionY,    blockSectionCount,
                       *opticalTable,       workerChunks,
                       options.directWorld, queueEntries,
                       unloadedSkips,       &directSectionCache_};
  light_internal::BlockLightPropagator propagation(host, result.layers.chunks,
                                                   result.layers.removed,
                                                   blockScratch);
  for (const LightPos &position : prepared.changedPositions)
    propagation.enqueueCheck(position);
  for (std::uint64_t key : prepared.loaded) {
    if (!prepared.persistedLoaded.contains(key))
      propagation.seedChunk(key);
  }
  for (std::uint64_t key : prepared.loaded) {
    if (prepared.persistedLoaded.contains(key)) {
      const std::uint8_t mask =
          persistedBoundaryMask(key, prepared.removed, LightLayer::Block);
      if (mask != 0) {
        propagation.seedOutgoing(key, mask);
        propagation.seedIncoming(key, mask);
      }
    } else {
      propagation.seedIncoming(key);
    }
  }
  // 边界重算：只把邻居贴面光拉进来一次，不做整块扫描。
  for (std::uint64_t key : prepared.touched) {
    if (prepared.loaded.contains(key))
      continue;
    propagation.seedIncoming(key);
  }
  // 对齐原版 26.1 ThreadedLevelLightEngine.updateChunkStatus +
  // LayerLightSectionStorage：卸载区块仅回收自身存储，不向已加载邻居触发暗波清除；
  // 只有同坐标原地替换几何（prepared.replaced）时才清旧入向光。
  for (std::uint64_t key : prepared.replaced)
    if (!prepared.removed.contains(key))
      propagation.clearIncomingFrom(key);
  propagation.run();
  propagation.commitLayers();
  statsLightQueueEntries.fetch_add(queueEntries, std::memory_order_relaxed);
  if (unloadedSkips > 0)
    statsUnloadedNeighborSkips.fetch_add(unloadedSkips,
                                         std::memory_order_relaxed);
  result.complete = propagation.isComplete();
  statsBlockWorkerCpuMs.fetch_add(currentThreadCpuMs() - cpuStart,
                                  std::memory_order_relaxed);
  return result;
}

LayerOutcome LightService::Impl::executeSkyLayer(const PreparedBatch &prepared) {
  const double cpuStart = currentThreadCpuMs();
  if (options.beforeLayerForTesting)
    options.beforeLayerForTesting(LightLayer::Sky);
  LayerOutcome result;
  result.layers = layerWorkspace(prepared, LightLayer::Sky);
  std::uint64_t queueEntries = 0;
  std::uint64_t unloadedSkips = 0;
  LightEngineHost host{minBlockSectionY,    blockSectionCount,
                       *opticalTable,       workerChunks,
                       options.directWorld, queueEntries,
                       unloadedSkips,       &directSectionCache_};
  // 存储资格判定范围：纯加载阶段仅对“非持久化新算块”（loaded\persistedLoaded）
  // 做资格同步；已从磁盘载入 isLightOn=1 的持久化块保留 Anvil 原始天光段，避免无外圈
  // 邻居时误删边界段导致 chunk.propagated=true、触发 persistedLightChunks 级联雪崩。
  // 有方块变更或原地替换时仍看 3x3 邻域（affected）。
  const bool simpleLoadPhase =
      prepared.changedPositions.empty() && prepared.replaced.empty();
  light_internal::FlatSet<std::uint64_t, light_internal::UInt64Hash>
      nonPersistedLoadScope;
  if (simpleLoadPhase) {
    nonPersistedLoadScope.reserve(prepared.loaded.size());
    for (std::uint64_t key : prepared.loaded) {
      if (!prepared.persistedLoaded.contains(key))
        nonPersistedLoadScope.insert(key);
    }
  }
  const auto &eligibilityScope =
      simpleLoadPhase ? nonPersistedLoadScope : prepared.affected;
  light_internal::SkyLightPropagator sky(host, result.layers.chunks,
                                         result.layers.removed,
                                         skyColumnSources, eligibilityScope,
                                         skyScratch);
  const bool needEligibilitySync =
      !nonPersistedLoadScope.empty() || !prepared.replaced.empty() ||
      !prepared.changedPositions.empty();
  std::vector<std::uint64_t> expandedSkyNeighbors;
  if (simpleLoadPhase) {
    if (needEligibilitySync)
      sky.syncStorageEligibility(&nonPersistedLoadScope);
    if (!prepared.loaded.empty()) {
      expandedSkyNeighbors = sky.expandNeighborEligibility(
          prepared.loaded, nonPersistedLoadScope);
    }
  }

  for (std::uint64_t key : prepared.loaded) {
    if (prepared.persistedLoaded.contains(key))
      sky.initPersistedSources(key);
    else
      sky.seedChunk(key);
  }
  for (std::uint64_t key : prepared.loaded) {
    if (prepared.persistedLoaded.contains(key)) {
      const std::uint8_t mask =
          persistedBoundaryMask(key, prepared.removed, LightLayer::Sky);
      if (mask != 0) {
        sky.seedOutgoing(key, mask);
        sky.seedIncoming(key, mask);
      }
    } else {
      sky.seedIncoming(key);
    }
  }
  for (std::uint64_t nKey : expandedSkyNeighbors)
    sky.seedIncoming(nKey);
  for (std::uint64_t key : prepared.touched) {
    if (prepared.loaded.contains(key))
      continue;
    sky.seedIncoming(key);
  }
  // 同方块光：卸载区块不向邻居传播暗波，仅原地替换时清理旧入向天空光。
  for (std::uint64_t key : prepared.replaced)
    if (!prepared.removed.contains(key))
      sky.clearIncomingFrom(key);

  std::vector<LightPos> orderedChanges = prepared.changedPositions;
  std::sort(orderedChanges.begin(), orderedChanges.end(),
            [](const LightPos &left, const LightPos &right) {
              if (left.x != right.x)
                return left.x < right.x;
              if (left.z != right.z)
                return left.z < right.z;
              return left.y < right.y;
            });
  struct PendingColumn {
    std::uint64_t key;
    int x;
    int z;
    int oldSource;
    int newSource;
  };
  std::vector<PendingColumn> postSeed;
  for (std::size_t begin = 0; begin < orderedChanges.size();) {
    std::size_t end = begin + 1;
    while (end < orderedChanges.size() &&
           orderedChanges[end].x == orderedChanges[begin].x &&
           orderedChanges[end].z == orderedChanges[begin].z)
      ++end;
    const LightPos &first = orderedChanges[begin];
    const std::uint64_t key = chunkKey(first.x >> 4, first.z >> 4);
    const int localX = first.x & 15;
    const int localZ = first.z & 15;
    const int oldSource = sky.columnSource(key, localX, localZ);
    int newSource = oldSource;
    for (std::size_t i = begin; i < end; ++i)
      newSource =
          sky.updateColumnSource(key, localX, localZ, orderedChanges[i].y);
    postSeed.push_back({key, localX, localZ, oldSource, newSource});
    begin = end;
  }
  // 在列光源更新前同步 3x3x3 存储资格：避免 applyColumnSource 为无存储资格的空段
  // 分配临时工作层并向空段大量入队（借鉴 ScalableLux 的空段跳过思路）。
  if (!simpleLoadPhase && needEligibilitySync)
    sky.syncStorageEligibility();
  for (const PendingColumn &column : postSeed)
    sky.applyColumnSource(column.key, column.x, column.z, column.oldSource,
                          column.newSource);
  for (const LightPos &position : prepared.changedPositions)
    sky.enqueueCheck(position);
  const bool needsSkyWork =
      sky.hasPendingWork() || !prepared.changedPositions.empty() ||
      !prepared.replaced.empty() || !prepared.touched.empty() ||
      !expandedSkyNeighbors.empty() ||
      prepared.persistedLoaded.size() != prepared.loaded.size();
  if (needsSkyWork) {
    sky.run();
    sky.commitLayers();
  }
  statsLightQueueEntries.fetch_add(queueEntries, std::memory_order_relaxed);
  if (unloadedSkips > 0)
    statsUnloadedNeighborSkips.fetch_add(unloadedSkips,
                                         std::memory_order_relaxed);
  for (std::uint64_t key : prepared.removed)
    skyColumnSources.erase(key);
  result.complete = sky.isComplete();
  statsSkyWorkerCpuMs.fetch_add(currentThreadCpuMs() - cpuStart,
                                std::memory_order_relaxed);
  return result;
}

void LightService::Impl::publishResult(LayerResult result) {
  while (!resultQueue->push(std::move(result))) {
    if (closing.load(std::memory_order_acquire))
      return;
    std::this_thread::yield();
  }
}

void LightService::Impl::markPersistedChunkModified(
    std::uint64_t key,
    const light_internal::FlatSet<std::uint64_t, light_internal::UInt64Hash>
        &removed) {
  auto it = workerChunks.find(key);
  if (it == workerChunks.end() || !it->second.persistedLight)
    return;
  it->second.persistedLight = false;
  const int chunkX = static_cast<int>(static_cast<std::int32_t>(key >> 32));
  const int chunkZ = static_cast<int>(static_cast<std::uint32_t>(key));
  for (int direction = 2; direction < 6; ++direction) {
    const LightPos delta = light_internal::kDirectionOffsets[direction];
    const std::uint64_t neighborKey =
        chunkKey(chunkX + delta.x, chunkZ + delta.z);
    if (removed.contains(neighborKey))
      continue;
    const auto nIt = workerChunks.find(neighborKey);
    if (nIt != workerChunks.end() && nIt->second.persistedLight) {
      persistedReseedNeighbors.push_back(neighborKey);
    }
  }
}

void LightService::Impl::publishChunkLayerSnapshot(
    LightLayer layer, std::uint64_t key,
    std::shared_ptr<LightChunkSnapshot> &view, std::uint64_t generation,
    std::uint64_t batchRevision,
    bool blockComplete, bool skyComplete, bool propagationComplete,
    bool protocolReady, std::uint32_t unsupportedCells,
    const std::vector<int> &dirtySections,
    std::vector<LayerResult> &ready) {
  auto &wc = workerChunks[key];
  auto &lastSlot =
      layer == LightLayer::Block ? wc.lastReadyBlock : wc.lastReadySky;
  auto &meta =
      layer == LightLayer::Block ? wc.protocolBaseBlock : wc.protocolBaseSky;
  light_internal::mutableLayerSnapshot(view);
  view->layer = layer;
  view->generation = generation;
  view->revision = batchRevision;
  view->blockLightComplete = blockComplete;
  view->skyLightComplete = skyComplete;
  view->propagationComplete = propagationComplete;
  view->protocolReady = protocolReady;
  view->unsupportedCells = unsupportedCells;
  view->changedSections.clear();
  view->deltaBaseRevision = 0;

  std::vector<int> changed = dirtySections;
  if (protocolReady) {
    if (meta.hasBase && meta.epoch == view->lifecycleEpoch &&
        meta.minBlockSectionY == view->minBlockSectionY &&
        meta.blockSectionCount == view->blockSectionCount)
      view->deltaBaseRevision = meta.revision;
    if (!meta.pendingDirty.empty() &&
        meta.pendingEpoch == view->lifecycleEpoch) {
      changed.insert(changed.end(), meta.pendingDirty.begin(),
                     meta.pendingDirty.end());
      meta.pendingDirty.clear();
      meta.pendingEpoch = 0;
    }
    meta.hasBase = true;
    meta.epoch = view->lifecycleEpoch;
    meta.revision = view->revision;
    meta.minBlockSectionY = view->minBlockSectionY;
    meta.blockSectionCount = view->blockSectionCount;
  } else {
    if (meta.pendingEpoch != view->lifecycleEpoch) {
      meta.pendingDirty.clear();
    }
    meta.pendingDirty.insert(meta.pendingDirty.end(), changed.begin(),
                             changed.end());
    meta.pendingEpoch = view->lifecycleEpoch;
  }
  std::sort(changed.begin(), changed.end());
  changed.erase(std::unique(changed.begin(), changed.end()), changed.end());
  view->changedSections.reserve(changed.size());
  for (int sectionY : changed)
    view->changedSections.push_back(
        {sectionY, layer == LightLayer::Sky, layer == LightLayer::Block});
  if (options.collectDiagnostics) {
    const auto count = static_cast<std::uint64_t>(changed.size());
    if (layer == LightLayer::Block)
      statsBlockChanges.fetch_add(count, std::memory_order_relaxed);
    else
      statsSkyChanges.fetch_add(count, std::memory_order_relaxed);
  }
  lastSlot = view;
  ready.push_back({layer, key, view});
}

void LightService::Impl::publishIndependentLayer(const PreparedBatch &prepared,
                                                 LayerOutcome &outcome,
                                                 LightLayer layer) {
  if (layer == LightLayer::Sky && !options.hasSkyLight)
    return;
  auto &nextRevision =
      layer == LightLayer::Block ? nextBlockLayerRevision : nextSkyLayerRevision;
  std::vector<LayerResult> ready;
  std::uint64_t batchRevision = 0;
  for (auto &[key, chunk] : outcome.layers.chunks) {
    if (!prepared.removed.contains(key) && chunk.propagated)
      markPersistedChunkModified(key, prepared.removed);
    if (!chunk.dirty || prepared.removed.contains(key))
      continue;
    if (batchRevision == 0)
      batchRevision = ++nextRevision;
    chunk.snapshot->lifecycleEpoch = chunk.lifecycleEpoch;
    std::uint32_t unsupported = 0;
    if (const auto wIt = workerChunks.find(key);
        wIt != workerChunks.end() && wIt->second.hasDirect) {
      for (const auto &sec : chunk.snapshot->sections)
        if (sec)
          unsupported += sec->unsupportedCells;
    }
    const bool blockComplete =
        layer == LightLayer::Block ? outcome.complete : false;
    const bool skyComplete =
        layer == LightLayer::Sky
            ? outcome.complete
            : (!options.hasSkyLight && layer == LightLayer::Block);
    publishChunkLayerSnapshot(
        layer, key, chunk.snapshot, prepared.maxGeneration, batchRevision,
        blockComplete, skyComplete, outcome.complete,
        outcome.complete, unsupported, chunk.dirtySections, ready);
  }
  std::sort(ready.begin(), ready.end(),
            [](const LayerResult &left, const LayerResult &right) {
              return left.key < right.key;
            });
  auto &batchPublished =
      layer == LightLayer::Block ? batchPublishedBlock : batchPublishedSky;
  batchPublished.reserve(batchPublished.size() + ready.size());
  for (LayerResult &result : ready) {
    batchPublished.emplace_back(result.key, result.snapshot);
    publishResult(std::move(result));
  }
  statsPublished.fetch_add(ready.size(), std::memory_order_relaxed);
}

void LightService::Impl::executeLayers(const PreparedBatch &prepared) {
  const bool needPropagation = !prepared.touched.empty() ||
                               !prepared.replaced.empty() ||
                               !prepared.changedPositions.empty();
  if (!needPropagation)
    return;
  LayerOutcome block = executeBlockLayer(prepared);
  publishIndependentLayer(prepared, block, LightLayer::Block);
  if (options.hasSkyLight) {
    LayerOutcome sky = executeSkyLayer(prepared);
    publishIndependentLayer(prepared, sky, LightLayer::Sky);
  }
}

PreparedBatch
LightService::Impl::processBatch(std::vector<PendingChunk> &batch) {
  batchPublishedBlock.clear();
  batchPublishedSky.clear();
  ++batchMetaEpoch_;
  directSectionCache_.beginBatch();
  PreparedBatch prepared = prepareBatch(batch);
  executeLayers(prepared);
  directSectionCache_.endBatch();
  refreshScratchMetrics();
  for (std::uint64_t key : prepared.removed) {
    workerChunks.erase(key);
    skyColumnSources.erase(key);
  }
  if (!prepared.removed.empty() && workerChunks.empty()) {
    compactScratchTaskQueues();
  }
  return prepared;
}

void LightService::Impl::compactWorkerContainers() {
  auto shrinkMap = [](auto &m) {
    if (m.empty()) {
      if (m.bucket_count() > 64)
        m.rehash(0);
    } else if (m.bucket_count() > 256 && m.bucket_count() > m.size() * 8) {
      m.rehash(m.size() * 2);
    }
  };
  shrinkMap(workerChunks);
  shrinkMap(skyColumnSources);
  shrinkMap(blockScratch.checks);
  shrinkMap(blockScratch.lightValues);
  shrinkMap(blockScratch.dirtySectionMasks);
  shrinkMap(blockScratch.dirtySectionsOverflow);
  shrinkMap(skyScratch.checks);
  shrinkMap(skyScratch.layersByChunk);
  shrinkMap(skyScratch.dirtySectionMasks);
  shrinkMap(skyScratch.dirtySectionsOverflow);
  shrinkMap(skyScratch.storedEligible);
  shrinkMap(skyScratch.nonEmptyMasks);
  if (workerChunks.empty()) {
    skyScratch.freeWorkingLayers.clear();
    skyScratch.freeWorkingLayers.shrink_to_fit();
    skyScratch.freeLightValues.clear();
    skyScratch.freeLightValues.shrink_to_fit();
  }
}

void LightService::Impl::refreshScratchMetrics() {
  const bool needsCompact = blockScratch.anyQueueNeedsCompact() ||
                            skyScratch.anyQueueNeedsCompact();
  scratchCompactable.store(needsCompact, std::memory_order_release);
  scratchQueueBytes.store(
      blockScratch.totalQueueBytes() + skyScratch.totalQueueBytes(),
      std::memory_order_release);
}

bool LightService::Impl::compactScratchTaskQueues() {
  bool shrunk = blockScratch.compactQueues();
  shrunk |= skyScratch.compactQueues();
  compactWorkerContainers();
  refreshScratchMetrics();
  return shrunk;
}

LightService::LightService(int minBlockSectionY, int blockSectionCount,
                           LightWorkerOptions options)
    : impl_(std::make_unique<Impl>(minBlockSectionY, blockSectionCount,
                                   options)) {}

LightService::~LightService() = default;

std::shared_ptr<const LightOpticalTable> LightService::opticalTable() const {
  return impl_->opticalTablePtr();
}

bool LightService::skyLightEnabled() const noexcept {
  return impl_->skyLightEnabled();
}

std::uint64_t LightService::instanceId() const noexcept {
  return impl_->instanceId();
}

std::uint64_t LightService::submitChunk(LightChunkInput input) {
  return impl_->submitChunk(std::move(input));
}

std::uint64_t
LightService::enqueueChunkLight(LightChunkInput input,
                                LightCompletionCallback onComplete,
                                std::uint64_t *outEpoch) {
  return impl_->enqueueChunkLight(std::move(input), std::move(onComplete),
                                  outEpoch);
}

std::future<LightService::LightCompletionResult>
LightService::lightChunkAsync(LightChunkInput input) {
  return impl_->lightChunkAsync(std::move(input));
}

std::uint64_t LightService::chunkEpoch(int chunkX, int chunkZ) const {
  return impl_->chunkEpoch(chunkX, chunkZ);
}

std::uint64_t
LightService::chunkSubmittedGeneration(int chunkX, int chunkZ) const {
  return impl_->chunkSubmittedGeneration(chunkX, chunkZ);
}

std::uint64_t LightService::reportBlockCell(LightCellUpdate update) {
  return impl_->reportBlockCell(update);
}

std::uint64_t LightService::reportBlockCells(
    std::span<const LightCellUpdate> updates) {
  return impl_->reportBlockCells(updates);
}

bool LightService::unloadChunk(int chunkX, int chunkZ) {
  return impl_->unloadChunk(chunkX, chunkZ);
}

bool LightService::unloadChunkIfEpoch(int chunkX, int chunkZ,
                                      std::uint64_t expectedEpoch,
                                      std::uint64_t expectedMaxGeneration) {
  return impl_->unloadChunkIfEpoch(chunkX, chunkZ, expectedEpoch,
                                   expectedMaxGeneration);
}

LightService::EvictionLightSnapshot LightService::evictionSnapshotForEpoch(
    int chunkX, int chunkZ, std::uint64_t expectedEpoch) const {
  return impl_->evictionSnapshotForEpoch(chunkX, chunkZ, expectedEpoch);
}

void LightService::drainPublished() { impl_->drainPublished(); }

std::shared_ptr<const LightChunkSnapshot>
LightService::latestLayerChunk(LightLayer layer, int chunkX, int chunkZ) const {
  return impl_->latestLayerChunk(layer, chunkX, chunkZ);
}

std::optional<std::array<int, 256>>
LightService::skyColumnSourcesForTesting(int chunkX, int chunkZ) const {
  return impl_->skyColumnSourcesForTesting(chunkX, chunkZ);
}

std::optional<BlockLightProperties>
LightService::opticalPropertiesForTesting(int x, int y, int z) const {
  return impl_->opticalPropertiesForTesting(x, y, z);
}

void LightService::setPublishCallback(
    std::function<void(std::shared_ptr<const LightChunkSnapshot>)> callback) {
  impl_->setPublishCallback(std::move(callback));
}

LightService::Stats LightService::stats() const { return impl_->stats(); }
LightService::ChunkStatus LightService::chunkStatus(int chunkX,
                                                    int chunkZ) const {
  return impl_->chunkStatus(chunkX, chunkZ);
}
bool LightService::flushAndWait(std::chrono::milliseconds timeout) {
  return impl_->flushAndWait(timeout);
}
bool LightService::isChunkSettled(int chunkX, int chunkZ) const {
  return impl_->isChunkSettled(chunkX, chunkZ);
}
bool LightService::waitForChunk(int chunkX, int chunkZ,
                                std::uint64_t generation,
                                std::chrono::milliseconds timeout) {
  return impl_->waitForChunk(chunkX, chunkZ, generation, timeout);
}
bool LightService::needsTaskQueueCompact() const noexcept {
  return impl_->needsTaskQueueCompact();
}
bool LightService::requestTaskQueueCompact(CleanupExecutionGate::Lease lease) {
  return impl_->requestTaskQueueCompact(std::move(lease));
}
std::size_t LightService::scratchTaskQueueBytesForTesting() const noexcept {
  return impl_->scratchTaskQueueBytesForTesting();
}
LightService::MemoryBreakdown
LightService::memoryBreakdownForTesting() const {
  return impl_->memoryBreakdownForTesting();
}
void LightService::resetMeasurementStats() { impl_->resetMeasurementStats(); }
std::string LightService::workerError() const { return impl_->workerError(); }
bool LightService::waitIdleForTesting() { return impl_->waitIdleForTesting(); }
bool LightService::waitWorkerSleepingForTesting() {
  return impl_->waitWorkerSleepingForTesting();
}
void LightService::pauseForTesting() { impl_->pauseForTesting(); }
void LightService::resumeForTesting() { impl_->resumeForTesting(); }
bool LightService::processChunkBatchForTesting(int chunkX, int chunkZ) {
  return impl_->processChunkBatchForTesting(chunkX, chunkZ);
}
void LightService::close() { impl_->close(); }

} // namespace tuff
