#pragma once
// 受管区块生命周期编排器（WorldChunkManager）：负责加载票驱动的异步加载/淘汰、
// 增量脏追踪与非阻塞异步自动保存、tick 就绪状态判定以及跨区块实体迁移交接。
// 存在原因：在不破坏 World 原有离线 loadChunk/unloadChunk 行为的前提下，
// 为在线服务端提供接近原版 ServerChunkCache/ChunkMap 的驻留与安全持久化协调层。

#include "tuff/world/level/chunk_lifecycle.hpp"
#include "tuff/world/level/world.hpp"
#include "tuff/world/level/tickets.hpp"

#include <atomic>
#include <chrono>
#include <deque>
#include <functional>
#include <cstdint>
#include <filesystem>
#include <map>
#include <limits>
#include <memory>
#include <optional>
#include <set>
#include <span>
#include <string>
#include <utility>
#include <vector>

namespace tuff {

namespace worldgen {
class ChunkGenerator;
class WorldGenScheduler;
} // namespace worldgen

// 在线世界生成统计：区分“驻留需求”（加载等级 <= FULL，生成后安装进 World）与
// “缓冲需求”（等级 34..44，只推进到对应 ChunkStatus 并留在生成缓存中）。
struct ChunkGenerationStats {
  std::size_t requested = 0;
  std::size_t completed = 0;
  std::size_t failed = 0;
  std::size_t bufferRequests = 0;
  std::size_t bufferCompleted = 0;
  std::size_t cachedChunks = 0;
  std::size_t evicted = 0;
  std::size_t dispatched = 0;
  std::size_t cancelled = 0;
};

// 单个受管区块的聚合观测视图，汇总生命周期状态、光照状态、保存阻塞原因与错误文本。
struct ManagedChunkInfo {
  ChunkLifecycleStatus lifecycle;
  std::optional<LightService::ChunkStatus> light;
  std::string blocker;
  std::string error;
};

// 关服排空时未能成功保存的区块诊断信息，供上层决定告警或人工介入。
struct ChunkShutdownIssue {
  ChunkTicketPos position;
  ChunkResidencyState state = ChunkResidencyState::Absent;
  std::uint64_t dirtyVersion = 0;
  std::uint64_t savedDirtyVersion = 0;
  std::string error;
};

// 显式 close() 的汇总结果，区分正常排空与未落盘区块列表。
struct ChunkShutdownResult {
  bool complete = false;
  bool workerStopped = false;
  std::vector<ChunkTicketPos> savedChunks;
  std::vector<ChunkShutdownIssue> unsavedChunks;
  std::string fatalError;
};

// 在线保存与卸载配置：默认不设人为低限额（不限制每刻检查/提交/在途保存数量与时间预算），
// 让无需求淘汰与落盘全速推进避免内存积压；单测仍可通过 `setAutosaveLimitsForTest` 注入显式限额。
// 保存成功的常驻区块进入原版 10 秒冷却期；失败请求则在退避后重新尝试其保留补丁。
struct AutosaveLimits {
  std::size_t maxCandidateChecks = std::numeric_limits<std::size_t>::max();
  std::size_t maxSubmissions = std::numeric_limits<std::size_t>::max();
  // 有界在途写盘窗口：保持多线程 I/O 与批量 WAL 满载，同时防止大批玩家同刻离线时
  // 瞬间将数千块地形/光照快照全堆进队列造成 HWM 尖峰。
  std::size_t maxInFlightSaves = 512;
  std::chrono::milliseconds candidateTimeBudget{0};
  std::chrono::milliseconds cooldown{10000};
  // 已失去加载需求的待卸载区块不再套用常驻 10 秒冷却（默认 0ms 立即落盘），
  // 避免卸载在途期间被光照/计划刻再次标脏后白白空等 10 秒。
  std::chrono::milliseconds noDemandCooldown{0};
  std::chrono::milliseconds failureBackoff{1000};
};

// 记录最近一次在线自动保存与单次 pump() 的调度统计，便于测试与背压观测。
struct AutosaveStats {
  std::size_t candidateChecks = 0;
  std::size_t submissions = 0;
  std::size_t inFlight = 0;
  std::size_t queued = 0;
};

struct PumpSaveStats {
  std::size_t candidateChecks = 0;
  std::size_t submissions = 0;
  std::size_t inFlight = 0;
};

enum class EntityChunkDataStatus {
  Empty,
  NonEmpty,
  Unsupported,
  Error,
  Unavailable,
};


// 描述区块当前的 tick 就绪度：区分加载等级、模拟等级以及方块刻/实体刻放行条件，
// 确保尚未加载完实体数据或等级不足的区块不会提前推进计划刻或实体。
struct ChunkTickReadiness {
  int loadingLevel = ticket_levels::NoTicketSource;
  int simulationLevel = ticket_levels::SimulationTrackerMax;
  // Matches 26.1 ChunkHolder.updateFutures + ChunkMap.prepareTickingChunk:
  // loadingLevel <= BlockTickingLevel (32) with a full 3x3 neighbor ring,
  // independent of simulationLevel and entityDataReady.
  bool blockTickPrepared = false;
  bool blockTicking = false;
  bool entityTicking = false;
  bool randomTicking = false;
  bool entityDataReady = false;
  std::string limitation;
};

// 可选接入的 T-4b-1 生命周期管理器；未构造此对象时，World 仍保持原有离线
// loadChunk/unloadChunk 行为。
//
// 当前受支持的 FULL 区块可携带地形、方块/流体计划刻、完整方块实体（移动活塞、
// 容器、比较器及无损保留的未知方块实体）以及当前支持的实体类型。物品跨区块
// 移动通过按 UUID 维护的紧凑交接账本协调，确保目标区块持久化落盘确认后，才会
// 清理旧源区块的实体列表。
class WorldChunkManager {
public:
  using EntityUuid = std::array<std::int32_t, 4>;
  static constexpr std::size_t compactEditBytes =
      sizeof(terrain::CompactBlockEdit);
  // 可选的第 7 个参数挂载 26.1 世界生成器：磁盘缺失区块不再以 Missing 结束，
  // 而是由专用生成线程按加载票等级生成，FULL 生成后经普通 install 路径进入 World 并落盘。
  WorldChunkManager(World &world, std::filesystem::path regionDirectory,
                    int viewDistance = 3, int simulationDistance = 10,
                    EntityChunkDataProbe entityProbe = {},
                    std::shared_ptr<RawEntityStore> entityStore = {},
                    std::shared_ptr<worldgen::ChunkGenerator> generator = {},
                    std::shared_ptr<RawChunkStore> poiStore = nullptr);
  WorldChunkManager(World &world, std::shared_ptr<RawChunkStore> store,
                    int viewDistance = 3, int simulationDistance = 10,
                    EntityChunkDataProbe entityProbe = {},
                    std::shared_ptr<RawEntityStore> entityStore = {},
                    std::shared_ptr<worldgen::ChunkGenerator> generator = {},
                    std::shared_ptr<RawChunkStore> poiStore = nullptr);
  ~WorldChunkManager() noexcept;

