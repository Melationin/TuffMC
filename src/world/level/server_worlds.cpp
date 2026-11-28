#include "redstone/world/level/server_worlds.hpp"

#include "redstone/core/hash.hpp"
#include "redstone/world/level/portal.hpp"
#include "redstone/world/levelgen/generator_factory.hpp"
#include "redstone/world/levelgen/noise_router.hpp"
#include "redstone/world/loot/loot_table_registry.hpp"
#include "redstone/world/loot/random_sequences.hpp"

#include <algorithm>
#include <chrono>
#include <iostream>
#include <stdexcept>

namespace redstone {
namespace {

std::uint64_t fnv1a64(std::string_view text) noexcept {
  std::uint64_t h = 14695981039346656037ULL;
  for (unsigned char c : text) {
    h ^= c;
    h *= 1099511628211ULL;
  }
  // SplitMix64 finalizer so similar names ("minecraft:the_nether" / "minecraft:the_end")
  // diverge completely across all 64 bits.
  h += 0x9e3779b97f4a7c15ULL;
  h = (h ^ (h >> 30)) * 0xbf58476d1ce4e5b9ULL;
  h = (h ^ (h >> 27)) * 0x94d049bb133111ebULL;
  return h ^ (h >> 31);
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
  const std::string normalized = normalizeDimensionId(dimensionId);
  if (normalized == "minecraft:overworld")
    return worldSeed;
  return worldSeed ^ fnv1a64(normalized);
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
    : randomSequences_(std::make_shared<RandomSequences>()) {}

ServerWorldSet::~ServerWorldSet() noexcept = default;

ServerWorldSet ServerWorldSet::open(const std::filesystem::path &worldDir,
                                    const ServerWorldOptions &options) {
  ServerWorldSet set;
  set.worldDir_ = worldDir;
  set.metadata_ = loadWorldMetadata(worldDir);
  set.randomSequences_ = std::make_shared<RandomSequences>(
      RandomSequences::load(randomSequencesPath(worldDir)));
  set.packSelection_ =
      selectWorldDataPacks(worldDir, set.metadata_.levelRoot);
  set.blockTagPacks_ = set.packSelection_.paths;
  for (const auto &extra : options.extraBlockTagPacks)
    set.blockTagPacks_.push_back(extra);

  if (!set.blockTagPacks_.empty()) {
    auto lootReg = std::make_shared<LootTableRegistry>();
    if (!lootReg->load(discoverDefaultLootDirectory(), set.blockTagPacks_)) {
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

  for (const DimensionStem &stem : set.metadata_.dimensions) {
    if (!filterSet.empty() && !filterSet.contains(stem.id))
      continue;
    auto level = std::make_unique<DimensionLevel>();
    level->stem = stem;
    level->regionDirectory = dimensionRegionDirectory(worldDir, stem.id);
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
    if (set.worldgenRegistries_) {
      level->generator = worldgen::createVanillaChunkGenerator(
          *set.worldgenRegistries_, stem.id, stem.type);
      if (!level->generator) {
        std::cerr << "WORLDGEN unsupported dimension " << stem.id
                  << ": missing chunks will not be generated" << std::endl;
      } else {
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
    }
    level->world->setGameTime(set.metadata_.gameTime);
    level->world->setDifficulty(set.metadata_.difficulty);
    level->world->setWorldSpawn(set.metadata_.spawnPos);
    level->world->setWorldSpawnDimension(set.metadata_.spawnDimension);
    level->world->setSeaLevel(level->generator ? level->generator->seaLevel()
                                               : stem.type.defaultSeaLevel);
    level->world->tntExplodes = set.metadata_.gameRules.tntExplodes;
    level->world->advanceWeather = set.metadata_.gameRules.advanceWeather;
    level->world->maxSnowAccumulationHeight =
        set.metadata_.gameRules.maxSnowAccumulationHeight;
    if (level->world->canHaveWeather()) {
      level->world->clearWeatherTime = set.metadata_.clearWeatherTime;
      level->world->rainTime = set.metadata_.rainTime;
      level->world->thunderTime = set.metadata_.thunderTime;
      level->world->raining = set.metadata_.raining;
      level->world->thundering = set.metadata_.thundering;
      level->world->prepareWeather();
    }
    level->world->waterSourceConversion =
        set.metadata_.gameRules.waterSourceConversion;
    level->world->lavaSourceConversion =
        set.metadata_.gameRules.lavaSourceConversion;
    level->world->randomTickSpeed = set.metadata_.gameRules.randomTickSpeed;
    // S-4：运行期刷怪开关只读这里的快照，绝不每刻重读 game_rules.dat。
    // spawn_monsters 只门控敌对类别（ServerChunkCache.spawnEnemies），
    // spawn_mobs 关闭时全类别停刷（与区块生成期 SpawnContext 同源）。
    level->world->spawnMobs = set.metadata_.gameRules.spawnMobs;
    level->world->spawnMonsters = set.metadata_.gameRules.spawnMonsters;
    // S-5：三个 CustomSpawner 规则的运行期快照。
    level->world->spawnPatrols = set.metadata_.gameRules.spawnPatrols;
    level->world->spawnPhantoms = set.metadata_.gameRules.spawnPhantoms;
    level->world->spawnWanderingTraders =
        set.metadata_.gameRules.spawnWanderingTraders;
    level->world->playersNetherPortalDefaultDelay =
        set.metadata_.gameRules.playersNetherPortalDefaultDelay;
    level->world->playersNetherPortalCreativeDelay =
        set.metadata_.gameRules.playersNetherPortalCreativeDelay;
    level->world->blockDropsEnabled = set.metadata_.gameRules.blockDrops;
    level->world->mobDropsEnabled = set.metadata_.gameRules.mobDrops;
    level->world->blockExplosionDropDecay =
        set.metadata_.gameRules.blockExplosionDropDecay;
    level->world->keepInventoryEnabled = set.metadata_.gameRules.keepInventory;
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
      level->chunkManager->setAsyncWorldGenLight(options.asyncWorldGenLight);
      level->chunkManager->setSaveOnlyOnUnload(options.saveOnlyOnUnload);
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
    set.levels_.push_back(std::move(level));
  }
  set.syncSkyDarken();
  return set;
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
  const std::int64_t overworldTicks =
      metadata_.worldClocks.state(BuiltinWorldClock::Overworld).totalTicks;
  const float overworldBase = overworldBaseSkyLightLevelForTicks(overworldTicks);
  for (const auto &level : levels_) {
    if (!level || !level->world)
      continue;
    const DimensionTypeSpec &dimType = level->world->dimension();
    const bool usesOverworldClock =
        !dimType.hasFixedTime && dimType.defaultClock == "minecraft:overworld";
    const float baseSkyLight =
        usesOverworldClock ? overworldBase : dimType.defaultBaseSkyLightLevel;
    if (usesOverworldClock) {
      level->world->setDayTime(overworldTicks);
    }
    level->world->setBaseSkyLightLevel(baseSkyLight);
    level->world->updateSkyBrightness();
  }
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
    }
  }
}

void ServerWorldSet::tick(bool runsNormally, bool tickChunks) {
  const auto tickStart = std::chrono::steady_clock::now();
  // Vanilla MinecraftServer.tickChildren advances WorldClocks once per server
  // tick rather than once per ServerLevel.
  metadata_.worldClocks.tick(runsNormally, metadata_.gameRules.advanceTime);
  syncSkyDarken();
  const std::int64_t preTickTime = metadata_.gameTime;
  const std::int64_t nextTime =
      (runsNormally && tickChunks) ? (preTickTime + 1) : preTickTime;
  for (const auto &level : levels_) {
    if (!level || !level->world)
      continue;
    // World::tick() itself increments time_ before draining scheduled ticks,
    // so set preTickTime before tick and ensure nextTime afterward even if a
    // manager is paused or skipping chunk ticks.
    level->world->setGameTime(preTickTime);
    if (level->chunkManager) {
      level->chunkManager->serverTick(tickChunks, runsNormally);
    } else if (runsNormally && tickChunks) {
      level->world->tick();
    } else {
      level->world->drainLightPublications();
    }
    level->world->setGameTime(nextTime);
  }
  syncSkyDarken();
  processPendingPortalTransfers(*this, {}, playerPortalTransferHandler_);
  metadata_.gameTime = nextTime;
  if (const DimensionLevel *ow = overworld(); ow && ow->world) {
    metadata_.clearWeatherTime = ow->world->clearWeatherTime;
    metadata_.rainTime = ow->world->rainTime;
    metadata_.thunderTime = ow->world->thunderTime;
    metadata_.raining = ow->world->raining;
    metadata_.thundering = ow->world->thundering;
  }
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
  if (const DimensionLevel *ow = overworld(); ow && ow->world) {
    setWorldMetadataWeather(metadata_, ow->world->clearWeatherTime,
                            ow->world->rainTime, ow->world->thunderTime,
                            ow->world->raining, ow->world->thundering);
  }
  setWorldMetadataTime(metadata_, metadata_.gameTime);
  saveWorldMetadata(worldDir_, metadata_);
  (void)metadata_.worldClocks.saveIfDirty(
      worldDir_ / "data" / "minecraft" / "world_clocks.dat");
  if (randomSequences_)
    (void)randomSequences_->saveIfDirty(randomSequencesPath(worldDir_));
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

} // namespace redstone
