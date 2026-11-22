#include "world/level/internal.hpp"

#include "redstone/world/entity/entity_codec.hpp"
#include "redstone/world/light/chunk_input.hpp"
#include "redstone/world/levelgen/biome_source.hpp"
// S-4：World 的 naturalSpawnScratch_ 是指向未完整类型的 unique_ptr，
// 析构函数在本编译单元定义，因此必须在这里看到完整定义。
#include "redstone/world/level/spawning/natural_spawner.hpp"

#include <iostream>
#include <set>
#include <span>
#include <string>
#include <vector>

namespace redstone {
namespace {

// 生成期实体标签 -> 主线程实体对象。对应 26.1 `ChunkStatusTasks.postLoadProtoChunk`
//（`ChunkStatusTasks.java:200-205`）里的
// `EntityType.loadEntitiesRecursive(entities, level, EntitySpawnReason.LOAD)`。
//
// 只在主线程调用（`World::installGeneratedProtoChunk` / `WorldChunkManager::installLoaded`）：
// worker 只产出 `nbt::Tag`。这里负责「结构校验 + 反序列化」，注册进 `World` 由调用方在
// 区块安装之后完成，失败时返回 false 并带出原因（绝不静默丢弃实体）。
bool decodeGeneratedEntityTags(World &world, std::span<const nbt::Tag> tags,
                               std::vector<std::shared_ptr<Entity>> &out,
                               std::string &error) {
  std::set<std::array<std::int32_t, 4>> seenUuids;
  for (const nbt::Tag &tag : tags) {
    if (tag.type != 10) {
      error = "generated entity tag must be TAG_Compound";
      return false;
    }
    const nbt::Tag *uuidTag = tag.get("UUID");
    if (uuidTag == nullptr || uuidTag->type != 11 ||
        uuidTag->ints.size() != 4) {
      error = "generated entity tag UUID must be IntArray[4]";
      return false;
    }
    const std::array<std::int32_t, 4> uuid{
        uuidTag->ints[0], uuidTag->ints[1], uuidTag->ints[2], uuidTag->ints[3]};
    if (uuid == std::array<std::int32_t, 4>{}) {
      error = "generated entity has a zero UUID";
      return false;
    }
    // 生成 worker 用线程本地 PRNG 分配 UUID；主线程注册前必须重新确认全局唯一，
    // 与 `World::addEntityWithId` 的重复检查保持同一判据。
    if (!seenUuids.insert(uuid).second || world.hasEntityUuid(uuid)) {
      error = "generated entity UUID collides with an existing entity";
      return false;
    }
    entity_codec::DecodedGeneralEntity decoded =
        entity_codec::decodeEntityNbt(world, tag);
    if (decoded.status != entity_codec::DecodeStatus::Ok || !decoded.entity) {
      error = "generated entity cannot be materialized: " + decoded.detail;
      return false;
    }
    for (const auto &owned : decoded.entities) {
      if (!owned || owned == decoded.entity)
        continue;
      if (owned->uuid == std::array<std::int32_t, 4>{} ||
          !seenUuids.insert(owned->uuid).second ||
          world.hasEntityUuid(owned->uuid)) {
        error = "generated passenger entity has zero or duplicate UUID";
        return false;
      }
    }
    out.push_back(std::move(decoded.entity));
  }
  return true;
}

} // namespace

World::World(int minY, int maxY, int maxNeighborUpdates)
    : chunkMap_(std::make_unique<ChunkMap>(this)),
      entityManager_(std::make_unique<EntitySectionManager>(this)), minY_(minY),
      maxY_(maxY), maxUpdates_(maxNeighborUpdates),
      tickQueue_(std::make_unique<BlockTickQueue>()),
      fluidTickQueue_(std::make_unique<FluidTickQueue>()),
      poiStorage_(std::make_unique<PoiStorage>(minY, maxY)),
      blockEventQueue_(std::make_unique<BlockEventQueue>()) {
  // Chunk section storage is a fixed inline array; reject a taller dimension
  // instead of silently truncating sections or indexing out of bounds.
  if (sectionCount() > kSectionCapacity)
    throw std::invalid_argument(
        "World: vertical range needs more than kSectionCapacity sections");
  dimension_.minY = minY;
  dimension_.height = maxY - minY;
  dimension_.logicalHeight = dimension_.height;
  cleanup_.manager = std::make_shared<PeriodicCleanupManager>();
  registerTickCleanupTasks();
}

World::CleanupRegistryHandle::~CleanupRegistryHandle() { unregisterAll(); }

World::CleanupRegistryHandle &
World::CleanupRegistryHandle::operator=(CleanupRegistryHandle &&other) noexcept {
  if (this != &other) {
    unregisterAll();
    manager = std::move(other.manager);
    autoAdvance = other.autoAdvance;
    blockTickTaskId = std::exchange(other.blockTickTaskId, 0);
    fluidTickTaskId = std::exchange(other.fluidTickTaskId, 0);
    lightTaskId = std::exchange(other.lightTaskId, 0);
  }
  return *this;
}

void World::CleanupRegistryHandle::unregisterAll() {
  if (!manager)
    return;
  if (lightTaskId != 0) {
    manager->unregisterTask(lightTaskId);
    lightTaskId = 0;
  }
  if (blockTickTaskId != 0) {
    manager->unregisterTask(blockTickTaskId);
    blockTickTaskId = 0;
  }
  if (fluidTickTaskId != 0) {
    manager->unregisterTask(fluidTickTaskId);
    fluidTickTaskId = 0;
  }
}

void World::registerTickCleanupTasks() {
  if (!cleanup_.manager)
    return;
  if (cleanup_.blockTickTaskId == 0 && tickQueue_) {
    BlockTickQueue *queue = tickQueue_.get();
    cleanup_.blockTickTaskId = cleanup_.manager->registerTask(
        "block_ticks", [queue](CleanupExecutionGate::Lease &) {
          queue->compactContainers();
          return true;
        });
  }
  if (cleanup_.fluidTickTaskId == 0 && fluidTickQueue_) {
    FluidTickQueue *queue = fluidTickQueue_.get();
    cleanup_.fluidTickTaskId = cleanup_.manager->registerTask(
        "fluid_ticks", [queue](CleanupExecutionGate::Lease &) {
          queue->compactContainers();
          return true;
        });
  }
}

void World::registerLightCleanupTask() {
  if (!cleanup_.manager || !lightService_ || cleanup_.lightTaskId != 0)
    return;
  LightService *service = lightService_.get();
  cleanup_.lightTaskId = cleanup_.manager->registerTask(
      "light_task_queues",
      [service](CleanupExecutionGate::Lease &lease) {
        if (!service->needsTaskQueueCompact())
          return false;
        return service->requestTaskQueueCompact(std::move(lease));
      });
}

void World::unregisterLightCleanupTask() {
  if (cleanup_.manager && cleanup_.lightTaskId != 0) {
    cleanup_.manager->unregisterTask(cleanup_.lightTaskId);
    cleanup_.lightTaskId = 0;
  }
}

void World::setCleanupManager(std::shared_ptr<PeriodicCleanupManager> manager,
                              bool autoAdvance) {
  cleanup_.unregisterAll();
  cleanup_.manager =
      manager ? std::move(manager) : std::make_shared<PeriodicCleanupManager>();
  cleanup_.autoAdvance = autoAdvance;
  registerTickCleanupTasks();
  registerLightCleanupTask();
}

World::World(DimensionTypeSpec dimension, int maxNeighborUpdates,
             std::string_view dimensionId)
    : World(dimension.minY, dimension.maxY(), maxNeighborUpdates) {
  validateEngineDimensionType(dimension, kSectionCapacity);
  setDimension(std::move(dimension), dimensionId);
}

void World::setDimension(DimensionTypeSpec dimension,
                         std::string_view dimensionId) {
  validateEngineDimensionType(dimension, kSectionCapacity);
  if (dimension.minY != minY_ || dimension.maxY() != maxY_) {
    throw std::invalid_argument(
        "World::setDimension: vertical range does not match world bounds");
  }
  const std::string resolvedId = dimensionId.empty()
                                     ? (dimension.id.empty()
                                            ? std::string("minecraft:overworld")
                                            : normalizeDimensionId(dimension.id))
                                     : normalizeDimensionId(dimensionId);
  dimension_ = std::move(dimension);
  if (dimension_.id.empty())
    dimension_.id = resolvedId;
  dimensionId_ = resolvedId;
  customSpawnersEnabled = (resolvedId == "minecraft:overworld");
  waterEvaporates = dimension_.waterEvaporates;
  fastLava = dimension_.fastLava;
  baseSkyLightLevel_ =
      (!dimension_.hasSkyLight && dimension_.hasCeiling) ? 4.0f : 15.0f;
  if (!canHaveWeather()) {
    oRainLevel = 0.0f;
    rainLevel = 0.0f;
    oThunderLevel = 0.0f;
    thunderLevel = 0.0f;
  }
  updateSkyBrightness();
}
World::~World() {
  disableLighting();
  cleanup_.unregisterAll();
  if (chunkMap_)
    chunkMap_->disableWorldGen();
  chunkMap_.reset();
  entityManager_.reset();
}
World::World(World &&other) noexcept
    : log(std::move(other.log)),
      blockEntityTicker(std::move(other.blockEntityTicker)),
      blockUpdateObserver(std::move(other.blockUpdateObserver)),
      fallingBlockLandObserver(std::move(other.fallingBlockLandObserver)),
      blockEventObserver(std::move(other.blockEventObserver)),
      lightPublicationObserver(std::move(other.lightPublicationObserver)),
      lightChunkLifecycleObserver(std::move(other.lightChunkLifecycleObserver)),
      blockUpdatesBroadcastObserver(
          std::move(other.blockUpdatesBroadcastObserver)),
      entityTrackingBroadcastObserver(
          std::move(other.entityTrackingBroadcastObserver)),
      entityAddedObserver(std::move(other.entityAddedObserver)),
      entityRemovedObserver(std::move(other.entityRemovedObserver)),
      entityTakenObserver(std::move(other.entityTakenObserver)),
      nightSkippedObserver(std::move(other.nightSkippedObserver)),
      weatherEventObserver(std::move(other.weatherEventObserver)),
      explosionObserver(std::move(other.explosionObserver)),
      unsupportedRandomTickObserver(
          std::move(other.unsupportedRandomTickObserver)),
      managedBlockMutationObserver(
          std::move(other.managedBlockMutationObserver)),
      tickMutationObserver(std::move(other.tickMutationObserver)),
      pistonEntityMutationObserver(
          std::move(other.pistonEntityMutationObserver)),
      blockEntityMutationObserver(
          std::move(other.blockEntityMutationObserver)),
      managedEntityMutationObserver(
          std::move(other.managedEntityMutationObserver)),
      enderPearlTicketObserver(std::move(other.enderPearlTicketObserver)),
      minecartImprovements(other.minecartImprovements),
      blockTickPositionReady(std::move(other.blockTickPositionReady)),
      entityTickPositionReady(std::move(other.entityTickPositionReady)),
      heightmapScanStats(other.heightmapScanStats),
      genericBlockEntityTickers(std::move(other.genericBlockEntityTickers)),
      pendingGenericBlockEntityTickers_(
          std::move(other.pendingGenericBlockEntityTickers_)),
      tickingGenericBlockEntities_(other.tickingGenericBlockEntities_),
      pistonTickerSlots(std::move(other.pistonTickerSlots)),
      pistonTickers(std::move(other.pistonTickers)),
      pendingPistonTickers(std::move(other.pendingPistonTickers)),
      tickingPistonBlockEntities(other.tickingPistonBlockEntities),
      containerTickStats(other.containerTickStats),
      containerTickerSlots(std::move(other.containerTickerSlots)),
      containerTickers(std::move(other.containerTickers)),
      pendingContainerTickers(std::move(other.pendingContainerTickers)),
      tickingContainerBlockEntities(other.tickingContainerBlockEntities),
      currentContainerTickerIndex_(other.currentContainerTickerIndex_),
      hopperItemWatchersBySection_(
          std::move(other.hopperItemWatchersBySection_)),
      hopperBlockWatchersByPos_(std::move(other.hopperBlockWatchersByPos_)),
      entities(std::move(other.entities)),
      nextEntityId(other.nextEntityId),
      random(std::move(other.random)),
      seed(other.seed),
      explosionStats(other.explosionStats),
      clipCalls(other.clipCalls),
      clipCells(other.clipCells),
      pistonNoClip(other.pistonNoClip),
      pistonCompletionObserver(std::move(other.pistonCompletionObserver)),
      tntExplodes(other.tntExplodes),
      waterSourceConversion(other.waterSourceConversion),
      lavaSourceConversion(other.lavaSourceConversion),
      spreadVines(other.spreadVines),
      fireSpreadRadiusAroundPlayer(other.fireSpreadRadiusAroundPlayer),
      waterEvaporates(other.waterEvaporates),
      fastLava(other.fastLava),
      fireSpreadPlayerPositions(std::move(other.fireSpreadPlayerPositions)),
      randomTickSpeed(other.randomTickSpeed),
      traceUpdates(other.traceUpdates),
      difficulty(other.difficulty),
      worldSpawn(other.worldSpawn),
      skyDarken(other.skyDarken),
      // S-2/S-4 运行期状态必须随 World 一起迁移；
      // naturalSpawnScratch_ 故意不迁移（内部持有指向旧 World
      // 的 Entity*/World* 坐标缓存，不能跨实例复用），新实例会懒创建。
      seaLevel(other.seaLevel),
      clearWeatherTime(other.clearWeatherTime),
      raining(other.raining),
      rainTime(other.rainTime),
      thundering(other.thundering),
      thunderTime(other.thunderTime),
      oRainLevel(other.oRainLevel),
      rainLevel(other.rainLevel),
      oThunderLevel(other.oThunderLevel),
      thunderLevel(other.thunderLevel),
      advanceWeather(other.advanceWeather),
      maxSnowAccumulationHeight(other.maxSnowAccumulationHeight),
      surfaceSlimeSpawnChance(other.surfaceSlimeSpawnChance),
      spawnMobs(other.spawnMobs),
      spawnMonsters(other.spawnMonsters),
      spawnPatrols(other.spawnPatrols),
      spawnPhantoms(other.spawnPhantoms),
      spawnWanderingTraders(other.spawnWanderingTraders),
      customSpawnersEnabled(other.customSpawnersEnabled),
      spawnRegistries(other.spawnRegistries),
      naturalSpawnStats(other.naturalSpawnStats),
      randomTickStats(other.randomTickStats),
      blockTags_(std::move(other.blockTags_)),
      blockTagRevision_(other.blockTagRevision_),
      blockReadCache_(std::move(other.blockReadCache_)),
      chunkMap_(std::move(other.chunkMap_)),
      randomTickingChunks_(std::move(other.randomTickingChunks_)),
      randomTickChunkScratch_(std::move(other.randomTickChunkScratch_)),
      precipitationChunkScratch_(std::move(other.precipitationChunkScratch_)),
      randomTickingDirty_(other.randomTickingDirty_),
      baseSkyLightLevel_(other.baseSkyLightLevel_),
      lastUpdatedSkyDarken_(other.lastUpdatedSkyDarken_),
      randValue_(other.randValue_),
      entityManager_(std::move(other.entityManager_)),
      minY_(other.minY_),
      maxY_(other.maxY_),
      maxUpdates_(other.maxUpdates_),
      updateCount_(other.updateCount_),
      dimension_(std::move(other.dimension_)),
      dimensionId_(std::move(other.dimensionId_)),
      worldSpawnDimension_(std::move(other.worldSpawnDimension_)),
      handlingTick_(other.handlingTick_),
      insideFluidTick_(other.insideFluidTick_),
      fluidDispatches_(other.fluidDispatches_),
      fluidWrites_(other.fluidWrites_),
      time_(other.time_),
      subTickCount_(other.subTickCount_),
      stack_(std::move(other.stack_)),
      added_(std::move(other.added_)),
      tickQueue_(std::move(other.tickQueue_)),
      fluidTickQueue_(std::move(other.fluidTickQueue_)),
      lightService_(std::move(other.lightService_)),
      generatedLightAdoptions_(other.generatedLightAdoptions_),
      cleanup_(std::move(other.cleanup_)),
      pendingPortalTransferIds_(std::move(other.pendingPortalTransferIds_)),
      poiStorage_(std::move(other.poiStorage_)),
      lightOptical_(other.lightOptical_),
      inWorldTick_(other.inWorldTick_),
      wireShouldSignal_(other.wireShouldSignal_),
      recentTorchToggles_(std::move(other.recentTorchToggles_)),
      pendingLightCells_(std::move(other.pendingLightCells_)),
      pendingLightChunkKeys_(std::move(other.pendingLightChunkKeys_)),
      managedLightPublishedObserver(
          std::move(other.managedLightPublishedObserver)),
      blockEventQueue_(std::move(other.blockEventQueue_)),
      blockEventsToReschedule_(std::move(other.blockEventsToReschedule_)),
      explosionCache_(other.explosionCache_),
      explosionGeneration_(other.explosionGeneration_),
      explosionTargets_(std::move(other.explosionTargets_)) {
  if (chunkMap_)
    chunkMap_->rebindWorld(this);
  if (entityManager_)
    entityManager_->rebindWorld(this);
  blockReadCache_.reset();
}
World &World::operator=(World &&other) noexcept {
  if (this == &other)
    return *this;
  disableLighting();
  cleanup_.unregisterAll();
  if (chunkMap_)
    chunkMap_->disableWorldGen();
  this->~World();
  new (this) World(std::move(other));
  return *this;
}

BlockTagRegistry::ReloadResult World::reloadBlockTags(const std::vector<std::filesystem::path> &packs) {
  auto next = std::make_shared<BlockTagRegistry>();
  auto result = next->reload(packs);
  if (result.applied) {
    blockTags_ = std::move(next);
    ++blockTagRevision_;
  }
  return result;
}
std::optional<bool> World::hasBlockTag(const BlockState &state, std::string_view tag) const {
  return blockTags_ ? blockTags_->contains(tag, state.nameView()) : blockHasTag(state, tag);
}


void World::setSeed(std::uint64_t value) {
  seed = value;
  random.setSeed(static_cast<std::int64_t>(value));
  randValue_ = static_cast<std::uint32_t>(
      (value ^ (value >> 32)) * 0x9E3779B9u + 1013904223u);
}

void World::invalidateChunkCaches(std::uint64_t key,
                                  WorldChunk *expected) noexcept {
  ChunkCacheSlot &slot =
      blockReadCache_.chunks[(key * 0x9E3779B97F4A7C15ull) >> 58];
  if (slot.key == key && (expected == nullptr || slot.chunk == expected)) {
    slot.key = ~std::uint64_t{0};
    slot.chunk = nullptr;
  }
  if (blockReadCache_.sectionKey == key) {
    blockReadCache_.sectionIndex = -1;
    blockReadCache_.section = nullptr;
  }
  if (expected != nullptr)
    removeRandomTickingChunk(*expected);
}

const World::Chunk *World::chunkAtCached(int x, int z) const {
  const auto key = chunkKey(x, z);
  ChunkCacheSlot &slot = blockReadCache_.chunks[(key * 0x9E3779B97F4A7C15ull) >> 58];
  if (slot.key == key)
    return (slot.chunk && slot.chunk->loaded && !slot.chunk->isInvalidated())
               ? slot.chunk
               : nullptr;
  Chunk *found = chunkMap_ ? chunkMap_->findWorldChunk(key) : nullptr;
  slot.key = key;
  slot.chunk = found;
  return (found && found->loaded && !found->isInvalidated()) ? found : nullptr;
}
std::uint64_t World::chunkLoadEpochForTest(int x, int z) const {
  const Chunk *chunk = chunkAt(x, z);
  return chunk ? chunk->loadEpoch : 0;
}

std::uint64_t World::chunkLightEpochForTest(int x, int z) const {
  const Chunk *chunk = chunkAt(x, z);
  return chunk ? chunk->lightLifecycleEpoch : 0;
}

std::uint64_t World::chunkRequiredLightGenerationForTest(int x, int z) const {
  const Chunk *chunk = chunkAt(x, z);
  return chunk ? chunk->requiredLightGeneration : 0;
}

World::Chunk *World::chunkAt(int x, int z) {
  return const_cast<Chunk *>(chunkAtCached(x, z));
}
const World::Chunk *World::chunkAt(int x, int z) const {
  return chunkAtCached(x, z);
}
bool World::installManagedChunk(
    int x, int z, std::shared_ptr<Chunk> chunk,
    const std::vector<ScheduledTick> &blockTicks,
    const std::vector<std::pair<ScheduledTick, FluidRef>> &fluidTicks,
    std::span<const std::shared_ptr<PistonMovingBlockEntity>> pistons,
    std::span<const std::shared_ptr<Entity>> itemEntities,
    std::span<const std::shared_ptr<Entity>> tntEntities,
    std::span<const nbt::Tag> blockEntityTags) {
  if (!chunk)
    return false;
  const std::uint64_t key = chunkKey(x, z);
  if (chunkMap_->findWorldChunk(key) != nullptr)
    return false;
  if (auto existing = chunkMap_->findHolder(key);
      existing && existing->heldKind() == HeldChunkKind::World)
    return false;
  chunk->loaded = false;
  chunk->randomTickIndex = Chunk::kInvalidRandomTickIndex;
  chunk->initialize({x, z}, minY_, maxY_ - minY_);
  const std::uint64_t loadEpoch = chunk->lightEpoch;
  chunk->refreshPersistedLightIndex(minY_ >> 4, sectionCount());
  chunkMap_->installWorldChunk(x, z, chunk);
  try {
    tickQueue_->addContainer(key);
    fluidTickQueue_->addContainer(key);
    for (const ScheduledTick &tick : blockTicks) {
      if (!tickQueue_->restore(key, tick, tick.block.block()))
        throw std::logic_error("failed to restore block tick");
    }
    for (const auto &[tick, fluid] : fluidTicks) {
      if (!fluidTickQueue_->restore(key, tick, fluid.fluid()))
        throw std::logic_error("failed to restore fluid tick");
    }
    for (const auto &piston : pistons) {
      if (!piston)
        throw std::logic_error("null moving piston entity");
      if ((piston->pos.x >> 4) != x || (piston->pos.z >> 4) != z ||
          piston->pos.y < minY_ || piston->pos.y >= maxY_) {
        throw std::logic_error("moving piston entity is outside chunk bounds");
      }
      installLoadedBlockEntity(*chunk, piston);
    }
    const int secCount = sectionCount();
    for (const nbt::Tag &tag : blockEntityTags) {
      if (tag.type != 10)
        throw std::logic_error("block entity tag is not a compound");
      const nbt::Tag *idTag = tag.get("id");
      const nbt::Tag *xTag = tag.get("x");
      const nbt::Tag *yTag = tag.get("y");
      const nbt::Tag *zTag = tag.get("z");
      if (!idTag || idTag->type != 8 || idTag->text.empty() || !xTag ||
          xTag->type < 1 || xTag->type > 4 || !yTag || yTag->type < 1 ||
          yTag->type > 4 || !zTag || zTag->type < 1 || zTag->type > 4) {
        throw std::logic_error("block entity tag is missing valid id/x/y/z");
      }
      const Pos bePos{static_cast<int>(xTag->number),
                      static_cast<int>(yTag->number),
                      static_cast<int>(zTag->number)};
      if ((bePos.x >> 4) != x || (bePos.z >> 4) != z ||
          bePos.y < minY_ || bePos.y >= maxY_) {
        throw std::logic_error("block entity is outside chunk bounds");
      }
      const int secIdx = sectionIndex(bePos.y);
      const BlockState stateAtPos =
          (secIdx >= 0 && secIdx < secCount)
              ? BlockState::fromId(
                    chunk->sections[static_cast<std::size_t>(secIdx)].get(
                        ((bePos.y & 15) << 8) | ((bePos.z & 15) << 4) |
                        (bePos.x & 15)))
              : airState();
      std::shared_ptr<BlockEntity> be = loadBlockEntityFromNbt(tag, stateAtPos);
      if (!be)
        throw std::logic_error("failed to load block entity from NBT");
      installLoadedBlockEntity(*chunk, std::move(be));
    }
    for (const auto &entity : itemEntities) {
      if (!entity)
        throw std::logic_error("null persisted item entity");
      if (entityManager_->hasUuid(entity->uuid))
        throw std::logic_error("duplicate entity UUID during install");
      entity->id = allocateEntityId();
      entity->removalObserved_ = false;
      entities.push_back(entity);
      if (!entityManager_->registerEntity(*entity)) {
        entities.pop_back();
        throw std::logic_error("duplicate entity UUID during install");
      }
    }
    for (const auto &entity : tntEntities) {
      if (!entity)
        throw std::logic_error("null persisted tnt entity");
      if (entityManager_->hasUuid(entity->uuid))
        throw std::logic_error("duplicate entity UUID during install");
      entity->id = allocateEntityId();
      entity->removalObserved_ = false;
      entities.push_back(entity);
      if (!entityManager_->registerEntity(*entity)) {
        entities.pop_back();
        throw std::logic_error("duplicate entity UUID during install");
      }
    }
    // 生成期已通过 ChunkMap 提交过光照登记：直接接管同一 ChunkHolder 的直读源，只对齐代次。
    const bool lightAlreadySubmitted =
        chunk->requiredLightGeneration != 0 && lightService_;
    loadChunk(x, z, /*registerLight=*/!lightAlreadySubmitted, loadEpoch);
    if (lightAlreadySubmitted) {
      ++generatedLightAdoptions_;
      const LightService::ChunkStatus status = lightService_->chunkStatus(x, z);
      if (status.loaded && status.lifecycleEpoch != 0)
        chunk->lightLifecycleEpoch = status.lifecycleEpoch;
    }
    reconcilePoiFromChunk(x, z, *chunk);
  } catch (...) {
    std::vector<std::shared_ptr<Entity>> insertedEntities;
    insertedEntities.reserve(itemEntities.size() + tntEntities.size());
    insertedEntities.insert(insertedEntities.end(), itemEntities.begin(),
                            itemEntities.end());
    insertedEntities.insert(insertedEntities.end(), tntEntities.begin(),
                            tntEntities.end());
    for (const auto &entity : insertedEntities) {
      if (!entity ||
          std::find(entities.begin(), entities.end(), entity) == entities.end())
        continue;
      entityManager_->detachEntity(*entity);
      std::erase(entities, entity);
    }
    if (!chunk->blockEntities.empty()) {
      bool removedPiston = false;
      bool removedContainer = false;
      for (auto &[bePos, be] : chunk->blockEntities) {
        if (!be)
          continue;
        be->removed = true;
        if (be->type == BlockEntityType::Piston) {
          if (auto pit = pistonTickerSlots.find(bePos);
              pit != pistonTickerSlots.end()) {
            pit->second->removed = true;
            pistonTickerSlots.erase(pit);
            removedPiston = true;
          }
        } else if (be->type == BlockEntityType::Hopper) {
          if (auto cit = containerTickerSlots.find(bePos);
              cit != containerTickerSlots.end()) {
            cit->second->removed = true;
            containerTickerSlots.erase(cit);
            removedContainer = true;
          }
        }
      }
      for (auto &[bePos, be] : chunk->blockEntities) {
        (void)bePos;
        if (be && isContainerBlockEntityType(be->type))
          static_cast<ContainerBlockEntity &>(*be).wakeWatchers(*this);
      }
      chunk->blockEntities.clear();
      if (removedPiston)
        sweepPistonTickers();
      if (removedContainer)
        sweepContainerTickers();
    }
    tickQueue_->removeContainer(key);
    fluidTickQueue_->removeContainer(key);
    removeRandomTickingChunk(*chunk);
    chunkMap_->evictChunk(x, z);
    blockReadCache_.reset();
    throw;
  }
  return true;
}

bool World::installGeneratedProtoChunk(
    std::shared_ptr<worldgen::ProtoChunk> protoPtr) {
  if (!protoPtr)
    return false;
  const ChunkTicketPos pos = protoPtr->pos();
  const std::uint64_t key = chunkKey(pos.x, pos.z);
  auto holder = chunkMap_->getOrCreateHolder(key);
  holder->clearEvicted();

  const bool fromExternal =
      (holder->heldKind() != HeldChunkKind::Proto ||
       holder->protoShared() != protoPtr);
  if (fromExternal)
    holder->setProto(std::move(protoPtr));

  // 生成期实体（S-3）：中心 `ProtoChunk::entities()` 里的纯 NBT 标签由主线程物化进
  // `World`（对应 26.1 `postLoadProtoChunk` -> `addWorldGenChunkEntities`）。
  // 先在晋升**之前**解码：失败就不安装，避免留下半成品区块。
  std::vector<std::shared_ptr<Entity>> generatedEntities;
  std::string entityError;
  if (const std::shared_ptr<worldgen::ProtoChunk> proto = holder->protoShared();
      proto != nullptr && !proto->entities().empty()) {
    if (!decodeGeneratedEntityTags(*this, proto->entities(), generatedEntities,
                                   entityError)) {
      std::cerr << "redstone: generated chunk (" << pos.x << "," << pos.z
                << ") entity materialization failed: " << entityError << '\n';
      return false;
    }
  }

  std::vector<Pos> postProcessingPositions;
  auto chunk = holder->promoteProtoToWorld(
      minY_, maxY_, &postProcessingPositions);
  if (!chunk)
    return false;

  chunk->loaded = true;
  if (!chunk->blockEntities.empty()) {
    for (const auto &[bePos, be] : chunk->blockEntities) {
      (void)bePos;
      if (be && !be->removed)
        registerBlockEntityForTicking(be);
    }
  }
  if (chunk->randomTickingSectionMask != 0)
    addRandomTickingChunk(*chunk, key);
  // 区块已经进入 `World`：按 26.1 `postLoadProtoChunk` 的时机把生成期实体整棵骑乘树
  // 注册进来。`addEntity` 负责分配运行时 id、校验 UUID 唯一性并建立空间索引。
  for (const std::shared_ptr<Entity> &entity : generatedEntities) {
    if (!entity || entity->isRemoved())
      continue;
    entity_codec::addEntityTreeToWorld(*this, entity);
  }
  ChunkCacheSlot &slot =
      blockReadCache_.chunks[(key * 0x9E3779B97F4A7C15ull) >> 58];
  slot.key = key;
  slot.chunk = chunk.get();
  blockReadCache_.sectionIndex = -1;
  tickQueue_->addContainer(key);
  fluidTickQueue_->addContainer(key);

  if (lightService_) {
    flushPendingLightCells();
    const LightService::ChunkStatus status =
        lightService_->chunkStatus(pos.x, pos.z);
    if (status.loaded) {
      ++generatedLightAdoptions_;
      if (status.lifecycleEpoch != 0)
        chunk->lightLifecycleEpoch = status.lifecycleEpoch;
      if (fromExternal) {
        // 零拷贝晋升后区段内容与原 ProtoChunk 相同，已经算好的光照仍然有效：
        // 只把 worker 的直读源从 ProtoChunk 句柄切到 ChunkMap 直读，保留各层与
        // 协议基准。切换不可用（没有直读回调等）时才退回整块重提交。
        const std::uint64_t rebound =
            lightService_->rebindChunkGeometry(pos.x, pos.z);
        if (rebound != 0)
          chunk->requiredLightGeneration =
              std::max(chunk->requiredLightGeneration, rebound);
        else
          reloadChunkLight(pos.x, pos.z);
      } else {
        // 引擎内部安装（调度器与 World 共用 ChunkMap）：同样把晋升后失效的
        // ProtoChunk 句柄切到 World 直读；没有句柄时该请求是廉价空操作。
        (void)lightService_->rebindChunkGeometry(pos.x, pos.z);
      }
      if (lightChunkLifecycleObserver)
        lightChunkLifecycleObserver(pos.x, pos.z, true);
    } else {
      if (auto input = makeLightChunkInput(pos.x, pos.z)) {
        const std::uint64_t seq = lightService_->submitChunk(std::move(*input));
        if (seq > 0)
          chunk->requiredLightGeneration =
              std::max(chunk->requiredLightGeneration, seq);
        chunk->persistedLight.reset();
      }
      if (lightChunkLifecycleObserver)
        lightChunkLifecycleObserver(pos.x, pos.z, true);
    }
  }
  reconcilePoiFromChunk(pos.x, pos.z, *chunk);

  for (const Pos &post : postProcessingPositions) {
    if (post.y < minY_ || post.y >= maxY_)
      continue;
    const FluidState fs = fluidStateOf(getBlock(post));
    if (!fs.isEmpty())
      scheduleFluidTick(post, fs.getType(), 1);
  }
  return true;
}

bool World::managedChunkTransientUnloadState(
    int x, int z, std::string &reason) const {
  if (handlingTick_) {
    reason = "chunk lifecycle cannot evict during the World tick";
    return true;
  }
  const std::uint64_t key = chunkKey(x, z);
  auto held = chunkMap_->findHolder(key);
  Chunk *heldWorld = held ? held->worldChunkRawMainThread()
                          : chunkMap_->findWorldChunk(key);
  if ((heldWorld && heldWorld->generationUserCount() > 0) ||
      (held && held->generationRefCount.load(std::memory_order_acquire) > 0)) {
    reason = "chunk is pinned by active world generation";
    return true;
  }
  for (const BlockEvent &event : blockEventQueue_->order) {
    if (chunkKey(event.pos.x >> 4, event.pos.z >> 4) == key) {
      reason = "chunk has a transient pending block event";
      return true;
    }
  }
  for (const BlockEvent &event : blockEventsToReschedule_) {
    if (chunkKey(event.pos.x >> 4, event.pos.z >> 4) == key) {
      reason = "chunk has a transient deferred block event";
      return true;
    }
  }
  return false;
}

bool World::managedChunkPersistenceState(int x, int z,
                                         std::string &reason) const {
  const std::uint64_t key = chunkKey(x, z);
  if (entityManager_->hasNonPlayerEntitiesInChunk(key)) {
    for (const Entity *entity : entitiesInSectionRange(x, x, z, z)) {
      const bool supportedMob =
          dynamic_cast<const Mob *>(entity) != nullptr &&
          isSupportedMobType(entity->typeName());
      if (!dynamic_cast<const ItemEntity *>(entity) &&
          !dynamic_cast<const PrimedTnt *>(entity) &&
          !dynamic_cast<const FallingBlockEntity *>(entity) &&
          !dynamic_cast<const Minecart *>(entity) && !supportedMob) {
        reason =
            "chunk contains an entity type outside supported persistence";
        return true;
      }
    }
  }
  return false;
}

bool World::removeManagedChunk(int x, int z, std::string &error,
                               bool allowTransientDrop) {
  if (managedChunkPersistenceState(x, z, error) ||
      (!allowTransientDrop &&
       managedChunkTransientUnloadState(x, z, error)))
    return false;
  const std::uint64_t key = chunkKey(x, z);
  auto holder = chunkMap_->findHolder(key);
  Chunk *resident = chunkMap_->findWorldChunk(key);
  if (!resident && holder)
    resident = holder->worldChunkRawMainThread();
  if (!resident) {
    error = "managed chunk is not resident in World";
    return false;
  }
  if (resident->generationUserCount() > 0 ||
      (holder && holder->generationRefCount.load(std::memory_order_acquire) > 0)) {
    error = "chunk is pinned by active world generation";
    return false;
  }
  // Invalidate every direct chunk/section pointer before node destruction.
  blockReadCache_.reset();
  unloadChunk(x, z);
  tickQueue_->removeContainer(key);
  fluidTickQueue_->removeContainer(key);
  std::erase_if(blockEventQueue_->order, [key](const BlockEvent &event) {
    return chunkKey(event.pos.x >> 4, event.pos.z >> 4) == key;
  });
  blockEventQueue_->index.clear();
  for (const BlockEvent &event : blockEventQueue_->order)
    blockEventQueue_->index.insert(event);
  std::erase_if(blockEventsToReschedule_, [key](const BlockEvent &event) {
    return chunkKey(event.pos.x >> 4, event.pos.z >> 4) == key;
  });
  if (!resident->blockEntities.empty()) {
    bool removedPistonTicker = false;
    bool removedContainerTicker = false;
    for (auto &[pos, be] : resident->blockEntities) {
      if (!be)
        continue;
      be->removed = true;
      if (be->type == BlockEntityType::Piston) {
        if (auto it = pistonTickerSlots.find(pos);
            it != pistonTickerSlots.end()) {
          it->second->removed = true;
          pistonTickerSlots.erase(it);
          removedPistonTicker = true;
        }
      } else if (be->type == BlockEntityType::Hopper) {
        if (auto it = containerTickerSlots.find(pos);
            it != containerTickerSlots.end()) {
          it->second->removed = true;
          containerTickerSlots.erase(it);
          removedContainerTicker = true;
        }
      }
    }
    for (auto &[pos, be] : resident->blockEntities) {
      (void)pos;
      if (be && isContainerBlockEntityType(be->type))
        static_cast<ContainerBlockEntity &>(*be).wakeWatchers(*this);
    }
    resident->blockEntities.clear();
    if (removedPistonTicker)
      sweepPistonTickers();
    if (removedContainerTicker)
      sweepContainerTickers();
  }
  const std::vector<Entity *> chunkEntities =
      entitiesInSectionRange(x, x, z, z);
  for (Entity *entity : chunkEntities) {
    entityManager_->detachEntity(*entity);
    std::erase_if(entities, [entity](const std::shared_ptr<Entity> &owned) {
      return owned.get() == entity;
    });
  }
  removeRandomTickingChunk(*resident);
  if (poiStorage_)
    poiStorage_->removeChunk(x, z);
  chunkMap_->evictChunk(x, z);
  blockReadCache_.reset();
  return true;
}

void World::addRandomTickingChunk(Chunk &chunk, std::uint64_t key) {
  if (chunk.randomTickIndex != Chunk::kInvalidRandomTickIndex)
    return;
  chunk.randomTickIndex = static_cast<std::uint32_t>(randomTickingChunks_.size());
  const int chunkX = static_cast<int>(static_cast<std::int32_t>(key >> 32));
  const int chunkZ =
      static_cast<int>(static_cast<std::int32_t>(key & 0xffffffffu));
  randomTickingChunks_.push_back(TickingChunkEntry{key, &chunk, chunkX, chunkZ});
  randomTickingDirty_ = true;
}

void World::removeRandomTickingChunk(Chunk &chunk) {
  const std::uint32_t idx = chunk.randomTickIndex;
  if (idx == Chunk::kInvalidRandomTickIndex)
    return;
  const std::size_t lastIdx = randomTickingChunks_.size() - 1;
  if (idx != lastIdx) {
    TickingChunkEntry moved = randomTickingChunks_[lastIdx];
    randomTickingChunks_[idx] = moved;
    moved.chunk->randomTickIndex = idx;
    randomTickingDirty_ = true;
  }
  randomTickingChunks_.pop_back();
  chunk.randomTickIndex = Chunk::kInvalidRandomTickIndex;
}

void World::updateChunkRandomTickMask(Chunk &chunk, std::uint64_t key,
                                      int sectionIdx, bool sectionTicking) {
  if (sectionIdx < 0 || sectionIdx >= kSectionCapacity)
    return;
  const std::uint32_t bit = std::uint32_t{1} << sectionIdx;
  const std::uint32_t prevMask = chunk.randomTickingSectionMask;
  const std::uint32_t nextMask =
      sectionTicking ? (prevMask | bit) : (prevMask & ~bit);
  if (nextMask == prevMask)
    return;
  chunk.randomTickingSectionMask = nextMask;
  if (!chunk.loaded)
    return;
  if (prevMask == 0 && nextMask != 0)
    addRandomTickingChunk(chunk, key);
  else if (prevMask != 0 && nextMask == 0)
    removeRandomTickingChunk(chunk);
}

void World::loadChunk(int x, int z, bool registerLight,
                      std::uint64_t lightEpoch) {
  const auto key = chunkKey(x, z);
  // 已经常驻：节点、高度图、刻容器、光照登记、生命周期代次全部就位，重复调用
  // 不该有任何副作用（尤其不该再向光照引擎提交一次）。
  if (Chunk *existing = chunkMap_->findWorldChunk(key);
      existing && existing->loaded)
    return;
  blockReadCache_.sectionIndex = -1;
  auto holder = chunkMap_->getOrCreateHolder(key);
  holder->clearEvicted();
  std::shared_ptr<Chunk> cPtr = holder->worldShared();
  if (!cPtr) {
    cPtr = std::make_shared<Chunk>();
    cPtr->loaded = false;
    cPtr->initialize({x, z}, minY_, maxY_ - minY_);
    holder->setWorld(cPtr);
  } else {
    cPtr->initialize({x, z}, minY_, maxY_ - minY_);
  }
  Chunk &c = *cPtr;
  const bool wasLoaded = c.loaded;
  c.loaded = true;
  chunkMap_->registerWorldIndex(key, &c);
  if (!wasLoaded && registerLight) {
    if (lightEpoch != 0)
      c.lightLifecycleEpoch = lightEpoch;
    else
      ++c.lightLifecycleEpoch;
  }
  if (lightEpoch != 0) {
    c.loadEpoch = lightEpoch;
    c.lightEpoch = lightEpoch;
  }
  if (c.randomTickingSectionMask != 0)
    addRandomTickingChunk(c, key);
  if (!c.heightmaps)
    c.heightmaps = std::make_unique<ChunkHeightmaps>(minY_, sectionCount() * 16);
  // Publish the fresh node so a cached miss cannot mask the load.
  ChunkCacheSlot &slot = blockReadCache_.chunks[(key * 0x9E3779B97F4A7C15ull) >> 58];
  slot.key = key;
  slot.chunk = &c;
  // LevelTicks.addContainer: every ticking chunk owns exactly one tick
  // container in each queue. Reloading a chunk keeps the pending ticks it
  // already had.
  tickQueue_->addContainer(key);
  fluidTickQueue_->addContainer(key);
  if (lightService_) {
    flushPendingLightCells();
    if (registerLight) {
      if (auto input = makeLightChunkInput(x, z)) {
        const std::uint64_t seq = lightService_->submitChunk(std::move(*input));
        if (seq > 0)
          c.requiredLightGeneration = std::max(c.requiredLightGeneration, seq);
        c.persistedLight.reset();
      }
    }
    if (!wasLoaded && lightChunkLifecycleObserver)
      lightChunkLifecycleObserver(x, z, true);
  }
}

void World::unloadChunk(int x, int z) {
  blockReadCache_.sectionIndex = -1;
  bool wasLoaded = false;
  chunkMap_->unloadWorldChunk(x, z, wasLoaded);
  if (lightService_) {
    flushPendingLightCells();
    // The lifecycle tombstone invalidates both full snapshots and queued owned
    // cell records from this loaded lifetime.
    lightService_->unloadChunk(x, z);
    if (wasLoaded && lightChunkLifecycleObserver)
      lightChunkLifecycleObserver(x, z, false);
  }
}

std::unique_ptr<LightChunkInput> World::makeLightChunkInput(int x, int z) const {
  const Chunk *chunk = chunkAt(x, z);
  if (!chunk || !lightService_)
    return nullptr;

  auto input = std::make_unique<LightChunkInput>();
  input->chunkX = x;
  input->chunkZ = z;
  input->lifecycleEpoch = chunk->lightLifecycleEpoch;
  input->minBlockSectionY = minY_ >> 4;
  input->blockSectionCount = sectionCount();
  input->persistedLight = chunk->persistedLight;
  // 只登记直读元数据：工作线程按坐标从 World 读区段，不在 worker 侧保留镜像。
  return input;
}

void World::drainLightPublications() {
  if (lightService_)
    lightService_->drainPublished();
}

int World::getBrightness(Pos pos, int skyDarken) const {
  if (!lightService_ || !isLoaded(pos))
    return 0;
  int block = 0;
  int sky = 0;
  if (const auto view = lightService_->latestLayerChunk(
          LightLayer::Block, chunkIndex(pos.x), chunkIndex(pos.z)))
    block = view->lightValue(LightLayer::Block, pos.x, pos.y, pos.z);
  if (const auto view = lightService_->latestLayerChunk(
          LightLayer::Sky, chunkIndex(pos.x), chunkIndex(pos.z)))
    sky = view->lightValue(LightLayer::Sky, pos.x, pos.y, pos.z);
  sky = std::max(0, sky - std::max(0, skyDarken));
  return std::max(block, sky);
}

void World::enableLighting(LightWorkerOptions options) {
  if (lightService_)
    return;
  // Heightmaps and the existing simulation permit an unaligned minY. The light
  // handoff alone requires section alignment because its keys use y >> 4.
  if ((minY_ & 15) != 0)
    throw std::invalid_argument(
        "lighting requires minY aligned to a 16-block section");
  options.hasSkyLight = options.hasSkyLight && dimension_.hasSkyLight;
  if (!options.directWorld.context) {
    options.directWorld.context = chunkMap_.get();
    options.directWorld.readSection = &ChunkMap::directReadSectionCallback;
  }
  lightService_ = std::make_unique<LightService>(
      minY_ >> 4, sectionCount(), options);
  lightOptical_ = lightService_->opticalTable().get();
  registerLightCleanupTask();
  lightService_->setPublishCallback(
      [this](std::shared_ptr<const LightChunkSnapshot> snapshot) {
        if (managedLightPublishedObserver && snapshot)
          managedLightPublishedObserver(snapshot->chunkX, snapshot->chunkZ);
        if (lightPublicationObserver)
          lightPublicationObserver(std::move(snapshot));
      });
  refreshLightSnapshots();
}

void World::flushPendingLightCells() {
  if (!lightService_ || pendingLightCells_.empty())
    return;
  const std::uint64_t seq =
      lightService_->reportBlockCells(pendingLightCells_);
  for (std::uint64_t key : pendingLightChunkKeys_) {
    if (Chunk *c = chunkMap_->findWorldChunk(key)) {
      c->hasPendingLightCell = false;
      if (seq > 0)
        c->requiredLightGeneration =
            std::max(c->requiredLightGeneration, seq);
    }
  }
  pendingLightChunkKeys_.clear();
  pendingLightCells_.clear();
}

void World::setChunkPersistedLight(int x, int z, PersistedChunkLight persisted) {
  if (Chunk *c = chunkAt(x, z)) {
    c->persistedLight = std::move(persisted);
    c->refreshPersistedLightIndex(minY_ >> 4, sectionCount());
  }
}

void World::reloadChunkLight(int x, int z) {
  if (!lightService_)
    return;
  flushPendingLightCells();
  Chunk *chunk = chunkAt(x, z);
  if (!chunk)
    return;
  if (auto input = makeLightChunkInput(x, z)) {
    const std::uint64_t seq = lightService_->submitChunk(std::move(*input));
    if (seq > 0)
      chunk->requiredLightGeneration =
          std::max(chunk->requiredLightGeneration, seq);
    chunk->persistedLight.reset();
  }
}

std::uint64_t World::submitGeneratedChunkLight(LightChunkInput input) {
  if (!lightService_)
    return 0;
  return lightService_->submitChunk(std::move(input));
}

std::uint64_t World::requestGeneratedChunkLightCompute(int x, int z) {
  if (!lightService_)
    return 0;
  return lightService_->requestChunkCompute(x, z);
}

bool World::adoptSectionStorage(int x, int z, int sectionY,
                                 BlockSection &&section) {
  Chunk *chunk = chunkAt(x, z);
  if (!chunk)
    return false;
  const int targetSection = World::sectionIndex(sectionY * 16);
  if (targetSection < 0 || targetSection >= sectionCount())
    return false;
  const std::size_t index = static_cast<std::size_t>(targetSection);
  blockReadCache_.sectionIndex = -1;
  Section &destination = chunk->sections[index];
  {
    std::unique_lock<std::shared_mutex> resizeLock;
    if (std::shared_mutex *mu = directResizeMutex(*chunk))
      resizeLock = std::unique_lock<std::shared_mutex>(*mu);
    destination = std::move(section);
    destination.setSectionY(static_cast<std::int8_t>(sectionY));
    // 光照的权威数据在 LightService 里；World 区段不保留原型携带的层。
    destination.blockLight.reset();
    destination.skyLight.reset();
  }
  const std::uint64_t key = chunkKey(x, z);
  if (poiStorage_) {
    std::vector<std::pair<std::uint16_t, PoiTypeId>> found;
    bool hasPoi = false;
    for (int cell = 0; cell < kLightVolume; ++cell) {
      const PoiTypeId poi = fastPoiTypeForState(destination.get(cell));
      if (poi == PoiTypeId::None)
        continue;
      hasPoi = true;
      found.emplace_back(static_cast<std::uint16_t>(cell), poi);
    }
    if (hasPoi)
      poiStorage_->reconcileSectionFromScan(x, z, targetSection, found, false);
    else
      poiStorage_->markSectionValidEmpty(x, z, targetSection);
  }
  updateChunkRandomTickMask(*chunk, key, targetSection,
                            destination.isRandomlyTicking());
  chunk->persistedLight.reset();
  return true;
}

void World::refreshLightSnapshots() {
  if (!lightService_)
    return;
  flushPendingLightCells();
  std::vector<std::uint64_t> keys;
  keys.reserve(chunkMap_->worldChunkCount());
  for (const auto &[key, chunk] : chunkMap_->worldIndex())
    if (chunk && chunk->loaded)
      keys.push_back(key);
  std::sort(keys.begin(), keys.end());
  for (std::uint64_t key : keys) {
    const int chunkX = static_cast<int>(key >> 32);
    const int chunkZ = static_cast<int>(static_cast<std::uint32_t>(key));
    if (auto input = makeLightChunkInput(chunkX, chunkZ)) {
      const std::uint64_t seq = lightService_->submitChunk(std::move(*input));
      if (Chunk *c = chunkAt(chunkX, chunkZ)) {
        if (seq > 0)
          c->requiredLightGeneration =
              std::max(c->requiredLightGeneration, seq);
        c->persistedLight.reset();
      }
    }
  }
}

void World::disableLighting() {
  unregisterLightCleanupTask();
  for (std::uint64_t key : pendingLightChunkKeys_) {
    if (Chunk *c = chunkMap_->findWorldChunk(key))
      c->hasPendingLightCell = false;
  }
  pendingLightChunkKeys_.clear();
  pendingLightCells_.clear();
  lightOptical_ = nullptr;
  lightService_.reset();
}
bool World::isChunkLoaded(int x, int z) const { return chunkAt(x, z) != nullptr; }
bool World::isLoaded(Pos p) const {
  // Level.getBlockState: bounds check, then the chunk cache (hash) lookup.
  return p.y >= minY_ && p.y < maxY_ &&
         chunkAt(chunkIndex(p.x), chunkIndex(p.z)) != nullptr;
}
const Heightmap *World::heightmap(int chunkX, int chunkZ,
                                  HeightmapType type) const {
  const Chunk *chunk = chunkAt(chunkX, chunkZ);
  return chunk && chunk->heightmaps ? chunk->heightmaps->find(type) : nullptr;
}
int World::height(HeightmapType type, int blockX, int blockZ) const {
  const Heightmap *map = heightmap(chunkIndex(blockX), chunkIndex(blockZ), type);
  return map ? map->height(blockX & 15, blockZ & 15) : minY_ - 1;
}
void World::primeHeightmaps() {
  for (const auto &[key, chunk] : chunkMap_->worldIndex()) {
    if (!chunk || !chunk->loaded)
      continue;
    primeHeightmaps(static_cast<int>(key >> 32),
                    static_cast<int>(static_cast<std::uint32_t>(key)));
  }
}

void World::primeHeightmaps(int chunkX, int chunkZ) {
  Chunk *found = chunkMap_->findWorldChunk(chunkX, chunkZ);
  if (!found || !found->loaded)
    return;
  Chunk &chunk = *found;
  if (!chunk.heightmaps)
    chunk.heightmaps =
        std::make_unique<ChunkHeightmaps>(minY_, sectionCount() * 16);
  int highestSectionPosition = minY_;
  for (int section = sectionCount(); section-- > 0;) {
    if (!chunk.sections[section].hasOnlyAir()) {
      highestSectionPosition = (minY_ >> 4) * 16 + section * 16 + 16;
      break;
    }
  }
  chunk.heightmaps->prime(
      highestSectionPosition, [this, chunkX, chunkZ](int x, int y, int z) {
        return getBlock({chunkX * 16 + x, y, chunkZ * 16 + z});
      });
}
void World::fillSectionColumn(int cx, int cz, int sy0, int sy1,
                              const BlockSection **out) const noexcept {
  const int count = sy1 - sy0 + 1;
  const Chunk *c = chunkAtCached(cx, cz);
  if (!c) {
    for (int i = 0; i < count; ++i)
      out[i] = nullptr;
    return;
  }
  const int total = sectionCount();
  for (int i = 0; i < count; ++i) {
    const int sy = sy0 + i;
    out[i] = (sy >= 0 && sy < total) ? &c->sections[static_cast<std::size_t>(sy)]
                                     : nullptr;
  }
}
const World::Section *World::loadedSectionAt(Pos p) const {
  if (p.y < minY_ || p.y >= maxY_)
    return nullptr;
  const int x = chunkIndex(p.x), z = chunkIndex(p.z);
  const auto key = chunkKey(x, z);
  const int index = sectionIndex(p.y);
  auto &cache = blockReadCache_;
  if (cache.sectionIndex == index && cache.sectionKey == key)
    return cache.section;
  const Chunk *c = chunkAt(x, z);
  if (!c || index >= sectionCount())
    return nullptr;
  const Section *s = &c->sections[index];
  cache.sectionKey = key;
  cache.sectionIndex = index;
  cache.section = s;
  return s;
}
std::optional<BlockState> World::getBlockIfLoaded(Pos p) const {
  if (p.y < minY_ || p.y >= maxY_)
    return isChunkLoaded(chunkIndex(p.x), chunkIndex(p.z))
               ? std::optional<BlockState>(airState())
               : std::nullopt;
  const Section *s = loadedSectionAt(p);
  if (!s)
    return std::nullopt;
  if (s->hasOnlyAir())
    return airState();
  const int cell = ((p.y & 15) << 8) | ((p.z & 15) << 4) | (p.x & 15);
  return BlockState::fromId(s->get(cell));
}
BlockState World::getBlock(Pos p) const {
  const Section *s = loadedSectionAt(p);
  if (!s || s->hasOnlyAir())
    return airState();
  const int cell = ((p.y & 15) << 8) | ((p.z & 15) << 4) | (p.x & 15);
  return BlockState::fromId(s->get(cell));
}
ChunkSnapshot World::snapshotChunk(int chunkX, int chunkZ) const {
  ChunkSnapshot snapshot;
  snapshot.minY = minY_;
  snapshot.maxY = maxY_;
  snapshot.sections.resize(static_cast<std::size_t>(sectionCount()));
  if (const Chunk *chunk = chunkAt(chunkX, chunkZ)) {
    for (std::size_t i = 0;
         i < snapshot.sections.size() && i < chunk->sections.size(); ++i) {
      // An untouched section is a default Section (single air, no storage), so
      // it copies over the snapshot's default entry without any branch.
      const Section &section = chunk->sections[i];
      SectionSnapshot &out = snapshot.sections[i];
      out.nonEmpty = section.nonEmpty;
      out.bits = section.bits();
      out.single = section.single;
      out.biomes = chunk->biomeSections[i];
      // The snapshot stays an owning copy: the network encoder runs off the
      // tick thread, so it must not read the live container.
      if (const SectionStorage *base = section.storage.get()) {
        visitSectionStorage(base, [&](const auto *block) {
          out.palette.assign(block->palette.begin(),
                             block->palette.begin() + block->paletteSize);
          if (block->bits <= 8) {
            out.bits = 8;
            out.indices8.resize(static_cast<std::size_t>(kLightVolume));
            for (std::size_t k = 0; k < kLightVolume; ++k)
              out.indices8[k] = static_cast<std::uint8_t>(block->indexAt(k));
          } else {
            out.bits = 16;
            out.indices16.resize(static_cast<std::size_t>(kLightVolume));
            for (std::size_t k = 0; k < kLightVolume; ++k)
              out.indices16[k] = block->indexAt(k);
          }
        });
      }
    }
  }
  forEachBlockEntityInChunk(
      chunkX, chunkZ, [&](const Pos &pos, const BlockEntity &be) {
        const BlockEntityTypeDesc &desc = blockEntityTypeDesc(be.type);
        if (!desc.buildUpdateTag || desc.id.empty())
          return;
        nbt::Tag tag;
        tag.type = 10;
        if (!desc.buildUpdateTag(be, tag))
          return;
        snapshot.blockEntities.push_back(ChunkBlockEntitySnapshot{
            pos, std::string(desc.id), std::move(tag)});
      });
  std::sort(snapshot.blockEntities.begin(), snapshot.blockEntities.end(),
            [](const ChunkBlockEntitySnapshot &a,
               const ChunkBlockEntitySnapshot &b) { return a.pos < b.pos; });
  return snapshot;
}

std::string_view World::getNoiseBiome(int quartX, int quartY, int quartZ) const {
  const int chunkX = quartX >= 0 ? (quartX / 4) : ((quartX - 3) / 4);
  const int chunkZ = quartZ >= 0 ? (quartZ / 4) : ((quartZ - 3) / 4);
  const Chunk *chunk = chunkAt(chunkX, chunkZ);
  if (!chunk)
    return "minecraft:plains";
  const int minQuartY = minY_ >= 0 ? (minY_ / 4) : ((minY_ - 3) / 4);
  const int maxQuartY = (maxY_ >= 0 ? (maxY_ / 4) : ((maxY_ - 3) / 4)) - 1;
  const int clampedY = std::clamp(quartY, minQuartY, maxQuartY);
  const int secIdx = sectionIndex(clampedY * 4);
  if (secIdx < 0 || secIdx >= static_cast<int>(chunk->sections.size()))
    return "minecraft:plains";
  const auto &biomes = chunk->biomeSections[static_cast<std::size_t>(secIdx)];
  if (!biomes || biomes->palette.empty())
    return "minecraft:plains";
  const int lqx = quartX & 3;
  const int lqy = clampedY & 3;
  const int lqz = quartZ & 3;
  const std::uint8_t idx =
      biomes->indices[static_cast<std::size_t>((lqy * 4 + lqz) * 4 + lqx)];
  if (idx >= biomes->palette.size())
    return "minecraft:plains";
  return biomes->palette[idx];
}

std::string_view World::getBiome(Pos pos) const {
  // 对应 `Level.getBiome(BlockPos)` -> `BiomeManager.getBiome`：以 8 角点抖动距离最小者
  // 选取 `4x4x4` Quart 网格上的噪声群系，而不是直接取 `pos >> 2` 的那一格。
  // 抖动种子由世界种子的 SHA-256 前 8 字节派生（`BiomeManager.obfuscateSeed`）。
  // TODO(S-4): getBiome 会进入每刻热路径；届时应把 `obfuscateSeed` 的结果缓存到
  // `setSeed`（当前每次调用做一次 8 字节 SHA-256，冷路径可接受）。
  const worldgen::BiomeManager biomeManager(worldgen::BiomeManager::obfuscateSeed(
      static_cast<std::int64_t>(seed)));
  return biomeManager.getBiome(
      pos.x, pos.y, pos.z, [this](int quartX, int quartY, int quartZ) {
        return getNoiseBiome(quartX, quartY, quartZ);
      });
}

void World::setSectionBiomes(int chunkX, int sectionY, int chunkZ,
                             std::shared_ptr<SectionBiomes> biomes) {
  // 只保证节点存在：设置群系不是光照输入变更，不应该顺手向光照引擎登记一次
  // （生成晋升路径正处在“方块尚未导入完”的中间态，那会触发一次错误的计算）。
  loadChunk(chunkX, chunkZ, /*registerLight=*/false);
  Chunk *chunk = chunkAt(chunkX, chunkZ);
  if (!chunk)
    return;
  const int secIdx = sectionIndex(sectionY * 16);
  if (secIdx < 0 || secIdx >= static_cast<int>(chunk->sections.size()))
    return;
  chunk->biomeSections[static_cast<std::size_t>(secIdx)] = std::move(biomes);
}
std::vector<PistonSnapshot>
World::snapshotChunkPistons(int chunkX, int chunkZ) const {
  std::vector<PistonSnapshot> result;
  const Chunk *chunk = chunkAt(chunkX, chunkZ);
  if (!chunk || chunk->blockEntities.empty())
    return result;
  for (const auto &[pos, be] : chunk->blockEntities) {
    if (!be || be->removed || be->type != BlockEntityType::Piston)
      continue;
    const auto *entity = blockEntityCast<PistonMovingBlockEntity>(be.get());
    if (!entity)
      continue;
    result.push_back(PistonSnapshot{pos, entity->movedState, entity->direction,
                                    entity->progressO, entity->extending,
                                    entity->source});
  }
  std::sort(result.begin(), result.end(),
            [](const PistonSnapshot &a, const PistonSnapshot &b) {
              return a.pos < b.pos;
            });
  return result;
}
std::vector<nbt::Tag>
World::snapshotChunkBlockEntities(int chunkX, int chunkZ) const {
  std::vector<nbt::Tag> result;
  const Chunk *chunk = chunkAt(chunkX, chunkZ);
  if (!chunk || chunk->blockEntities.empty())
    return result;
  std::vector<std::pair<Pos, const BlockEntity *>> entries;
  entries.reserve(chunk->blockEntities.size());
  for (const auto &[pos, be] : chunk->blockEntities) {
    if (!be || be->removed)
      continue;
    entries.emplace_back(pos, be.get());
  }
  std::sort(entries.begin(), entries.end(),
            [](const auto &a, const auto &b) { return a.first < b.first; });
  result.reserve(entries.size());
  for (const auto &[pos, be] : entries) {
    (void)pos;
    result.push_back(saveBlockEntityWithId(*be));
  }
  return result;
}
void World::reconcilePoiFromChunk(int cx, int cz, const Chunk &chunk) {
  if (!poiStorage_)
    return;
  const int count = sectionCount();
  std::vector<std::pair<std::uint16_t, PoiTypeId>> found;
  for (int si = 0; si < count; ++si) {
    const Section &sec = chunk.sections[static_cast<std::size_t>(si)];
    if (!sec.storage) {
      const PoiTypeId singlePoi = fastPoiTypeForState(sec.single);
      if (singlePoi == PoiTypeId::None) {
        poiStorage_->markSectionValidEmpty(cx, cz, si);
        continue;
      }
      found.resize(static_cast<std::size_t>(kLightVolume));
      for (int i = 0; i < kLightVolume; ++i)
        found[static_cast<std::size_t>(i)] = {
            static_cast<std::uint16_t>(i), singlePoi};
      poiStorage_->reconcileSectionFromScan(cx, cz, si, found, false);
      continue;
    }

    found.clear();
    bool hasAnyPoi = false;
    visitSectionStorage(sec.storage.get(), [&](const auto *typed) {
      using BlockT = std::remove_pointer_t<decltype(typed)>;
      std::array<PoiTypeId, BlockT::kPaletteCapacity> palettePoi{};
      const std::size_t paletteCount =
          std::min<std::size_t>(typed->paletteSize, BlockT::kPaletteCapacity);
      for (std::size_t p = 0; p < paletteCount; ++p) {
        const PoiTypeId poi = fastPoiTypeForState(typed->palette[p]);
        palettePoi[p] = poi;
        if (poi != PoiTypeId::None)
          hasAnyPoi = true;
      }
      if (!hasAnyPoi)
        return;
      for (int i = 0; i < kLightVolume; ++i) {
        const PoiTypeId poi =
            palettePoi[typed->indexAt(static_cast<std::size_t>(i))];
        if (poi != PoiTypeId::None)
          found.emplace_back(static_cast<std::uint16_t>(i), poi);
      }
    });
    if (!hasAnyPoi) {
      poiStorage_->markSectionValidEmpty(cx, cz, si);
    } else {
      poiStorage_->reconcileSectionFromScan(cx, cz, si, found, false);
    }
  }
}

void World::rawSetBlock(Pos p, BlockState state) {
  if (p.y < minY_ || p.y >= maxY_)
    return;
  const int cx = chunkIndex(p.x);
  const int cz = chunkIndex(p.z);
  Chunk *c = chunkAt(cx, cz);
  if (!c)
    return;
  // Writing the value a fresh section already holds (air, state id 0) is a
  // no-op in Section::set, so an untouched section never materialises storage.
  const int si = sectionIndex(p.y);
  Section &section = c->sections[si];
  const int index = ((p.y & 15) << 8) | ((p.z & 15) << 4) | (p.x & 15);
  const BlockState::Id previous =
      section.set(index, state.id(), /*compact=*/true, directResizeMutex(*c));
  if (previous != state.id()) {
    updateChunkRandomTickMask(*c, chunkKey(cx, cz), si,
                              section.isRandomlyTicking());
    c->persistedLight.reset();
    if (poiStorage_ &&
        (fastPoiTypeForState(previous) != PoiTypeId::None ||
         fastPoiTypeForState(state.id()) != PoiTypeId::None)) {
      poiStorage_->onBlockStateChange(PoiPos{p.x, p.y, p.z}, previous,
                                      state.id());
    }
    if (managedBlockMutationObserver) {
      const BlockState old = BlockState::fromId(previous);
      managedBlockMutationObserver(p, old, state);
    }
    if (lightService_ &&
        lightOptical_->classForState(previous) !=
            lightOptical_->classForState(state.id())) {
      const LightCellUpdate update{p.x, p.y, p.z, state.id()};
      const std::uint64_t seq = lightService_->reportBlockCell(update);
      if (seq > 0)
        c->requiredLightGeneration = std::max(c->requiredLightGeneration, seq);
    }
  }
}
void World::importSectionBlocks(
    int cx, int cz, int sectionY, std::span<const BlockState::Id> palette,
    std::span<const std::uint16_t, kLightVolume> indices) {
  if (palette.empty() || palette.size() > static_cast<std::size_t>(kLightVolume))
    return;
  Chunk *c = chunkAt(cx, cz);
  if (!c)
    return;
  const int secBaseY = sectionY * 16;
  if ((minY_ & 15) != 0 || secBaseY < minY_ || secBaseY + 15 >= maxY_) {
    for (int i = 0; i < kLightVolume; ++i) {
      const BlockState::Id sid =
          palette.size() == 1 ? palette[0] : palette[indices[i]];
      const BlockState s = BlockState::fromId(sid);
      if (s.isAir())
        continue;
      const int y = secBaseY + (i >> 8);
      if (y >= minY_ && y < maxY_)
        rawSetBlock({cx * 16 + (i & 15), y, cz * 16 + ((i >> 4) & 15)}, s);
    }
    return;
  }
  const int si = sectionIndex(secBaseY);
  Section &sec = c->sections[si];
  blockReadCache_.sectionIndex = -1;
  if (palette.size() == 1) {
    const BlockState::Id sid = palette[0];
    if (BlockState::fromId(sid).isAir()) {
      if (poiStorage_)
        poiStorage_->markSectionValidEmpty(cx, cz, si);
      return;
    }
    std::unique_lock<std::shared_mutex> resizeLock;
    if (std::shared_mutex *mu = directResizeMutex(*c))
      resizeLock = std::unique_lock<std::shared_mutex>(*mu);
    sec.storage.reset();
    sec.single = sid;
    sec.nonEmpty = static_cast<std::uint16_t>(kLightVolume);
    sec.initSingleRandomTick(sid);
    if (poiStorage_) {
      const PoiTypeId singlePoi = fastPoiTypeForState(sid);
      if (singlePoi == PoiTypeId::None) {
        poiStorage_->markSectionValidEmpty(cx, cz, si);
      } else {
        std::vector<std::pair<std::uint16_t, PoiTypeId>> found(kLightVolume);
        for (int i = 0; i < kLightVolume; ++i)
          found[static_cast<std::size_t>(i)] = {
              static_cast<std::uint16_t>(i), singlePoi};
        poiStorage_->reconcileSectionFromScan(cx, cz, si, found, false);
      }
    }
  } else {
    const std::uint8_t targetBits =
        palette.size() > 256 ? 16 : minBitsForPaletteSize(palette.size());
    auto block = makeSectionStorageForBits(targetBits);
    std::uint16_t nonEmpty = 0;
    std::uint16_t tickingCount = 0;
    sec.randomTickByMinisection.fill(0);
    std::vector<std::pair<std::uint16_t, PoiTypeId>> poiFound;
    bool hasAnyPoi = false;
    visitSectionStorage(block.get(), [&](auto *typed) {
      using BlockT = std::remove_pointer_t<decltype(typed)>;
      const std::size_t paletteCount =
          std::min(palette.size(), BlockT::kPaletteCapacity);
      typed->paletteSize = static_cast<std::uint16_t>(paletteCount);
      std::array<bool, kLightVolume> isNonAir{};
      std::array<PoiTypeId, kLightVolume> palettePoi{};
      for (std::size_t p = 0; p < paletteCount; ++p) {
        const BlockState::Id sid = palette[p];
        typed->palette[p] = sid;
        typed->paletteTicking[p] = stateIsRandomlyTickingId(sid) ? 1 : 0;
        isNonAir[p] = !BlockState::fromId(sid).isAir();
        const PoiTypeId poi = fastPoiTypeForState(sid);
        palettePoi[p] = poi;
        if (poi != PoiTypeId::None)
          hasAnyPoi = true;
      }
      for (int i = 0; i < kLightVolume; ++i) {
        const std::uint16_t pi = indices[static_cast<std::size_t>(i)];
        typed->setIndexAt(static_cast<std::size_t>(i), pi);
        if (isNonAir[pi])
          ++nonEmpty;
        if (typed->paletteTicking[pi]) {
          ++tickingCount;
          ++sec.randomTickByMinisection[static_cast<std::size_t>(i) /
                                        kRandomTickMinisectionSize];
        }
        if (hasAnyPoi && palettePoi[pi] != PoiTypeId::None)
          poiFound.emplace_back(static_cast<std::uint16_t>(i), palettePoi[pi]);
      }
    });
    std::unique_lock<std::shared_mutex> resizeLock;
    if (std::shared_mutex *mu = directResizeMutex(*c))
      resizeLock = std::unique_lock<std::shared_mutex>(*mu);
    sec.nonEmpty = nonEmpty;
    sec.tickingBlockCount = tickingCount;
    if (nonEmpty == 0) {
      sec.storage.reset();
      sec.single = 0;
    } else {
      sec.storage = std::move(block);
    }
    if (poiStorage_) {
      if (!hasAnyPoi) {
        poiStorage_->markSectionValidEmpty(cx, cz, si);
      } else {
        poiStorage_->reconcileSectionFromScan(cx, cz, si, poiFound, false);
      }
    }
  }
  updateChunkRandomTickMask(*c, chunkKey(cx, cz), si, sec.isRandomlyTicking());
  c->persistedLight.reset();
}
std::map<Pos, BlockState> World::allBlocks() const {
  std::map<Pos, BlockState> result;
  for (const auto &[key, cPtr] : chunkMap_->worldIndex()) {
    if (!cPtr || !cPtr->loaded)
      continue;
    const Chunk &c = *cPtr;
    const int chunkX = static_cast<int>(key >> 32);
    const int chunkZ = static_cast<int>(key & 0xffffffffu);
    for (int si = 0; si < sectionCount(); ++si) {
      const Section &s = c.sections[si];
      if (s.hasOnlyAir())
        continue;
      for (int i = 0; i < 4096; ++i) {
        const auto id = s.get(i);
        BlockState state = BlockState::fromId(id);
        if (state.isAir())
          continue;
        result.emplace(Pos{chunkX * 16 + (i & 15),
                           minY_ + static_cast<int>(si) * 16 +
                               ((i >> 8) & 15),
                           chunkZ * 16 + ((i >> 4) & 15)},
                       state);
      }
    }
  }
  return result;
}
} // namespace redstone