  WorldChunkManager(const WorldChunkManager &) = delete;
  WorldChunkManager &operator=(const WorldChunkManager &) = delete;

  TicketSourceManager &ticketSources() { return tickets_; }
  const TicketSourceManager &ticketSources() const { return tickets_; }

  // 各类加载票来源更新接口：同步修改 TicketSourceManager 并将等级差异转发至生命周期控制器。
  TicketSourceUpdate setPlayer(PlayerTicketId id, bool present,
                               ChunkTicketPos center, bool spectator = false);
  TicketSourceUpdate addPlayer(PlayerTicketId id, ChunkTicketPos center,
                               bool spectator = false);
  TicketSourceUpdate movePlayer(PlayerTicketId id, ChunkTicketPos center,
                                bool spectator = false);
  TicketSourceUpdate removePlayer(PlayerTicketId id);
  TicketSourceUpdate setViewDistance(int distance);
  TicketSourceUpdate setSimulationDistance(int distance);
  TicketSystemUpdate setForced(const ChunkTicketPos &position, bool forced);
  TicketSystemUpdate addPortalTicket(const ChunkTicketPos &position,
                                     int radius = 3);
  TicketSystemUpdate addEnderPearlTicket(const ChunkTicketPos &position,
                                          int radius = 2);
  TicketSystemUpdate addDragonTicket(const ChunkTicketPos &position,
                                     int radius = 9);
  TicketSystemUpdate removeDragonTicket(const ChunkTicketPos &position,
                                        int radius = 9);
  // 启动阶段批量恢复：按精确的票据标识与剩余刻数安装所有校验通过的持久化加载票，
  // 并将加载等级变化转发给生命周期控制器。
  TicketSystemUpdate restorePersistentTickets(
      std::span<const std::pair<ChunkTicketPos, Ticket>> tickets);

