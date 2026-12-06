#include "tuff/world/level/world_chunk_manager.hpp"
#include "tuff/world/chunk/atomic_journal.hpp"
#include "tuff/world/entity/entity.hpp"
#include "tuff/world/fluid/fluid.hpp"
#include "tuff/world/block/entity/piston.hpp"
#include "tuff/world/levelgen/chunk_generator.hpp"
#include "tuff/world/levelgen/worldgen_scheduler.hpp"
#include "tuff/world/level/world_observers.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <iostream>
#include <stdexcept>
#include <thread>
#include <utility>

namespace tuff {
namespace {

ChunkGenerationStats
readSchedulerStats(const worldgen::WorldGenScheduler &scheduler) {
  ChunkGenerationStats stats;
  const worldgen::StreamingDemandStats s = scheduler.streamingStats();
  stats.requested = s.requested;
  stats.completed = s.completed;
  stats.failed = s.failed;
  stats.bufferRequests = s.bufferRequests;
  stats.bufferCompleted = s.bufferCompleted;
  stats.cachedChunks = scheduler.heldChunkCount();
  stats.evicted = s.evicted;
  stats.dispatched = s.dispatched;
  stats.cancelled = s.cancelled;
  return stats;
}

} // namespace
class WorldChunkManager::EntityReadStore final : public RawChunkStore {
public:
  EntityReadStore(std::shared_ptr<RawChunkStore> inner,
                  EntityChunkDataProbe entityProbe)
      : inner_(std::move(inner)), entityProbe_(std::move(entityProbe)) {}

  StoreReadResult readChunk(const ChunkTicketPos &position) override {
    StoreReadResult raw = inner_->readChunk(position);
    if (raw.status == StoreReadStatus::Found) {
      try {
        raw.entityData = entityProbe_(position);
      } catch (const std::exception &error) {
        raw.entityData = EntityChunkDataResult{
            EntityChunkDataResult::Status::Error, error.what()};
      }
    }
    return raw;
  }

