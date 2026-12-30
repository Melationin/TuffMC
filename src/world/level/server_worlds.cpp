#include "tuff/world/level/server_worlds.hpp"

#include "tuff/commands/command.hpp"
#include "tuff/core/hash.hpp"
#include "tuff/world/entity/entity_section_manager.hpp"
#include "tuff/world/entity/entity_base.hpp"
#include "tuff/world/chunk/data_fixer.hpp"
#include "tuff/world/level/datapack_state.hpp"
#include "tuff/world/level/end_dragon_fight.hpp"
#include "tuff/world/level/map_data.hpp"
#include "tuff/world/level/portal.hpp"
#include "tuff/world/level/raid.hpp"
#include "tuff/world/level/saved_data.hpp"
#include "tuff/world/level/spawning/custom_spawners.hpp"
#include "tuff/world/level/world_border.hpp"
#include "tuff/world/level/world_observers.hpp"
#include "tuff/world/levelgen/generator_factory.hpp"
#include "tuff/world/levelgen/noise_router.hpp"
#include "tuff/world/loot/loot_table_registry.hpp"
#include "tuff/world/loot/random_sequences.hpp"
#include "tuff/world/scores/boss_bar.hpp"
#include "tuff/world/scores/scoreboard.hpp"
#include "tuff/world/storage/world_layout.hpp"
#include "tuff/world/storage/world_upgrader.hpp"

#include <algorithm>
#include <chrono>
#include <iostream>
#include <map>
#include <span>
#include <stdexcept>

namespace tuff {
namespace detail {
thread_local bool gSafeModeWorldOpen = false;
void setSafeModeWorldOpen(bool enabled) noexcept {
  gSafeModeWorldOpen = enabled;
}
bool isSafeModeWorldOpen() noexcept { return gSafeModeWorldOpen; }
} // namespace detail

namespace {

std::string utf8FilenameString(const std::filesystem::path &path) {
  const std::u8string u8 = path.filename().u8string();
  return std::string(reinterpret_cast<const char *>(u8.data()), u8.size());
}

void appendUniquePackId(std::vector<std::string> &dst, std::string_view id) {
  if (id.empty())
    return;
  if (std::find(dst.begin(), dst.end(), id) == dst.end())
    dst.emplace_back(id);
}

DataPackState buildInitialDataPackState(const nbt::RootTag &levelRoot,
                                        const WorldDataPackSelection &selection,
                                        bool safeMode) {
  DataPackState state;
  state.enabledPacks.clear();
  state.disabledPacks.clear();

  const nbt::Tag *dataTag = levelRoot.value.get("Data");
  const nbt::Tag *dpTag =
      (dataTag && dataTag->isCompound()) ? dataTag->get("DataPacks") : nullptr;
  const nbt::Tag *enTag =
      (dpTag && dpTag->isCompound()) ? dpTag->get("Enabled") : nullptr;
  const nbt::Tag *disTag =
      (dpTag && dpTag->isCompound()) ? dpTag->get("Disabled") : nullptr;

  if (safeMode) {
    state.enabledPacks.push_back("vanilla");
    if (enTag && enTag->isList()) {
      for (const nbt::Tag &entry : enTag->asList()) {
        if (entry.isString() && entry.asStringView() != "vanilla")
          appendUniquePackId(state.disabledPacks, entry.asStringView());
      }
    }
    if (disTag && disTag->isList()) {
      for (const nbt::Tag &entry : disTag->asList()) {
        if (entry.isString() && entry.asStringView() != "vanilla")
          appendUniquePackId(state.disabledPacks, entry.asStringView());
      }
    }
    return state;
  }

  if (enTag && enTag->isList()) {
    for (const nbt::Tag &entry : enTag->asList()) {
      if (entry.isString())
        appendUniquePackId(state.enabledPacks, entry.asStringView());
    }
  }
  if (state.enabledPacks.empty())
    state.enabledPacks.push_back("vanilla");
  for (const auto &path : selection.paths) {
    const std::string id = "file/" + utf8FilenameString(path);
    appendUniquePackId(state.enabledPacks, id);
  }
  if (disTag && disTag->isList()) {
    for (const nbt::Tag &entry : disTag->asList()) {
      if (!entry.isString())
        continue;
      const std::string_view id = entry.asStringView();
      if (!state.isEnabled(id))
        appendUniquePackId(state.disabledPacks, id);
    }
  }
  return state;
}

void syncDataPacksToLevelRoot(nbt::RootTag &levelRoot,
                              const DataPackState &packs) {
  nbt::Tag *dataTag = levelRoot.value.get("Data");
  if (!dataTag || !dataTag->isCompound())
    return;
  nbt::Tag dp = nbt::Tag::makeCompound();
  std::vector<nbt::Tag> enabledList;
  enabledList.reserve(packs.enabledPacks.size());
  for (const std::string &id : packs.enabledPacks)
    enabledList.push_back(nbt::Tag::makeString(id));
  std::vector<nbt::Tag> disabledList;
  disabledList.reserve(packs.disabledPacks.size());
  for (const std::string &id : packs.disabledPacks) {
    if (!packs.isEnabled(id))
      disabledList.push_back(nbt::Tag::makeString(id));
  }
  dp.put("Enabled", nbt::Tag::makeList(8, std::move(enabledList)));
  dp.put("Disabled", nbt::Tag::makeList(8, std::move(disabledList)));
  dataTag->put("DataPacks", std::move(dp));
}

std::vector<PersistentTicketRecord>
buildPersistentTicketSnapshot(const WorldChunkManager &manager) {
  std::vector<PersistentTicketRecord> out;
  const auto active =
      manager.ticketSources().tickets().storage().persistentTickets();
  out.reserve(active.size());
  for (const auto &[pos, ticket] : active) {
    if (ticket.type().persist()) {
      out.push_back(PersistentTicketRecord{
          .x = pos.x,
          .z = pos.z,
          .type = std::string(ticket.type().name),
          .level = ticket.level(),
          .ticksLeft = ticket.ticksLeft(),
      });
    }
  }
  return out;
}

} // namespace

std::uint64_t deriveDimensionSeed(std::uint64_t worldSeed,
                                  std::string_view dimensionId) {
  // Vanilla 26.1 (MinecraftServer.java:458-460, ServerLevel.java:1770-1771)
  // uses the single world seed across Overworld, Nether, End, and custom dimensions.
  (void)dimensionId;
  return worldSeed;
}

float overworldBaseSkyLightLevelForTicks(std::int64_t totalTicks) noexcept {
  // 26.1 Timelines.OVERWORLD_DAY (period = 24000):
  //   SKY_LIGHT_LEVEL base = 15.0F, FloatModifier.MULTIPLY keyframes:
  //     133 -> 1.0F, 11867 -> 1.0F, 13670 -> 0.26666668F, 22330 -> 0.26666668F
  constexpr std::int64_t kPeriod = 24000;
  constexpr float kNightMultiplier = 0.26666668f;
  std::int64_t t = totalTicks % kPeriod;
  if (t < 0)
    t += kPeriod;
  float mult = 1.0f;
  if (t >= 133 && t <= 11867) {
    mult = 1.0f;
  } else if (t > 11867 && t < 13670) {
    const float alpha = static_cast<float>(t - 11867) /
                        static_cast<float>(13670 - 11867);
    mult = 1.0f + (kNightMultiplier - 1.0f) * alpha;
  } else if (t >= 13670 && t <= 22330) {
    mult = kNightMultiplier;
  } else {
    const std::int64_t elapsed = (t > 22330) ? (t - 22330) : (kPeriod - 22330 + t);
    const float alpha =
        static_cast<float>(elapsed) / static_cast<float>(kPeriod + 133 - 22330);
    mult = kNightMultiplier + (1.0f - kNightMultiplier) * alpha;
  }
  return 15.0f * mult;
}

int overworldSkyDarkenForTicks(std::int64_t totalTicks) noexcept {
  const float skyLightLevel = overworldBaseSkyLightLevelForTicks(totalTicks);
  return std::clamp(static_cast<int>(15.0f - skyLightLevel), 0, 11);
}

ServerWorldSet::ServerWorldSet()
    : randomSequences_(std::make_shared<RandomSequences>()),
      scheduledFunctions_(std::make_shared<ScheduledFunctionQueue>()),
      sharedWeather_(std::make_shared<SharedWeatherData>()),
      selfHandle_(std::make_shared<ServerWorldSet *>(this)) {
  randomSequences_->setDirty();
}

ServerWorldSet::~ServerWorldSet() noexcept {
  for (const auto &level : levels_) {
    if (level && level->world) {
      BossBarManager::clearWorld(*level->world);
      storage::clearStopwatchesForWorld(*level->world);
    }
  }
  if (selfHandle_)
    *selfHandle_ = nullptr;
}

ServerWorldSet::ServerWorldSet(ServerWorldSet &&other) noexcept
    : worldDir_(std::move(other.worldDir_)),
      metadata_(std::move(other.metadata_)),
      packSelection_(std::move(other.packSelection_)),
      blockTagPacks_(std::move(other.blockTagPacks_)),
      cleanupManager_(std::move(other.cleanupManager_)),
      worldgenRegistries_(std::move(other.worldgenRegistries_)),
      randomSequences_(std::move(other.randomSequences_)),
      scheduledFunctions_(std::move(other.scheduledFunctions_)),
      sharedWeather_(std::move(other.sharedWeather_)),
      lootTables_(std::move(other.lootTables_)),
      levels_(std::move(other.levels_)),
      playerPortalTransferHandler_(
          std::move(other.playerPortalTransferHandler_)),
      worldClockChangedHandler_(std::move(other.worldClockChangedHandler_)),
      selfHandle_(std::move(other.selfHandle_)) {
  if (selfHandle_)
    *selfHandle_ = this;
}

ServerWorldSet &ServerWorldSet::operator=(ServerWorldSet &&other) noexcept {
  if (this == &other)
    return *this;
  if (selfHandle_)
    *selfHandle_ = nullptr;
  worldDir_ = std::move(other.worldDir_);
  metadata_ = std::move(other.metadata_);
  packSelection_ = std::move(other.packSelection_);
  blockTagPacks_ = std::move(other.blockTagPacks_);
  cleanupManager_ = std::move(other.cleanupManager_);
  worldgenRegistries_ = std::move(other.worldgenRegistries_);
  randomSequences_ = std::move(other.randomSequences_);
  scheduledFunctions_ = std::move(other.scheduledFunctions_);
  sharedWeather_ = std::move(other.sharedWeather_);
  lootTables_ = std::move(other.lootTables_);
  levels_ = std::move(other.levels_);
  playerPortalTransferHandler_ =
      std::move(other.playerPortalTransferHandler_);
  worldClockChangedHandler_ = std::move(other.worldClockChangedHandler_);
  selfHandle_ = std::move(other.selfHandle_);
  if (selfHandle_)
    *selfHandle_ = this;
  return *this;
}

namespace {

struct ServerWorldClockBinding {
  std::weak_ptr<ServerWorldSet *> server;
  World *world;
  void (ServerWorldSet::*nightSkipped)(World &);

