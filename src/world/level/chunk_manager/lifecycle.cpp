#include "tuff/world/level/world_chunk_manager.hpp"
#include "tuff/world/chunk/atomic_journal.hpp"
#include "tuff/world/entity/entity_base.hpp"
#include "tuff/world/fluid/fluid.hpp"
#include "tuff/world/block/entity/piston.hpp"
#include "tuff/world/levelgen/chunk_generator.hpp"
#include "tuff/world/levelgen/worldgen_scheduler.hpp"
#include "tuff/world/level/world_observers.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <ctime>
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
  for (auto &[pos, holder] : managedHolders_) {
    (void)pos;
    if (holder)
      holder->clearPersistence();
  }
  managedHolders_.clear();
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
      [this](Entity &entity, Vec3 oldPosition, bool removed) {
        recordEntityMutation(entity, oldPosition, removed);
      };
  world_.observers().blockTickPositionReady = [this](Pos pos) {
    const ChunkTicketPos key{pos.x >> 4, pos.z >> 4};
    auto found = readiness_.find(key);
    return found != readiness_.end() && found->second.blockTicking;
  };
  world_.observers().blockEventPositionReady = [this](Pos pos) {
    const ChunkTicketPos key{pos.x >> 4, pos.z >> 4};
    auto found = readiness_.find(key);
    if (found != readiness_.end()) {
      return found->second.simulationLevel <=
             ticket_levels::BlockTickingLevel;
    }
    return tickets_.query(key).simulationLevel <=
           ticket_levels::BlockTickingLevel;
  };
  world_.observers().entityTickPositionReady = [this](Pos pos) {
    const ChunkTicketPos key{pos.x >> 4, pos.z >> 4};
    auto found = readiness_.find(key);
    return found != readiness_.end() && found->second.entityTicking;
  };
  world_.observers().randomTickPositionReady = [this](Pos pos) {
    const ChunkTicketPos key{pos.x >> 4, pos.z >> 4};
    auto found = readiness_.find(key);
    return found != readiness_.end() && found->second.randomTicking;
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
  world_.observers().chunkEntitiesLoaded = [this](int chunkX, int chunkZ) {
    const ChunkPersistenceState *chunk = findManagedChunk(chunkX, chunkZ);
    return chunk != nullptr && chunk->entityDataReady;
  };
  world_.pois().setDirtyObserver([this](int chunkX, int chunkZ) {
    recordPoiMutation(chunkX, chunkZ);
  });
  if (poiStore_) {
    const int minPoiSecY = world_.pois().minSectionY();
    const int maxPoiSecY = minPoiSecY + world_.pois().sectionCount() - 1;
    world_.pois().setChunkLoader(
        [store = poiStore_, minPoiSecY, maxPoiSecY](int cx, int cz) -> DecodedPoiChunk {
          const StoreReadResult raw = store->readChunk(ChunkTicketPos{cx, cz});
          if (raw.status == StoreReadStatus::Missing) {
            DecodedPoiChunk res;
            res.status = DecodedPoiChunk::Status::Missing;
            return res;
          }
          if (raw.status != StoreReadStatus::Found) {
            DecodedPoiChunk res;
            res.status = DecodedPoiChunk::Status::Corrupt;
            res.detail = raw.detail;
            return res;
          }
          return decodePoiChunk(raw.nbt, minPoiSecY, maxPoiSecY);
        });
    world_.pois().setChunkSaver(
        [store = poiStore_](int cx, int cz,
                            std::span<const std::uint8_t> bytes) -> bool {
          const int ts = static_cast<int>(std::time(nullptr));
          return store->writeChunk(ChunkTicketPos{cx, cz}, bytes, ts).wrote;
        });
  }
}

void WorldChunkManager::detachWorldCallbacks() {
  world_.observers().managedBlockMutationObserver = {};
  world_.observers().tickMutationObserver = {};
  world_.observers().pistonEntityMutationObserver = {};
  world_.observers().blockEntityMutationObserver = {};
  world_.observers().managedEntityMutationObserver = {};
  world_.observers().blockTickPositionReady = {};
  world_.observers().blockEventPositionReady = {};
  world_.observers().entityTickPositionReady = {};
  world_.observers().randomTickPositionReady = {};
  world_.observers().managedLightPublishedObserver = {};
  world_.observers().enderPearlTicketObserver = {};
  world_.observers().dragonTicketObserver = {};
  world_.observers().hasActiveTickets = {};
  world_.observers().chunkEntitiesLoaded = {};
  world_.pois().setDirtyObserver({});
  world_.pois().setChunkLoader({});
  world_.pois().setChunkSaver({});
  for (const auto &ent : world_.entities) {
    if (ent && ent->persistenceChunkTracked) {
      ent->persistenceChunkTracked = false;
      ent->persistenceChunkX = 0;
      ent->persistenceChunkZ = 0;
    }
  }
  trackedEntityCount_ = 0;
}

