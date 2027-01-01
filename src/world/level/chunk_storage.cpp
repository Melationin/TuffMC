#ifdef TUFF_PLUGIN_LOADER
#include "mods/plugin_loader/bridge/action.hpp"
#endif
#include "world/level/internal.hpp"
#include "world/gameplay_bindings.hpp"
#include "tuff/world/entity/entity_section_manager.hpp"

#include "tuff/world/entity/entity_codec.hpp"
#include "tuff/world/light/chunk_input.hpp"
#include "tuff/world/levelgen/biome_source.hpp"
#include "tuff/world/levelgen/chunk_generator.hpp"
// S-4：World 的 naturalSpawnScratch_ 是指向未完整类型的 unique_ptr，
// 析构函数在本编译单元定义，因此必须在这里看到完整定义。
#include "tuff/world/level/spawning/natural_spawner.hpp"
#include "tuff/world/level/datapack_state.hpp"
#include "tuff/world/level/end_dragon_fight.hpp"
#include "tuff/world/level/gameevent/game_event.hpp"
#include "tuff/world/level/raid.hpp"
#include "tuff/world/level/world_border.hpp"
#include "tuff/world/level/world_observers.hpp"
#include "tuff/world/loot/loot_table_registry.hpp"
#include "tuff/world/loot/random_sequences.hpp"
#include "tuff/world/item/item.hpp"
#include "tuff/world/scores/scoreboard.hpp"

#include <atomic>
#include <iostream>
#include <set>
#include <span>
#include <string>
#include <vector>