  void applyTicketUpdate(const TicketSystemUpdate &update);
  // 同步加载指定区块列表（例如传送门搜索/生成目标区）；allowGenerate 为 false 时
  // 仅从磁盘加载既有区块（带 POI），缺失区块保持未加载以避免误触发大规模世界生成。
  void ensureChunksLoadedSync(std::span<const ChunkTicketPos> positions,
                              bool allowGenerate = false);
  // 排空一批已完成的加载/保存任务，推送光照发布通知，并启动待处理的脏块保存或
  // 已释放区块的淘汰。此方法绝不阻塞等待 I/O。
  void pump();
  // 推进一个真实服务端游戏刻。加载票超时衰减仅在此处发生，对齐原版 ServerChunkCache
  // 的 runsNormally/tickChunks 条件；pump() 永不老化加载票。
  void serverTick(bool tickChunks = true, bool runsNormally = true);

  // 通过 World 进行的所有写入仍正常工作。管理器会观察成功的 World::setBlock/rawSetBlock
  // 修改（包含嵌套写入），并仅记录落入受管区块中的变更。
  // 主线程受管区块回调：install 与 evict 均在对应的 World 驻留状态变更之后触发，
  // 两者均不执行磁盘 I/O。
  std::function<void(const ChunkTicketPos &)> managedChunkInstalled;
  std::function<void(const ChunkTicketPos &)> managedChunkRemoved;
  std::vector<std::pair<int, int>> managedChunks() const;
  const AutosaveStats &lastAutosaveStats() const { return autosaveStats_; }
  const PumpSaveStats &lastPumpSaveStatsForTest() const {
    return pumpSaveStats_;
  }
  std::uint64_t tickTimeEntriesVisitedForTest() const {
    return tickTimeEntriesVisited_;
  }
  std::size_t pendingEditEntriesForTest(
      const ChunkTicketPos &position) const {
    const auto found = managed_.find(position);
    return found == managed_.end() ? 0 : found->second.pendingEdits.size();
  }
  std::size_t pendingEditPayloadBytesForTest(
      const ChunkTicketPos &position) const {
    return pendingEditEntriesForTest(position) * compactEditBytes;
  }
  std::size_t retainedPatchEntriesForTest(
      const ChunkTicketPos &position) const {
    const auto found = managed_.find(position);
    return found != managed_.end() && found->second.retainedPatch
               ? found->second.retainedPatch->size()
               : 0;
  }
  std::size_t retainedPatchPayloadBytesForTest(
      const ChunkTicketPos &position) const {
    return retainedPatchEntriesForTest(position) * compactEditBytes;
  }
  std::size_t inFlightPatchEntriesForTest(
      const ChunkTicketPos &position) const {
    const auto found = managed_.find(position);
    return found != managed_.end() && found->second.inFlightPatch
               ? found->second.inFlightPatch->size()
               : 0;
  }
  void setAutosaveLimitsForTest(AutosaveLimits limits) {
    autosaveLimits_ = std::move(limits);
  }
  bool setBlock(Pos pos, BlockState state, int flags = 3, int limit = 512);
  void rawSetBlock(Pos pos, BlockState state);
  // 手动重新排入保存失败的受管区块，尝试恢复落盘。
  bool retrySave(const ChunkTicketPos &position);
  std::optional<ManagedChunkInfo>
  managedStatus(const ChunkTicketPos &position) const;
  ChunkTickReadiness tickReadiness(const ChunkTicketPos &position) const;
  bool isManaged(const ChunkTicketPos &position) const;
  std::optional<ChunkLifecycleStatus>
  lifecycleStatus(const ChunkTicketPos &position) const;
  // 世界生成是否挂载、累计统计与当前生成缓存大小（测试与诊断用）。
  bool chunkGenerationEnabled() const { return generator_ != nullptr; }
  worldgen::ChunkGenerator *generator() const noexcept {
    return generator_.get();
  }
  ChunkGenerationStats generationStats() const;
  bool hasFailedGenerationWrites() const;
  std::vector<AsyncChunkWriteFailure> failedGenerationWrites() const;
  std::size_t retryFailedGenerationWrites();
  // 生成缓存回收：向流式调度器发起异步裁剪请求，主线程不阻塞等待。
  void requestGenerationCacheTrimForTest();
  // 并行生成线程数；0 = 自动（hardware_concurrency/2 夹在 1..8）。
  void setGenerationThreads(int threads) noexcept {
    generationThreads_.store(threads, std::memory_order_relaxed);
  }
  void setGenerationThreadsForTest(int threads) {
    setGenerationThreads(threads);
  }
  void setSaveOnlyOnUnload(bool enabled) noexcept {
    saveOnlyOnUnload_ = enabled;
  }
  bool saveOnlyOnUnload() const noexcept { return saveOnlyOnUnload_; }
  void setAutoSaveEnabled(bool enabled) noexcept { autoSaveEnabled_ = enabled; }
  bool autoSaveEnabled() const noexcept { return autoSaveEnabled_; }
  // 显式强制保存全部脏受管区块及脱载脏 POI（对齐 26.1 ChunkMap.saveAllChunks，
  // 不受 autoSaveEnabled_ / saveOnlyOnUnload_ / 冷却期限制；flush=true 时等待落盘并 syncAll）。
  std::size_t saveAllDirtyChunks(bool flush = false);