  StoreWriteResult writeChunk(const ChunkTicketPos &position,
                              std::span<const std::uint8_t> nbt,
                              int timestampSeconds) override {
    return inner_->writeChunk(position, nbt, timestampSeconds);
  }
  void writeChunkAsync(const ChunkTicketPos &position,
                       std::vector<std::uint8_t> nbt,
                       int timestampSeconds) override {
    inner_->writeChunkAsync(position, std::move(nbt), timestampSeconds);
  }
  bool flushPending() override { return inner_->flushPending(); }
  bool hasFailedWrites() const override { return inner_->hasFailedWrites(); }
  std::vector<AsyncChunkWriteFailure> failedWrites() const override {
    return inner_->failedWrites();
  }
  std::size_t retryFailed() override { return inner_->retryFailed(); }
  bool syncAll(std::string *errorOut = nullptr) override {
    return inner_->syncAll(errorOut);
  }

private:
  std::shared_ptr<RawChunkStore> inner_;
  EntityChunkDataProbe entityProbe_;
};

WorldChunkManager::WorldChunkManager(
    World &world, std::filesystem::path regionDirectory, int viewDistance,
    int simulationDistance, EntityChunkDataProbe entityProbe,
    std::shared_ptr<RawEntityStore> entityStore,
    std::shared_ptr<worldgen::ChunkGenerator> generator,
    std::shared_ptr<RawChunkStore> poiStore)
    : world_(world), tickets_(viewDistance, simulationDistance) {
  initializeCallbacks();
  const std::filesystem::path journalWorldDir = regionDirectory.parent_path();
  const std::filesystem::path regionSubDir =
      regionDirectory.filename().empty() ? std::filesystem::path("region")
                                         : regionDirectory.filename();
  if (!journalWorldDir.empty())
    (void)AtomicJournal::recover(journalWorldDir);
  const std::filesystem::path entityDirectory = journalWorldDir / "entities";
  const std::filesystem::path poiDirectory = journalWorldDir / "poi";
  const bool defaultEntityStore = !entityStore;
  const bool defaultPoiStore = !poiStore;
  // I/O worker 与世界生成线程共享同一个串行化 store，避免并发改写 region 头部。
  generationStore_ = std::make_shared<SerializedChunkStore>(
      std::make_shared<RegionFileStore>(std::move(regionDirectory)));
  terrainStore_ = generationStore_;
  entityStore_ = std::move(entityStore);
  if (!entityStore_)
    entityStore_ = std::make_shared<RegionEntityStore>(entityDirectory);
  poiStore_ = std::move(poiStore);
  if (!poiStore_)
    poiStore_ = std::make_shared<RegionFileStore>(poiDirectory);
  (void)entityProbe;
  generator_ = std::move(generator);
  const int minPoiSecY = world_.pois().minSectionY();
  const int maxPoiSecY = minPoiSecY + world_.pois().sectionCount() - 1;
  (void)regionSubDir;
  (void)defaultEntityStore;
  (void)defaultPoiStore;
  // 启动阶段已通过 AtomicJournal::recover 完成崩溃日志回放；运行期区块写盘默认走
  // 多线程 RegionFileCache 并发直写（单块写时复制扇区安全）并在 close() 统一 syncAll()，
  // 避免所有 I/O 线程在 journalWorldMutex 与逐批 fsync 上串行排队。
  controller_ = std::make_unique<ChunkLifecycleController>(
      terrainStore_,
      ChunkResidentCallbacks{
          [this](LifecycleLoadedChunk &&loaded) {
            return installLoaded(std::move(loaded));
          },
          [this](const ChunkTicketPos &position, std::uint64_t epoch) {
            return evictLoaded(position, epoch);
          },
          [this](const ChunkTicketPos &position, std::uint64_t epoch,
                 int loadingLevel) {
            return requestChunkGeneration(position, epoch, loadingLevel);
          },
      },
      entityStore_, poiStore_, minPoiSecY, maxPoiSecY, std::nullopt);
  installWorldCallbacks();
}

WorldChunkManager::WorldChunkManager(
    World &world, std::shared_ptr<RawChunkStore> store, int viewDistance,
    int simulationDistance, EntityChunkDataProbe entityProbe,
    std::shared_ptr<RawEntityStore> entityStore,
    std::shared_ptr<worldgen::ChunkGenerator> generator,
    std::shared_ptr<RawChunkStore> poiStore)
    : world_(world), tickets_(viewDistance, simulationDistance) {
  initializeCallbacks();
  entityStore_ = std::move(entityStore);
  poiStore_ = std::move(poiStore);
  generator_ = std::move(generator);
  generationStore_ = std::make_shared<SerializedChunkStore>(std::move(store));
  if (entityStore_) {
    terrainStore_ = generationStore_;
  } else {
    EntityChunkDataProbe resolvedProbe;
    if (entityProbe) {
      resolvedProbe = std::move(entityProbe);
    } else {
      resolvedProbe = [](const ChunkTicketPos &) {
        return EntityChunkDataResult{
            EntityChunkDataResult::Status::Unavailable,
            "injected store has no entity-region readiness probe"};
      };
    }
    terrainStore_ = std::make_shared<EntityReadStore>(
        generationStore_, std::move(resolvedProbe));
  }
  const int minPoiSecY = world_.pois().minSectionY();
  const int maxPoiSecY = minPoiSecY + world_.pois().sectionCount() - 1;
  controller_ = std::make_unique<ChunkLifecycleController>(
      terrainStore_,
      ChunkResidentCallbacks{
          [this](LifecycleLoadedChunk &&loaded) {
            return installLoaded(std::move(loaded));
          },
          [this](const ChunkTicketPos &position, std::uint64_t epoch) {
            return evictLoaded(position, epoch);
          },
          [this](const ChunkTicketPos &position, std::uint64_t epoch,
                 int loadingLevel) {
            return requestChunkGeneration(position, epoch, loadingLevel);
          },
      },
      entityStore_, poiStore_, minPoiSecY, maxPoiSecY);
  installWorldCallbacks();
}

WorldChunkManager::~WorldChunkManager() noexcept {
  try {
    (void)close();
  } catch (...) {
    // Explicit close() is the inspectable path. Destruction remains noexcept.
  }
  stopGenerationThread();
}

void WorldChunkManager::installWorldCallbacks() {
  world_.observers().managedBlockMutationObserver =
      [this](Pos pos, const BlockState &oldState,
             const BlockState &newState) {
        recordBlockMutation(pos, oldState, newState);
      };
  world_.observers().tickMutationObserver = [this](Pos pos) { recordTickMutation(pos); };
  world_.observers().pistonEntityMutationObserver =
      [this](Pos pos) { recordPistonMutation(pos); };
  world_.observers().blockEntityMutationObserver =
      [this](Pos pos) { recordBlockEntityMutation(pos); };
  world_.observers().managedEntityMutationObserver =
      [this](Vec3 oldPosition, Vec3 newPosition,
             const std::array<std::int32_t, 4> &uuid, bool removed) {
        recordEntityMutation(oldPosition, newPosition, uuid, removed);
      };
  world_.observers().blockTickPositionReady = [this](Pos pos) {
    const ChunkTicketPos key{pos.x >> 4, pos.z >> 4};
    auto found = readiness_.find(key);
    return found != readiness_.end() && found->second.blockTicking;
  };
  world_.observers().entityTickPositionReady = [this](Pos pos) {
    const ChunkTicketPos key{pos.x >> 4, pos.z >> 4};
    auto found = readiness_.find(key);
    return found != readiness_.end() && found->second.entityTicking;
  };
  world_.observers().managedLightPublishedObserver = [this](int chunkX, int chunkZ) {
    recordLightPublished(chunkX, chunkZ);
  };
  world_.observers().enderPearlTicketObserver = [this](int chunkX, int chunkZ) {
    addEnderPearlTicket({chunkX, chunkZ}, 2);
    return ticket_types::EnderPearl.timeout;
  };
  world_.observers().dragonTicketObserver =
      [this](bool active, ChunkTicketPos center, int radius) {
        if (active)
          (void)addDragonTicket(center, radius);
        else
          (void)removeDragonTicket(center, radius);
      };
  world_.observers().hasActiveTickets = [this]() {
    return tickets_.tickets().storage().shouldKeepDimensionActive();
  };
  world_.pois().setDirtyObserver([this](int chunkX, int chunkZ) {
    recordPoiMutation(chunkX, chunkZ);
  });
}

void WorldChunkManager::detachWorldCallbacks() {
  world_.observers().managedBlockMutationObserver = {};
  world_.observers().tickMutationObserver = {};
  world_.observers().pistonEntityMutationObserver = {};
  world_.observers().blockEntityMutationObserver = {};
  world_.observers().managedEntityMutationObserver = {};
  world_.observers().blockTickPositionReady = {};
  world_.observers().entityTickPositionReady = {};
  world_.observers().managedLightPublishedObserver = {};
  world_.observers().enderPearlTicketObserver = {};
  world_.observers().dragonTicketObserver = {};
  world_.observers().hasActiveTickets = {};
  world_.pois().setDirtyObserver({});
}

void WorldChunkManager::initializeCallbacks() {
  if (world_.observers().managedBlockMutationObserver || world_.observers().tickMutationObserver ||
      world_.observers().pistonEntityMutationObserver ||
      world_.observers().blockEntityMutationObserver ||
      world_.observers().managedEntityMutationObserver || world_.observers().blockTickPositionReady ||
      world_.observers().entityTickPositionReady || world_.observers().managedLightPublishedObserver)
    throw std::logic_error("World already has a managed chunk owner");
}

TicketSourceUpdate WorldChunkManager::setPlayer(PlayerTicketId id, bool present,
                                                ChunkTicketPos center,
                                                bool spectator) {
  if (!accepting())
    return {};
  const bool ignored = spectator && !world_.rules.spectatorsGenerateChunks;
  if (!present || ignored) {
    if (present && ignored)
      ignoredSpectators_.insert(id);
    else
      ignoredSpectators_.erase(id);
    TicketSourceUpdate update = tickets_.removePlayer(id);
    applyTicketUpdate(update.tickets);
    return update;
  }
  ignoredSpectators_.erase(id);
  TicketSourceUpdate update = tickets_.setPlayer(id, true, center);
  applyTicketUpdate(update.tickets);
  return update;
}

TicketSourceUpdate WorldChunkManager::addPlayer(PlayerTicketId id,
                                                ChunkTicketPos center,
                                                bool spectator) {
  if (!accepting())
    return {};
  if (spectator && !world_.rules.spectatorsGenerateChunks) {
    ignoredSpectators_.insert(id);
    TicketSourceUpdate update = tickets_.removePlayer(id);
    applyTicketUpdate(update.tickets);
    return update;
  }
  ignoredSpectators_.erase(id);
  TicketSourceUpdate update = tickets_.addPlayer(id, center);
  applyTicketUpdate(update.tickets);
  return update;
}

TicketSourceUpdate WorldChunkManager::movePlayer(PlayerTicketId id,
                                                 ChunkTicketPos center,
                                                 bool spectator) {
  if (!accepting())
    return {};
  if (spectator && !world_.rules.spectatorsGenerateChunks) {
    ignoredSpectators_.insert(id);
    TicketSourceUpdate update = tickets_.removePlayer(id);
    applyTicketUpdate(update.tickets);
    return update;
  }
  if (ignoredSpectators_.erase(id) > 0) {
    TicketSourceUpdate update = tickets_.addPlayer(id, center);
    applyTicketUpdate(update.tickets);
    return update;
  }
  TicketSourceUpdate update = tickets_.movePlayer(id, center);
  applyTicketUpdate(update.tickets);
  return update;
}

TicketSourceUpdate
WorldChunkManager::removePlayer(PlayerTicketId id) {
  if (!accepting())
    return {};
  ignoredSpectators_.erase(id);
  TicketSourceUpdate update = tickets_.removePlayer(id);
  applyTicketUpdate(update.tickets);
  return update;
}

TicketSourceUpdate
WorldChunkManager::setViewDistance(int distance) {
  if (!accepting())
    return {};
  TicketSourceUpdate update = tickets_.setViewDistance(distance);
  applyTicketUpdate(update.tickets);
  return update;
}

TicketSourceUpdate
WorldChunkManager::setSimulationDistance(int distance) {
  if (!accepting())
    return {};
  TicketSourceUpdate update = tickets_.setSimulationDistance(distance);
  applyTicketUpdate(update.tickets);
  return update;
}

TicketSystemUpdate WorldChunkManager::restorePersistentTickets(
    std::span<const std::pair<ChunkTicketPos, Ticket>> tickets) {
  if (!accepting())
    return {};
  TicketSystemUpdate update = tickets_.restorePersistentTickets(tickets);
  applyTicketUpdate(update);
  return update;
}

TicketSystemUpdate
WorldChunkManager::setForced(const ChunkTicketPos &position, bool forced) {
  if (!accepting())
    return {};
  TicketSystemUpdate update = tickets_.setForced(position, forced);
  applyTicketUpdate(update);
  return update;
}

TicketSystemUpdate
WorldChunkManager::addPortalTicket(const ChunkTicketPos &position, int radius) {
  if (!accepting())
    return {};
  TicketSystemUpdate update;
  tickets_.tickets().addTicket(
      position,
      Ticket(ticket_types::Portal, ticket_levels::FullChunkLevel - radius),
      &update);
  applyTicketUpdate(update);
  return update;
}

TicketSystemUpdate
WorldChunkManager::addEnderPearlTicket(const ChunkTicketPos &position,
                                       int radius) {
  if (!accepting())
    return {};
  TicketSystemUpdate update;
  tickets_.tickets().addTicket(
      position,
      Ticket(ticket_types::EnderPearl, ticket_levels::FullChunkLevel - radius),
      &update);
  applyTicketUpdate(update);
  return update;
}

TicketSystemUpdate
WorldChunkManager::addDragonTicket(const ChunkTicketPos &position, int radius) {
  if (!accepting())
    return {};
  TicketSystemUpdate update;
  tickets_.tickets().addTicket(
      position,
      Ticket(ticket_types::Dragon, ticket_levels::FullChunkLevel - radius),
      &update);
  applyTicketUpdate(update);
  return update;
}

TicketSystemUpdate
WorldChunkManager::removeDragonTicket(const ChunkTicketPos &position,
                                      int radius) {
  if (!accepting())
    return {};
  TicketSystemUpdate update;
  tickets_.tickets().removeTicket(
      position,
      Ticket(ticket_types::Dragon, ticket_levels::FullChunkLevel - radius),
      &update);
  applyTicketUpdate(update);
  return update;
}

void WorldChunkManager::ensureChunksLoadedSync(
    std::span<const ChunkTicketPos> positions, bool allowGenerate) {
  if (!accepting() || positions.empty())
    return;
  std::vector<ChunkTicketPos> unique;
  unique.reserve(positions.size());
  for (const ChunkTicketPos &pos : positions) {
    if (std::find(unique.begin(), unique.end(), pos) == unique.end())
      unique.push_back(pos);
  }
  std::vector<ChunkTicketPos> toRequest;
  std::vector<ChunkTicketPos> waitList;
  toRequest.reserve(unique.size());
  waitList.reserve(unique.size());
  for (const ChunkTicketPos &pos : unique) {
    if (world_.isChunkLoaded(pos.x, pos.z))
      continue;
    const auto status = controller_->status(pos);
    if (status && status->state == ChunkResidencyState::Reading) {
      waitList.push_back(pos);
      continue;
    }
    if (!allowGenerate && generator_ != nullptr) {
      // 仅搜索已有传送门时不触发大规模世界生成（例如主世界 128 格半径 = 289 区块），
      // 只加载磁盘上已经存在的区块。
      if (!generationStore_ ||
          generationStore_->readChunk(pos).status != StoreReadStatus::Found) {
        continue;
      }
    }
    toRequest.push_back(pos);
    waitList.push_back(pos);
  }
  if (waitList.empty())
    return;
  if (!toRequest.empty()) {
    std::vector<TicketOperation> ops;
    ops.reserve(toRequest.size());
    for (const ChunkTicketPos &pos : toRequest) {
      ops.push_back(TicketOperation::add(
          pos, Ticket(ticket_types::Unknown, ticket_levels::FullChunkLevel)));
    }
    TicketSystemUpdate update = tickets_.tickets().applyBatch(ops);
    applyTicketUpdate(update);
  }
  const auto deadline =
      std::chrono::steady_clock::now() + std::chrono::seconds(30);
  while (std::chrono::steady_clock::now() < deadline) {
    pump();
    bool anyReading = false;
    for (const ChunkTicketPos &pos : waitList) {
      if (world_.isChunkLoaded(pos.x, pos.z))
        continue;
      const auto status = controller_->status(pos);
      if (status && status->state == ChunkResidencyState::Reading) {
        anyReading = true;
        break;
      }
    }
    if (!anyReading)
      break;
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
  }
}

void WorldChunkManager::applyTicketUpdate(const TicketSystemUpdate &update) {
  if (!accepting())
    return;
  if (update.loadingChanges.empty() && update.simulationChanges.empty())
    return;
  observeTickTime();
  controller_->applyLoadingChanges(update.loadingChanges);
  if (world_.chunkMap().scheduler() != nullptr)
    publishGenerationKeepCenters();
  // 加载等级不仅决定磁盘驻留，也决定缺失区块应生成到哪个 ChunkStatus：
  // 34..44 的缓冲需求只推进生成缓存，<= FULL 由生命周期控制器触发驻留生成。
  for (const ChunkLevelChange &change : update.loadingChanges) {
    if (change.newLevel <= ticket_levels::FullChunkLevel)
      cancelGeneration(change.position, false);
    else if (change.newLevel <= ticket_levels::MaxLevel) {
      cancelGeneration(change.position, true);
      // 仅当票据等级增强（数值变小、目标生成阶段提高）时才发起缓冲生成；
      // 玩家远离导致等级变大（如 33→35→37）无需把离开中的区块重新塞进缓冲队列。
      if (change.newLevel < change.oldLevel)
        requestBufferGeneration(change.position, change.newLevel);
    } else
      cancelGeneration(change.position, true);
  }
  for (const ChunkLevelChange &change : update.loadingChanges) {
    auto managed = managed_.find(change.position);
    if (managed == managed_.end()) {
      if (change.newLevel > ticket_levels::FullChunkLevel)
        errors_.erase(change.position);
      continue;
    }
    reclassifyCooldown(change.position);
    reclassifyDynamicRetry(change.position);
    if (change.newLevel <= ticket_levels::FullChunkLevel) {
      managed->second.transientEventRetryScheduled = false;
      continue;
    }
    // 失去加载需求准备卸载时，若非写盘失败退避且 noDemandCooldown==0，则清除残留的
    // 常驻 10 秒自动保存冷却，使脏块可以立即落盘驱逐而不必干等冷却到期。
    if (autosaveLimits_.noDemandCooldown.count() <= 0 &&
        managed->second.failedVersion == 0) {
      if (managed->second.cooldownScheduled) {
        heldSaveCooldowns_.erase(
            {managed->second.nextSaveAttempt, change.position});
        noDemandSaveCooldowns_.erase(
            {managed->second.nextSaveAttempt, change.position});
        managed->second.cooldownScheduled = false;
      }
      managed->second.nextSaveAttempt = {};
    }
    // The demand edge is the only work this socket-facing path extracts. Held
    // and unrelated resident chunks remain absent from this loop.
    if (managed->second.inFlightVersion != 0) {
      enqueueDemandSaveCandidate(change.position);
    } else {
      auto status = controller_->status(change.position);
      if (status && managed->second.dirtyVersion > status->dirtyVersion) {
        (void)controller_->markDirty(change.position,
                                     managed->second.dirtyVersion);
        status = controller_->status(change.position);
      }
      if (status && status->dirtyVersion > status->savedDirtyVersion)
        enqueueDemandSaveCandidate(change.position);
      else
        enqueueEvictionRetry(change.position);
    }
  }
  refreshReadinessForChanges(update.loadingChanges, update.simulationChanges);
  pump();
}

void WorldChunkManager::pumpGeneratedLightWork() {
  if (!generatedLightQueue_)
    return;
  LightService *light = world_.lightingEnabled() ? world_.lightService() : nullptr;
  if (generatedLightContext_)
    generatedLightContext_->set(
        light ? light->opticalTable() : nullptr,
        light ? light->skyLightEnabled() : world_.dimension().hasSkyLight);
  std::vector<worldgen::GeneratedLightWork> works =
      generatedLightQueue_->drain();
  if (light == nullptr) {
    // 未启用光照：这类世界本就不该产生光照工作，丢弃即可（不留下半套登记）。
    generatedLightRequests_.clear();
    return;
  }
  for (worldgen::GeneratedLightWork &work : works) {
    // 若该坐标的 ChunkHolder 已被调度器裁剪，或已晋升为常驻 WorldChunk，绝不能再把
    // 生成期的 ProtoChunk 光照输入覆盖提交进 LightService（否则会覆盖 WorldChunk 的
    // lifecycleEpoch 导致 lightReady 永久为 false，且滞留旧 ProtoChunk 句柄）。
    const auto holder = world_.chunkMap().findHolder(
        packChunkKey(work.position.x, work.position.z));
    if (!holder || holder->heldKind() != HeldChunkKind::Proto)
      continue;
    if (work.compute) {
      if (holder->heldKind() == HeldChunkKind::Proto) {
        const auto liveProto = holder->protoShared();
        if (const auto existing = generatedLightRequests_.find(work.position);
            existing != generatedLightRequests_.end()) {
          const auto boundProto = existing->second.proto.lock();
          if (boundProto && liveProto && boundProto.get() != liveProto.get())
            continue;
        }
      }
      const std::uint64_t generation = world_.requestGeneratedChunkLightCompute(
          work.position.x, work.position.z);
      if (generation != 0) {
        auto &req = generatedLightRequests_[work.position];
        req.compute = generation;
        if (req.proto.expired() && holder->heldKind() == HeldChunkKind::Proto)
          req.proto = holder->protoShared();
        if (req.lifecycleEpoch == 0)
          req.lifecycleEpoch =
              light->chunkStatus(work.position.x, work.position.z)
                  .lifecycleEpoch;
      }
    } else {
      std::weak_ptr<const BaseChunk> protoWeak = work.input.chunkHandle;
      if (holder->heldKind() == HeldChunkKind::Proto) {
        const auto liveProto = holder->protoShared();
        if (work.input.chunkHandle &&
            (!liveProto || liveProto.get() != work.input.chunkHandle.get()))
          continue;
        if (protoWeak.expired())
          protoWeak = liveProto;
      }
      const bool alreadyComplete =
          (work.input.precomputedLight &&
           work.input.precomputedLight->isLightOn) ||
          (work.input.persistedLight && work.input.persistedLight->isLightOn);
      const std::uint64_t generation =
          world_.submitGeneratedChunkLight(std::move(work.input));
      if (generation != 0) {
        const std::uint64_t lightEpoch =
            light->chunkStatus(work.position.x, work.position.z).lifecycleEpoch;
        auto &req = generatedLightRequests_[work.position];
        req.submit = generation;
        req.compute = alreadyComplete ? generation : 0;
        req.proto = std::move(protoWeak);
        req.lifecycleEpoch = lightEpoch;
      }
    }
  }
}

void WorldChunkManager::unloadEvictedGeneratedLight() {
  auto *scheduler = world_.chunkMap().scheduler();
  if (!scheduler)
    return;
  const std::vector<ChunkTicketPos> evicted = scheduler->drainEvictedChunks();
  if (evicted.empty())
    return;
  LightService *light = world_.lightService();
  for (const ChunkTicketPos &position : evicted) {
    if (world_.isChunkLoaded(position.x, position.z))
      continue;
    generatedLightRequests_.erase(position);
    if (light != nullptr)
      light->unloadChunk(position.x, position.z);
  }
}

void WorldChunkManager::pump() {
  world_.drainLightPublications();
  if (!accepting())
    return;
  observeTickTime();
  publishGenerationKeepCenters();
  // 先注销被裁剪区块的光照登记，再提交新的生成期输入：同一坐标若“先裁后重用”，
  // 晚到的 unload 不能把新一代的登记抹掉。
  unloadEvictedGeneratedLight();
  pumpGeneratedLightWork();
  processCompletedGeneration();
  controller_->drain();
  processSaveCompletions();
  pumpSaveStats_ = {};
  const std::size_t limit = autosaveLimits_.maxCandidateChecks;
  auto remainingChecks = [&]() noexcept -> std::size_t {
    return limit > pumpSaveStats_.candidateChecks
               ? (limit - pumpSaveStats_.candidateChecks)
               : 0;
  };
  processNoDemandSaveBudget(limit);
  processDemandSaveCandidates(remainingChecks());
  processEvictionRetries(remainingChecks());
  pumpSaveStats_.inFlight = savingInFlight_.size();
  world_.drainLightPublications();
  processLightSaveCompletions();
}

void WorldChunkManager::serverTick(bool tickChunks, bool runsNormally) {
  if (!accepting())
    return;
  if (runsNormally || !tickChunks) {
    const TicketHolderLookup holders = [this](const ChunkTicketPos &position) {
      TicketHolderState result;
      const auto status = controller_->status(position);
      result.present =
          status &&
          (status->state == ChunkResidencyState::Reading ||
           status->state == ChunkResidencyState::Resident ||
           status->state == ChunkResidencyState::Saving ||
           status->state == ChunkResidencyState::EvictPending);
      // ChunkHolder.readyForSaving is the completed install/dependency state,
      // not RegionFile write completion. Dirty or Saving residents must still
      // age expiring tickets; eviction separately waits for savedDirtyVersion.
      result.readyForSaving =
          status &&
          (status->state == ChunkResidencyState::Resident ||
           status->state == ChunkResidencyState::Saving ||
           status->state == ChunkResidencyState::EvictPending);
      return result;
    };
    TicketSystemUpdate update = tickets_.tick(holders);
    applyTicketUpdate(update);
  }
  if (tickChunks)
    world_.tick(runsNormally);
  pump();
  if (runsNormally && tickChunks)
    processAutosaveBudget();
}

void WorldChunkManager::processSaveCompletions() {
  std::vector<ChunkTicketPos> saving(savingInFlight_.begin(),
                                     savingInFlight_.end());
  const auto now = std::chrono::steady_clock::now();
  for (const ChunkTicketPos &position : saving) {
    auto found = managed_.find(position);
    if (found == managed_.end()) {
      savingInFlight_.erase(position);
      continue;
    }
    ManagedChunk &chunk = found->second;
    if (chunk.inFlightVersion == 0) {
      savingInFlight_.erase(position);
      chunk.inFlightPatch.reset();
      continue;
    }
    const auto status = controller_->status(position);
    if (!status) {
      chunk.inFlightVersion = 0;
      chunk.inFlightPatch.reset();
      savingInFlight_.erase(position);
      continue;
    }
    const bool succeeded =
        status->savedDirtyVersion >= chunk.inFlightVersion;
    const bool failed =
        status->state == ChunkResidencyState::Resident &&
        status->failure == ChunkLoadFailure::Io &&
        status->savedDirtyVersion < chunk.inFlightVersion;
    if (!succeeded && !failed)
      continue;

    const std::uint64_t completedVersion = chunk.inFlightVersion;
    finishInFlightSave(position, chunk, succeeded);
    savingInFlight_.erase(position);
    const bool newerDirty =
        status->dirtyVersion > status->savedDirtyVersion ||
        chunk.dirtyVersion > status->savedDirtyVersion;

    if (succeeded) {
      // The worker root now contains the accepted patch. A version accepted
      // while it was in flight remains in pendingEdits and becomes a new patch.
      chunk.dynamicBlocked = false;
      if (newerDirty) {
        if (status->demand) {
          deferSaveCandidate(position, autosaveLimits_.cooldown);
          enqueueAutosaveCandidate(position);
        } else if (autosaveLimits_.noDemandCooldown.count() > 0) {
          // No-demand cooldown is consumed by bounded pump work even while
          // the game tick is frozen.
          deferSaveCandidate(position, autosaveLimits_.noDemandCooldown);
        } else {
          chunk.nextSaveAttempt = {};
          enqueueDemandSaveCandidate(position);
        }
      } else if (!status->demand) {
        enqueueEvictionRetry(position);
      } else {
        chunk.nextSaveAttempt = now + autosaveLimits_.cooldown;
      }
    } else {
      // A failed write may have failed before mutating the worker template.
      // Keep the exact shared snapshot for retry; pendingEdits already owns the
      // newer delta and is merged on the next accepted version.
      chunk.failedVersion = completedVersion;
      deferSaveCandidate(position, autosaveLimits_.failureBackoff);
      if (status->demand)
        enqueueAutosaveCandidate(position);
      chunk.failedVersion = 0;
    }
  }
}

void WorldChunkManager::enqueueDemandSaveCandidate(
    const ChunkTicketPos &position) {
  auto found = managed_.find(position);
  if (found != managed_.end() &&
      demandSaveQueued_.insert(position).second)
    demandSaveCandidates_.push_back({position, found->second.epoch});
}

void WorldChunkManager::enqueueEvictionRetry(
    const ChunkTicketPos &position) {
  auto found = managed_.find(position);
  if (found != managed_.end() &&
      evictionRetryQueued_.insert(position).second)
    evictionRetries_.push_back({position, found->second.epoch});
}

void WorldChunkManager::processDemandSaveCandidates(std::size_t maxEntries) {
  std::size_t entries = 0;
  std::size_t submissions = 0;
  while (entries < maxEntries && !demandSaveCandidates_.empty() &&
         pumpSaveStats_.submissions + submissions <
             autosaveLimits_.maxSubmissions &&
         savingInFlight_.size() < autosaveLimits_.maxInFlightSaves) {
    const SaveCandidate candidate = demandSaveCandidates_.front();
    demandSaveCandidates_.pop_front();
    ++entries;
    auto found = managed_.find(candidate.position);
    if (found == managed_.end()) {
      demandSaveQueued_.erase(candidate.position);
      continue;
    }
    if (found->second.epoch != candidate.epoch)
      continue;
    demandSaveQueued_.erase(candidate.position);
    const ChunkTicketPos &position = candidate.position;
    if (found->second.inFlightVersion != 0)
      continue;
    ManagedChunk &chunk = found->second;
    const auto status = controller_->status(position);
    if (!status)
      continue;
    if (status->demand) {
      // Demand returned before eviction: only the real server-tick autosave
      // path may now submit this chunk.
      enqueueAutosaveCandidate(position);
      continue;
    }
    if (status->dirtyVersion <= status->savedDirtyVersion) {
      enqueueEvictionRetry(position);
      continue;
    }
    const auto now = std::chrono::steady_clock::now();
    if (now < chunk.nextSaveAttempt) {
      deferSaveCandidate(
          position, std::chrono::duration_cast<std::chrono::milliseconds>(
                        chunk.nextSaveAttempt - now));
      continue;
    }
    if (scheduleSave(position, chunk, false))
      ++submissions;
  }
  pumpSaveStats_.candidateChecks += entries;
  pumpSaveStats_.submissions += submissions;
}

void WorldChunkManager::processEvictionRetries(std::size_t maxEntries) {
  std::vector<ChunkTicketPos> retryLater;
  std::size_t entries = 0;
  while (entries < maxEntries && !evictionRetries_.empty()) {
    const SaveCandidate candidate = evictionRetries_.front();
    evictionRetries_.pop_front();
    ++entries;
    auto found = managed_.find(candidate.position);
    if (found == managed_.end()) {
      evictionRetryQueued_.erase(candidate.position);
      continue;
    }
    if (found->second.epoch != candidate.epoch)
      continue;
    evictionRetryQueued_.erase(candidate.position);
    const ChunkTicketPos &position = candidate.position;
    auto status = controller_->status(position);
    if (!status)
      continue;
    if (status->demand) {
      enqueueAutosaveCandidate(position);
      continue;
    }
    if (found->second.dirtyVersion > status->dirtyVersion) {
      (void)controller_->markDirty(position, found->second.dirtyVersion);
      status = controller_->status(position);
      if (!status)
        continue;
    }
    if (status->dirtyVersion > status->savedDirtyVersion) {
      enqueueDemandSaveCandidate(position);
      continue;
    }
    if (status->state != ChunkResidencyState::EvictPending)
      continue;
    if (!controller_->retryEviction(position))
      retryLater.push_back(position);
  }
  for (const ChunkTicketPos &position : retryLater)
    enqueueEvictionRetry(position);
  pumpSaveStats_.candidateChecks += entries;
}

void WorldChunkManager::enqueueAutosaveCandidate(
    const ChunkTicketPos &position) {
  auto found = managed_.find(position);
  if (found == managed_.end() || !found->second.blocker.empty() ||
      found->second.inFlightVersion != 0 ||
      savingInFlight_.contains(position))
    return;
  ManagedChunk &chunk = found->second;
  if (saveOnlyOnUnload_ && chunk.generated)
    return;
  if (chunk.cooldownScheduled)
    return;
  const auto now = std::chrono::steady_clock::now();
  if (now < chunk.nextSaveAttempt) {
    deferSaveCandidate(
        position, std::chrono::duration_cast<std::chrono::milliseconds>(
                      chunk.nextSaveAttempt - now));
    return;
  }
  if (autosaveQueued_.insert(position).second)
    autosaveCandidates_.push_back({position, chunk.epoch});
}

void WorldChunkManager::reclassifyDynamicRetry(
    const ChunkTicketPos &position) {
  auto found = managed_.find(position);
  if (found == managed_.end())
    return;
  const auto status = controller_->status(position);
  if (status && !status->demand) {
    if (heldDynamicQueued_.erase(position) &&
        noDemandDynamicQueued_.insert(position).second)
      noDemandDynamicRetries_.push_back({position, found->second.epoch});
  } else if (noDemandDynamicQueued_.erase(position) &&
             heldDynamicQueued_.insert(position).second) {
    heldDynamicRetries_.push_back({position, found->second.epoch});
  }
}

void WorldChunkManager::reclassifyCooldown(
    const ChunkTicketPos &position) {
  auto found = managed_.find(position);
  if (found == managed_.end() || !found->second.cooldownScheduled)
    return;
  ManagedChunk &chunk = found->second;
  heldSaveCooldowns_.erase({chunk.nextSaveAttempt, position});
  noDemandSaveCooldowns_.erase({chunk.nextSaveAttempt, position});
  const auto status = controller_->status(position);
  if (status && !status->demand)
    noDemandSaveCooldowns_.insert({chunk.nextSaveAttempt, position});
  else
    heldSaveCooldowns_.insert({chunk.nextSaveAttempt, position});
}

void WorldChunkManager::deferSaveCandidate(
    const ChunkTicketPos &position, std::chrono::milliseconds delay) {
  auto found = managed_.find(position);
  if (found == managed_.end())
    return;
  ManagedChunk &chunk = found->second;
  if (chunk.cooldownScheduled)
    return;
  chunk.nextSaveAttempt = std::chrono::steady_clock::now() + delay;
  chunk.cooldownScheduled = true;
  reclassifyCooldown(position);
}

void WorldChunkManager::enqueueDynamicRetry(
    const ChunkTicketPos &position) {
  auto found = managed_.find(position);
  if (found == managed_.end())
    return;
  const auto status = controller_->status(position);
  if (status && !status->demand) {
    if (noDemandDynamicQueued_.insert(position).second)
      noDemandDynamicRetries_.push_back({position, found->second.epoch});
  } else if (heldDynamicQueued_.insert(position).second) {
    heldDynamicRetries_.push_back({position, found->second.epoch});
  }
}

void WorldChunkManager::noteDynamicBlocker(
    const ChunkTicketPos &position, std::string reason) {
  auto found = managed_.find(position);
  if (found == managed_.end())
    return;
  found->second.dynamicBlocked = true;
  errors_[position] = reason;
  enqueueDynamicRetry(position);
}

void WorldChunkManager::processNoDemandSaveBudget(
    std::size_t maxEntries) {
  std::size_t entries = 0;
  std::size_t submissions = 0;
  bool dynamicChecked = false;
  while (entries < maxEntries &&
         pumpSaveStats_.submissions + submissions <
             autosaveLimits_.maxSubmissions &&
         savingInFlight_.size() < autosaveLimits_.maxInFlightSaves) {
    const auto now = std::chrono::steady_clock::now();
    if (!noDemandSaveCooldowns_.empty() &&
        noDemandSaveCooldowns_.begin()->first <= now) {
      const ChunkTicketPos position =
          noDemandSaveCooldowns_.begin()->second;
      noDemandSaveCooldowns_.erase(noDemandSaveCooldowns_.begin());
      ++entries;
      auto found = managed_.find(position);
      if (found == managed_.end())
        continue;
      const auto status = controller_->status(position);
      if (status && status->demand) {
        reclassifyCooldown(position);
        enqueueAutosaveCandidate(position);
        continue;
      }
      found->second.cooldownScheduled = false;
      if (processAutosaveCandidate(position, now))
        ++submissions;
      continue;
    }
    if (dynamicChecked || noDemandDynamicRetries_.empty())
      break;
    const SaveCandidate candidate = noDemandDynamicRetries_.front();
    noDemandDynamicRetries_.pop_front();
    dynamicChecked = true;
    ++entries;
    auto found = managed_.find(candidate.position);
    if (found == managed_.end()) {
      noDemandDynamicQueued_.erase(candidate.position);
      continue;
    }
    if (found->second.epoch != candidate.epoch ||
        !noDemandDynamicQueued_.contains(candidate.position))
      continue;
    noDemandDynamicQueued_.erase(candidate.position);
    const auto status = controller_->status(candidate.position);
    if (!status)
      continue;
    if (status->demand) {
      enqueueAutosaveCandidate(candidate.position);
      enqueueDynamicRetry(candidate.position);
      continue;
    }
    std::string reason;
    if (persistenceBlocker(candidate.position, reason)) {
      noteDynamicBlocker(candidate.position, std::move(reason));
      continue;
    }
    found->second.dynamicBlocked = false;
    if (processAutosaveCandidate(candidate.position, now))
      ++submissions;
  }
  pumpSaveStats_.candidateChecks += entries;
  pumpSaveStats_.submissions += submissions;
}

bool WorldChunkManager::processAutosaveCandidate(
    const ChunkTicketPos &position,
    std::chrono::steady_clock::time_point now) {
  auto found = managed_.find(position);
  if (found == managed_.end())
    return false;
  ManagedChunk &chunk = found->second;
  const auto status = controller_->status(position);
  if (!status || chunk.inFlightVersion != 0 ||
      status->state == ChunkResidencyState::Saving ||
      status->dirtyVersion <= status->savedDirtyVersion ||
      !chunk.blocker.empty())
    return false;
  if (now < chunk.nextSaveAttempt) {
    deferSaveCandidate(
        position, std::chrono::duration_cast<std::chrono::milliseconds>(
                      chunk.nextSaveAttempt - now));
    return false;
  }
  return scheduleSave(position, chunk, false);
}

void WorldChunkManager::processAutosaveBudget() {
  autosaveStats_ = {};
  const bool hasTimeBudget =
      autosaveLimits_.candidateTimeBudget > std::chrono::milliseconds{0};
  const auto deadline = std::chrono::steady_clock::now() +
                        autosaveLimits_.candidateTimeBudget;
  autosaveStats_.inFlight = savingInFlight_.size();
  autosaveStats_.queued = autosaveCandidates_.size() +
                          heldSaveCooldowns_.size() +
                          heldDynamicRetries_.size();
  if (autosaveLimits_.maxInFlightSaves == 0 ||
      savingInFlight_.size() >= autosaveLimits_.maxInFlightSaves)
    return;

  const bool preferDynamic = preferHeldDynamic_;
  preferHeldDynamic_ = !preferHeldDynamic_;
  bool dynamicAttempted = false;
  while (autosaveStats_.candidateChecks <
             autosaveLimits_.maxCandidateChecks &&
         autosaveStats_.submissions < autosaveLimits_.maxSubmissions &&
         savingInFlight_.size() < autosaveLimits_.maxInFlightSaves) {
    const auto now = std::chrono::steady_clock::now();
    if (hasTimeBudget && autosaveStats_.candidateChecks > 0 && now >= deadline)
      break;
    if (!heldSaveCooldowns_.empty() &&
        heldSaveCooldowns_.begin()->first <= now) {
      const ChunkTicketPos position = heldSaveCooldowns_.begin()->second;
      heldSaveCooldowns_.erase(heldSaveCooldowns_.begin());
      ++autosaveStats_.candidateChecks;
      auto found = managed_.find(position);
      if (found == managed_.end())
        continue;
      const auto status = controller_->status(position);
      if (status && !status->demand) {
        reclassifyCooldown(position);
        continue;
      }
      found->second.cooldownScheduled = false;
      if (processAutosaveCandidate(position, now))
        ++autosaveStats_.submissions;
      continue;
    }
    const bool takeDynamic =
        !dynamicAttempted && !heldDynamicRetries_.empty() &&
        (preferDynamic || autosaveCandidates_.empty());
    if (takeDynamic) {
      const SaveCandidate candidate = heldDynamicRetries_.front();
      heldDynamicRetries_.pop_front();
      dynamicAttempted = true;
      ++autosaveStats_.candidateChecks;
      auto found = managed_.find(candidate.position);
      if (found == managed_.end()) {
        heldDynamicQueued_.erase(candidate.position);
        continue;
      }
      if (found->second.epoch != candidate.epoch ||
          !heldDynamicQueued_.contains(candidate.position))
        continue;
      heldDynamicQueued_.erase(candidate.position);
      const auto status = controller_->status(candidate.position);
      if (!status)
        continue;
      if (!status->demand) {
        enqueueDynamicRetry(candidate.position);
        continue;
      }
      std::string reason;
      if (persistenceBlocker(candidate.position, reason)) {
        noteDynamicBlocker(candidate.position, std::move(reason));
        continue;
      }
      found->second.dynamicBlocked = false;
      if (processAutosaveCandidate(candidate.position, now))
        ++autosaveStats_.submissions;
      continue;
    }
    if (autosaveCandidates_.empty())
      break;
    const SaveCandidate candidate = autosaveCandidates_.front();
    autosaveCandidates_.pop_front();
    auto found = managed_.find(candidate.position);
    if (found != managed_.end() &&
        found->second.epoch == candidate.epoch)
      autosaveQueued_.erase(candidate.position);
    ++autosaveStats_.candidateChecks;
    if (found != managed_.end() &&
        found->second.epoch == candidate.epoch &&
        processAutosaveCandidate(candidate.position, now))
      ++autosaveStats_.submissions;
  }
  autosaveStats_.inFlight = savingInFlight_.size();
  autosaveStats_.queued = autosaveCandidates_.size() +
                          heldSaveCooldowns_.size() +
                          heldDynamicRetries_.size();
}

std::vector<std::pair<int, int>> WorldChunkManager::managedChunks() const {
  std::vector<std::pair<int, int>> result;
  result.reserve(managed_.size());
  for (const auto &[position, chunk] : managed_) {
    (void)chunk;
    result.emplace_back(position.x, position.z);
  }
  return result;
}

std::size_t WorldChunkManager::entityReadMetadataCountForTest() const {
  return 0;
}

ChunkLifecycleController::MemoryBreakdown
WorldChunkManager::lifecycleMemoryBreakdownForTest() const {
  return controller_ ? controller_->memoryBreakdownForTest()
                     : ChunkLifecycleController::MemoryBreakdown{};
}

bool WorldChunkManager::setBlock(Pos pos, BlockState state, int flags,
                                 int limit) {
  return accepting() && world_.setBlock(pos, state, flags, limit);
}

void WorldChunkManager::rawSetBlock(Pos pos, BlockState state) {
  if (accepting())
    world_.rawSetBlock(pos, state);
}

bool WorldChunkManager::retrySave(const ChunkTicketPos &position) {
  if (!accepting())
    return false;
  auto found = managed_.find(position);
  if (found == managed_.end() ||
      savingInFlight_.size() >= autosaveLimits_.maxInFlightSaves)
    return false;
  found->second.failedVersion = 0;
  const bool queued = scheduleSave(position, found->second, true);
  pump();
  return queued;
}

std::optional<ManagedChunkInfo>
WorldChunkManager::managedStatus(const ChunkTicketPos &position) const {
  if (!managed_.contains(position) && !errors_.contains(position))
    return std::nullopt;
  auto lifecycle = controller_->status(position);
  if (!lifecycle)
    return std::nullopt;
  ManagedChunkInfo result;
  result.lifecycle = std::move(*lifecycle);
  if (const LightService *light = world_.lightService())
    result.light = light->chunkStatus(position.x, position.z);
  if (auto managed = managed_.find(position); managed != managed_.end())
    result.blocker = managed->second.blocker;
  if (auto error = errors_.find(position); error != errors_.end())
    result.error = error->second;
  return result;
}

bool WorldChunkManager::isManaged(const ChunkTicketPos &position) const {
  return managed_.contains(position);
}

std::optional<ChunkLifecycleStatus>
WorldChunkManager::lifecycleStatus(const ChunkTicketPos &position) const {
  return controller_->status(position);
}
ChunkTickReadiness
WorldChunkManager::tickReadiness(const ChunkTicketPos &position) const {
  auto found = readiness_.find(position);
  if (found != readiness_.end())
    return found->second;
  return managed_.contains(position) ? computeReadiness(position)
                                     : ChunkTickReadiness{};
}


ChunkShutdownResult WorldChunkManager::close() {
  if (closed_)
    return lastShutdownResult_;
  ChunkShutdownResult result;
  if (closing_)
    return result;
  closing_ = true;
  // 先停生成线程：它可能与 I/O worker 共享 region store，且其完成的区块在关服时
  // 尚未安装到 World，没有需要写回的状态。
  stopGenerationThread();
  if (generationStore_)
    generationStore_->flushPending();
  observeTickTime();

  std::vector<ChunkTicketPos> initiallyManaged;
  initiallyManaged.reserve(managed_.size());
  for (const auto &[position, chunk] : managed_) {
    (void)chunk;
    initiallyManaged.push_back(position);
  }

  auto drain = [&] {
    controller_->drain();
    world_.drainLightPublications();
    processLightSaveCompletions();
  };
  phmap::flat_hash_set<ChunkTicketPos, ChunkTicketPosHash> unsaved;
  std::vector<ChunkTicketPos> savedCandidates;
  try {
    if (LightService *light = world_.lightService()) {
      world_.flushPendingLightCells();
      (void)light->flushAndWait(std::chrono::milliseconds{5000});
    }
    drain();
    if (poiStore_) {
      for (auto &[position, chunk] : managed_) {
        if (const PoiChunkColumn *poiCol =
                world_.pois().findColumn(position.x, position.z);
            poiCol != nullptr && poiCol->dirty && !chunk.poiDirty) {
          chunk.poiDirty = true;
          chunk.poiDirtyRevision = poiCol->revision;
          ++chunk.dirtyVersion;
          (void)controller_->markDirty(position, chunk.dirtyVersion);
        }
      }
    }
    for (;;) {
      bool queued = false;
      bool waiting = false;
      for (auto &[position, chunk] : managed_) {
        auto status = controller_->status(position);
        if (!status)
          continue;
        if (chunk.inFlightVersion != 0 &&
            status->savedDirtyVersion >= chunk.inFlightVersion) {
          finishInFlightSave(position, chunk, true);
        } else if (chunk.inFlightVersion != 0 &&
                   status->state == ChunkResidencyState::Resident &&
                   status->failure == ChunkLoadFailure::Io &&
                   status->savedDirtyVersion < chunk.inFlightVersion) {
          const std::uint64_t failedVer = chunk.inFlightVersion;
          finishInFlightSave(position, chunk, false);
          chunk.failedVersion = failedVer;
        }
        if (!chunk.blocker.empty())
          continue;
        std::string dynamicReason;
        if (persistenceBlocker(position, dynamicReason)) {
          noteDynamicBlocker(position, std::move(dynamicReason));
          continue;
        }
        chunk.dynamicBlocked = false;
        if (chunk.inFlightVersion != 0 ||
            status->state == ChunkResidencyState::Saving) {
          waiting = true;
          continue;
        }
        if (chunk.dirtyVersion > status->dirtyVersion) {
          (void)controller_->markDirty(position, chunk.dirtyVersion);
          status = controller_->status(position);
          if (!status)
            continue;
        }
        if (status->dirtyVersion > status->savedDirtyVersion &&
            chunk.failedVersion != status->dirtyVersion) {
          if (scheduleSave(position, chunk, true))
            queued = true;
        }
      }
      if (queued) {
        drain();
        continue;
      }
      if (waiting) {
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
        drain();
        continue;
      }
      break;
    }

    // Ticks installed in the last real game tick are queued only on that
    // server tick. Give accepted saves one bounded tick to reach the worker.
    if (controller_) {
      for (int pass = 0; pass < 2000; ++pass) {
        bool waiting = false;
        drain();
        for (auto &[position, chunk] : managed_) {
          const auto status = controller_->status(position);
          if (!status)
            continue;
          const bool serverTickOwned =
              chunk.dirtyVersion > status->dirtyVersion;
          if (serverTickOwned)
            (void)controller_->markDirty(position, chunk.dirtyVersion);
          const auto refreshed = controller_->status(position);
          if (!refreshed)
            continue;
          if (chunk.inFlightVersion != 0 &&
              refreshed->savedDirtyVersion >= chunk.inFlightVersion) {
            finishInFlightSave(position, chunk, true);
          } else if (chunk.inFlightVersion != 0 &&
                     refreshed->state == ChunkResidencyState::Resident &&
                     refreshed->failure == ChunkLoadFailure::Io &&
                     refreshed->savedDirtyVersion < chunk.inFlightVersion) {
            const std::uint64_t failedVer = chunk.inFlightVersion;
            finishInFlightSave(position, chunk, false);
            chunk.failedVersion = failedVer;
          }
          if (chunk.inFlightVersion != 0 ||
              (refreshed->state == ChunkResidencyState::Saving)) {
            waiting = true;
            continue;
          }
          if (refreshed->dirtyVersion >
                  refreshed->savedDirtyVersion &&
              chunk.failedVersion != refreshed->dirtyVersion) {
            if (scheduleSave(position, chunk, true))
              waiting = true;
          }
        }
        if (!waiting)
          break;
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
      }
    }

    for (const ChunkTicketPos &position : initiallyManaged) {
      auto found = managed_.find(position);
      if (found == managed_.end())
        continue;
      ManagedChunk &chunk = found->second;
      const auto status = controller_->status(position);
      if (!status)
        continue;
      std::string reason = chunk.blocker;
      if (reason.empty() &&
          status->dirtyVersion > status->savedDirtyVersion) {
        if (const auto err = errors_.find(position); err != errors_.end()) {
          reason = err->second;
        } else {
          reason = status->detail.empty() ? "dirty chunk was not saved"
                                          : status->detail;
        }
      }
      if (!reason.empty()) {
        unsaved.insert(position);
        ChunkShutdownIssue issue;
        issue.position = position;
        issue.state = status->state;
        issue.dirtyVersion = status->dirtyVersion;
        issue.savedDirtyVersion = status->savedDirtyVersion;
        issue.error = std::move(reason);
        result.unsavedChunks.push_back(std::move(issue));
      } else if (status->dirtyVersion != 0) {
        savedCandidates.push_back(position);
      }
    }

    if (unsaved.empty()) {
      for (const ChunkTicketPos &position : initiallyManaged) {
        if (!managed_.contains(position))
          continue;
        controller_->updateDemand(position, ticket_levels::NoTicketSource);
        (void)controller_->retryEviction(position);
        drain();
      }
      for (const ChunkTicketPos &position : initiallyManaged) {
        auto found = managed_.find(position);
        if (found == managed_.end() || unsaved.contains(position))
          continue;
        const auto status = controller_->status(position);
        ChunkShutdownIssue issue;
        issue.position = position;
        issue.state = status ? status->state : ChunkResidencyState::Absent;
        issue.dirtyVersion = status ? status->dirtyVersion : 0;
        issue.savedDirtyVersion = status ? status->savedDirtyVersion : 0;
        issue.error = found->second.blocker.empty()
                          ? "managed chunk could not be evicted during shutdown"
                          : found->second.blocker;
        unsaved.insert(position);
        result.unsavedChunks.push_back(std::move(issue));
      }
    }

    std::string closeSyncError;
    const bool closeSyncOk = controller_->close(&closeSyncError);
    result.workerStopped = true;
    if (!closeSyncOk) {
      const std::string detail =
          closeSyncError.empty()
              ? "chunk storage syncAll failed during close"
              : closeSyncError;
      if (result.fatalError.empty())
        result.fatalError = detail;
      else
        result.fatalError += "; " + detail;
    }
    drain();
    detachWorldCallbacks();
  } catch (const std::exception &error) {
    result.fatalError = error.what();
    if (controller_) {
      std::string closeSyncError;
      if (!controller_->close(&closeSyncError) && !closeSyncError.empty()) {
        if (!result.fatalError.empty())
          result.fatalError += "; ";
        result.fatalError += closeSyncError;
      }
    }
    result.workerStopped = true;
    detachWorldCallbacks();
    for (const ChunkTicketPos &position : initiallyManaged) {
      if (unsaved.contains(position))
        continue;
      auto found = managed_.find(position);
      if (found == managed_.end())
        continue;
      const auto status = controller_->status(position);
      ChunkShutdownIssue issue;
      issue.position = position;
      issue.state = status ? status->state : ChunkResidencyState::Absent;
      issue.dirtyVersion = status ? status->dirtyVersion : 0;
      issue.savedDirtyVersion = status ? status->savedDirtyVersion : 0;
      issue.error = result.fatalError;
      unsaved.insert(position);
      result.unsavedChunks.push_back(std::move(issue));
    }
  }

  for (const ChunkTicketPos &position : savedCandidates) {
    if (!unsaved.contains(position))
      result.savedChunks.push_back(position);
  }
  if (generationStore_) {
    (void)generationStore_->flushPending();
    bool hasUnmanagedFailure = false;
    for (const AsyncChunkWriteFailure &failure :
         generationStore_->failedWrites()) {
      if (!unsaved.contains(failure.position)) {
        hasUnmanagedFailure = true;
        break;
      }
    }
    if (hasUnmanagedFailure) {
      (void)generationStore_->retryFailed();
      (void)generationStore_->flushPending();
    }
    std::string genSyncError;
    if (!generationStore_->syncAll(&genSyncError)) {
      const std::string detail =
          genSyncError.empty()
              ? "generation store syncAll failed during close"
              : genSyncError;
      if (result.fatalError.empty())
        result.fatalError = detail;
      else
        result.fatalError += "; " + detail;
    }
    for (const AsyncChunkWriteFailure &failure :
         generationStore_->failedWrites()) {
      if (unsaved.contains(failure.position))
        continue;
      unsaved.insert(failure.position);
      ChunkShutdownIssue issue;
      issue.position = failure.position;
      issue.state = ChunkResidencyState::Absent;
      issue.dirtyVersion = failure.version;
      issue.savedDirtyVersion = 0;
      issue.error = failure.detail.empty()
                        ? "async generated-chunk write failed"
                        : failure.detail;
      result.unsavedChunks.push_back(std::move(issue));
    }
  }
  result.complete = result.workerStopped && result.unsavedChunks.empty() &&
                    result.fatalError.empty();
  closed_ = true;
  lastShutdownResult_ = result;
  return result;
}

// ---------------------------------------------------------------------------
// 在线世界生成
// ---------------------------------------------------------------------------

worldgen::WorldGenScheduler *WorldChunkManager::ensureWorldGenScheduler() {
  if (!generator_ || !accepting())
    return nullptr;
  if (auto *existing = world_.chunkMap().scheduler())
    return existing;
  if (!generatedLightQueue_)
    generatedLightQueue_ = std::make_shared<worldgen::GeneratedLightQueue>();
  if (!generatedLightContext_)
    generatedLightContext_ = std::make_shared<worldgen::LightOpticalContext>();
  LightService *light =
      world_.lightingEnabled() ? world_.lightService() : nullptr;
  generatedLightContext_->set(
      light ? light->opticalTable() : nullptr,
      light ? light->skyLightEnabled() : world_.dimension().hasSkyLight);

  worldgen::WorldGenSchedulerConfig config;
  int threads = generationThreads_.load(std::memory_order_relaxed);
  if (threads <= 0) {
    const unsigned hc = std::thread::hardware_concurrency();
    threads = static_cast<int>(std::clamp<unsigned>(hc / 2u, 1u, 8u));
  }
  config.threadCount = static_cast<std::size_t>(threads);
  config.asyncWorldGenLight = asyncWorldGenLight_;
  config.encodeResidencyRoot = false;
  // 并行生成引擎：挂在 World::chunkMap() 内共享 ChunkHolder 表与光照直读视图，
  // 其邻居生成视图仍只读磁盘 store；worker 只构造光照输入投递，主线程 pump 提交。
  auto &scheduler = world_.chunkMap().enableWorldGen(
      *generator_, static_cast<std::int64_t>(world_.seed),
      generationStore_.get(), generatedLightContext_,
      generatedLightQueue_.get(), config);
  keepCentersSyncedWithScheduler_ = false;
  publishGenerationKeepCenters();
  return &scheduler;
}

void WorldChunkManager::stopGenerationThread() {
  if (auto *scheduler = world_.chunkMap().scheduler()) {
    unloadEvictedGeneratedLight();
    lastGenerationStats_ = readSchedulerStats(*scheduler);
    scheduler->shutdownStreaming();
    unloadEvictedGeneratedLight();
    world_.chunkMap().disableWorldGen();
    lastGenerationStats_.cachedChunks = 0;
  }
  if (LightService *light = world_.lightService()) {
    for (const auto &[position, req] : generatedLightRequests_) {
      (void)req;
      if (!world_.isChunkLoaded(position.x, position.z))
        light->unloadChunk(position.x, position.z);
    }
  }
  if (generatedLightQueue_)
    generatedLightQueue_->clear();
  if (generatedLightContext_)
    generatedLightContext_->set(nullptr);
  generatedLightRequests_.clear();
  lastKeepCenters_.clear();
  lastKeepRadius_ = 15;
  keepCentersSyncedWithScheduler_ = false;
}

bool WorldChunkManager::requestChunkGeneration(
    const ChunkTicketPos &position, std::uint64_t epoch, int loadingLevel) {
  (void)loadingLevel;
  auto *scheduler = ensureWorldGenScheduler();
  if (!scheduler)
    return false;
  worldgen::DemandRequest request;
  request.pos = position;
  request.targetStatus = worldgen::ChunkStatusId::Full;
  request.residency = true;
  request.knownMissingOnDisk = false;
  request.epoch = epoch;
  request.gameTime = world_.gameTime();
  scheduler->submitDemand(request);
  return true;
}

void WorldChunkManager::requestBufferGeneration(const ChunkTicketPos &position,
                                                int loadingLevel) {
  if (!generator_ || !accepting() || managed_.contains(position))
    return;
  const auto status = worldgen::generationStatusForLevel(loadingLevel);
  if (!status)
    return;
  auto *scheduler = ensureWorldGenScheduler();
  if (!scheduler)
    return;
  worldgen::DemandRequest request;
  request.pos = position;
  request.targetStatus = *status;
  request.residency = false;
  request.knownMissingOnDisk = false;
  request.epoch = 0;
  request.gameTime = 0;
  scheduler->submitDemand(request);
}

void WorldChunkManager::cancelGeneration(const ChunkTicketPos &position,
                                         bool cancelResidency) {
  if (!generator_)
    return;
  if (auto *scheduler = world_.chunkMap().scheduler())
    scheduler->cancelDemand(position, cancelResidency);
}

void WorldChunkManager::requestGenerationCacheTrimForTest() {
  if (auto *scheduler = world_.chunkMap().scheduler())
    scheduler->requestAsyncTrim();
}

void WorldChunkManager::publishGenerationKeepCenters() {
  if (!generator_ || !accepting())
    return;
  auto *scheduler = world_.chunkMap().scheduler();
  if (!scheduler)
    return;
  const int keepRadius =
      tickets_.viewDistance() + ticket_levels::RadiusAroundFullChunk + 2;
  const auto &players = tickets_.players();
  bool changed = !keepCentersSyncedWithScheduler_ ||
                 keepRadius != lastKeepRadius_ ||
                 players.size() != lastKeepCenters_.size();
  if (!changed) {
    std::size_t index = 0;
    for (const auto &[id, player] : players) {
      (void)id;
      if (lastKeepCenters_[index] != player.center) {
        changed = true;
        break;
      }
      ++index;
    }
  }
  if (!changed)
    return;
  lastKeepCenters_.clear();
  lastKeepCenters_.reserve(players.size());
  for (const auto &[id, player] : players) {
    (void)id;
    lastKeepCenters_.push_back(player.center);
  }
  lastKeepRadius_ = keepRadius;
  keepCentersSyncedWithScheduler_ = true;
  scheduler->updatePriorityCenters(lastKeepCenters_, lastKeepRadius_);
  scheduler->requestAsyncTrim();
}

void WorldChunkManager::processCompletedGeneration() {
  if (!generator_)
    return;
  auto *scheduler = world_.chunkMap().scheduler();
  if (!scheduler)
    return;
  std::vector<worldgen::CompletedResidency> completed =
      scheduler->drainCompletedResidency();
  for (worldgen::CompletedResidency &item : completed) {
    if (!accepting())
      continue;
    if (!item.ok) {
      controller_->failGeneratedChunk(item.pos, item.epoch, item.detail);
      continue;
    }
    if (!item.proto) {
      controller_->failGeneratedChunk(
          item.pos, item.epoch,
          "generation scheduler did not retain the generated chunk");
      continue;
    }
    // 加载生命周期跨 Proto -> World 保持不变。
    item.proto->loadEpoch = item.epoch;
    item.proto->lightEpoch = item.epoch;

    LifecycleLoadedChunk loaded;
    loaded.position = item.pos;
    loaded.epoch = item.epoch;
    loaded.chunkX = item.pos.x;
    loaded.chunkZ = item.pos.z;
    loaded.statusName = "minecraft:full";
    loaded.generated = true;
    loaded.directEncode = true;
    loaded.isLightOn = item.proto->isLightCorrect();
    loaded.entityData = EntityChunkDataResult{
        EntityChunkDataResult::Status::Empty, {}};
    loaded.lightSubmissionGeneration =
        item.proto->lightSubmissionGeneration();
    loaded.blockTicks = item.proto->blockTicks();
    loaded.fluidTicks = item.proto->fluidTicks();
    loaded.movingPistons = item.proto->movingPistons();
    loaded.blockEntities = item.proto->pendingBlockEntities();
    loaded.entities = item.proto->entities();
    const auto &pp = item.proto->postProcessing();
    const int minSecY = item.proto->minSectionY();
    for (std::size_t s = 0; s < pp.size(); ++s) {
      const int secY = minSecY + static_cast<int>(s);
      for (std::int16_t packed : pp[s]) {
        loaded.postProcessingPositions.push_back(
            worldgen::ProtoChunk::unpackOffsetCoordinates(
                packed, item.pos, secY));
      }
    }
    const std::shared_ptr<const BaseChunk> completedProtoBase = item.proto;
    const std::uint64_t protoLightSubGen =
        item.proto->lightSubmissionGeneration();
    loaded.generatedProto = std::move(item.proto);

    auto requestMatchesCompletedProto =
        [&](const GeneratedLightRequest &req) -> bool {
      const std::weak_ptr<const BaseChunk> emptyWeak;
      const bool protoUnset =
          !req.proto.owner_before(emptyWeak) &&
          !emptyWeak.owner_before(req.proto);
      if (!protoUnset) {
        const auto locked = req.proto.lock();
        if (!locked || locked.get() != completedProtoBase.get())
          return false;
      }
      if (protoLightSubGen != 0 && req.submit != 0 &&
          req.submit != protoLightSubGen)
        return false;
      return true;
    };

    // 生成期光照：仅当 generatedLightRequests_ 中的 ProtoChunk 身份与 LightService
    // 生命周期代次均匹配当前完成的生成实例时，才接管其请求序号。
    LightService *light = world_.lightService();
    const LightService::ChunkStatus preStatus =
        light ? light->chunkStatus(item.pos.x, item.pos.z)
              : LightService::ChunkStatus{};
    std::uint64_t expectedSubmit = 0;
    std::uint64_t expectedCompute = 0;
    std::uint64_t expectedLightEpoch = 0;
    bool matchedLightRequest = false;
    if (auto found = generatedLightRequests_.find(item.pos);
        found != generatedLightRequests_.end() &&
        requestMatchesCompletedProto(found->second) &&
        (found->second.lifecycleEpoch == 0 || !preStatus.loaded ||
         preStatus.lifecycleEpoch == found->second.lifecycleEpoch)) {
      loaded.lightSubmissionGeneration = found->second.submit;
      loaded.lightComputeGeneration = found->second.compute;
      expectedSubmit = found->second.submit;
      expectedCompute = found->second.compute;
      expectedLightEpoch = found->second.lifecycleEpoch;
      matchedLightRequest = true;
    }
    if (!controller_->completeGeneratedChunkDirect(
            item.pos, item.epoch, std::move(loaded))) {
      // 仅当该坐标仍受管或仍持有 FULL 驻留需求时保留诊断文本，避免已退出的历史坐标永久滞留 errors_。
      if (managed_.contains(item.pos) ||
          tickets_.query(item.pos).loadingLevel <=
              ticket_levels::FullChunkLevel) {
        errors_[item.pos] =
            "generated chunk arrived after its demand was retired";
      } else {
        errors_.erase(item.pos);
      }
      // 迟到的结果不会再安装：仅在当前坐标未常驻 World、未切换到新的 ProtoChunk、
      // 且 generatedLightRequests_ 与 LightService 当前记录均匹配该过期生成实例时才撤销。
      if (matchedLightRequest && !world_.isChunkLoaded(item.pos.x, item.pos.z)) {
        const auto holder = world_.chunkMap().findHolder(
            packChunkKey(item.pos.x, item.pos.z));
        const bool newerProtoActive =
            holder && holder->heldKind() == HeldChunkKind::Proto &&
            holder->protoShared().get() != completedProtoBase.get();
        if (!newerProtoActive) {
          if (auto reqIt = generatedLightRequests_.find(item.pos);
              reqIt != generatedLightRequests_.end() &&
              requestMatchesCompletedProto(reqIt->second) &&
              reqIt->second.submit == expectedSubmit &&
              reqIt->second.compute == expectedCompute &&
              reqIt->second.lifecycleEpoch == expectedLightEpoch) {
            const std::uint64_t reqMaxGen =
                std::max(reqIt->second.submit, reqIt->second.compute);
            generatedLightRequests_.erase(reqIt);
            if (light != nullptr) {
              const LightService::ChunkStatus lstatus =
                  light->chunkStatus(item.pos.x, item.pos.z);
              if (lstatus.loaded &&
                  (expectedLightEpoch == 0 ||
                   lstatus.lifecycleEpoch == expectedLightEpoch) &&
                  (reqMaxGen == 0 ||
                   lstatus.submittedGeneration <= reqMaxGen)) {
                light->unloadChunk(item.pos.x, item.pos.z);
              }
            }
          }
        }
      }
      continue;
    }
    if (auto reqIt = generatedLightRequests_.find(item.pos);
        reqIt != generatedLightRequests_.end() &&
        requestMatchesCompletedProto(reqIt->second)) {
      generatedLightRequests_.erase(reqIt);
    }
  }
}

ChunkGenerationStats WorldChunkManager::generationStats() const {
  if (const auto *scheduler = world_.chunkMap().scheduler())
    return readSchedulerStats(*scheduler);
  return lastGenerationStats_;
}

bool WorldChunkManager::hasFailedGenerationWrites() const {
  return generationStore_ && generationStore_->hasFailedWrites();
}

std::vector<AsyncChunkWriteFailure>
WorldChunkManager::failedGenerationWrites() const {
  return generationStore_ ? generationStore_->failedWrites()
                          : std::vector<AsyncChunkWriteFailure>{};
}

std::size_t WorldChunkManager::retryFailedGenerationWrites() {
  return generationStore_ ? generationStore_->retryFailed() : 0;
}
} // namespace tuff