namespace tuff {
namespace {
const detail::GameplayBindingsAutoRegister kGameplayBindings;

std::atomic<std::uint64_t> gNextClimbableWorldSeq{1};

std::uint64_t nextInitialClimbableRevision() noexcept {
  return (gNextClimbableWorldSeq.fetch_add(1, std::memory_order_relaxed) << 32) |
         1ull;
}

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
    if (!tag.isCompound()) {
      error = "generated entity tag must be TAG_Compound";
      return false;
    }
    const nbt::Tag *uuidTag = tag.get("UUID");
    if (uuidTag == nullptr || !uuidTag->isIntArray() ||
        uuidTag->asInts().size() != 4) {
      error = "generated entity tag UUID must be IntArray[4]";
      return false;
    }
    const auto &ints = uuidTag->asInts();
    const std::array<std::int32_t, 4> uuid{ints[0], ints[1], ints[2], ints[3]};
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
    : tags_(vanillaTagBundle()),
      randomSequences_(std::make_shared<RandomSequences>()),
      chunkMap_(std::make_unique<ChunkMap>(this)),
      observers_(std::make_unique<WorldObservers>()),
      customSpawners_(std::make_unique<worldgen::CustomSpawnerSet>()),
      entityManager_(std::make_unique<EntitySectionManager>(this)), minY_(minY),
      maxY_(maxY),
      tickQueue_(std::make_unique<BlockTickQueue>()),
      fluidTickQueue_(std::make_unique<FluidTickQueue>()),
      cleanup_(std::make_unique<CleanupRegistryHandle>()),
      poiStorage_(std::make_unique<PoiStorage>(minY, maxY)),
      blockEventQueue_(std::make_unique<BlockEventQueue>()),
      neighborUpdater_(makeNeighborUpdater(maxNeighborUpdates)),
      diagnostics_(std::make_unique<WorldDiagnostics>()),
      blockEntityTickers_(std::make_unique<BlockEntityTickManager>()),
      gameEventDispatcher_(makeGameEventDispatcher()),
      raids_(std::make_unique<Raids>()),
      worldBorder_(std::make_unique<WorldBorder>()),
      dataPacks_(std::make_unique<DataPackState>()),
      triggers_(std::make_unique<TriggerStore>()),
      scoreboard_(std::make_unique<Scoreboard>()),
      climbableBlockRevision_(nextInitialClimbableRevision()) {
  // Chunk section storage is a fixed inline array; reject a taller dimension
  // instead of silently truncating sections or indexing out of bounds.
  if (sectionCount() > kSectionCapacity)
    throw std::invalid_argument(
        "World: vertical range needs more than kSectionCapacity sections");
  registerGameplayBehaviours();
  dimension_.minY = minY;
  dimension_.height = maxY - minY;
  dimension_.logicalHeight = dimension_.height;
  cleanup_->manager = std::make_shared<PeriodicCleanupManager>();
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
    entitySectionTaskId = std::exchange(other.entitySectionTaskId, 0);
    chunkSectionTaskId = std::exchange(other.chunkSectionTaskId, 0);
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
  if (chunkSectionTaskId != 0) {
    manager->unregisterTask(chunkSectionTaskId);
    chunkSectionTaskId = 0;
  }
  if (entitySectionTaskId != 0) {
    manager->unregisterTask(entitySectionTaskId);
    entitySectionTaskId = 0;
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
  if (!cleanup_ || !cleanup_->manager)
    return;
  if (cleanup_->blockTickTaskId == 0 && tickQueue_) {
    BlockTickQueue *queue = tickQueue_.get();
    cleanup_->blockTickTaskId = cleanup_->manager->registerTask(
        "block_ticks", [queue](CleanupExecutionGate::Lease &) {
          queue->compactContainers();
          return true;
        });
  }
  if (cleanup_->fluidTickTaskId == 0 && fluidTickQueue_) {
    FluidTickQueue *queue = fluidTickQueue_.get();
    cleanup_->fluidTickTaskId = cleanup_->manager->registerTask(
        "fluid_ticks", [queue](CleanupExecutionGate::Lease &) {
          queue->compactContainers();
          return true;
        });
  }
  if (cleanup_->entitySectionTaskId == 0 && entityManager_) {
    EntitySectionManager *manager = entityManager_.get();
    cleanup_->entitySectionTaskId = cleanup_->manager->registerTask(
        "entity_sections", [manager](CleanupExecutionGate::Lease &) {
          return manager->storage().compactPeriodic();
        });
  }
  if (cleanup_->chunkSectionTaskId == 0) {
    World *world = this;
    cleanup_->chunkSectionTaskId = cleanup_->manager->registerTask(
        "chunk_sections", [world](CleanupExecutionGate::Lease &) {
          return world->compactDirtyBlockSections(16) > 0;
        });
  }
}

void World::registerLightCleanupTask() {
  if (!cleanup_ || !cleanup_->manager || !lightService_ ||
      cleanup_->lightTaskId != 0)
    return;
  LightService *service = lightService_.get();
  cleanup_->lightTaskId = cleanup_->manager->registerTask(
      "light_task_queues",
      [service](CleanupExecutionGate::Lease &lease) {
        if (!service->needsTaskQueueCompact())
          return false;
        return service->requestTaskQueueCompact(std::move(lease));
      });
}

void World::unregisterLightCleanupTask() {
  if (cleanup_ && cleanup_->manager && cleanup_->lightTaskId != 0) {
    cleanup_->manager->unregisterTask(cleanup_->lightTaskId);
    cleanup_->lightTaskId = 0;
  }
}

void World::setCleanupManager(std::shared_ptr<PeriodicCleanupManager> manager,
                              bool autoAdvance) {
  cleanup_->unregisterAll();
  cleanup_->manager =
      manager ? std::move(manager) : std::make_shared<PeriodicCleanupManager>();
  cleanup_->autoAdvance = autoAdvance;
  registerTickCleanupTasks();
  registerLightCleanupTask();
}

const std::shared_ptr<PeriodicCleanupManager> &
World::cleanupManager() const noexcept {
  return cleanup_->manager;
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
  customSpawnersEnabled = dimension_.customSpawnersEnabled;
  waterEvaporates = dimension_.waterEvaporates;
  fastLava = dimension_.fastLava;
  weather_.baseSkyLightLevel = dimension_.defaultBaseSkyLightLevel;
  if (!canHaveWeather()) {
    weather_.oRainLevel = 0.0f;
    weather_.rainLevel = 0.0f;
    weather_.oThunderLevel = 0.0f;
    weather_.thunderLevel = 0.0f;
  }
  if (dimension_.hasEnderDragonFight) {
    if (!dragonFight_) {
      dragonFight_ = std::make_unique<EndDragonFight>();
      dragonFight_->init(*this, randomSequenceSeed(), Pos{0, 0, 0});
    }
  } else {
    dragonFight_.reset();
  }
  updateSkyBrightness();
}

EndDragonFight &World::ensureDragonFight() {
  if (!dragonFight_) {
    dragonFight_ = std::make_unique<EndDragonFight>();
    dragonFight_->init(*this, randomSequenceSeed(), Pos{0, 0, 0});
  }
  return *dragonFight_;
}

void World::setDragonFight(std::unique_ptr<EndDragonFight> fight) {
  dragonFight_ = std::move(fight);
}

namespace {
std::string normalizeCommandResourceId(std::string_view id) {
  if (id.empty())
    return {};
  if (id.find(':') != std::string_view::npos)
    return std::string(id);
  return "minecraft:" + std::string(id);
}
} // namespace

Scoreboard &World::scoreboard() {
  if (!scoreboard_)
    scoreboard_ = std::make_unique<Scoreboard>();
  return *scoreboard_;
}

const Scoreboard &World::scoreboard() const {
  return *scoreboard_;
}

void World::sendSystemMessage(int targetEntityId, const nbt::Tag &component,
                              bool overlay) {
  if (!observers_ || !observers_->systemChatObserver)
    return;
  SystemChatBroadcast msg;
  msg.targetEntityId = targetEntityId;
  msg.component = component;
  msg.overlay = overlay;
  observers_->systemChatObserver(msg);
}

void World::sendTitle(const TitleBroadcast &title) {
  if (!observers_ || !observers_->titleObserver)
    return;
  observers_->titleObserver(title);
}

namespace {

std::string normalizeScheduleEventId(std::string_view id, bool isTag) {
  if (isTag) {
    const std::string_view clean = id.starts_with('#') ? id.substr(1) : id;
    return "#" + normalizeCommandResourceId(clean);
  }
  return normalizeCommandResourceId(id);
}

} // namespace

void ScheduledFunctionQueue::schedule(std::string id, std::int64_t triggerTime,
                                      bool isTag, bool replace,
                                      std::string callbackId) {
  std::string normalized = normalizeScheduleEventId(id, isTag);
  std::string normalizedCallback =
      callbackId.empty()
          ? (isTag && normalized.starts_with('#') ? normalized.substr(1)
                                                  : normalized)
          : normalizeCommandResourceId(callbackId);
  if (replace) {
    const auto removed =
        std::erase_if(events, [&](const ScheduledFunction &entry) {
          return entry.id == normalized;
        });
    if (removed > 0)
      dirty = true;
  }
  // Matches TimerQueue.schedule (TimerQueue.java:65-73): deduplicate identical (id, time).
  const bool duplicate = std::any_of(
      events.begin(), events.end(), [&](const ScheduledFunction &entry) {
        return entry.id == normalized && entry.triggerTime == triggerTime;
      });
  if (!duplicate) {
    events.push_back(ScheduledFunction{std::move(normalized), triggerTime,
                                       nextSequentialId++, isTag,
                                       std::move(normalizedCallback)});
    dirty = true;
  }
}

int ScheduledFunctionQueue::clear(std::string_view id) {
  const std::string normalized =
      id.starts_with('#')
          ? ("#" + normalizeCommandResourceId(id.substr(1)))
          : normalizeCommandResourceId(id);
  const auto removed =
      std::erase_if(events, [&](const ScheduledFunction &entry) {
        return entry.id == id || entry.id == normalized;
      });
  if (removed > 0)
    dirty = true;
  return static_cast<int>(removed);
}

void ScheduledFunctionQueue::load(std::vector<ScheduledFunction> loaded) {
  events.clear();
  nextSequentialId = 1;
  events.reserve(loaded.size());
  for (ScheduledFunction &fn : loaded) {
    const std::string eventId =
        fn.id.empty() ? normalizeScheduleEventId(fn.callbackId, fn.isTag)
                      : fn.id;
    const std::string cbId =
        fn.callbackId.empty()
            ? (fn.isTag && eventId.starts_with('#')
                   ? normalizeCommandResourceId(
                         std::string_view(eventId).substr(1))
                   : normalizeCommandResourceId(eventId))
            : normalizeCommandResourceId(fn.callbackId);
    const bool duplicate = std::any_of(
        events.begin(), events.end(), [&](const ScheduledFunction &existing) {
          return existing.id == eventId &&
                 existing.triggerTime == fn.triggerTime;
        });
    if (!duplicate) {
      events.push_back(ScheduledFunction{eventId, fn.triggerTime,
                                         nextSequentialId++, fn.isTag, cbId});
    }
  }
  dirty = false;
}

void World::scheduleFunction(std::string id, std::int64_t triggerTime,
                             bool isTag, bool replace) {
  if (sharedScheduledFunctions_) {
    sharedScheduledFunctions_->schedule(std::move(id), triggerTime, isTag,
                                        replace);
    return;
  }
  std::string normalized = normalizeScheduleEventId(id, isTag);
  std::string callbackId =
      (isTag && normalized.starts_with('#')) ? normalized.substr(1) : normalized;
  if (replace) {
    std::erase_if(scheduledFunctions, [&](const ScheduledFunction &entry) {
      return entry.id == normalized;
    });
  }
  const bool duplicate = std::any_of(
      scheduledFunctions.begin(), scheduledFunctions.end(),
      [&](const ScheduledFunction &entry) {
        return entry.id == normalized && entry.triggerTime == triggerTime;
      });
  if (!duplicate) {
    scheduledFunctions.push_back(ScheduledFunction{
        std::move(normalized), triggerTime, nextScheduledFunctionSeq_++, isTag,
        std::move(callbackId)});
  }
}

int World::clearScheduledFunction(std::string_view id) {
  if (sharedScheduledFunctions_)
    return sharedScheduledFunctions_->clear(id);
  const std::string normalized =
      id.starts_with('#')
          ? ("#" + normalizeCommandResourceId(id.substr(1)))
          : normalizeCommandResourceId(id);
  const auto before = scheduledFunctions.size();
  std::erase_if(scheduledFunctions, [&](const ScheduledFunction &entry) {
    return entry.id == id || entry.id == normalized;
  });
  return static_cast<int>(before - scheduledFunctions.size());
}

void World::registerFunction(std::string id,
                             std::vector<std::string> commands) {
  functions[normalizeCommandResourceId(id)] = std::move(commands);
}

void World::registerFunctionTag(std::string tagId,
                                std::vector<std::string> targets) {
  if (tagId.starts_with('#'))
    tagId.erase(tagId.begin());
  std::vector<std::string> normalized;
  normalized.reserve(targets.size());
  for (const std::string &t : targets) {
    if (t.starts_with('#'))
      normalized.push_back("#" + normalizeCommandResourceId(t.substr(1)));
    else
      normalized.push_back(normalizeCommandResourceId(t));
  }
  functionTags[normalizeCommandResourceId(tagId)] = std::move(normalized);
}

const std::vector<std::string> *
World::findFunction(std::string_view id) const {
  const std::string norm = normalizeCommandResourceId(id);
  auto it = functions.find(norm);
  return it != functions.end() ? &it->second : nullptr;
}

const std::vector<std::string> *
World::findFunctionTag(std::string_view tagId) const {
  if (tagId.starts_with('#'))
    tagId.remove_prefix(1);
  const std::string norm = normalizeCommandResourceId(tagId);
  auto it = functionTags.find(norm);
  return it != functionTags.end() ? &it->second : nullptr;
}

void World::ensureDefaultAdvancements() const {
  if (defaultAdvancementsSeeded_)
    return;
  defaultAdvancementsSeeded_ = true;
  auto add = [&](std::string id, std::optional<std::string> parent,
                 std::vector<std::string> criteria) {
    if (advancements_.contains(id))
      return;
    std::string key = id;
    advancements_.emplace(
        std::move(key),
        AdvancementDefinition{std::move(id), std::move(parent),
                              std::move(criteria)});
  };
  add("minecraft:story/root", std::nullopt, {"crafting_table"});
  add("minecraft:story/mine_stone", "minecraft:story/root", {"get_stone"});
  add("minecraft:story/upgrade_tools", "minecraft:story/mine_stone",
      {"stone_pickaxe"});
  add("minecraft:story/smelt_iron", "minecraft:story/upgrade_tools", {"iron"});
  add("minecraft:story/iron_tools", "minecraft:story/smelt_iron",
      {"iron_pickaxe"});
  add("minecraft:story/mine_diamond", "minecraft:story/iron_tools",
      {"diamond"});
  add("minecraft:story/lava_bucket", "minecraft:story/smelt_iron",
      {"lava_bucket"});
  add("minecraft:story/obtain_armor", "minecraft:story/smelt_iron",
      {"iron_helmet", "iron_chestplate", "iron_leggings", "iron_boots"});
  add("minecraft:story/enchant_item", "minecraft:story/mine_diamond",
      {"enchanted_item"});
  add("minecraft:story/form_obsidian", "minecraft:story/lava_bucket",
      {"obsidian"});
  add("minecraft:story/deflect_arrow", "minecraft:story/obtain_armor",
      {"deflected_projectile"});
  add("minecraft:story/shiny_gear", "minecraft:story/mine_diamond",
      {"diamond_helmet", "diamond_chestplate", "diamond_leggings",
       "diamond_boots"});
  add("minecraft:story/enter_the_nether", "minecraft:story/form_obsidian",
      {"entered_nether"});
  add("minecraft:story/cure_zombie_villager",
      "minecraft:story/enter_the_nether", {"cured_zombie"});
  add("minecraft:story/follow_ender_eye", "minecraft:story/enter_the_nether",
      {"in_stronghold"});
  add("minecraft:story/enter_the_end", "minecraft:story/follow_ender_eye",
      {"entered_end"});
  add("minecraft:nether/root", std::nullopt, {"entered_nether"});
  add("minecraft:end/root", std::nullopt, {"entered_end"});
  add("minecraft:adventure/root", std::nullopt, {"killed_by_something"});
  add("minecraft:husbandry/root", std::nullopt, {"consumed_item"});
}

void World::registerAdvancement(AdvancementDefinition def) {
  ensureDefaultAdvancements();
  def.id = normalizeCommandResourceId(def.id);
  if (def.parent.has_value() && !def.parent->empty())
    *def.parent = normalizeCommandResourceId(*def.parent);
  else
    def.parent.reset();
  if (def.criteria.empty())
    def.criteria.push_back("requirement");
  advancements_[def.id] = std::move(def);
}

const AdvancementDefinition *
World::findAdvancement(std::string_view id) const {
  ensureDefaultAdvancements();
  const std::string norm = normalizeCommandResourceId(id);
  auto it = advancements_.find(norm);
  return it != advancements_.end() ? &it->second : nullptr;
}

const std::map<std::string, AdvancementDefinition, std::less<>> &
World::advancements() const {
  ensureDefaultAdvancements();
  return advancements_;
}
World::~World() {
  // 必须先停止世界生成线程池，再关闭并销毁光照服务，最后释放 ChunkMap；
  // 避免生成线程在析构窗口向已销毁的 LightService 提交，或 LightService 读已销毁的 ChunkMap。
  if (chunkMap_)
    chunkMap_->disableWorldGen();
  disableLighting();
  if (cleanup_)
    cleanup_->unregisterAll();
  chunkMap_.reset();
  entityManager_.reset();
}
World::World(World &&other) noexcept
    : log(std::move(other.log)),
      minecartImprovements(other.minecartImprovements),
      entities(std::move(other.entities)),
      nextEntityId(other.nextEntityId),
      random(std::move(other.random)),
      seed(other.seed),
      disableExplosionGrid(other.disableExplosionGrid),
      pistonNoClip(other.pistonNoClip),
      rules(other.rules),
      waterEvaporates(other.waterEvaporates),
      fastLava(other.fastLava),
      fireSpreadPlayerPositions(std::move(other.fireSpreadPlayerPositions)),
      traceUpdates(other.traceUpdates),
      difficulty(other.difficulty),
      worldSpawn(other.worldSpawn),
      worldSpawnYaw(other.worldSpawnYaw),
      worldSpawnPitch(other.worldSpawnPitch),
      skyDarken(other.skyDarken),
      // S-2/S-4 运行期状态必须随 World 一起迁移；
      // naturalSpawnScratch_ 故意不迁移（内部持有指向旧 World
      // 的 Entity*/World* 坐标缓存，不能跨实例复用），新实例会懒创建。
      seaLevel(other.seaLevel),
      surfaceSlimeSpawnChance(other.surfaceSlimeSpawnChance),
      customSpawnersEnabled(other.customSpawnersEnabled),
      spawnRegistries(other.spawnRegistries),
      chunkGenerator(other.chunkGenerator),
      commandStorage(std::move(other.commandStorage)),
      functions(std::move(other.functions)),
      functionTags(std::move(other.functionTags)),
      scheduledFunctions(std::move(other.scheduledFunctions)),
      tags_(std::move(other.tags_)),
      blockTags_(std::move(other.blockTags_)),
      blockTagRevision_(other.blockTagRevision_),
      lootTables_(std::move(other.lootTables_)),
      recipeRegistry_(std::move(other.recipeRegistry_)),
      randomSequences_(std::move(other.randomSequences_)),
      randomSequenceSeedOverride_(other.randomSequenceSeedOverride_),
      blockReadCache_(std::move(other.blockReadCache_)),
      chunkMap_(std::move(other.chunkMap_)),
      randomTickingChunks_(std::move(other.randomTickingChunks_)),
      randomTickChunkScratch_(std::move(other.randomTickChunkScratch_)),
      loadedChunksSorted_(std::move(other.loadedChunksSorted_)),
      cachedWorldIndexRevision_(other.cachedWorldIndexRevision_),
      randomTickingDirty_(other.randomTickingDirty_),
      weather_(other.weather_),
      observers_(std::move(other.observers_)),
      randValue_(other.randValue_),
      customSpawners_(std::move(other.customSpawners_)),
      entityManager_(std::move(other.entityManager_)),
      navigatingMobs_(std::move(other.navigatingMobs_)),
      playerGrid_(std::move(other.playerGrid_)),
      minY_(other.minY_),
      maxY_(other.maxY_),
      dimension_(std::move(other.dimension_)),
      dimensionId_(std::move(other.dimensionId_)),
      worldSpawnDimension_(std::move(other.worldSpawnDimension_)),
      handlingTick_(other.handlingTick_),
      insideFluidTick_(other.insideFluidTick_),
      fluidDispatches_(other.fluidDispatches_),
      fluidWrites_(other.fluidWrites_),
      time_(other.time_),
      lastInhabitedUpdate_(other.lastInhabitedUpdate_),
      externalGameTime_(other.externalGameTime_),
      dayTime_(other.dayTime_),
      subTickCount_(other.subTickCount_),
      tickQueue_(std::move(other.tickQueue_)),
      fluidTickQueue_(std::move(other.fluidTickQueue_)),
      lightService_(std::move(other.lightService_)),
      cleanup_(std::move(other.cleanup_)),
      pendingPortalTransferIds_(std::move(other.pendingPortalTransferIds_)),
      poiStorage_(std::move(other.poiStorage_)),
      lightOptical_(other.lightOptical_),
      inWorldTick_(other.inWorldTick_),
      wireShouldSignal_(other.wireShouldSignal_),
      recentTorchToggles_(std::move(other.recentTorchToggles_)),
      pendingLightCells_(std::move(other.pendingLightCells_)),
      pendingLightChunkKeys_(std::move(other.pendingLightChunkKeys_)),
      dirtyCompactChunkKeys_(std::move(other.dirtyCompactChunkKeys_)),
      blockEventQueue_(std::move(other.blockEventQueue_)),
      neighborUpdater_(std::move(other.neighborUpdater_)),
      diagnostics_(std::move(other.diagnostics_)),
      blockEntityTickers_(std::move(other.blockEntityTickers_)),
      gameEventDispatcher_(std::move(other.gameEventDispatcher_)),
      explosionWorkspace_(std::move(other.explosionWorkspace_)),
      raids_(std::move(other.raids_)),
      dragonFight_(std::move(other.dragonFight_)),
      worldBorder_(std::move(other.worldBorder_)),
      dataPacks_(std::move(other.dataPacks_)),
      triggers_(std::move(other.triggers_)),
      maps_(std::move(other.maps_)),
      nextMapId_(other.nextMapId_),
      scoreboard_(std::move(other.scoreboard_)),
      advancements_(std::move(other.advancements_)),
      defaultAdvancementsSeeded_(other.defaultAdvancementsSeeded_),
      nextScheduledFunctionSeq_(other.nextScheduledFunctionSeq_),
      sharedScheduledFunctions_(std::move(other.sharedScheduledFunctions_)),
      ownsScheduledFunctionTick_(other.ownsScheduledFunctionTick_),
      anyClimbableBlockPossible_(other.anyClimbableBlockPossible_),
      climbableBlockRevision_(other.climbableBlockRevision_),
      pushCandidatesScratch_(std::move(other.pushCandidatesScratch_)) {
  if (chunkMap_)
    chunkMap_->rebindWorld(this);
  if (entityManager_)
    entityManager_->rebindWorld(this);
  if (cleanup_ && cleanup_->manager && cleanup_->chunkSectionTaskId != 0) {
    cleanup_->manager->unregisterTask(cleanup_->chunkSectionTaskId);
    cleanup_->chunkSectionTaskId = 0;
    registerTickCleanupTasks();
  }
  blockReadCache_.reset();
}
World &World::operator=(World &&other) noexcept {
  if (this == &other)
    return *this;
  if (chunkMap_)
    chunkMap_->disableWorldGen();
  disableLighting();
  if (cleanup_)
    cleanup_->unregisterAll();
  this->~World();
  new (this) World(std::move(other));
  return *this;
}

TagReloadResult World::reloadTags(const std::vector<std::filesystem::path> &packs) {
  auto result = reloadWorldTagBundle(packs);
  if (result.applied && result.bundle) {
    tags_ = result.bundle;
    if (result.bundle->hasCustomBlocks) {
      blockTags_ = std::make_shared<BlockTagRegistry>(result.bundle);
    } else {
      blockTags_.reset();
    }
    ++blockTagRevision_;
    anyClimbableBlockPossible_ = true;
    ++climbableBlockRevision_;
  }
  return result;
}

bool World::isPotentialClimbableBlock(BlockState state) const noexcept {
  if (state.id() == 0)
    return false;
  return state.block().isTrapdoor() || hasTag(state, BlockTag::Climbable) ||
         hasTag(state, BlockTag::Trapdoors);
}

void World::noteClimbableBlockChange(BlockState oldState,
                                     BlockState newState) noexcept {
  if (isPotentialClimbableBlock(newState)) {
    anyClimbableBlockPossible_ = true;
    ++climbableBlockRevision_;
  } else if (anyClimbableBlockPossible_ &&
             isPotentialClimbableBlock(oldState)) {
    ++climbableBlockRevision_;
  }
}

void World::noteChunkClimbableBlocks(const Chunk &chunk) noexcept {
  if (anyClimbableBlockPossible_) {
    ++climbableBlockRevision_;
    return;
  }
  const int secCount = sectionCount();
  for (int si = 0; si < secCount; ++si) {
    const Section &sec = chunk.sections[static_cast<std::size_t>(si)];
    if (sec.hasOnlyAir())
      continue;
    if (!sec.storagePtr()) {
      if (isPotentialClimbableBlock(BlockState::fromId(sec.singleValue()))) {
        anyClimbableBlockPossible_ = true;
        ++climbableBlockRevision_;
        return;
      }
      continue;
    }
    bool found = false;
    visitSectionStorage(sec.storagePtr(), [&](const auto *typed) {
      using BlockT = std::remove_pointer_t<decltype(typed)>;
      if constexpr (BlockT::kIsDirect) {
        for (int i = 0; i < kLightVolume; ++i) {
          if (isPotentialClimbableBlock(
                  BlockState::fromId(typed->valueAt(static_cast<std::size_t>(i))))) {
            found = true;
            return;
          }
        }
      } else {
        for (std::uint16_t p = 0; p < typed->paletteSize; ++p) {
          if (isPotentialClimbableBlock(BlockState::fromId(typed->palette[p]))) {
            found = true;
            return;
          }
        }
      }
    });
    if (found) {
      anyClimbableBlockPossible_ = true;
      ++climbableBlockRevision_;
      return;
    }
  }
}

BlockTagRegistry::ReloadResult World::reloadBlockTags(const std::vector<std::filesystem::path> &packs) {
  auto res = reloadTags(packs);
  BlockTagRegistry::ReloadResult out;
  out.applied = res.applied;
  out.diagnostics = std::move(res.diagnostics);
  return out;
}

const WorldTagBundle &World::tagBundle() const noexcept {
  return tags_ ? *tags_ : *vanillaTagBundle();
}

std::shared_ptr<const WorldTagBundle> World::tagBundlePtr() const noexcept {
  return tags_ ? tags_ : vanillaTagBundle();
}

bool World::hasTag(const BlockState &state, BlockTag tag) const noexcept {
  return tagBundle().hasTag(state, tag);
}

bool World::hasTag(const Block &block, BlockTag tag) const noexcept {
  return tagBundle().hasTag(block, tag);
}

bool World::hasTag(const Item &item, ItemTag tag) const noexcept {
  return tagBundle().hasTag(item, tag);
}

bool World::hasTag(EntityTypeId id, EntityTypeTag tag) const noexcept {
  return tagBundle().hasTag(id, tag);
}

bool World::hasTag(std::string_view entityType, EntityTypeTag tag) const noexcept {
  return tagBundle().hasTag(entityType, tag);
}

bool World::hasTag(std::string_view biomeId, BiomeTag tag) const noexcept {
  return tagBundle().hasTag(biomeId, tag);
}

bool World::hasTag(std::string_view structureId, StructureTag tag) const noexcept {
  return tagBundle().hasTag(structureId, tag);
}

std::optional<bool> World::hasBlockTag(const BlockState &state, std::string_view tag) const {
  return tagBundle().blocks.contains(tag, state.block().index());
}

std::optional<bool> World::hasItemTag(const Item &item, std::string_view tag) const {
  return tagBundle().items.contains(tag, static_cast<std::uint32_t>(item.index()));
}

std::optional<bool> World::hasItemTag(std::string_view itemId, std::string_view tag) const {
  return tagBundle().items.containsByName(tag, itemId);
}

std::optional<bool> World::hasEntityTypeTag(std::string_view entityType, std::string_view tag) const {
  return tagBundle().entityTypes.containsByName(tag, entityType);
}

std::optional<bool> World::hasBiomeTag(std::string_view biomeId, std::string_view tag) const {
  return tagBundle().biomes.containsByName(tag, biomeId);
}

std::optional<bool> World::hasStructureTag(std::string_view structureId, std::string_view tag) const {
  return tagBundle().structures.containsByName(tag, structureId);
}

const LootTableRegistry &World::lootTables() const {
  return lootTables_ ? *lootTables_ : defaultLootTableRegistry();
}

void World::setLootTables(std::shared_ptr<const LootTableRegistry> registry) {
  lootTables_ = std::move(registry);
}

bool World::reloadLootTables(const std::vector<std::filesystem::path> &packs,
                             std::vector<std::string> *outErrors) {
  auto next = std::make_shared<LootTableRegistry>();
  const bool ok = next->load(discoverDefaultLootDirectory(), packs);
  if (outErrors)
    *outErrors = next->diagnostics().errors;
  if (ok)
    lootTables_ = std::move(next);
  return ok;
}

void World::setRandomSequences(std::shared_ptr<RandomSequences> sequences) {
  randomSequences_ =
      sequences ? std::move(sequences) : std::make_shared<RandomSequences>();
}


void World::setSeed(std::uint64_t value) {
  seed = value;
  random.setSeed(static_cast<std::int64_t>(value));
  soundSeedGenerator_.setSeed(
      static_cast<std::int64_t>(value ^ 0x5EED500D12345678ULL));
  randValue_ = static_cast<std::uint32_t>(
      (value ^ (value >> 32)) * 0x9E3779B9u + 1013904223u);
}

void World::invalidateChunkCaches(std::uint64_t key,
                                  WorldChunk *expected) noexcept {
  ChunkCacheSlot &slot =
      blockReadCache_.chunks[(key * 0x9E3779B97F4A7C15ull) >> 58];
  if (slot.valid && slot.key == key &&
      (expected == nullptr || slot.chunk == expected)) {
    slot.valid = false;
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
  if (slot.valid && slot.key == key)
    return (slot.chunk && slot.chunk->loaded && !slot.chunk->isInvalidated())
               ? slot.chunk
               : nullptr;
  Chunk *found = chunkMap_ ? chunkMap_->findWorldChunk(key) : nullptr;
  slot.key = key;
  slot.chunk = found;
  slot.valid = true;
  return (found && found->loaded && !found->isInvalidated()) ? found : nullptr;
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
    std::span<const nbt::Tag> blockEntityTags,
    const std::optional<DecodedPoiChunk> &decodedPoi) {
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
  chunk->refreshPersistedLightIndex(minY_ >> 4, sectionCount());
  chunkMap_->installWorldChunk(x, z, chunk);
  bool installedPoiColumn = false;
  try {
    tickQueue_->addContainer(key);
    fluidTickQueue_->addContainer(key);
    // Matches 26.1 LevelChunkTicks(List<SavedTick>) (LevelChunkTicks.java:27-33):
    // reserve pending saved tick keys in ticksPerPosition on chunk install so
    // hasScheduledTick / hasFluidTick return true and duplicate live scheduling
    // is suppressed prior to startTickingChunk unpack.
    for (const terrain::SavedTick &pending : chunk->pendingSavedBlockTicks) {
      const BlockRef block(pending.id);
      if (!block.empty())
        (void)tickQueue_->reserveKey(key, {pending.x, pending.y, pending.z},
                                     block.block());
    }
    for (const terrain::SavedTick &pending : chunk->pendingSavedFluidTicks) {
      const FluidRef fluid(pending.id);
      if (!fluid.empty())
        (void)fluidTickQueue_->reserveKey(
            key, {pending.x, pending.y, pending.z}, fluid.fluid());
    }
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
      if (!tag.isCompound())
        throw std::logic_error("block entity tag is not a compound");
      const nbt::Tag *idTag = tag.get("id");
      const nbt::Tag *xTag = tag.get("x");
      const nbt::Tag *yTag = tag.get("y");
      const nbt::Tag *zTag = tag.get("z");
      if (!idTag || !idTag->isString() || idTag->asStringView().empty() ||
          !xTag || !xTag->isInteger() || !yTag || !yTag->isInteger() ||
          !zTag || !zTag->isInteger()) {
        throw std::logic_error("block entity tag is missing valid id/x/y/z");
      }
      const Pos bePos{static_cast<int>(xTag->asNumber()),
                      static_cast<int>(yTag->asNumber()),
                      static_cast<int>(zTag->asNumber())};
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
        continue;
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
    // 唯一光照入口：所有区块都在进入 World 时由 loadChunk 统一登记进 LightService。
    loadChunk(x, z, /*registerLight=*/true);
    if (poiStorage_) {
      // Matches 26.1 SectionStorage.unpackChunk (SectionStorage.java:179):
      // if a POI column for (x, z) is already loaded in PoiStorage (whether
      // dirty, freshly flushed from an off-terrain mutation during the async
      // terrain read, or retained across terrain eviction), NEVER overwrite it
      // with a potentially stale worker-decoded snapshot.
      if (poiStorage_->findColumn(x, z) == nullptr && decodedPoi.has_value()) {
        poiStorage_->applyDecodedChunk(x, z, *decodedPoi);
        installedPoiColumn = (poiStorage_->findColumn(x, z) != nullptr);
      }
    }
    reconcilePoiFromChunk(x, z, *chunk, /*markDirtyOnChange=*/true);
  } catch (...) {
    if (poiStorage_ && installedPoiColumn)
      poiStorage_->removeChunk(x, z);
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
    clearChunkBlockEntities(*chunk);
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
      std::cerr << "tuff: generated chunk (" << pos.x << "," << pos.z
                << ") entity materialization failed: " << entityError << '\n';
      return false;
    }
  }

  std::vector<Pos> postProcessingPositions;
  std::vector<terrain::SavedTick> blockTicks;
  std::vector<terrain::SavedTick> fluidTicks;
  std::vector<terrain::MovingPistonEntity> movingPistons;
  auto chunk = holder->promoteProtoToWorld(
      minY_, maxY_, &postProcessingPositions, &blockTicks, &fluidTicks,
      &movingPistons);
  if (!chunk)
    return false;

  chunk->loaded = true;
  noteChunkClimbableBlocks(*chunk);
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
  slot.valid = true;
  blockReadCache_.sectionIndex = -1;
  tickQueue_->addContainer(key);
  fluidTickQueue_->addContainer(key);
  const auto wrappingAddTime = [](std::int64_t a, std::int64_t b) noexcept {
    return static_cast<std::int64_t>(static_cast<std::uint64_t>(a) +
                                     static_cast<std::uint64_t>(b));
  };
  std::int64_t blockOrder = -static_cast<std::int64_t>(blockTicks.size());
  for (const terrain::SavedTick &tick : blockTicks) {
    if ((tick.x >> 4) != pos.x || (tick.z >> 4) != pos.z || tick.y < minY_ ||
        tick.y >= maxY_) {
      continue;
    }
    if (!isSupportedBlock(tick.id))
      continue;
    const BlockRef block(tick.id);
    if (block.empty())
      continue;
    const ScheduledTick restored{{tick.x, tick.y, tick.z},
                                 block,
                                 wrappingAddTime(time_, tick.delay),
                                 std::clamp(tick.priority, -3, 3),
                                 blockOrder++};
    (void)tickQueue_->restore(key, restored, block.block());
  }
  std::int64_t fluidOrder = -static_cast<std::int64_t>(fluidTicks.size());
  for (const terrain::SavedTick &tick : fluidTicks) {
    if ((tick.x >> 4) != pos.x || (tick.z >> 4) != pos.z || tick.y < minY_ ||
        tick.y >= maxY_) {
      continue;
    }
    const FluidRef fluid(tick.id);
    if (fluid.empty())
      continue;
    const ScheduledTick restored{{tick.x, tick.y, tick.z},
                                 BlockRef{},
                                 wrappingAddTime(time_, tick.delay),
                                 std::clamp(tick.priority, -3, 3),
                                 fluidOrder++};
    (void)fluidTickQueue_->restore(key, restored, fluid.fluid());
  }
  for (const terrain::MovingPistonEntity &decoded : movingPistons) {
    if ((decoded.x >> 4) != pos.x || (decoded.z >> 4) != pos.z ||
        decoded.y < minY_ || decoded.y >= maxY_) {
      continue;
    }
    auto piston = std::make_shared<PistonMovingBlockEntity>();
    piston->pos = {decoded.x, decoded.y, decoded.z};
    piston->movedState = decoded.movedState;
    piston->direction = static_cast<Direction>(decoded.facing);
    piston->extending = decoded.extending;
    piston->source = decoded.source;
    piston->progress = decoded.progressO;
    piston->progressO = decoded.progressO;
    piston->lastTicked = -1;
    installLoadedBlockEntity(*chunk, piston);
    if (!piston->removed)
      registerBlockEntityForTicking(piston);
  }

  if (lightService_) {
    flushPendingLightCells();
    const std::uint64_t expectedEpoch =
        (chunk->isLightCorrect() &&
         chunk->litLightServiceId() == lightService_->instanceId())
            ? chunk->litLightEpoch()
            : 0;
    const std::uint64_t liveEpoch =
        (expectedEpoch != 0 &&
         lightService_->chunkEpoch(pos.x, pos.z) == expectedEpoch)
            ? expectedEpoch
            : 0;
    if (liveEpoch != 0) {
      chunk->lightLifecycleEpoch = liveEpoch;
      chunk->requiredLightGeneration = std::max(
          chunk->requiredLightGeneration,
          lightService_->chunkSubmittedGeneration(pos.x, pos.z));
      chunk->persistedLight.reset();
    } else if (auto input = makeLightChunkInput(pos.x, pos.z)) {
      chunk->clearLitLightIdentity();
      const std::uint64_t seq = lightService_->submitChunk(std::move(*input));
      if (seq > 0) {
        chunk->lightLifecycleEpoch = lightService_->chunkEpoch(pos.x, pos.z);
        chunk->requiredLightGeneration =
            std::max(chunk->requiredLightGeneration, seq);
      }
      chunk->persistedLight.reset();
    }
    if (observers_->lightChunkLifecycleObserver)
      observers_->lightChunkLifecycleObserver(pos.x, pos.z, true);
  }
  reconcilePoiFromChunk(pos.x, pos.z, *chunk);

  bool allNeighborsLoaded = true;
  for (int dx = -1; dx <= 1 && allNeighborsLoaded; ++dx) {
    for (int dz = -1; dz <= 1; ++dz) {
      if (!isChunkLoaded(pos.x + dx, pos.z + dz)) {
        allNeighborsLoaded = false;
        break;
      }
    }
  }
  if (allNeighborsLoaded) {
    const int minSecY = minY_ >> 4;
    for (std::size_t s = 0; s < chunk->postProcessing.size(); ++s) {
      if (chunk->postProcessing[s].empty())
        continue;
      std::vector<std::int16_t> offsets = std::move(chunk->postProcessing[s]);
      chunk->postProcessing[s].clear();
      const int secY = minSecY + static_cast<int>(s);
      for (std::int16_t packed : offsets) {
        const Pos post =
            worldgen::ProtoChunk::unpackOffsetCoordinates(packed, pos, secY);
        if (post.y < minY_ || post.y >= maxY_)
          continue;
        const BlockState current = getBlock(post);
        const FluidState fs = fluidStateOf(current);
        if (!fs.isEmpty())
          fluidTick(*this, post, current, fs);
        if (isLiquidBlock(current)) {
          current.block().tick(*this, post, current, random);
        } else {
          const BlockState updated = updateFromNeighbourShapes(post, current);
          if (!(updated == current))
            setBlock(post, updated, 276);
        }
      }
    }
  } else {
    for (const Pos &post : postProcessingPositions) {
      if (post.y < minY_ || post.y >= maxY_)
        continue;
      const BlockState current =
          chunk->getBlockState(post.x, post.y, post.z);
      if (current.isAir())
        continue;
      if (blockStateHasFluid(current.id())) {
        const FluidState fs = fluidStateOf(current);
        if (!fs.isEmpty())
          scheduleFluidTick(post, fs.getType(), 1);
      }
      if (worldgen::needsShapePostProcess(current)) {
        const BlockState updated = updateFromNeighbourShapes(post, current);
        if (!(updated == current))
          setBlock(post, updated, 276);
      }
    }
    for (auto &sec : chunk->postProcessing)
      sec.clear();
  }
#ifdef TUFF_PLUGIN_LOADER
  plugin::Action installed(*this, nullptr, TP_CHUNK_LOAD);
  installed.pos = {pos.x, 0, pos.z};
  installed.flags = 1;
  installed.finish(true);
#endif
  return true;
}

bool World::managedChunkTransientUnloadState(
    int x, int z, std::string &reason) const {
  const auto &tickers = blockEntityTickers();
  if (handlingTick_ || inTickEntities_ ||
      tickers.tickingPistonBlockEntities ||
      tickers.tickingContainerBlockEntities ||
      tickers.tickingGenericBlockEntities_) {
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
  if (blockEventQueue_ && blockEventQueue_->hasQueuedInChunk(key)) {
    reason = "chunk has a transient pending block event";
    return true;
  }
  if (blockEventQueue_ && blockEventQueue_->hasDeferredInChunk(key)) {
    reason = "chunk has a transient deferred block event";
    return true;
  }
  return false;
}

bool World::managedChunkPersistenceState(int x, int z,
                                         std::string &reason) const {
  const std::uint64_t key = chunkKey(x, z);
  if (entityManager_->hasNonPlayerEntitiesInChunk(key)) {
    for (const Entity *entity : entitiesInSectionRange(x, x, z, z)) {
      if (entity && !entity->canSerialize() &&
          !entity->excludedFromChunkStorage()) {
        reason = "chunk contains an entity type outside supported persistence: " +
                 entity->persistenceDescription();
        return true;
      }
    }
  }
  return false;
}

bool World::removeManagedChunk(int x, int z, std::string &error,
                               bool allowTransientDrop) {
  const auto &tickers = blockEntityTickers();
  if (handlingTick_ || inTickEntities_ ||
      tickers.tickingPistonBlockEntities ||
      tickers.tickingContainerBlockEntities ||
      tickers.tickingGenericBlockEntities_) {
    error = "chunk lifecycle cannot evict during the World tick";
    return false;
  }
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
  if (blockEventQueue_)
    blockEventQueue_->eraseInChunk(key);
  clearChunkBlockEntities(*resident);
  const std::vector<Entity *> chunkEntities =
      entitiesInSectionRange(x, x, z, z);
  std::vector<std::shared_ptr<Entity>> toUnload;
  phmap::flat_hash_set<const Entity *> seenUnload;
  auto collectRidingTree = [&](auto &&self, Entity &ent) -> void {
    if (ent.isPlayer())
      return;
    if (!seenUnload.insert(&ent).second)
      return;
    if (auto owned = entityManager_->findById(ent.id); owned.get() == &ent)
      toUnload.push_back(std::move(owned));
    for (const auto &passenger : ent.getPassengers()) {
      if (passenger)
        self(self, *passenger);
    }
  };
  for (Entity *entity : chunkEntities) {
    if (!entity || entity->isPlayer())
      continue;
    // 26.1 PersistentEntitySectionManager.java:214 & snapshotChunkItemEntities:
    // passengers belong to their root vehicle's chunk lifecycle; never detach a
    // passenger whose root vehicle is a player or sits in a different chunk.
    if (entity->isPassenger()) {
      const Entity &root = entity->getRootVehicle();
      if (root.isPlayer())
        continue;
      const int rootCx = static_cast<int>(std::floor(root.position.x / 16.0));
      const int rootCz = static_cast<int>(std::floor(root.position.z / 16.0));
      if (rootCx != x || rootCz != z)
        continue;
    }
    collectRidingTree(collectRidingTree, *entity);
  }
  for (const std::shared_ptr<Entity> &owned : toUnload) {
    Entity *entity = owned.get();
    entity->onUnloadFromWorld(*this);
    if (observers().entityRemovedObserver && !entity->removalObserved_) {
      entity->removalObserved_ = true;
      observers().entityRemovedObserver(entity->id);
    }
    entityManager_->detachEntity(*entity);
    entity->lastWorld_ = nullptr;
  }
  // Compact once per column, keeping the order of all survivors.
  if (!toUnload.empty()) {
    std::erase_if(entities, [&](const std::shared_ptr<Entity> &cand) {
      return seenUnload.contains(cand.get());
    });
  }
  removeRandomTickingChunk(*resident);
  if (poiStorage_) {
    // Matches 26.1 ChunkMap.processUnloads -> poiManager.flush(pos):
    // SectionStorage / PoiManager retains loaded POI columns and village
    // section distances independently of terrain unloading. When a persistence
    // backend is attached, flush dirty POIs without erasing the column.
    if (poiStorage_->hasPersistenceBackend()) {
      (void)poiStorage_->flushChunk(x, z);
    } else {
      poiStorage_->removeChunk(x, z);
    }
  }
  chunkMap_->evictChunk(x, z);
  blockReadCache_.reset();
  return true;
}

void World::loadChunk(int x, int z, bool registerLight) {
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
  noteChunkClimbableBlocks(c);
  chunkMap_->registerWorldIndex(key, &c);
  if (c.randomTickingSectionMask != 0)
    addRandomTickingChunk(c, key);
  if (!c.heightmaps.initialized())
    c.heightmaps.init(minY_, sectionCount() * 16);
  // Publish the fresh node so a cached miss cannot mask the load.
  ChunkCacheSlot &slot = blockReadCache_.chunks[(key * 0x9E3779B97F4A7C15ull) >> 58];
  slot.key = key;
  slot.chunk = &c;
  slot.valid = true;
  // A neighbor may have gone back to sleep with no accessible inventory.
  if (!wasLoaded && !blockEntityTickers().hopperBlockWatchersByPos_.empty()) {
    for (const auto &[pos, entity] : c.blockEntities) {
      invalidateHopperBlockWatchers(*this, pos);
      if (entity && entity->type == BlockEntityType::Comparator)
        wakeChestHoppersNearComparator(*this, pos);
    }
  }
  // LevelTicks.addContainer: every ticking chunk owns exactly one tick
  // container in each queue. Reloading a chunk keeps the pending ticks it
  // already had.
  tickQueue_->addContainer(key);
  fluidTickQueue_->addContainer(key);
  if (lightService_) {
    flushPendingLightCells();
    if (registerLight) {
      const std::uint64_t expectedEpoch =
          (c.isLightCorrect() &&
           c.litLightServiceId() == lightService_->instanceId())
              ? c.litLightEpoch()
              : 0;
      const std::uint64_t liveEpoch =
          (expectedEpoch != 0 &&
           lightService_->chunkEpoch(x, z) == expectedEpoch)
              ? expectedEpoch
              : 0;
      if (liveEpoch != 0) {
        c.lightLifecycleEpoch = liveEpoch;
        c.requiredLightGeneration = std::max(
            c.requiredLightGeneration,
            lightService_->chunkSubmittedGeneration(x, z));
        c.persistedLight.reset();
      } else if (auto input = makeLightChunkInput(x, z)) {
        c.clearLitLightIdentity();
        const std::uint64_t seq = lightService_->submitChunk(std::move(*input));
        if (seq > 0) {
          c.lightLifecycleEpoch = lightService_->chunkEpoch(x, z);
          c.requiredLightGeneration = std::max(c.requiredLightGeneration, seq);
        }
        c.persistedLight.reset();
      }
    }
    if (!wasLoaded && observers_->lightChunkLifecycleObserver)
      observers_->lightChunkLifecycleObserver(x, z, true);
  }
#ifdef TUFF_PLUGIN_LOADER
  if (!wasLoaded) {
    plugin::Action installed(*this, nullptr, TP_CHUNK_LOAD);
    installed.pos = {x, 0, z};
    installed.finish(true);
  }
#endif
}

void World::unloadChunk(int x, int z) {
  blockReadCache_.sectionIndex = -1;
  if (anyClimbableBlockPossible_)
    ++climbableBlockRevision_;
  bool wasLoaded = false;
  chunkMap_->unloadWorldChunk(x, z, wasLoaded);
  // Soft unload keeps the block entities, so their normal detach hooks do
  // not run. Invalidate both cross-border dependencies and the hopper's own
  // position without changing its inventory or ticking order on reload.
  if (wasLoaded && !blockEntityTickers().hopperBlockWatchersByPos_.empty()) {
    if (auto *chunk = findChunkForBlockEntity(x, z)) {
      for (const auto &[pos, entity] : chunk->blockEntities)
        invalidateHopperBlockWatchers(*this, pos);
    }
  }
  if (gameEventDispatcher_)
    gameEventDispatcher_->clearChunkListeners(x, z);
  if (lightService_) {
    flushPendingLightCells();
    // The lifecycle tombstone invalidates both full snapshots and queued owned
    // cell records from this loaded lifetime.
    lightService_->unloadChunk(x, z);
    if (wasLoaded && observers_->lightChunkLifecycleObserver)
      observers_->lightChunkLifecycleObserver(x, z, false);
  }
#ifdef TUFF_PLUGIN_LOADER
  if (wasLoaded) {
    plugin::Action unloaded(*this, nullptr, TP_CHUNK_UNLOAD);
    unloaded.pos = {x, 0, z};
    unloaded.finish(true);
  }
#endif
}

std::unique_ptr<LightChunkInput> World::makeLightChunkInput(int x, int z) const {
  const Chunk *chunk = chunkAt(x, z);
  if (!chunk || !lightService_)
    return nullptr;

  auto input = std::make_unique<LightChunkInput>();
  input->chunkX = x;
  input->chunkZ = z;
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
  // Matches 26.1 LevelLightEngine.getRawBrightness (LevelLightEngine.java:148-165):
  // gate on chunk residency rather than block build-height isLoaded(pos), so light
  // reads in the padding sections below minY ([minY - 16, minY - 1]) and above
  // maxY resolve stored/inherited light through LightChunkSnapshot::lightValue.
  const int cx = chunkIndex(pos.x);
  const int cz = chunkIndex(pos.z);
  if (!lightService_ || !isChunkLoaded(cx, cz))
    return 0;
  int block = 0;
  int sky = 0;
  if (const auto view = lightService_->latestLayerChunk(LightLayer::Block, cx, cz))
    block = view->lightValue(LightLayer::Block, pos.x, pos.y, pos.z);
  if (dimension_.hasSkyLight && lightService_->skyLightEnabled()) {
    if (const auto view = lightService_->latestLayerChunk(LightLayer::Sky, cx, cz))
      sky = view->lightValue(LightLayer::Sky, pos.x, pos.y, pos.z);
  }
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
  auto service = std::make_shared<LightService>(
      minY_ >> 4, sectionCount(), options);
  service->setPublishCallback(
      [this](std::shared_ptr<const LightChunkSnapshot> snapshot) {
        if (observers_->managedLightPublishedObserver && snapshot)
          observers_->managedLightPublishedObserver(snapshot->chunkX,
                                                    snapshot->chunkZ);
        if (observers_->lightPublicationObserver)
          observers_->lightPublicationObserver(std::move(snapshot));
      });
  {
    std::lock_guard<std::mutex> lock(lightServiceMutex_);
    lightService_ = std::move(service);
  }
  lightOptical_ = lightService_->opticalTable().get();
  registerLightCleanupTask();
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
    if (seq > 0) {
      chunk->lightLifecycleEpoch = lightService_->chunkEpoch(x, z);
      chunk->requiredLightGeneration =
          std::max(chunk->requiredLightGeneration, seq);
    }
    chunk->persistedLight.reset();
  }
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
        if (seq > 0) {
          c->lightLifecycleEpoch = lightService_->chunkEpoch(chunkX, chunkZ);
          c->requiredLightGeneration =
              std::max(c->requiredLightGeneration, seq);
        }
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
  std::shared_ptr<LightService> oldService;
  {
    std::lock_guard<std::mutex> lock(lightServiceMutex_);
    oldService = std::move(lightService_);
  }
  if (oldService)
    oldService->close();
}
bool World::isChunkLoaded(int x, int z) const { return chunkAt(x, z) != nullptr; }
bool World::isLoaded(Pos p) const {
  // Level.getBlockState: bounds check, then the chunk cache (hash) lookup.
  return p.y >= minY_ && p.y < maxY_ &&
         chunkAt(chunkIndex(p.x), chunkIndex(p.z)) != nullptr;
}
bool World::isLoaded(Pos p, const WorldChunk *&outChunk) const {
  if (p.y < minY_ || p.y >= maxY_) {
    outChunk = nullptr;
    return false;
  }
  outChunk = chunkAt(chunkIndex(p.x), chunkIndex(p.z));
  return outChunk != nullptr;
}
bool World::isLoaded(Pos p, WorldChunk *&outChunk) {
  if (p.y < minY_ || p.y >= maxY_) {
    outChunk = nullptr;
    return false;
  }
  outChunk = chunkAt(chunkIndex(p.x), chunkIndex(p.z));
  return outChunk != nullptr;
}
const Heightmap *World::heightmap(int chunkX, int chunkZ,
                                  HeightmapType type) const {
  const Chunk *chunk = chunkAt(chunkX, chunkZ);
  return chunk && chunk->heightmaps.initialized()
             ? chunk->heightmaps.find(type)
             : nullptr;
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
  if (!chunk.heightmaps.initialized())
    chunk.heightmaps.init(minY_, sectionCount() * 16);
  int highestSectionPosition = minY_;
  for (int section = sectionCount(); section-- > 0;) {
    if (!chunk.sections[section].hasOnlyAir()) {
      highestSectionPosition = (minY_ >> 4) * 16 + section * 16 + 16;
      break;
    }
  }
  chunk.heightmaps.prime(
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
      // The snapshot stays an owning packed copy: the network encoder runs off
      // the tick thread, so it must not read the live container.
      out.blocks = section.blocks.clone();
      out.biomes = chunk->biomeSections[i].clone();
    }
  }
  forEachBlockEntityInChunk(
      chunkX, chunkZ, [&](const Pos &pos, const BlockEntity &be) {
        const BlockEntityTypeDesc &desc = blockEntityTypeDesc(be.type);
        if (be.removed || desc.id.empty())
          return;
        // ClientboundLevelChunkPacketData.BlockEntityInfo.create includes
        // position and type even when there is no incremental update tag.
        // Never substitute persistent NBT (e.g. container inventories).
        nbt::Tag tag = nbt::Tag::makeCompound();
        if (desc.buildUpdateTag && !desc.buildUpdateTag(be, tag))
          tag = nbt::Tag::makeCompound();
        snapshot.blockEntities.push_back(ChunkBlockEntitySnapshot{
            pos, std::string(desc.id), std::move(tag)});
      });
  std::sort(snapshot.blockEntities.begin(), snapshot.blockEntities.end(),
            [](const ChunkBlockEntitySnapshot &a,
               const ChunkBlockEntitySnapshot &b) { return a.pos < b.pos; });
  return snapshot;
}

void World::setSectionBiomes(int chunkX, int sectionY, int chunkZ,
                             BiomePalettedContainer biomes) {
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
void World::reconcilePoiFromChunk(int cx, int cz, const Chunk &chunk,
                                  bool markDirtyOnChange) {
  if (!poiStorage_)
    return;
  const int count = sectionCount();
  std::vector<std::pair<std::uint16_t, PoiTypeId>> found;
  for (int si = 0; si < count; ++si) {
    // 26.1 PoiSection.refresh：从 poi/*.mca 加载且已标记 Valid=true 的区段保持原记录
    // （含村民认领后的 freeTickets）不变，不重新扫描覆盖。
    if (poiStorage_->isSectionValid(cx, cz, si))
      continue;
    const Section &sec = chunk.sections[static_cast<std::size_t>(si)];
    if (!sec.storagePtr()) {
      const PoiTypeId singlePoi = fastPoiTypeForState(sec.singleValue());
      if (singlePoi == PoiTypeId::None) {
        poiStorage_->markSectionValidEmpty(cx, cz, si);
        continue;
      }
      found.resize(static_cast<std::size_t>(kLightVolume));
      for (int i = 0; i < kLightVolume; ++i)
        found[static_cast<std::size_t>(i)] = {
            static_cast<std::uint16_t>(i), singlePoi};
      poiStorage_->reconcileSectionFromScan(cx, cz, si, found,
                                            markDirtyOnChange);
      continue;
    }

    found.clear();
    bool hasAnyPoi = false;
    visitSectionStorage(sec.storagePtr(), [&](const auto *typed) {
      using BlockT = std::remove_cv_t<std::remove_pointer_t<decltype(typed)>>;
      if constexpr (BlockT::kIsDirect) {
        for (int i = 0; i < kLightVolume; ++i) {
          const PoiTypeId poi =
              fastPoiTypeForState(typed->valueAt(static_cast<std::size_t>(i)));
          if (poi != PoiTypeId::None) {
            hasAnyPoi = true;
            found.emplace_back(static_cast<std::uint16_t>(i), poi);
          }
        }
      } else {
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
      }
    });
    if (!hasAnyPoi) {
      poiStorage_->markSectionValidEmpty(cx, cz, si);
    } else {
      poiStorage_->reconcileSectionFromScan(cx, cz, si, found,
                                            markDirtyOnChange);
    }
  }
}

void World::markSectionDirtyForCompaction(Chunk &chunk, std::uint64_t key,
                                          int si) {
  if (si < 0 || si >= static_cast<int>(kSectionCapacity))
    return;
  const std::uint64_t bit = std::uint64_t{1} << static_cast<unsigned>(si);
  if ((chunk.sectionCompactDirtyMask & bit) == 0) {
    if (chunk.sectionCompactDirtyMask == 0)
      dirtyCompactChunkKeys_.push_back(key);
    chunk.sectionCompactDirtyMask |= bit;
  }
}

std::size_t World::compactDirtyBlockSections(std::size_t maxSections) {
  if (!chunkMap_ || dirtyCompactChunkKeys_.empty() || maxSections == 0)
    return 0;
  std::size_t compacted = 0;
  const int secCount = sectionCount();
  while (!dirtyCompactChunkKeys_.empty() && compacted < maxSections) {
    const std::uint64_t key = dirtyCompactChunkKeys_.back();
    Chunk *c = chunkMap_->findWorldChunk(key);
    if (!c || c->sectionCompactDirtyMask == 0) {
      dirtyCompactChunkKeys_.pop_back();
      continue;
    }
    std::shared_mutex *resizeMutex = directResizeMutex(*c);
    while (c->sectionCompactDirtyMask != 0 && compacted < maxSections) {
      const int si = std::countr_zero(c->sectionCompactDirtyMask);
      c->sectionCompactDirtyMask &= (c->sectionCompactDirtyMask - 1);
      if (si < secCount) {
        c->sections[static_cast<std::size_t>(si)].compact(resizeMutex);
        ++compacted;
      }
    }
    if (c->sectionCompactDirtyMask == 0)
      dirtyCompactChunkKeys_.pop_back();
  }
  if (dirtyCompactChunkKeys_.empty() && dirtyCompactChunkKeys_.capacity() > 64)
    dirtyCompactChunkKeys_.shrink_to_fit();
  return compacted;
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
    noteClimbableBlockChange(BlockState::fromId(previous), state);
    const std::uint64_t key = chunkKey(cx, cz);
    if (section.storagePtr() != nullptr)
      markSectionDirtyForCompaction(*c, key, si);
    updateChunkRandomTickMask(*c, key, si, section.isRandomlyTicking());
    c->persistedLight.reset();
    if (poiStorage_ &&
        (fastPoiTypeForState(previous) != PoiTypeId::None ||
         fastPoiTypeForState(state.id()) != PoiTypeId::None)) {
      poiStorage_->onBlockStateChange(PoiPos{p.x, p.y, p.z}, previous,
                                      state.id());
    }
    if (observers_->managedBlockMutationObserver) {
      const BlockState old = BlockState::fromId(previous);
      observers_->managedBlockMutationObserver(p, old, state);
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
      std::unique_lock<std::shared_mutex> resizeLock;
      if (std::shared_mutex *mu = directResizeMutex(*c))
        resizeLock = std::unique_lock<std::shared_mutex>(*mu);
      sec.storageSharedMut().reset();
      sec.setSingleValue(0);
      sec.lastPaletteValid = false;
      sec.nonEmpty = 0;
      sec.tickingBlockCount = 0;
      sec.fluidCount = 0;
      sec.resetRandomTickFilter(true);
      if (poiStorage_)
        poiStorage_->markSectionValidEmpty(cx, cz, si);
      updateChunkRandomTickMask(*c, chunkKey(cx, cz), si, false);
      c->persistedLight.reset();
      if (anyClimbableBlockPossible_)
        ++climbableBlockRevision_;
      return;
    }
    std::unique_lock<std::shared_mutex> resizeLock;
    if (std::shared_mutex *mu = directResizeMutex(*c))
      resizeLock = std::unique_lock<std::shared_mutex>(*mu);
    sec.storageSharedMut().reset();
    sec.setSingleValue(sid);
    sec.lastPaletteValid = false;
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
    std::uint16_t fluidCount = 0;
    sec.resetCollisionCounts();
    sec.resetRandomTickFilter(true);
    std::vector<std::pair<std::uint16_t, PoiTypeId>> poiFound;
    bool hasAnyPoi = false;
    visitSectionStorage(block.get(), [&](auto *typed) {
      using BlockT = std::remove_pointer_t<decltype(typed)>;
      if constexpr (BlockT::kIsDirect) {
        for (int i = 0; i < kLightVolume; ++i) {
          const std::uint16_t pi = indices[static_cast<std::size_t>(i)];
          const BlockState::Id sid =
              pi < palette.size() ? palette[pi] : BlockState::Id{0};
          typed->setIndexAt(static_cast<std::size_t>(i),
                            static_cast<std::uint16_t>(sid));
          sec.noteImportedCollisionCell(sid);
          if (!BlockState::fromId(sid).isAir())
            ++nonEmpty;
          if (blockStateHasFluid(sid))
            ++fluidCount;
          if (stateIsRandomlyTickingId(sid)) {
            sec.noteImportedRandomTickCell(i, tickingCount);
            ++tickingCount;
          }
          const PoiTypeId poi = fastPoiTypeForState(sid);
          if (poi != PoiTypeId::None) {
            hasAnyPoi = true;
            poiFound.emplace_back(static_cast<std::uint16_t>(i), poi);
          }
        }
      } else {
        const std::size_t paletteCount =
            std::min(palette.size(), BlockT::kPaletteCapacity);
        typed->paletteSize = static_cast<std::uint16_t>(paletteCount);
        std::array<bool, BlockT::kPaletteCapacity> isNonAir{};
        std::array<bool, BlockT::kPaletteCapacity> hasFluid{};
        std::array<PoiTypeId, BlockT::kPaletteCapacity> palettePoi{};
        for (std::size_t p = 0; p < paletteCount; ++p) {
          const BlockState::Id sid = palette[p];
          typed->palette[p] = sid;
          typed->extra.setTickingIndex(static_cast<std::uint16_t>(p),
                                       stateIsRandomlyTickingId(sid));
          isNonAir[p] = !BlockState::fromId(sid).isAir();
          hasFluid[p] = blockStateHasFluid(sid);
          const PoiTypeId poi = fastPoiTypeForState(sid);
          palettePoi[p] = poi;
          if (poi != PoiTypeId::None)
            hasAnyPoi = true;
        }
        for (int i = 0; i < kLightVolume; ++i) {
          const std::uint16_t pi = indices[static_cast<std::size_t>(i)];
          typed->setIndexAt(static_cast<std::size_t>(i), pi);
          sec.noteImportedCollisionCell(typed->palette[pi]);
          if (isNonAir[pi])
            ++nonEmpty;
          if (hasFluid[pi])
            ++fluidCount;
          if (typed->extra.isTickingIndex(pi)) {
            sec.noteImportedRandomTickCell(i, tickingCount);
            ++tickingCount;
          }
          if (hasAnyPoi && palettePoi[pi] != PoiTypeId::None)
            poiFound.emplace_back(static_cast<std::uint16_t>(i), palettePoi[pi]);
        }
      }
    });
    std::unique_lock<std::shared_mutex> resizeLock;
    if (std::shared_mutex *mu = directResizeMutex(*c))
      resizeLock = std::unique_lock<std::shared_mutex>(*mu);
    sec.nonEmpty = nonEmpty;
    sec.tickingBlockCount = tickingCount;
    sec.fluidCount = fluidCount;
    sec.lastPaletteValid = false;
    if (nonEmpty == 0) {
      sec.storageSharedMut().reset();
      sec.setSingleValue(0);
    } else {
      sec.storageSharedMut() = std::move(block);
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
  bool paletteHasClimbable = false;
  for (BlockState::Id sid : palette) {
    if (isPotentialClimbableBlock(BlockState::fromId(sid))) {
      paletteHasClimbable = true;
      break;
    }
  }
  if (paletteHasClimbable) {
    anyClimbableBlockPossible_ = true;
    ++climbableBlockRevision_;
  } else if (anyClimbableBlockPossible_) {
    ++climbableBlockRevision_;
  }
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

std::int64_t World::chunkInhabitedTime(int chunkX, int chunkZ) const noexcept {
  const Chunk *chunk = chunkAt(chunkX, chunkZ);
  return chunk ? chunk->inhabitedTime : 0;
}

void World::setChunkInhabitedTime(int chunkX, int chunkZ,
                                  std::int64_t value) noexcept {
  if (Chunk *chunk = chunkAt(chunkX, chunkZ)) {
    chunk->inhabitedTime = value;
  }
}
} // namespace tuff