  // 显式关服流程可等待已接收的 I/O 完成。会先拒绝新需求与迟到的加载安装，随后
  // 保存所有脏的受管区块（包括仍持有加载票的区块）。存在保存失败或阻塞的区块会
  // 保持驻留并在 unsavedChunks 中返回。常规 pump() 仍保持非阻塞。
  ChunkShutdownResult close();
  const ChunkShutdownResult &lastShutdownResult() const {
    return lastShutdownResult_;
  }
  // 测试可见的所有权检查：每次读取的实体元数据在失败、过期或完成后必须归零；
  // 就绪度缓存也仅限于当前驻留的受管中心区块，而非保留所有历史访问过的邻居记录。
  std::size_t entityReadMetadataCountForTest() const;
  std::size_t readinessCacheSizeForTest() const { return readiness_.size(); }
  std::size_t entityPositionLedgerSizeForTest() const {
    return entityLastPositions_.size();
  }
  std::size_t lifecycleCoordinateCountForTest() const {
    return managed_.size();
  }
  ChunkLifecycleController::MemoryBreakdown
  lifecycleMemoryBreakdownForTest() const;
  bool accepting() const {
    return !closing_.load(std::memory_order_acquire) &&
           !closed_.load(std::memory_order_acquire);
  }

private:
  struct SaveCandidate {
    ChunkTicketPos position;
    std::uint64_t epoch = 0;
  };

  // 单个驻留受管区块的增量修改与保存状态机。
  // 存在原因：通过 epoch、dirtyVersion、pendingEdits 与 retainedPatch 将主线程模拟修改
  // 与后台 I/O 快照解耦，避免保存期间的新写入丢失或阻塞主线程。
  struct ManagedChunk {
    std::uint64_t epoch = 0;
    std::uint64_t dirtyVersion = 0;
    std::uint64_t inFlightVersion = 0;
    std::uint64_t failedVersion = 0;
    std::uint64_t terrainDirtyVersion = 0;
    std::uint64_t savedTerrainVersion = 0;
    std::uint64_t inFlightTerrainVersion = 0;
    bool poiSlotPresent = false;
    bool poiDirty = false;
    std::uint64_t poiDirtyRevision = 0;
    std::uint64_t inFlightPoiVersion = 0;
    std::uint64_t inFlightPoiRevision = 0;
    std::int64_t lastObservedGameTime = 0;
    std::int64_t transientEventRetryTime = 0;
    bool transientEventRetryScheduled = false;
    bool entityDataReady = false;
    bool entitySlotPresent = false;
    std::string entityDataDetail;
    // 压缩的 sectionY/localIndex 键 -> 进程内稳定的 BlockState ID。
    std::map<std::uint32_t, BlockState::Id> pendingEdits;
    ChunkLifecycleController::ChunkEditPatch retainedPatch;
    ChunkLifecycleController::ChunkEditPatch inFlightPatch;
    std::chrono::steady_clock::time_point nextSaveAttempt{};
    bool cooldownScheduled = false;
    bool dynamicBlocked = false;
    phmap::flat_hash_set<int> writableSections;
    std::string blocker;
    bool initialLightComplete = false;
    bool initialLightBaselineRecorded = false;
    bool needsLightSave = false;
    bool generated = false;
    bool directEncode = false;
    bool hadPostProcessing = false;
    std::uint64_t savedBlockLightRevision = 0;
    std::uint64_t savedSkyLightRevision = 0;
  };