void WorldChunkManager::initializeCallbacks() {
  if (world_.observers().managedBlockMutationObserver || world_.observers().tickMutationObserver ||
      world_.observers().pistonEntityMutationObserver ||
      world_.observers().blockEntityMutationObserver ||
      world_.observers().managedEntityMutationObserver || world_.observers().blockTickPositionReady ||
      world_.observers().blockEventPositionReady ||
      world_.observers().entityTickPositionReady ||
      world_.observers().randomTickPositionReady ||
      world_.observers().managedLightPublishedObserver)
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

void WorldChunkManager::ensureAreaLoadedSync(ChunkTicketPos min,
                                             ChunkTicketPos max,
                                             AreaLoad mode) {
  if (!accepting())
    return;
  const bool search = mode == AreaLoad::PortalSearch;
  std::vector<ChunkTicketPos> missing;
  for (int cx = min.x; cx <= max.x; ++cx) {
    for (int cz = min.z; cz <= max.z; ++cz) {
      if (world_.isChunkLoaded(cx, cz))
        continue;
      if (search && portalFreeColumns_.contains({cx, cz}))
        continue;
      missing.push_back({cx, cz});
    }
  }
  if (missing.empty())
    return;
  ensureChunksLoadedSync(missing, mode == AreaLoad::Generate);
  if (!search)
    return;

  // PoiManager.ensureLoadedAndValid remembers checked columns. TUFF drops
  // POIs with terrain, so only reuse verified negatives. A positive column
  // still needs its blocks to validate the portal and calculate the exit.
  for (const auto &pos : missing) {
    if (!world_.isChunkLoaded(pos.x, pos.z) || !isManaged(pos))
      continue; // Missing, failed and timed-out reads must remain retryable.
    const auto *col = world_.pois().findColumn(pos.x, pos.z);
    if (col && (col->typeMask & poiTypeMask(PoiTypeId::NetherPortal)))
      continue;
    // Bound memory for worlds with widely scattered portal traffic.
    if (portalFreeColumns_.size() >= 4096)
      portalFreeColumns_.clear();
    portalFreeColumns_.insert(pos);
  }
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
    ChunkPersistenceState *chunk = findManagedChunk(change.position);
    if (!chunk) {
      if (change.newLevel > ticket_levels::FullChunkLevel)
        errors_.erase(change.position);
      continue;
    }
    const bool newDemand = change.newLevel <= ticket_levels::FullChunkLevel;
    chunk->setHasDemand(newDemand);
    reclassifyCooldown(change.position, *chunk);
    reclassifyDynamicRetry(change.position, *chunk);
    if (newDemand) {
      chunk->transientEventRetryScheduled = false;
      continue;
    }
    // 失去加载需求准备卸载时，若非写盘失败退避且 noDemandCooldown==0，则清除残留的
    // 常驻 10 秒自动保存冷却，使脏块可以立即落盘驱逐而不必干等冷却到期。
    if (autosaveLimits_.noDemandCooldown.count() <= 0 &&
        chunk->failedVersion == 0) {
      if (chunk->clearFlagEdge(ChunkPersistenceState::kCooldownScheduled)) {
        heldSaveCooldowns_.erase(
            {chunk->nextSaveAttempt, change.position});
        noDemandSaveCooldowns_.erase(
            {chunk->nextSaveAttempt, change.position});
      }
      chunk->nextSaveAttempt = {};
    }
    // The demand edge is the only work this socket-facing path extracts. Held
    // and unrelated resident chunks remain absent from this loop.
    if (chunk->inFlightVersion != 0) {
      enqueueDemandSaveCandidate(change.position, *chunk);
    } else if (chunk->isDirty()) {
      if (chunk->clearFlagEdge(ChunkPersistenceState::kControllerDirtyPending))
        (void)controller_->markDirty(change.position, chunk->dirtyVersion);
      enqueueDemandSaveCandidate(change.position, *chunk);
    } else {
      enqueueEvictionRetry(change.position, *chunk);
    }
  }
  refreshReadinessForChanges(update.loadingChanges, update.simulationChanges);
  pump();
}

void WorldChunkManager::pump() {
  world_.drainLightPublications();
  if (!accepting())
    return;
  observeTickTime();
  flushPendingControllerDirtySync();
  publishGenerationKeepCenters();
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
  // Matches 26.1 ChunkMap.tick (ChunkMap.java:450-457):
  // PoiManager.tick always runs regardless of level.noSave (/save-off);
  // only terrain/chunk saves and unloads are gated by autoSaveEnabled_.
  flushOffTerrainPois();
  if (autoSaveEnabled_) {
    processNoDemandSaveBudget(limit);
    processDemandSaveCandidates(remainingChecks());
    processEvictionRetries(remainingChecks());
  }
  pumpSaveStats_.inFlight = inFlightSaveCount_;
  world_.drainLightPublications();
  processLightSaveCompletions();
}