  void operator()() const {
    if (const auto owner = server.lock(); owner && *owner)
      ((**owner).*nightSkipped)(*world);
  }
};

ServerWorldSet *lootServer(const World &world) {
  const auto *binding =
      world.observers().nightSkippedObserver.target<ServerWorldClockBinding>();
  if (!binding)
    return nullptr;
  const auto owner = binding->server.lock();
  return owner ? *owner : nullptr;
}

} // namespace

std::optional<std::int64_t> lootClockTicks(const World &world,
                                           std::string_view clockId) {
  if (const auto *server = lootServer(world)) {
    if (const auto *clock = server->metadata().worldClocks.findClock(clockId))
      return clock->totalTicks;
    return std::nullopt;
  }
  return world.dayTime();
}

void loadLootStructureChunk(World &world, ChunkTicketPos position,
                            bool allowGenerate) {
  if (auto *server = lootServer(world)) {
    if (auto *level = server->find(world.dimensionId());
        level && level->world.get() == &world && level->chunkManager)
      level->chunkManager->ensureChunksLoadedSync(std::span{&position, 1},
                                                  allowGenerate);
  }
}

void ServerWorldSet::bindClockReader(World &world) {
  std::weak_ptr<ServerWorldSet *> weakSelf = selfHandle_;
  world.observers().findEntityInOtherDimensions =
      [weakSelf, &world](const auto &uuid) -> std::shared_ptr<Entity> {
    const auto handle = weakSelf.lock();
    if (!handle || !*handle)
      return {};
    for (const auto &level : (*handle)->levels_) {
      if (!level || !level->world || level->world.get() == &world)
        continue;
      auto entity = level->world->entitySectionManager().findByUuid(uuid);
      if (entity && !entity->isRemoved())
        return entity;
    }
    return {};
  };
  world.observers().transferPearlOwner =
      [weakSelf, &world](Entity &entity, const Vec3 &pos) {
    const auto handle = weakSelf.lock();
    auto *source = entity.lastWorldPtr();
    if (!handle || !*handle || !source || source == &world ||
        world.hasEntityUuid(entity.uuid))
      return false;
    auto &server = **handle;
    auto *from = server.find(source->dimensionId());
    auto *to = server.find(world.dimensionId());
    if (!from || !to || from->world.get() != source || to->world.get() != &world)
      return false;
    auto owned = source->entitySectionManager().findByUuid(entity.uuid);
    if (owned.get() != &entity)
      return false;
    if (entity.isPlayer() && server.playerPortalTransferHandler_) {
      PortalTransitionResult transition;
      transition.targetDimensionId = world.dimensionId();
      transition.position = pos;
      transition.deltaMovement = entity.deltaMovement;
      transition.addPortalTicket = false;
      return server.playerPortalTransferHandler_(
                 {*source, world, from->chunkManager.get(), to->chunkManager.get(),
                  owned, transition}) &&
             entity.lastWorldPtr() == &world && entity.isRegisteredInWorld();
    }
    const auto previous = entity.position;
    if (!source->detachEntityForDimensionTransfer(owned))
      return false;
    entity.setPos(pos);
    if (!world.addEntity(owned)) {
      entity.setPos(previous);
      source->addEntity(owned);
      return false;
    }
    entity.setOldPosAndRot();
    return true;
  };
  world.setClockTimeReader(
      [weakSelf](std::string_view clockId) -> std::optional<std::int64_t> {
        const auto owner = weakSelf.lock();
        if (!owner || !*owner)
          return std::nullopt;
        if (const WorldClockState *clock =
                (*owner)->metadata_.worldClocks.findClock(clockId)) {
          return clock->totalTicks;
        }
        return std::nullopt;
      });
}

void ServerWorldSet::bindClockReaders() {
  for (const auto &level : levels_) {
    if (level && level->world)
      bindClockReader(*level->world);
  }
}

void ServerWorldSet::bindSharedWeather() {
  if (!sharedWeather_)
    sharedWeather_ = std::make_shared<SharedWeatherData>();
  // Matches 26.1 MinecraftServer.getWeatherData() + ServerLevel.advanceWeatherCycle()
  // (MinecraftServer.java:1140-1145, 1803-1814; ServerLevel.java:699-759, 1779-1781):
  // every weather-capable dimension shares WeatherData and advances its timers
  // during its own tick in level iteration order.
  for (const auto &level : levels_) {
    if (level && level->world) {
      level->world->bindSharedWeather(sharedWeather_,
                                      level->world->canHaveWeather());
    }
  }
}

void ServerWorldSet::syncMetadataFromSharedWeather() {
  if (!sharedWeather_)
    return;
  metadata_.clearWeatherTime = sharedWeather_->clearWeatherTime;
  metadata_.rainTime = sharedWeather_->rainTime;
  metadata_.thunderTime = sharedWeather_->thunderTime;
  metadata_.raining = sharedWeather_->raining;
  metadata_.thundering = sharedWeather_->thundering;
}

void ServerWorldSet::bindNightSkippedObserver(World &world) {
  world.observers().nightSkippedObserver =
      ServerWorldClockBinding{selfHandle_, &world, &ServerWorldSet::handleNightSkipped};
}

void ServerWorldSet::bindNightSkippedObservers() {
  for (const auto &level : levels_) {
    if (level && level->world)
      bindNightSkippedObserver(*level->world);
  }
  bindClockReaders();
  bindSharedWeather();
}

void ServerWorldSet::handleNightSkipped(World &world) {
  const DimensionTypeSpec &dim = world.dimension();
  if (!dim.hasSkyLight || dim.hasFixedTime || dim.defaultClock.empty()) {
    return;
  }
  if (metadata_.gameRules.advanceTime && world.rules.advanceTime) {
    if (metadata_.worldClocks.skipToWakeUpFromSleep(dim.defaultClock)) {
      syncSkyDarken();
      if (worldClockChangedHandler_ &&
          dim.defaultClock == "minecraft:overworld") {
        worldClockChangedHandler_(BuiltinWorldClock::Overworld);
      }
    }
  }
  // Matches 26.1 ServerLevel.tick (ServerLevel.java:366-368, Level.java:954-956):
  // sleeping resets weather only when ADVANCE_WEATHER is enabled AND active rain
  // strength exceeds the isRaining() threshold (rainLevel > 0.2f).
  if (world.rules.advanceWeather && world.isRaining()) {
    world.resetWeatherCycle();
    for (const auto &level : levels_) {
      if (level && level->world)
        level->world->syncWeatherFromShared();
    }
    syncMetadataFromSharedWeather();
  }
}

ServerWorldSet ServerWorldSet::open(const std::filesystem::path &worldDir,
                                    const ServerWorldOptions &options) {
  ServerWorldSet set;
  set.worldDir_ = worldDir;
  set.metadata_ =
      loadWorldMetadata(worldDir, /*restoreLevelDatFromOld=*/!options.readOnly);
  set.sharedWeather_->clearWeatherTime = set.metadata_.clearWeatherTime;
  set.sharedWeather_->rainTime = set.metadata_.rainTime;
  set.sharedWeather_->thunderTime = set.metadata_.thunderTime;
  set.sharedWeather_->raining = set.metadata_.raining;
  set.sharedWeather_->thundering = set.metadata_.thundering;
  const auto sequencesPath = randomSequencesPath(worldDir);
  try {
    *set.randomSequences_ = RandomSequences::load(sequencesPath);
  } catch (const std::exception &e) {
    // Preserve the unreadable file until the replacement sequences are used.
    set.randomSequences_->clearDirty();
    std::cerr << "Cannot load " << sequencesPath << ": " << e.what() << '\n';
  }
  const bool safeModeOpen = detail::isSafeModeWorldOpen();
  if (safeModeOpen) {
    set.packSelection_ = WorldDataPackSelection{};
    set.blockTagPacks_.clear();
  } else {
    set.packSelection_ =
        selectWorldDataPacks(worldDir, set.metadata_.levelRoot);
    set.blockTagPacks_ = set.packSelection_.paths;
    for (const auto &extra : options.extraBlockTagPacks)
      set.blockTagPacks_.push_back(extra);
  }
  const DataPackState initialDataPacks = buildInitialDataPackState(
      set.metadata_.levelRoot, set.packSelection_, safeModeOpen);

  if (!set.blockTagPacks_.empty()) {
    auto lootReg = std::make_shared<LootTableRegistry>();
    const bool loaded =
        lootReg->load(discoverDefaultLootDirectory(), set.blockTagPacks_);
    for (const auto &error : lootReg->diagnostics().errors)
      std::cerr << "Loot resource: " << error << '\n';
    if (!loaded) {
      std::string msg = "cannot load loot table packs";
      if (!lootReg->diagnostics().errors.empty())
        msg += ": " + lootReg->diagnostics().errors.front();
      throw std::runtime_error(msg);
    }
    set.lootTables_ = std::move(lootReg);
  }

  phmap::flat_hash_set<std::string, AnkerlStringHash, std::equal_to<>> filterSet;
  for (const auto &rawId : options.dimensionsFilter)
    filterSet.insert(normalizeDimensionId(rawId));

  if (!options.worldgenDirectory.empty()) {
    set.worldgenRegistries_ = std::make_shared<worldgen::WorldgenRegistries>(
        worldgen::WorldgenRegistries::loadFromDirectory(
            options.worldgenDirectory));
  }

  const auto parsedWorldGen = worldgen::findParsedWorldGenSettings(worldDir);
  const bool generateFeatures =
      parsedWorldGen ? parsedWorldGen->generateFeatures : true;
  const worldgen::WorldgenRegistries *registriesPtr =
      set.worldgenRegistries_ ? &*set.worldgenRegistries_ : nullptr;

  const storage::WorldLayout layout(worldDir);
  for (const DimensionStem &stem : set.metadata_.dimensions) {
    if (!filterSet.empty() && !filterSet.contains(stem.id))
      continue;
    if (!stem.type.hasFixedTime && !stem.type.defaultClock.empty()) {
      set.metadata_.worldClocks.ensureClock(stem.type.defaultClock);
    }
    auto level = std::make_unique<DimensionLevel>();
    level->stem = stem;
    level->regionDirectory = layout.regionDir(stem.id);
    level->world = std::make_unique<World>(
        stem.type, options.maxNeighborUpdates, stem.id);
    level->world->setCleanupManager(set.cleanupManager_, false);
    level->seed = deriveDimensionSeed(
        static_cast<std::uint64_t>(set.metadata_.seed), stem.id);
    level->world->setSeed(level->seed);
    level->world->setRandomSequences(set.randomSequences_);
    level->world->setRandomSequenceSeedOverride(set.metadata_.seed);
    if (set.lootTables_)
      level->world->setLootTables(set.lootTables_);
    const worldgen::LevelStemGeneratorSpec *dimGenSpec = nullptr;
    if (parsedWorldGen) {
      if (auto it = parsedWorldGen->dimensionGenerators.find(stem.id);
          it != parsedWorldGen->dimensionGenerators.end()) {
        dimGenSpec = &it->second;
      }
    }
    if (dimGenSpec != nullptr) {
      level->generator = worldgen::createChunkGenerator(
          registriesPtr, stem.id, stem.type, *dimGenSpec, generateFeatures);
    } else if (registriesPtr != nullptr) {
      level->generator = worldgen::createVanillaChunkGenerator(
          *registriesPtr, stem.id, stem.type);
      if (level->generator)
        level->generator->setGenerateStructuresEnabled(generateFeatures);
    }
    if ((registriesPtr != nullptr || dimGenSpec != nullptr) &&
        !level->generator) {
      std::cerr << "WORLDGEN unsupported dimension " << stem.id
                << ": missing chunks will not be generated" << std::endl;
    } else if (level->generator) {
      // S-3：生成期刷怪开关必须由主线程显式交给生成器（worker 只读快照）。
      // spawnMobs 来自 game_rules.dat / 旧 level.dat 的 minecraft:spawn_mobs；
      // hasCeiling 来自维度类型（下界 true）。`disableMobGeneration` 由
      // NoiseGeneratorSettings 自己携带，不需要在这里传。
      worldgen::SpawnContext spawnContext;
      spawnContext.spawnMobs = set.metadata_.gameRules.spawnMobs;
      spawnContext.hasCeiling = stem.type.hasCeiling;
      spawnContext.skyLightEnabled = stem.type.hasSkyLight;
      level->generator->setSpawnContext(spawnContext);
    }
    level->world->setGameTime(set.metadata_.gameTime);
    level->world->setDifficulty(set.metadata_.difficulty);
    level->world->setWorldSpawn(set.metadata_.spawnPos);
    level->world->setWorldSpawnDimension(set.metadata_.spawnDimension);
    level->world->setWorldSpawnRotation(set.metadata_.spawnYaw,
                                        set.metadata_.spawnPitch);
    level->world->chunkGenerator = level->generator.get();
    {
      const auto dimDataDir =
          resolveDimensionDataDirectory(level->regionDirectory) / "data" /
          "minecraft";
      const auto borderPath = dimDataDir / "world_border.dat";
      if (!level->world->worldBorder().loadFile(borderPath) &&
          set.metadata_.worldBorder.has_value()) {
        level->world->worldBorder().loadNbt(*set.metadata_.worldBorder);
      }
      (void)level->world->raids().loadFile(dimDataDir / "raids.dat");
      if (stem.type.customSpawnersEnabled) {
        if (!level->world->customSpawners().wanderingTrader.loadFile(
                worldgen::WanderingTraderSpawner::savedDataPath(worldDir))) {
          (void)level->world->customSpawners().wanderingTrader.loadFile(
              dimDataDir / "wandering_trader.dat");
        }
      }
    }
    if (stem.type.hasEnderDragonFight) {
      EndDragonFight &fight = level->world->ensureDragonFight();
      const auto fightPath = resolveDimensionDataDirectory(level->regionDirectory) /
                             "data" / "minecraft" / "ender_dragon_fight.dat";
      if (!fight.loadFile(fightPath) && set.metadata_.dragonFight.has_value())
        fight.loadNbt(*set.metadata_.dragonFight);
      fight.init(*level->world, set.metadata_.seed, Pos{0, 0, 0});
    }
    level->world->setSeaLevel(level->generator ? level->generator->seaLevel()
                                               : stem.type.defaultSeaLevel);
    level->world->applyGameRules(set.metadata_.gameRules);
    level->world->dataPacks().enabledPacks = initialDataPacks.enabledPacks;
    level->world->dataPacks().disabledPacks = initialDataPacks.disabledPacks;
    set.bindClockReader(*level->world);
    level->world->bindSharedWeather(set.sharedWeather_, false);
    if (level->world->canHaveWeather()) {
      level->world->prepareWeather();
    }
    // S-4：群系 spawners / spawn_costs 与结构 spawn_overrides 的只读来源。
    // 生命周期由 ServerWorldSet 的 shared_ptr 持有；未挂载 --worldgen 时为 nullptr，
    // 运行期据此跳过刷怪并计数。
    level->world->spawnRegistries = set.worldgenRegistries_.get();
    if (!set.blockTagPacks_.empty()) {
      const auto reload = level->world->reloadBlockTags(set.blockTagPacks_);
      if (!reload.applied) {
        std::string msg = "cannot load block tag packs for " + stem.id;
        if (!reload.diagnostics.empty())
          msg += ": " + reload.diagnostics.front();
        throw std::runtime_error(msg);
      }
      level->blockTagsLoaded = true;
      level->blockTagPackCount = set.blockTagPacks_.size();
    }
    // 启用世界生成时允许全新的世界目录：region/ 会在第一次写盘时创建。
    if (options.withChunkManagers &&
        (std::filesystem::is_directory(level->regionDirectory) ||
         level->generator != nullptr)) {
      const auto ticketPath = ticketDataPath(level->regionDirectory);
      level->initialTickets = loadPersistentTickets(ticketPath);
      level->chunkManager = std::make_unique<WorldChunkManager>(
          *level->world, level->regionDirectory, options.viewDistance,
          options.simulationDistance, EntityChunkDataProbe{},
          std::shared_ptr<RawEntityStore>{}, level->generator);
      if (options.worldgenThreads > 0)
        level->chunkManager->setGenerationThreads(options.worldgenThreads);
      level->chunkManager->setSaveOnlyOnUnload(options.saveOnlyOnUnload);
      level->chunkManager->setPreserveBlockStateNbt(options.preserveBlockStateNbt);
      if (!level->initialTickets.empty()) {
        std::vector<std::pair<ChunkTicketPos, Ticket>> restore;
        restore.reserve(level->initialTickets.size());
        for (const auto &record : level->initialTickets) {
          const TicketType *ticketType = findTicketTypeByName(record.type);
          if (!ticketType || !ticketType->persist()) {
            throw std::runtime_error("unsupported persistent ticket type: " +
                                     record.type);
          }
          restore.emplace_back(
              ChunkTicketPos{record.x, record.z},
              Ticket(*ticketType, record.level, record.ticksLeft));
        }
        (void)level->chunkManager->restorePersistentTickets(restore);
      }
    }
    set.bindNightSkippedObserver(*level->world);
    level->world->setExternalGameTime(true);
    set.levels_.push_back(std::move(level));
  }
  World *bossBarPrimary = nullptr;
  if (DimensionLevel *ow = set.overworld(); ow && ow->world) {
    bossBarPrimary = ow->world.get();
  } else {
    for (const auto &level : set.levels_) {
      if (level && level->world) {
        bossBarPrimary = level->world.get();
        break;
      }
    }
  }
  if (bossBarPrimary) {
    for (const auto &level : set.levels_) {
      if (level && level->world && level->world.get() != bossBarPrimary) {
        BossBarManager::shareWithPrimary(*level->world, *bossBarPrimary);
      }
    }
    (void)storage::loadCustomBossEventsSavedData(
        layout, BossBarManager::forWorld(*bossBarPrimary));
  }
  if (DimensionLevel *ow = set.overworld(); ow && ow->world) {
    (void)ow->world->scoreboard().loadFile(Scoreboard::savedDataPath(worldDir));
    (void)loadCommandStorage(*ow->world, worldDir);
    (void)loadWorldMaps(*ow->world, worldDir);
    (void)storage::loadStopwatchesSavedData(
        layout, storage::stopwatchesForWorld(*ow->world));
  }
  {
    std::vector<ScheduledEventEntry> loadedEvents;
    std::string schedErr;
    if (loadScheduledEventsFile(worldDir, loadedEvents, &schedErr)) {
      std::vector<ScheduledFunction> fns;
      fns.reserve(loadedEvents.size());
      for (const ScheduledEventEntry &entry : loadedEvents) {
        const bool isTag = (entry.callbackType == "minecraft:function_tag");
        ScheduledFunction fn;
        fn.id = entry.name;
        fn.triggerTime = entry.triggerTime;
        fn.isTag = isTag;
        fn.callbackId = entry.callbackId;
        fns.push_back(std::move(fn));
      }
      set.scheduledFunctions_->load(std::move(fns));
    } else if (!schedErr.empty()) {
      std::cerr << "Cannot load scheduled_events.dat: " << schedErr << '\n';
    }
  }
  set.bindSharedWeather();
  set.bindScheduledFunctions();
  set.syncSkyDarken();
  return set;
}

void ServerWorldSet::bindScheduledFunctions() {
  if (!scheduledFunctions_)
    scheduledFunctions_ = std::make_shared<ScheduledFunctionQueue>();
  DimensionLevel *ow = overworld();
  for (const auto &level : levels_) {
    if (!level || !level->world)
      continue;
    const bool ownsTick = (level.get() == ow);
    level->world->setSharedScheduledFunctions(scheduledFunctions_, ownsTick);
  }
}

DimensionLevel *ServerWorldSet::find(std::string_view dimensionId) {
  std::string normalized;
  try {
    normalized = normalizeDimensionId(dimensionId);
  } catch (const std::invalid_argument &) {
    return nullptr;
  }
  for (const auto &level : levels_) {
    if (level && level->stem.id == normalized)
      return level.get();
  }
  return nullptr;
}

const DimensionLevel *
ServerWorldSet::find(std::string_view dimensionId) const {
  return const_cast<ServerWorldSet *>(this)->find(dimensionId);
}

DimensionLevel *ServerWorldSet::overworld() {
  if (auto *ow = find("minecraft:overworld"))
    return ow;
  return levels_.empty() ? nullptr : levels_.front().get();
}

const DimensionLevel *ServerWorldSet::overworld() const {
  return const_cast<ServerWorldSet *>(this)->overworld();
}

DimensionLevel *ServerWorldSet::findRespawnDimension() {
  if (!metadata_.spawnDimension.empty()) {
    if (DimensionLevel *dim = find(metadata_.spawnDimension))
      return dim;
  }
  return overworld();
}

const DimensionLevel *ServerWorldSet::findRespawnDimension() const {
  return const_cast<ServerWorldSet *>(this)->findRespawnDimension();
}

command::Source ServerWorldSet::createCommandSourceStack() {
  command::Source src;
  src.permissionLevel = 4;
  src.name = "Server";
  if (DimensionLevel *respawn = findRespawnDimension();
      respawn && respawn->world) {
    src.world = respawn->world.get();
  }
  src.position = {static_cast<double>(metadata_.spawnPos.x),
                  static_cast<double>(metadata_.spawnPos.y),
                  static_cast<double>(metadata_.spawnPos.z)};
  return src;
}

command::Source
ServerWorldSet::createGameLoopCommandSource(int permissionLevel) {
  command::Source src = createCommandSourceStack();
  src.permissionLevel = permissionLevel;
  src.silent = true;
  return src;
}

const LootTableRegistry &ServerWorldSet::lootTables() const {
  return lootTables_ ? *lootTables_ : defaultLootTableRegistry();
}

void ServerWorldSet::enableLighting(LightWorkerOptions options) {
  for (const auto &level : levels_) {
    if (level && level->world)
      level->world->enableLighting(options);
  }
}

void ServerWorldSet::syncSkyDarken() {
  for (const auto &level : levels_) {
    if (!level || !level->world)
      continue;
    if (!level->world->hasBoundWorldClock())
      bindClockReader(*level->world);
    const DimensionTypeSpec &dimType = level->world->dimension();
    const WorldClockState *dimClock =
        (!dimType.hasFixedTime && !dimType.defaultClock.empty())
            ? metadata_.worldClocks.findClock(dimType.defaultClock)
            : nullptr;
    const bool usesDayNightCycle =
        dimClock != nullptr && dimType.hasSkyLight &&
        dimType.defaultClock != "minecraft:the_end";
    const float baseSkyLight =
        usesDayNightCycle
            ? overworldBaseSkyLightLevelForTicks(dimClock->totalTicks)
            : dimType.defaultBaseSkyLightLevel;
    level->world->setBaseSkyLightLevel(baseSkyLight);
    level->world->updateSkyBrightness();
    level->world->syncSkyAndMoonFromTime(false);
  }
}

void ServerWorldSet::setWeatherParameters(int clearTime, int rainTime,
                                          bool isRaining, bool isThundering) {
  if (!sharedWeather_)
    sharedWeather_ = std::make_shared<SharedWeatherData>();
  sharedWeather_->clearWeatherTime = clearTime;
  sharedWeather_->rainTime = rainTime;
  sharedWeather_->thunderTime = rainTime;
  sharedWeather_->raining = isRaining;
  sharedWeather_->thundering = isThundering;
  for (const auto &level : levels_) {
    if (level && level->world)
      level->world->syncWeatherFromShared();
  }
  setWorldMetadataWeather(metadata_, clearTime, rainTime, rainTime, isRaining,
                          isThundering);
}

bool ServerWorldSet::setAutoSaveEnabled(bool enabled) {
  bool changed = false;
  for (const auto &level : levels_) {
    if (level && level->chunkManager &&
        level->chunkManager->autoSaveEnabled() != enabled) {
      level->chunkManager->setAutoSaveEnabled(enabled);
      changed = true;
    }
  }
  return changed;
}

bool ServerWorldSet::autoSaveEnabled() const noexcept {
  for (const auto &level : levels_) {
    if (level && level->chunkManager && level->chunkManager->autoSaveEnabled())
      return true;
  }
  return false;
}

std::size_t ServerWorldSet::saveAllChunks(bool flush, bool force,
                                          std::string *errorOut) {
  if (errorOut)
    errorOut->clear();
  const auto report = [&](const std::string &reason) {
    if (errorOut) {
      if (!errorOut->empty())
        *errorOut += "; ";
      *errorOut += reason;
    } else {
      std::cerr << "WORLD_SAVE_ERROR " << reason << '\n';
    }
  };
  std::size_t saved = 0;
  for (const auto &level : levels_) {
    if (!level)
      continue;
    if (level->chunkManager) {
      if (force || level->chunkManager->autoSaveEnabled()) {
        // WorldChunkManager::saveAllDirtyChunks scans all dirty resident chunks
        // (including newly generated chunks, even under /tick freeze or
        // saveOnlyOnUnload) while respecting autoSaveEnabled_ for deferred
        // chunk unloads when force=true under /save-off.
        std::string detail;
        try {
          saved += level->chunkManager->saveAllDirtyChunks(
              flush, &detail, /*waitForWrites=*/force);
        } catch (const std::exception &err) {
          detail += std::string(" chunk save exception: ") + err.what();
        }
        if (!detail.empty())
          report(level->stem.id + ": " + detail);
      } else if (level->world) {
        // Under /save-off (level.noSave && !force), skip terrain saves but
        // keep POI storage flushing active (matching Java ChunkMap.tick).
        (void)level->world->pois().flushDirty();
      }
    } else if (level->world) {
      (void)level->world->pois().flushDirty();
    }
  }
  try {
    saveMetadataAndTickets();
  } catch (const std::exception &err) {
    if (!errorOut)
      throw;
    report(std::string("metadata or ticket save failed: ") + err.what());
  }
  return saved;
}

void ServerWorldSet::setDifficulty(Difficulty difficulty) {
  setWorldMetadataDifficulty(metadata_, difficulty);
  for (const auto &level : levels_) {
    if (level && level->world)
      level->world->setDifficulty(difficulty);
  }
}

void ServerWorldSet::setWorldSpawn(Pos pos, std::string_view dimensionId) {
  setWorldMetadataSpawn(metadata_, pos, dimensionId);
  for (const auto &level : levels_) {
    if (level && level->world) {
      level->world->setWorldSpawn(metadata_.spawnPos);
      level->world->setWorldSpawnDimension(metadata_.spawnDimension);
      level->world->setWorldSpawnRotation(metadata_.spawnYaw,
                                          metadata_.spawnPitch);
    }
  }
}

void ServerWorldSet::tick(bool runsNormally, bool tickChunks) {
  const auto tickStart = std::chrono::steady_clock::now();
  bool needsWeatherBind = false;
  for (const auto &level : levels_) {
    if (!level || !level->world)
      continue;
    if (!level->world->hasBoundWorldClock())
      bindClockReader(*level->world);
    if (level->world->weather().sharedData.get() != sharedWeather_.get() ||
        level->world->weather().ownsSharedWeatherCycle !=
            level->world->canHaveWeather())
      needsWeatherBind = true;
  }
  if (needsWeatherBind)
    bindSharedWeather();
  // Vanilla MinecraftServer.tickChildren advances WorldClocks once per server
  // tick rather than once per ServerLevel.
  metadata_.worldClocks.tick(runsNormally, metadata_.gameRules.advanceTime);
  syncSkyDarken();
  // Matches 26.1 ServerLevel.tickTime + DerivedLevelData.getGameTime
  // (ServerLevel.java:465-473, DerivedLevelData.java:23-26):
  // publish the advanced gameTime to EVERY loaded dimension BEFORE draining
  // scheduled functions or ticking any dimension, so cross-dimension callbacks
  // running during Overworld's tick see the same gameTime in Nether/End.
  const std::int64_t preTickTime = metadata_.gameTime;
  const std::int64_t nextTime =
      (runsNormally && tickChunks) ? (preTickTime + 1) : preTickTime;
  metadata_.gameTime = nextTime;
  for (const auto &level : levels_) {
    if (!level || !level->world)
      continue;
    level->world->setExternalGameTime(true);
    if (level->world->gameTime() != preTickTime)
      level->world->setGameTime(preTickTime);
    level->world->publishGameTime(nextTime);
  }
  for (const auto &level : levels_) {
    if (!level || !level->world)
      continue;
    // A falling block must know the transfer result before landing. Other
    // entities still use the end-of-tick queue. Never retain this capture.
    auto &transfer = level->world->observers().transferFallingBlockNow;
    struct RestoreTransfer {
      decltype(transfer) slot;
      std::function<void(Entity &, Pos, PortalKind)> previous;
      ~RestoreTransfer() { slot = std::move(previous); }
    } restore{transfer, std::move(transfer)};
    transfer = [this, &source = *level->world](Entity &entity, Pos pos,
                                               PortalKind kind) {
      auto findWorld = [this](std::string_view id) -> World * {
        auto *dest = find(id);
        return dest ? dest->world.get() : nullptr;
      };
      auto findManager = [this](std::string_view id) -> WorldChunkManager * {
        auto *dest = find(id);
        return dest ? dest->chunkManager.get() : nullptr;
      };
      teleportEntityThroughPortal(source, entity.weak_from_this().lock(), pos,
                                  findWorld, findManager, {},
                                  playerPortalTransferHandler_, kind);
    };
    if (level->chunkManager) {
      level->chunkManager->serverTick(tickChunks, runsNormally);
    } else if (tickChunks) {
      level->world->tick(runsNormally);
    } else {
      level->world->drainLightPublications();
    }
    if (level->world->gameTime() != nextTime)
      level->world->publishGameTime(nextTime);
  }
  for (const auto &level : levels_) {
    if (level && level->world)
      level->world->syncWeatherFromShared();
  }
  syncSkyDarken();
  processPendingPortalTransfers(*this, {}, playerPortalTransferHandler_);
  syncMetadataFromSharedWeather();
  if (runsNormally && tickChunks && cleanupManager_) {
    const double elapsedMs =
        std::chrono::duration<double, std::milli>(
            std::chrono::steady_clock::now() - tickStart)
            .count();
    cleanupManager_->advanceTick(elapsedMs);
  }
}

void ServerWorldSet::pumpAll() {
  for (const auto &level : levels_) {
    if (!level)
      continue;
    if (level->chunkManager)
      (void)level->chunkManager->pump();
    if (level->world)
      level->world->drainLightPublications();
  }
}

void ServerWorldSet::saveMetadataAndTickets() {
  if (worldDir_.empty())
    return;
  const storage::WorldLayout layout(worldDir_);
  if (sharedWeather_) {
    syncMetadataFromSharedWeather();
    WeatherState weatherSnap;
    weatherSnap.clearWeatherTime = sharedWeather_->clearWeatherTime;
    weatherSnap.rainTime = sharedWeather_->rainTime;
    weatherSnap.thunderTime = sharedWeather_->thunderTime;
    weatherSnap.raining = sharedWeather_->raining;
    weatherSnap.thundering = sharedWeather_->thundering;
    (void)storage::saveWeatherSavedData(layout, weatherSnap);
  }
  for (const auto &level : levels_) {
    if (!level || !level->world || !level->world->dragonFight())
      continue;
    EndDragonFight *fight = level->world->dragonFight();
    setWorldMetadataDragonFight(metadata_, fight->saveNbt());
    const auto fightPath = resolveDimensionDataDirectory(level->regionDirectory) /
                           "data" / "minecraft" / "ender_dragon_fight.dat";
    (void)fight->saveIfDirty(fightPath);
    break;
  }
  for (const auto &level : levels_) {
    if (!level || !level->world)
      continue;
    const auto dimDataDir =
        resolveDimensionDataDirectory(level->regionDirectory) / "data" /
        "minecraft";
    (void)level->world->worldBorder().saveIfDirty(dimDataDir /
                                                  "world_border.dat");
    (void)level->world->raids().saveIfDirty(dimDataDir / "raids.dat");
    if (level->stem.type.customSpawnersEnabled) {
      (void)level->world->customSpawners().wanderingTrader.saveIfDirty(
          worldgen::WanderingTraderSpawner::savedDataPath(worldDir_));
    }
  }
  if (DimensionLevel *ow = overworld(); ow && ow->world) {
    setWorldMetadataWorldBorder(metadata_, ow->world->worldBorder());
    syncDataPacksToLevelRoot(metadata_.levelRoot, ow->world->dataPacks());
    Scoreboard &sb = ow->world->scoreboard();
    if (sb.hasUnsavedDiffAgainstDocument())
      sb.setDirty();
    (void)sb.saveIfDirty(Scoreboard::savedDataPath(worldDir_));
    (void)saveCommandStorage(*ow->world, worldDir_);
    (void)saveWorldMaps(*ow->world, worldDir_);
    (void)storage::saveStopwatchesSavedData(
        layout, storage::stopwatchesForWorld(*ow->world));
  }
  {
    World *bossBarPrimary = nullptr;
    if (DimensionLevel *ow = overworld(); ow && ow->world) {
      bossBarPrimary = ow->world.get();
    } else {
      for (const auto &level : levels_) {
        if (level && level->world) {
          bossBarPrimary = level->world.get();
          break;
        }
      }
    }
    if (bossBarPrimary) {
      (void)storage::saveCustomBossEventsSavedData(
          layout, BossBarManager::forWorld(*bossBarPrimary));
    }
  }
  setWorldMetadataTime(metadata_, metadata_.gameTime);
  saveWorldMetadata(worldDir_, metadata_);
  (void)metadata_.worldClocks.saveIfDirty(
      worldDir_ / "data" / "minecraft" / "world_clocks.dat");
  if (randomSequences_)
    (void)randomSequences_->saveIfDirty(randomSequencesPath(worldDir_));
  if (scheduledFunctions_ && scheduledFunctions_->dirty) {
    std::vector<ScheduledFunction> sorted = scheduledFunctions_->events;
    std::sort(sorted.begin(), sorted.end(),
              [](const ScheduledFunction &a, const ScheduledFunction &b) {
                if (a.triggerTime != b.triggerTime)
                  return a.triggerTime < b.triggerTime;
                return a.sequentialId < b.sequentialId;
              });
    std::vector<ScheduledEventEntry> entries;
    entries.reserve(sorted.size());
    for (const ScheduledFunction &fn : sorted) {
      ScheduledEventEntry entry;
      entry.name = fn.id;
      entry.triggerTime = fn.triggerTime;
      entry.callbackType =
          fn.isTag ? "minecraft:function_tag" : "minecraft:function";
      entry.callbackId =
          !fn.callbackId.empty()
              ? fn.callbackId
              : ((fn.isTag && fn.id.starts_with('#')) ? fn.id.substr(1)
                                                      : fn.id);
      entries.push_back(std::move(entry));
    }
    std::string schedErr;
    if (saveScheduledEventsFile(worldDir_, entries, &schedErr)) {
      scheduledFunctions_->dirty = false;
    } else if (!schedErr.empty()) {
      std::cerr << "Cannot save scheduled_events.dat: " << schedErr << '\n';
    }
  }
  for (const auto &level : levels_) {
    if (!level || !level->chunkManager)
      continue;
    const auto ticketPath = ticketDataPath(level->regionDirectory);
    const auto records = buildPersistentTicketSnapshot(*level->chunkManager);
    if (!records.empty() || std::filesystem::exists(ticketPath))
      savePersistentTickets(ticketPath, records);
  }
}

void ServerWorldSet::flushAndSaveOnShutdown() {
  for (const auto &level : levels_) {
    if (!level || !level->chunkManager)
      continue;
    const ChunkShutdownResult result = level->chunkManager->close();
    if (!result.complete) {
      throw std::runtime_error(
          "incomplete shutdown for dimension " + level->stem.id +
          (result.fatalError.empty() ? "" : ": " + result.fatalError));
    }
  }
  saveMetadataAndTickets();
}

namespace {

std::pair<std::string, std::string> splitStorageKey(std::string_view key) {
  const std::size_t colon = key.find(':');
  if (colon == std::string_view::npos)
    return {"minecraft", std::string(key)};
  std::string ns = colon == 0 ? std::string("minecraft")
                              : std::string(key.substr(0, colon));
  return {std::move(ns), std::string(key.substr(colon + 1))};
}

void readCommandStorageNamespaceFile(World &world,
                                     const std::filesystem::path &path,
                                     std::string_view ns) {
  const auto root = saved_data::readGzipNbt(path);
  if (!root || !root->value.isCompound())
    return;
  const nbt::Tag *dvTag = root->value.get("DataVersion");
  const std::int64_t dv =
      (dvTag && dvTag->isInteger()) ? dvTag->asNumber() : 0;
  if (dv > kCurrentDataVersion) {
    throw nbt::Error("unsupported future command_storage DataVersion: " +
                     std::to_string(dv));
  }
  const nbt::Tag *data = root->value.get("data");
  const nbt::Tag &src = (data && data->isCompound()) ? *data : root->value;
  const nbt::Tag *contents = src.get("contents");
  if (!contents || !contents->isCompound())
    return;
  for (const auto &[pathKey, val] : contents->asCompound()) {
    if (val.isCompound()) {
      world.commandStorage[std::string(ns) + ":" + pathKey] = val;
    }
  }
}

} // namespace

std::filesystem::path commandStoragePath(const std::filesystem::path &worldDir,
                                         std::string_view ns) {
  return worldDir / "data" /
         (ns.empty() ? std::string("minecraft") : std::string(ns)) /
         "command_storage.dat";
}

int loadCommandStorage(World &world, const std::filesystem::path &worldDir) {
  if (worldDir.empty())
    return 0;
  const auto dataDir = worldDir / "data";
  std::error_code ec;
  if (!std::filesystem::is_directory(dataDir, ec) || ec)
    return 0;
  const std::size_t before = world.commandStorage.size();
  for (const auto &entry : std::filesystem::directory_iterator(dataDir, ec)) {
    if (ec)
      break;
    if (entry.is_directory(ec)) {
      const std::string ns = entry.path().filename().string();
      const auto file = entry.path() / "command_storage.dat";
      if (std::filesystem::exists(file, ec) && !ec)
        readCommandStorageNamespaceFile(world, file, ns);
    } else if (entry.is_regular_file(ec)) {
      const std::string fname = entry.path().filename().string();
      constexpr std::string_view kPrefix = "command_storage_";
      if (fname.starts_with(kPrefix) && fname.ends_with(".dat") &&
          fname.size() > kPrefix.size() + 4) {
        const std::string ns =
            fname.substr(kPrefix.size(), fname.size() - kPrefix.size() - 4);
        const auto modernFile = commandStoragePath(worldDir, ns);
        if (!std::filesystem::exists(modernFile, ec))
          readCommandStorageNamespaceFile(world, entry.path(), ns);
      }
    }
  }
  return static_cast<int>(world.commandStorage.size() - before);
}

int saveCommandStorage(const World &world,
                       const std::filesystem::path &worldDir) {
  if (worldDir.empty())
    return 0;
  std::map<std::string, nbt::Tag, std::less<>> byNs;
  for (const auto &[fullId, val] : world.commandStorage) {
    if (!val.isCompound() || val.asCompound().empty())
      continue;
    auto [ns, path] = splitStorageKey(fullId);
    auto it = byNs.find(ns);
    if (it == byNs.end())
      it = byNs.emplace(std::move(ns), nbt::Tag::makeCompound()).first;
    it->second.put(std::move(path), val);
  }
  // Also clear any previously saved namespace file whose entries were all removed.
  const auto dataDir = worldDir / "data";
  std::error_code ec;
  if (std::filesystem::is_directory(dataDir, ec) && !ec) {
    for (const auto &entry : std::filesystem::directory_iterator(dataDir, ec)) {
      if (ec)
        break;
      if (!entry.is_directory(ec))
        continue;
      const auto file = entry.path() / "command_storage.dat";
      if (std::filesystem::exists(file, ec) && !ec) {
        const std::string ns = entry.path().filename().string();
        if (byNs.find(ns) == byNs.end())
          byNs.emplace(ns, nbt::Tag::makeCompound());
      }
    }
  }
  int saved = 0;
  for (auto &[ns, contents] : byNs) {
    nbt::RootTag doc;
    doc.name.clear();
    doc.value = nbt::Tag::makeCompound();
    doc.value.put("DataVersion", nbt::Tag::makeInt(kCurrentDataVersion));
    nbt::Tag data = nbt::Tag::makeCompound();
    data.put("contents", std::move(contents));
    doc.value.put("data", std::move(data));
    saved_data::writeGzipNbtAtomic(commandStoragePath(worldDir, ns), doc, false);
    ++saved;
  }
  return saved;
}

} // namespace tuff