  // 回调绑定与世界驻留安装/淘汰（在加载安装和卸载阶段协调 World 与控制器状态）。
  void initializeCallbacks();
  void installWorldCallbacks();
  void detachWorldCallbacks();
  bool installLoaded(LifecycleLoadedChunk &&loaded);
  bool evictLoaded(const ChunkTicketPos &position, std::uint64_t epoch);
  void recordBlockMutation(Pos pos, const BlockState &oldState,
                           const BlockState &newState);
  void recordTickMutation(Pos pos);
  void recordPistonMutation(Pos pos);
  void recordBlockEntityMutation(Pos pos);
  void recordPoiMutation(int chunkX, int chunkZ);
  void recordLightPublished(int chunkX, int chunkZ);
  void processLightSaveCompletions();
  void finishInFlightSave(const ChunkTicketPos &position, ManagedChunk &chunk,
                          bool succeeded);

  // 对齐原版 26.1 PersistentEntitySectionManager：仅按实体位置变更标脏涉及区块，
  // 不做跨区块保存顺序阻塞，各区块独立快照并在卸载/关服时统一 flush。
  void recordEntityMutation(
      Vec3 oldPosition, Vec3 newPosition,
      const EntityUuid &uuid, bool removed);
  // 异步保存队列调度、冷却退避与阻塞检测（区分可重试瞬态阻塞与永久持久化阻塞）。
  void observeTickTime();
  void processSaveCompletions();
  void processDemandSaveCandidates(std::size_t maxEntries);
  void processEvictionRetries(std::size_t maxEntries);
  bool processAutosaveCandidate(const ChunkTicketPos &position,
                                std::chrono::steady_clock::time_point now);
  void processAutosaveBudget();
  void processNoDemandSaveBudget(std::size_t maxEntries);
  void enqueueDynamicRetry(const ChunkTicketPos &position);
  void reclassifyDynamicRetry(const ChunkTicketPos &position);
  void reclassifyCooldown(const ChunkTicketPos &position);
  void enqueueDemandSaveCandidate(const ChunkTicketPos &position);
  void enqueueEvictionRetry(const ChunkTicketPos &position);
  void enqueueAutosaveCandidate(const ChunkTicketPos &position);
  void deferSaveCandidate(const ChunkTicketPos &position,
                          std::chrono::milliseconds delay);
  void noteDynamicBlocker(const ChunkTicketPos &position,
                          std::string reason);
  bool scheduleSave(const ChunkTicketPos &position, ManagedChunk &chunk,
                    bool forceRetry);
  bool persistenceBlocker(const ChunkTicketPos &position,
                          std::string &reason) const;
  bool transientUnloadBlocker(const ChunkTicketPos &position,
                              std::string &reason) const;
  // 根据加载等级、模拟等级与实体数据就绪状态重算并缓存邻居范围的 tick 就绪度。
  ChunkTickReadiness computeReadiness(const ChunkTicketPos &position) const;
  void refreshReadinessAround(const ChunkTicketPos &position);
  void refreshReadinessForChanges(std::span<const ChunkLevelChange> loading,
                                  std::span<const ChunkLevelChange> simulation);
  // 对齐 26.1 ChunkMap.prepareTickingChunk：区块首次进入 block-ticking（neighbors Full）时
  // 顺序执行 LevelChunk.postProcessGeneration 与 ServerLevel.startTickingChunk（解包相对延迟计划刻）。
  void prepareTickingChunk(const ChunkTicketPos &position);
  void postProcessChunkGeneration(const ChunkTicketPos &position,
                                  World::Chunk &worldChunk,
                                  ManagedChunk &managed);
  void startTickingChunk(const ChunkTicketPos &position,
                         World::Chunk &worldChunk, ManagedChunk &managed);
  void flushOffTerrainPois();