void WorldChunkManager::serverTick(bool tickChunks, bool runsNormally) {
  if (!accepting())
    return;
  if (runsNormally || !tickChunks) {
    const TicketHolderLookup holders = [this](const ChunkTicketPos &position) {
      TicketHolderState result;
      if (findManagedChunk(position) != nullptr) {
        result.present = true;
        result.readyForSaving = true;
        return result;
      }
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
  if (runsNormally && tickChunks && autoSaveEnabled_)
    processAutosaveBudget();
}

void WorldChunkManager::processSaveCompletions() {
  if (savingInFlightList_.empty())
    return;
  std::vector<SaveCandidate> saving;
  saving.swap(savingInFlightList_);
  const auto now = std::chrono::steady_clock::now();
  for (const SaveCandidate &candidate : saving) {
    ChunkPersistenceState *chunkPtr = findManagedChunk(candidate.position);
    if (!chunkPtr || chunkPtr->epoch != candidate.epoch)
      continue;
    ChunkPersistenceState &chunk = *chunkPtr;
    if (chunk.inFlightVersion == 0) {
      if (chunk.clearFlagEdge(ChunkPersistenceState::kSavingInFlight) &&
          inFlightSaveCount_ > 0) {
        --inFlightSaveCount_;
      }
      chunk.inFlightSectionMask = 0;
      chunk.inFlightSectionOverflow.clear();
      continue;
    }
    const ChunkTicketPos &position = candidate.position;
    const auto status = controller_->status(position);
    if (!status) {
      chunk.inFlightVersion = 0;
      chunk.inFlightSectionMask = 0;
      chunk.inFlightSectionOverflow.clear();
      if (chunk.clearFlagEdge(ChunkPersistenceState::kSavingInFlight) &&
          inFlightSaveCount_ > 0) {
        --inFlightSaveCount_;
      }
      continue;
    }
    const bool succeeded =
        status->savedDirtyVersion >= chunk.inFlightVersion;
    const bool failed =
        status->state == ChunkResidencyState::Resident &&
        status->failure == ChunkLoadFailure::Io &&
        status->savedDirtyVersion < chunk.inFlightVersion;
    if (!succeeded && !failed) {
      savingInFlightList_.push_back(candidate);
      continue;
    }

    const std::uint64_t completedVersion = chunk.inFlightVersion;
    finishInFlightSave(position, chunk, succeeded,
                       succeeded ? status->savedDirtyVersion : 0);
    const bool newerDirty = chunk.isDirty();

    if (succeeded) {
      // The worker root now contains the accepted section patches. Any section
      // edited while in flight remains marked in dirtySectionMask for next save.
      chunk.clearFlag(ChunkPersistenceState::kDynamicBlocked);
      if (newerDirty) {
        if (chunk.hasDemand()) {
          deferSaveCandidate(position, chunk, autosaveLimits_.cooldown);
          enqueueAutosaveCandidate(position, chunk);
        } else {
          if (chunk.clearFlagEdge(ChunkPersistenceState::kControllerDirtyPending))
            (void)controller_->markDirty(position, chunk.dirtyVersion);
          if (autosaveLimits_.noDemandCooldown.count() > 0) {
            // No-demand cooldown is consumed by bounded pump work even while
            // the game tick is frozen.
            deferSaveCandidate(position, chunk, autosaveLimits_.noDemandCooldown);
          } else {
            chunk.nextSaveAttempt = {};
            enqueueDemandSaveCandidate(position, chunk);
          }
        }
      } else if (!chunk.hasDemand()) {
        enqueueEvictionRetry(position, chunk);
      } else {
        chunk.nextSaveAttempt = now + autosaveLimits_.cooldown;
      }
    } else {
      // A failed write may have failed before mutating the worker template.
      // Retained section bits were restored into retainedSectionMask by
      // finishInFlightSave; dirtySectionMask holds newer edits for next save.
      chunk.failedVersion = completedVersion;
      deferSaveCandidate(position, chunk, autosaveLimits_.failureBackoff);
      if (chunk.hasDemand())
        enqueueAutosaveCandidate(position, chunk);
      chunk.failedVersion = 0;
    }
  }
}

void WorldChunkManager::enqueueDemandSaveCandidate(
    const ChunkTicketPos &position, ChunkPersistenceState &chunk) {
  if (chunk.setFlagEdge(ChunkPersistenceState::kDemandSaveQueued))
    demandSaveCandidates_.push_back({position, chunk.epoch});
}

void WorldChunkManager::enqueueEvictionRetry(
    const ChunkTicketPos &position, ChunkPersistenceState &chunk) {
  if (chunk.setFlagEdge(ChunkPersistenceState::kEvictionRetryQueued))
    evictionRetries_.push_back({position, chunk.epoch});
}

void WorldChunkManager::processDemandSaveCandidates(std::size_t maxEntries) {
  std::size_t entries = 0;
  std::size_t submissions = 0;
  while (entries < maxEntries && !demandSaveCandidates_.empty() &&
         pumpSaveStats_.submissions + submissions <
             autosaveLimits_.maxSubmissions &&
         inFlightSaveCount_ < autosaveLimits_.maxInFlightSaves) {
    const SaveCandidate candidate = demandSaveCandidates_.front();
    demandSaveCandidates_.pop_front();
    ++entries;
    ChunkPersistenceState *chunkPtr = findManagedChunk(candidate.position);
    if (!chunkPtr || chunkPtr->epoch != candidate.epoch)
      continue;
    ChunkPersistenceState &chunk = *chunkPtr;
    chunk.clearFlag(ChunkPersistenceState::kDemandSaveQueued);
    const ChunkTicketPos &position = candidate.position;
    if (chunk.inFlightVersion != 0)
      continue;
    if (chunk.hasDemand()) {
      // Demand returned before eviction: only the real server-tick autosave
      // path may now submit this chunk.
      enqueueAutosaveCandidate(position, chunk);
      continue;
    }
    if (!chunk.isDirty()) {
      enqueueEvictionRetry(position, chunk);
      continue;
    }
    const auto now = std::chrono::steady_clock::now();
    if (now < chunk.nextSaveAttempt) {
      deferSaveCandidate(
          position, chunk,
          std::chrono::duration_cast<std::chrono::milliseconds>(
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
    ChunkPersistenceState *chunk = findManagedChunk(candidate.position);
    if (!chunk || chunk->epoch != candidate.epoch)
      continue;
    chunk->clearFlag(ChunkPersistenceState::kEvictionRetryQueued);
    const ChunkTicketPos &position = candidate.position;
    if (chunk->hasDemand()) {
      enqueueAutosaveCandidate(position, *chunk);
      continue;
    }
    if (chunk->isDirty()) {
      if (chunk->clearFlagEdge(ChunkPersistenceState::kControllerDirtyPending))
        (void)controller_->markDirty(position, chunk->dirtyVersion);
      enqueueDemandSaveCandidate(position, *chunk);
      continue;
    }
    if (!controller_->retryEviction(position)) {
      const auto status = controller_->status(position);
      if (status && status->state == ChunkResidencyState::EvictPending)
        retryLater.push_back(position);
    }
  }
  for (const ChunkTicketPos &position : retryLater) {
    if (ChunkPersistenceState *chunk = findManagedChunk(position))
      enqueueEvictionRetry(position, *chunk);
  }
  pumpSaveStats_.candidateChecks += entries;
}

void WorldChunkManager::enqueueAutosaveCandidate(
    const ChunkTicketPos &position, ChunkPersistenceState &chunk) {
  if (!chunk.blocker.empty() || chunk.inFlightVersion != 0 ||
      chunk.hasFlag(ChunkPersistenceState::kSavingInFlight))
    return;
  if (saveOnlyOnUnload_ && chunk.generated)
    return;
  if (chunk.hasFlag(ChunkPersistenceState::kCooldownScheduled))
    return;
  const auto now = std::chrono::steady_clock::now();
  if (now < chunk.nextSaveAttempt) {
    deferSaveCandidate(
        position, chunk,
        std::chrono::duration_cast<std::chrono::milliseconds>(
            chunk.nextSaveAttempt - now));
    return;
  }
  if (chunk.setFlagEdge(ChunkPersistenceState::kAutosaveQueued))
    autosaveCandidates_.push_back({position, chunk.epoch});
}

void WorldChunkManager::reclassifyDynamicRetry(
    const ChunkTicketPos &position, ChunkPersistenceState &chunk) {
  if (!chunk.hasDemand()) {
    if (chunk.clearFlagEdge(ChunkPersistenceState::kHeldDynamicQueued) &&
        chunk.setFlagEdge(ChunkPersistenceState::kNoDemandDynamicQueued))
      noDemandDynamicRetries_.push_back({position, chunk.epoch});
  } else if (chunk.clearFlagEdge(
                 ChunkPersistenceState::kNoDemandDynamicQueued) &&
             chunk.setFlagEdge(ChunkPersistenceState::kHeldDynamicQueued)) {
    heldDynamicRetries_.push_back({position, chunk.epoch});
  }
}

void WorldChunkManager::reclassifyCooldown(
    const ChunkTicketPos &position, ChunkPersistenceState &chunk) {
  if (!chunk.hasFlag(ChunkPersistenceState::kCooldownScheduled))
    return;
  heldSaveCooldowns_.erase({chunk.nextSaveAttempt, position});
  noDemandSaveCooldowns_.erase({chunk.nextSaveAttempt, position});
  if (!chunk.hasDemand())
    noDemandSaveCooldowns_.insert({chunk.nextSaveAttempt, position});
  else
    heldSaveCooldowns_.insert({chunk.nextSaveAttempt, position});
}

void WorldChunkManager::deferSaveCandidate(
    const ChunkTicketPos &position, ChunkPersistenceState &chunk,
    std::chrono::milliseconds delay) {
  if (chunk.hasFlag(ChunkPersistenceState::kCooldownScheduled))
    return;
  chunk.nextSaveAttempt = std::chrono::steady_clock::now() + delay;
  chunk.setFlag(ChunkPersistenceState::kCooldownScheduled);
  reclassifyCooldown(position, chunk);
}

void WorldChunkManager::enqueueDynamicRetry(
    const ChunkTicketPos &position, ChunkPersistenceState &chunk) {
  if (!chunk.hasDemand()) {
    if (chunk.setFlagEdge(ChunkPersistenceState::kNoDemandDynamicQueued))
      noDemandDynamicRetries_.push_back({position, chunk.epoch});
  } else if (chunk.setFlagEdge(ChunkPersistenceState::kHeldDynamicQueued)) {
    heldDynamicRetries_.push_back({position, chunk.epoch});
  }
}

void WorldChunkManager::noteDynamicBlocker(
    const ChunkTicketPos &position, ChunkPersistenceState &chunk,
    std::string reason) {
  chunk.setFlag(ChunkPersistenceState::kDynamicBlocked);
  errors_[position] = std::move(reason);
  enqueueDynamicRetry(position, chunk);
}

void WorldChunkManager::processNoDemandSaveBudget(
    std::size_t maxEntries) {
  std::size_t entries = 0;
  std::size_t submissions = 0;
  bool dynamicChecked = false;
  while (entries < maxEntries &&
         pumpSaveStats_.submissions + submissions <
             autosaveLimits_.maxSubmissions &&
         inFlightSaveCount_ < autosaveLimits_.maxInFlightSaves) {
    const auto now = std::chrono::steady_clock::now();
    if (!noDemandSaveCooldowns_.empty() &&
        noDemandSaveCooldowns_.begin()->first <= now) {
      const ChunkTicketPos position =
          noDemandSaveCooldowns_.begin()->second;
      noDemandSaveCooldowns_.erase(noDemandSaveCooldowns_.begin());
      ++entries;
      ChunkPersistenceState *chunk = findManagedChunk(position);
      if (!chunk)
        continue;
      if (chunk->hasDemand()) {
        reclassifyCooldown(position, *chunk);
        enqueueAutosaveCandidate(position, *chunk);
        continue;
      }
      chunk->clearFlag(ChunkPersistenceState::kCooldownScheduled);
      if (processAutosaveCandidate(position, *chunk, now))
        ++submissions;
      continue;
    }
    if (dynamicChecked || noDemandDynamicRetries_.empty())
      break;
    const SaveCandidate candidate = noDemandDynamicRetries_.front();
    noDemandDynamicRetries_.pop_front();
    dynamicChecked = true;
    ++entries;
    ChunkPersistenceState *chunk = findManagedChunk(candidate.position);
    if (!chunk || chunk->epoch != candidate.epoch ||
        !chunk->clearFlagEdge(ChunkPersistenceState::kNoDemandDynamicQueued))
      continue;
    if (chunk->hasDemand()) {
      enqueueAutosaveCandidate(candidate.position, *chunk);
      enqueueDynamicRetry(candidate.position, *chunk);
      continue;
    }
    std::string reason;
    if (persistenceBlocker(candidate.position, reason)) {
      noteDynamicBlocker(candidate.position, *chunk, std::move(reason));
      continue;
    }
    chunk->clearFlag(ChunkPersistenceState::kDynamicBlocked);
    if (processAutosaveCandidate(candidate.position, *chunk, now))
      ++submissions;
  }
  pumpSaveStats_.candidateChecks += entries;
  pumpSaveStats_.submissions += submissions;
}

bool WorldChunkManager::processAutosaveCandidate(
    const ChunkTicketPos &position, ChunkPersistenceState &chunk,
    std::chrono::steady_clock::time_point now) {
  if (chunk.inFlightVersion != 0 ||
      chunk.hasFlag(ChunkPersistenceState::kSavingInFlight) ||
      !chunk.isDirty() || !chunk.blocker.empty())
    return false;
  if (now < chunk.nextSaveAttempt) {
    deferSaveCandidate(
        position, chunk,
        std::chrono::duration_cast<std::chrono::milliseconds>(
            chunk.nextSaveAttempt - now));
    return false;
  }
  return scheduleSave(position, chunk, false);
}

void WorldChunkManager::processAutosaveBudget() {
  autosaveStats_ = {};
  autosaveStats_.inFlight = inFlightSaveCount_;
  autosaveStats_.queued = autosaveCandidates_.size() +
                          heldSaveCooldowns_.size() +
                          heldDynamicRetries_.size();
  if (!autoSaveEnabled_)
    return;
  const bool hasTimeBudget =
      autosaveLimits_.candidateTimeBudget > std::chrono::milliseconds{0};
  const auto deadline = std::chrono::steady_clock::now() +
                        autosaveLimits_.candidateTimeBudget;
  if (autosaveLimits_.maxInFlightSaves == 0 ||
      inFlightSaveCount_ >= autosaveLimits_.maxInFlightSaves)
    return;

  const bool preferDynamic = preferHeldDynamic_;
  preferHeldDynamic_ = !preferHeldDynamic_;
  bool dynamicAttempted = false;
  while (autosaveStats_.candidateChecks <
             autosaveLimits_.maxCandidateChecks &&
         autosaveStats_.submissions < autosaveLimits_.maxSubmissions &&
         inFlightSaveCount_ < autosaveLimits_.maxInFlightSaves) {
    const auto now = std::chrono::steady_clock::now();
    if (hasTimeBudget && autosaveStats_.candidateChecks > 0 && now >= deadline)
      break;
    if (!heldSaveCooldowns_.empty() &&
        heldSaveCooldowns_.begin()->first <= now) {
      const ChunkTicketPos position = heldSaveCooldowns_.begin()->second;
      heldSaveCooldowns_.erase(heldSaveCooldowns_.begin());
      ++autosaveStats_.candidateChecks;
      ChunkPersistenceState *chunk = findManagedChunk(position);
      if (!chunk)
        continue;
      if (!chunk->hasDemand()) {
        reclassifyCooldown(position, *chunk);
        continue;
      }
      chunk->clearFlag(ChunkPersistenceState::kCooldownScheduled);
      if (processAutosaveCandidate(position, *chunk, now))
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
      ChunkPersistenceState *chunk = findManagedChunk(candidate.position);
      if (!chunk || chunk->epoch != candidate.epoch ||
          !chunk->clearFlagEdge(ChunkPersistenceState::kHeldDynamicQueued))
        continue;
      if (!chunk->hasDemand()) {
        enqueueDynamicRetry(candidate.position, *chunk);
        continue;
      }
      std::string reason;
      if (persistenceBlocker(candidate.position, reason)) {
        noteDynamicBlocker(candidate.position, *chunk, std::move(reason));
        continue;
      }
      chunk->clearFlag(ChunkPersistenceState::kDynamicBlocked);
      if (processAutosaveCandidate(candidate.position, *chunk, now))
        ++autosaveStats_.submissions;
      continue;
    }
    if (autosaveCandidates_.empty())
      break;
    const SaveCandidate candidate = autosaveCandidates_.front();
    autosaveCandidates_.pop_front();
    ChunkPersistenceState *chunk = findManagedChunk(candidate.position);
    ++autosaveStats_.candidateChecks;
    if (chunk && chunk->epoch == candidate.epoch) {
      chunk->clearFlag(ChunkPersistenceState::kAutosaveQueued);
      if (processAutosaveCandidate(candidate.position, *chunk, now))
        ++autosaveStats_.submissions;
    }
  }
  autosaveStats_.inFlight = inFlightSaveCount_;
  autosaveStats_.queued = autosaveCandidates_.size() +
                          heldSaveCooldowns_.size() +
                          heldDynamicRetries_.size();
}

std::vector<std::pair<int, int>> WorldChunkManager::managedChunks() const {
  std::vector<std::pair<int, int>> result;
  result.reserve(managedHolders_.size());
  for (const auto &[position, holder] : managedHolders_) {
    (void)holder;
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
  ChunkPersistenceState *chunk = findManagedChunk(position);
  if (!chunk || inFlightSaveCount_ >= autosaveLimits_.maxInFlightSaves)
    return false;
  chunk->failedVersion = 0;
  const bool queued = scheduleSave(position, *chunk, true);
  pump();
  return queued;
}

void WorldChunkManager::flushOffTerrainPois() {
  if (!poiStore_ || dirtyOffTerrainPois_.empty())
    return;
  std::vector<ChunkTicketPos> positions(dirtyOffTerrainPois_.begin(),
                                        dirtyOffTerrainPois_.end());
  dirtyOffTerrainPois_.clear();
  for (const ChunkTicketPos &pos : positions) {
    if (managedHolders_.contains(pos))
      continue;
    if (!world_.pois().flushChunk(pos.x, pos.z))
      dirtyOffTerrainPois_.insert(pos);
  }
}

std::size_t WorldChunkManager::saveAllDirtyChunks(bool flush,
                                                  std::string *errorOut,
                                                  bool waitForWrites) {
  if (errorOut)
    errorOut->clear();
  const auto fail = [&](std::string reason) {
    if (!errorOut)
      std::cerr << "CHUNK_SAVE_ERROR " << reason << '\n';
    else if (errorOut->empty())
      *errorOut = std::move(reason);
  };
  if (!accepting()) {
    fail("chunk manager is closing");
    return 0;
  }
  observeTickTime();
  flushPendingControllerDirtySync();
  world_.drainLightPublications();
  processLightSaveCompletions();
  flushOffTerrainPois();
  if (poiStore_) {
    for (auto &[position, holder] : managedHolders_) {
      ChunkPersistenceState *chunk = holder ? holder->persistence() : nullptr;
      if (!chunk)
        continue;
      if (const PoiChunkColumn *poiCol =
              world_.pois().findColumn(position.x, position.z);
          poiCol != nullptr && poiCol->dirty && !chunk->poiDirty) {
        chunk->poiDirty = true;
        chunk->poiDirtyRevision = poiCol->revision;
        ++chunk->dirtyVersion;
        if (!chunk->hasDemand()) {
          chunk->clearFlag(ChunkPersistenceState::kControllerDirtyPending);
          (void)controller_->markDirty(position, chunk->dirtyVersion);
        } else if (chunk->setFlagEdge(
                       ChunkPersistenceState::kControllerDirtyPending)) {
          pendingControllerDirtySync_.push_back({position, chunk->epoch});
        }
      }
    }
  }
  std::size_t submitted = 0;
  const auto submitDirty = [&](bool initial) {
    for (auto &[position, holder] : managedHolders_) {
      ChunkPersistenceState *chunk = holder ? holder->persistence() : nullptr;
      if (!chunk || !chunk->isDirty() || chunk->inFlightVersion != 0 ||
          !chunk->blocker.empty())
        continue;
      // Retry previous failures on a new command, but do not spin on a
      // dynamic blocker or a failed worker write within this command.
      if (!initial) {
        if (chunk->hasFlag(ChunkPersistenceState::kDynamicBlocked))
          continue;
        const auto status = controller_->status(position);
        if (status && status->failure == ChunkLoadFailure::Io)
          continue;
      }
      if (scheduleSave(position, *chunk, /*forceRetry=*/true))
        ++submitted;
    }
  };
  submitDirty(true);
  if (flush || waitForWrites) {
    for (int pass = 0; pass < 2000; ++pass) {
      controller_->drain();
      processSaveCompletions();
      world_.drainLightPublications();
      processLightSaveCompletions();
      flushOffTerrainPois();
      if (inFlightSaveCount_ == 0) {
        // A pre-existing write may have covered only an older revision.
        submitDirty(false);
        if (inFlightSaveCount_ == 0)
          break;
      }
      std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    for (const auto &[position, holder] : managedHolders_) {
      const auto *chunk = holder ? holder->persistence() : nullptr;
      if (!chunk)
        continue;
      std::string reason = chunk->blocker;
      // An unsupported entity may block persistence without having produced
      // a dirty snapshot. Recheck live state instead of trusting stale errors.
      if (!chunk->isDirty() && !chunk->inFlightVersion && reason.empty() &&
          !persistenceBlocker(position, reason))
        continue;
      if (chunk->inFlightVersion) {
        reason = "timed out waiting for chunk write";
      } else if (reason.empty()) {
        if (const auto it = errors_.find(position); it != errors_.end())
          reason = it->second;
        else if (const auto status = controller_->status(position);
                 status && status->failure == ChunkLoadFailure::Io)
          reason = status->detail;
      }
      fail("chunk (" + std::to_string(position.x) + ", " +
           std::to_string(position.z) + "): " +
           (reason.empty() ? "dirty chunk was not saved" : reason));
      break;
    }
    if (inFlightSaveCount_ != 0)
      fail("timed out waiting for chunk writes");
    if (generationStore_ && !generationStore_->flushPending())
      fail("generated chunk write failed");
  }
  if (flush) {
    (void)world_.pois().flushDirty();
    if (poiStore_ && world_.pois().hasDirtyChunks())
      fail("POI write failed");
    const auto sync = [&](const auto &store, const char *name) {
      std::string detail;
      if (store && !store->syncAll(&detail))
        fail(std::string(name) + " syncAll failed" +
             (detail.empty() ? "" : ": " + detail));
    };
    sync(terrainStore_, "terrain");
    sync(entityStore_, "entity");
    sync(poiStore_, "POI");
  } else if (!dirtyOffTerrainPois_.empty()) {
    fail("off-terrain POI write failed");
  }
  return submitted;
}

std::optional<ManagedChunkInfo>
WorldChunkManager::managedStatus(const ChunkTicketPos &position) const {
  const ChunkPersistenceState *managed = findManagedChunk(position);
  if (managed == nullptr && !errors_.contains(position))
    return std::nullopt;
  auto lifecycle = lifecycleStatus(position);
  if (!lifecycle)
    return std::nullopt;
  ManagedChunkInfo result;
  result.lifecycle = std::move(*lifecycle);
  if (const LightService *light = world_.lightService())
    result.light = light->chunkStatus(position.x, position.z);
  if (managed != nullptr)
    result.blocker = managed->blocker;
  if (auto error = errors_.find(position); error != errors_.end())
    result.error = error->second;
  return result;
}

bool WorldChunkManager::isManaged(const ChunkTicketPos &position) const {
  return findManagedChunk(position) != nullptr;
}

std::optional<ChunkLifecycleStatus>
WorldChunkManager::lifecycleStatus(const ChunkTicketPos &position) const {
  ChunkPersistenceState *chunk = findManagedChunk(position);
  if (chunk &&
      chunk->clearFlagEdge(ChunkPersistenceState::kControllerDirtyPending)) {
    (void)controller_->markDirty(position, chunk->dirtyVersion);
  }
  return controller_->status(position);
}
ChunkTickReadiness
WorldChunkManager::tickReadiness(const ChunkTicketPos &position) const {
  auto found = readiness_.find(position);
  if (found != readiness_.end())
    return found->second;
  return findManagedChunk(position) != nullptr ? computeReadiness(position)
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
  flushPendingControllerDirtySync();

  std::vector<ChunkTicketPos> initiallyManaged;
  initiallyManaged.reserve(managedHolders_.size());
  for (const auto &[position, holder] : managedHolders_) {
    (void)holder;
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
      flushOffTerrainPois();
      for (auto &[position, holder] : managedHolders_) {
        ChunkPersistenceState *chunk = holder ? holder->persistence() : nullptr;
        if (!chunk)
          continue;
        if (const PoiChunkColumn *poiCol =
                world_.pois().findColumn(position.x, position.z);
            poiCol != nullptr && poiCol->dirty && !chunk->poiDirty) {
          chunk->poiDirty = true;
          chunk->poiDirtyRevision = poiCol->revision;
          ++chunk->dirtyVersion;
          chunk->clearFlag(ChunkPersistenceState::kControllerDirtyPending);
          (void)controller_->markDirty(position, chunk->dirtyVersion);
        }
      }
    }
    for (;;) {
      bool queued = false;
      bool waiting = false;
      for (auto &[position, holder] : managedHolders_) {
        ChunkPersistenceState *chunkPtr =
            holder ? holder->persistence() : nullptr;
        if (!chunkPtr)
          continue;
        ChunkPersistenceState &chunk = *chunkPtr;
        if (chunk.clearFlagEdge(ChunkPersistenceState::kControllerDirtyPending))
          (void)controller_->markDirty(position, chunk.dirtyVersion);
        auto status = controller_->status(position);
        if (!status)
          continue;
        if (chunk.inFlightVersion != 0 &&
            status->savedDirtyVersion >= chunk.inFlightVersion) {
          finishInFlightSave(position, chunk, true, status->savedDirtyVersion);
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
          noteDynamicBlocker(position, chunk, std::move(dynamicReason));
          continue;
        }
        chunk.clearFlag(ChunkPersistenceState::kDynamicBlocked);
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
        for (auto &[position, holder] : managedHolders_) {
          ChunkPersistenceState *chunkPtr =
              holder ? holder->persistence() : nullptr;
          if (!chunkPtr)
            continue;
          ChunkPersistenceState &chunk = *chunkPtr;
          if (chunk.clearFlagEdge(ChunkPersistenceState::kControllerDirtyPending))
            (void)controller_->markDirty(position, chunk.dirtyVersion);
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
            finishInFlightSave(position, chunk, true,
                               refreshed->savedDirtyVersion);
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
      ChunkPersistenceState *chunkPtr = findManagedChunk(position);
      if (!chunkPtr)
        continue;
      ChunkPersistenceState &chunk = *chunkPtr;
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
        if (ChunkPersistenceState *chunk = findManagedChunk(position))
          chunk->setHasDemand(false);
        else
          continue;
        controller_->updateDemand(position, ticket_levels::NoTicketSource);
        (void)controller_->retryEviction(position);
        // All live-world saves have settled. Unloading a chunk can publish a
        // boundary relight for its neighbours. Do not dirty their saved
        // versions with light from a partially dismantled world. Keep draining
        // IO and checking eviction failures, including any real late writes.
        controller_->drain();
      }
      for (const ChunkTicketPos &position : initiallyManaged) {
        ChunkPersistenceState *chunkPtr = findManagedChunk(position);
        if (!chunkPtr || unsaved.contains(position))
          continue;
        const auto status = controller_->status(position);
        ChunkShutdownIssue issue;
        issue.position = position;
        issue.state = status ? status->state : ChunkResidencyState::Absent;
        issue.dirtyVersion = status ? status->dirtyVersion : 0;
        issue.savedDirtyVersion = status ? status->savedDirtyVersion : 0;
        issue.error = chunkPtr->blocker.empty()
                          ? "managed chunk could not be evicted during shutdown"
                          : chunkPtr->blocker;
        unsaved.insert(position);
        result.unsavedChunks.push_back(std::move(issue));
      }
    }

    if (poiStore_) {
      flushOffTerrainPois();
      (void)world_.pois().flushDirty();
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
    // No more saves can be scheduled after the storage worker closes.
    controller_->drain();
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
      if (!isManaged(position))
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

  worldgen::WorldGenSchedulerConfig config;
  int threads = generationThreads_.load(std::memory_order_relaxed);
  if (threads <= 0) {
    const unsigned hc = std::thread::hardware_concurrency();
    threads = static_cast<int>(std::clamp<unsigned>(hc / 2u, 1u, 8u));
  }
  config.threadCount = static_cast<std::size_t>(threads);
  config.encodeResidencyRoot = false;
  // 并行生成引擎：挂在 World::chunkMap() 内共享 ChunkHolder 表；光照仅在区块进入
  // World 时由主线程统一登记进 LightService。
  auto &scheduler = world_.chunkMap().enableWorldGen(
      *generator_, static_cast<std::int64_t>(world_.seed),
      generationStore_.get(), config);
  keepCentersSyncedWithScheduler_ = false;
  publishGenerationKeepCenters();
  return &scheduler;
}

void WorldChunkManager::stopGenerationThread() {
  if (auto *scheduler = world_.chunkMap().scheduler()) {
    lastGenerationStats_ = readSchedulerStats(*scheduler);
    scheduler->shutdownStreaming();
    world_.chunkMap().disableWorldGen();
    lastGenerationStats_.cachedChunks = 0;
  }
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
  if (!generator_ || !accepting() || isManaged(position))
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
    loaded.generatedProto = std::move(item.proto);

    if (!controller_->completeGeneratedChunkDirect(
            item.pos, item.epoch, std::move(loaded))) {
      // 仅当该坐标仍受管或仍持有 FULL 驻留需求时保留诊断文本，避免已退出的历史坐标永久滞留 errors_。
      if (isManaged(item.pos) ||
          tickets_.query(item.pos).loadingLevel <=
              ticket_levels::FullChunkLevel) {
        errors_[item.pos] =
            "generated chunk arrived after its demand was retired";
      } else {
        errors_.erase(item.pos);
      }
      continue;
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