  // 在线世界生成：主线程非阻塞向 WorldGenScheduler 提交/取消需求与优先中心，
  // 并在 pump() 阶段排空完成结果后经 ChunkLifecycleController 安装。
  worldgen::WorldGenScheduler *ensureWorldGenScheduler();
  void stopGenerationThread();
  bool requestChunkGeneration(const ChunkTicketPos &position,
                              std::uint64_t epoch, int loadingLevel);
  void requestBufferGeneration(const ChunkTicketPos &position,
                               int loadingLevel);
  void cancelGeneration(const ChunkTicketPos &position,
                        bool cancelResidency = false);
  void processCompletedGeneration();
  void publishGenerationKeepCenters();

  // 在未单独提供 RawEntityStore 时，于地形读盘阶段同步探查实体区块可读性的包装存储。
  class EntityReadStore;
  World &world_;
  TicketSourceManager tickets_;
  std::shared_ptr<RawChunkStore> terrainStore_;
  std::shared_ptr<RawEntityStore> entityStore_;
  std::shared_ptr<RawChunkStore> poiStore_;
  std::unique_ptr<ChunkLifecycleController> controller_;
  phmap::flat_hash_map<ChunkTicketPos, ManagedChunk, ChunkTicketPosHash>
      managed_;
  phmap::flat_hash_map<ChunkTicketPos, ChunkTickReadiness, ChunkTicketPosHash>
      readiness_;
  phmap::flat_hash_map<ChunkTicketPos, std::string, ChunkTicketPosHash> errors_;
  std::deque<SaveCandidate> autosaveCandidates_;
  phmap::flat_hash_set<ChunkTicketPos, ChunkTicketPosHash> autosaveQueued_;
  std::deque<SaveCandidate> demandSaveCandidates_;
  phmap::flat_hash_set<ChunkTicketPos, ChunkTicketPosHash> demandSaveQueued_;
  std::deque<SaveCandidate> evictionRetries_;
  phmap::flat_hash_set<ChunkTicketPos, ChunkTicketPosHash> evictionRetryQueued_;
  phmap::flat_hash_set<ChunkTicketPos, ChunkTicketPosHash> savingInFlight_;
  std::deque<SaveCandidate> heldDynamicRetries_;
  phmap::flat_hash_set<ChunkTicketPos, ChunkTicketPosHash> heldDynamicQueued_;
  std::deque<SaveCandidate> noDemandDynamicRetries_;
  phmap::flat_hash_set<ChunkTicketPos, ChunkTicketPosHash>
      noDemandDynamicQueued_;
  phmap::flat_hash_set<ChunkTicketPos, ChunkTicketPosHash> pendingLightSave_;
  phmap::flat_hash_set<ChunkTicketPos, ChunkTicketPosHash>
      lightNotificationQueue_;
  phmap::flat_hash_set<ChunkTicketPos, ChunkTicketPosHash> tickTimeSensitive_;
  phmap::flat_hash_map<EntityUuid, Vec3, EntityUuidHash> entityLastPositions_;
  std::set<std::pair<std::chrono::steady_clock::time_point,
                     ChunkTicketPos>>
      heldSaveCooldowns_;
  std::set<std::pair<std::chrono::steady_clock::time_point,
                     ChunkTicketPos>>
      noDemandSaveCooldowns_;
  AutosaveLimits autosaveLimits_;
  AutosaveStats autosaveStats_;
  PumpSaveStats pumpSaveStats_;
  bool preferHeldDynamic_ = false;
  std::int64_t lastObservedTickTime_ =
      std::numeric_limits<std::int64_t>::min();
  std::uint64_t tickTimeEntriesVisited_ = 0;
  std::atomic<bool> closing_{false};
  std::atomic<bool> closed_{false};
  ChunkShutdownResult lastShutdownResult_;

  // ---- 世界生成（统一由 World::chunkMap() 持有调度器与 ChunkHolder）----
  std::shared_ptr<worldgen::ChunkGenerator> generator_;
  std::shared_ptr<RawChunkStore> generationStore_;
  std::vector<ChunkTicketPos> lastKeepCenters_;
  int lastKeepRadius_ = 15;
  bool keepCentersSyncedWithScheduler_ = false;
  std::atomic<int> generationThreads_{0};
  bool saveOnlyOnUnload_ = false;
  bool autoSaveEnabled_ = true;
  bool unpackingSavedTicks_ = false;
  phmap::flat_hash_set<ChunkTicketPos, ChunkTicketPosHash> dirtyOffTerrainPois_;
  ChunkGenerationStats lastGenerationStats_;
  phmap::flat_hash_set<PlayerTicketId> ignoredSpectators_;
};

} // namespace tuff
