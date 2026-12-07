// S-5：CustomSpawner 与 finalizeSpawn 细化回归测试。
// 口径遵循 docs/spawn/mob_spawning_testing_plan.md 第 1 节：
//   * 硬不变量（规则门控、难度/光照/时间阈值、数量区间）用确定性断言；
//   * 随机行为（1/5 概率、5% 幼体、1% 骷髅骑士、0.25% 鸡骑士）用大样本统计收敛；
//   * 针对独立随机流和明确的抽样顺序使用固定种子的回归断言。
#include "tuff/world/level/world.hpp"
#include "tuff/world/level/spawning/custom_spawners.hpp"
#include "tuff/world/entity/entity.hpp"
#include "tuff/world/entity/mob.hpp"
#include "tuff/world/entity/player.hpp"
#include "tuff/world/entity/entity_codec.hpp"
#include "tuff/world/light/snapshot.hpp"
#include "tuff/world/level/poi.hpp"
#include "tuff/world/chunk/storage.hpp"
#include "tuff/world/levelgen/worldgen.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <iostream>
#include <memory>
#include <optional>
#include <set>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace {

using namespace tuff;
using namespace tuff::worldgen;

const WorldgenRegistries *gRegistries = nullptr;

void require(bool condition, const std::string &message) {
  if (!condition)
    throw std::runtime_error(message);
}

std::shared_ptr<ServerPlayer> spawnPlayer(World &world, Vec3 pos,
                                          const char *name = "Tester",
                                          bool spectator = false) {
  auto player = std::make_shared<ServerPlayer>(world, pos, name);
  player->setSpectator(spectator);
  world.addEntity(player);
  return player;
}

void buildPlatform(World &world, int chunkX, int chunkZ, int y,
                   const Block &block) {
  world.loadChunk(chunkX, chunkZ);
  for (int x = chunkX * 16; x < chunkX * 16 + 16; ++x)
    for (int z = chunkZ * 16; z < chunkZ * 16 + 16; ++z)
      world.rawSetBlock(Pos{x, y, z}, block.defaultState());
  world.primeHeightmaps(chunkX, chunkZ);
}

void setBiomeAllSections(World &world, int chunkX, int chunkZ,
                         const char *biomeId) {
  for (int sectionY = world.minY() >> 4; sectionY <= (world.maxY() - 1) >> 4;
       ++sectionY) {
    world.setSectionBiomes(chunkX, sectionY, chunkZ,
                           makeUniformSectionBiomes(biomeId));
  }
}

void prepareArea(World &world, int minChunkX, int maxChunkX, int minChunkZ,
                 int maxChunkZ, int floorY, const Block &floor,
                 const char *biomeId = "minecraft:plains") {
  for (int chunkX = minChunkX; chunkX <= maxChunkX; ++chunkX)
    for (int chunkZ = minChunkZ; chunkZ <= maxChunkZ; ++chunkZ) {
      buildPlatform(world, chunkX, chunkZ, floorY, floor);
      setBiomeAllSections(world, chunkX, chunkZ, biomeId);
    }
}

// 整区块天空光 = 15 的持久化光照夹具（不伪造合成亮度，只写真实半字节数据）。
void setChunkSkyLight(World &world, int chunkX, int chunkZ, int sky) {
  PersistedChunkLight persisted;
  persisted.isLightOn = true;
  const std::uint8_t nibble =
      static_cast<std::uint8_t>((sky << 4) | (sky & 0x0f));
  for (int sectionY = world.minY() >> 4; sectionY <= (world.maxY() - 1) >> 4;
       ++sectionY) {
    PersistedLightSection section;
    section.sectionY = sectionY;
    std::array<std::uint8_t, 2048> skyBytes{};
    skyBytes.fill(nibble);
    section.blockLight = std::array<std::uint8_t, 2048>{};
    section.skyLight = skyBytes;
    persisted.sections.push_back(std::move(section));
  }
  world.setChunkPersistedLight(chunkX, chunkZ, std::move(persisted));
}

std::size_t countMobs(World &world, std::string_view typeId) {
  std::size_t count = 0;
  for (const auto &entity : world.entities) {
    if (!entity || entity->isRemoved())
      continue;
    if (dynamic_cast<Mob *>(entity.get()) == nullptr)
      continue;
    if (entity->typeName() == typeId)
      ++count;
  }
  return count;
}

std::vector<Mob *> mobsOfType(World &world, std::string_view typeId) {
  std::vector<Mob *> out;
  for (const auto &entity : world.entities) {
    if (!entity || entity->isRemoved())
      continue;
    auto *mob = dynamic_cast<Mob *>(entity.get());
    if (mob != nullptr && entity->typeName() == typeId)
      out.push_back(mob);
  }
  return out;
}

void runTicks(World &world, int ticks) {
  for (int i = 0; i < ticks; ++i)
    world.tick();
}

void resetTimers(World &world) {
  world.customSpawners().wanderingTrader.setTickDelayForTesting(1);
  world.customSpawners().wanderingTrader.setSpawnDelayForTesting(1200);
  world.customSpawners().wanderingTrader.setSpawnChanceForTesting(100);
  world.customSpawners().patrol.setNextTickForTesting(1);
  world.customSpawners().phantom.setNextTickForTesting(0);
  world.customSpawners().cat.setNextTickForTesting(1);
}

// ===========================================================================
// 三个 GameRule 的持久化与旧 level.dat 映射
// ===========================================================================
void testRulePersistence() {
  namespace fs = std::filesystem;
  const fs::path dir = fs::current_path() / "custom-spawner-rules-scratch";
  fs::remove_all(dir);
  fs::create_directories(dir);
  WorldGameRules rules;
  rules.spawnPatrols = false;
  rules.spawnPhantoms = false;
  rules.spawnWanderingTraders = false;
  saveWorldGameRules(dir, rules);
  const WorldGameRules loaded = loadWorldGameRules(gameRulesPath(dir));
  require(!loaded.spawnPatrols && !loaded.spawnPhantoms &&
              !loaded.spawnWanderingTraders,
          "spawn_patrols/phantoms/wandering_traders must round trip in "
          "game_rules.dat");

  // GameRuleRegistryFix 的旧键映射：doPatrolSpawning / doInsomnia /
  // doTraderSpawning -> 26.1 命名空间键。
  nbt::RootTag root;
  root.value = nbt::Tag::makeCompound();
  nbt::Tag data = nbt::Tag::makeCompound();
  nbt::Tag legacyRules = nbt::Tag::makeCompound();
  const auto putString = [&legacyRules](const char *name) {
    legacyRules.put(name, nbt::Tag::makeString("false"));
  };
  putString("doPatrolSpawning");
  putString("doInsomnia");
  putString("doTraderSpawning");
  data.put("GameRules", std::move(legacyRules));
  root.value.put("Data", std::move(data));
  const WorldGameRules legacy = loadWorldGameRulesFromLevel(root);
  require(!legacy.spawnPatrols && !legacy.spawnPhantoms &&
              !legacy.spawnWanderingTraders,
          "legacy doPatrolSpawning/doInsomnia/doTraderSpawning must map to "
          "the 26.1 S-5 rules");
  fs::remove_all(dir);
  std::cout << "[S5-rules] game_rules.dat + legacy level.dat mapping ok"
            << std::endl;
}

// ===========================================================================
// 规则门控
// ===========================================================================
void testRuleGates() {
  // (a) spawnMobs=false：CustomSpawner 整段不执行（ServerChunkCache 只在
  // doMobSpawning 为真时调用 tickCustomSpawners）。
  {
    World world(-64, 320);
    world.spawnRegistries = gRegistries;
    world.setDifficulty(Difficulty::Normal);
    prepareArea(world, 0, 0, 0, 0, 69, Blocks::STONE);
    spawnPlayer(world, {8.5, 70.0, 8.5});
    world.rules.spawnMobs = false;
    resetTimers(world);
    runTicks(world, 1);
    const auto &stats = world.customSpawners().stats;
    require(stats.ticks == 1, "tickCustomSpawners must observe the tick");
    require(stats.skippedSpawnMobsDisabled == 1,
            "spawnMobs=false must skip the whole custom-spawner section");
    require(stats.traderTimerTicks == 0 && stats.patrolTimerTicks == 0 &&
                stats.phantomTimerTicks == 0 && stats.catTimerTicks == 0,
            "spawnMobs=false must not advance any custom spawner timer");
    require(countMobs(world, "minecraft:wandering_trader") == 0,
            "spawnMobs=false must not spawn a trader");
    require(countMobs(world, "minecraft:phantom") == 0,
            "spawnMobs=false must not spawn a phantom");
    require(countMobs(world, "minecraft:pillager") == 0,
            "spawnMobs=false must not spawn a pillager");
    require(countMobs(world, "minecraft:cat") == 0,
            "spawnMobs=false must not spawn a cat");
  }
  // (b) 三个新规则各自关闭时对应 spawner 0 产出。
  {
    World world(-64, 320);
    world.spawnRegistries = nullptr; // 隔离自然刷怪
    world.setDifficulty(Difficulty::Normal);
    world.skyDarken = 10;
    prepareArea(world, 0, 0, 0, 0, 69, Blocks::STONE);
    auto player = spawnPlayer(world, {8.5, 70.0, 8.5});
    player->timeSinceRest = 1000000;
    world.rules.spawnPatrols = false;
    world.rules.spawnPhantoms = false;
    world.rules.spawnWanderingTraders = false;
    resetTimers(world);
    for (int i = 0; i < 200; ++i) {
      resetTimers(world);
      world.tickCustomSpawners(true);
    }
    const auto &stats = world.customSpawners().stats;
    require(stats.traderDelayAttempts == 0 && stats.traderSpawnAttempts == 0,
            "spawn_wandering_traders=false must block the trader");
    require(stats.patrolAttempts == 0,
            "spawn_patrols=false must block the patrol timer attempt");
    require(stats.phantomAttempts == 0,
            "spawn_phantoms=false must block the phantom timer attempt");
    require(countMobs(world, "minecraft:wandering_trader") == 0 &&
                countMobs(world, "minecraft:pillager") == 0 &&
                countMobs(world, "minecraft:phantom") == 0,
            "disabled rules must produce no custom-spawner mobs");
  }
  // (c) randomTickSpeed=0 且没有可随机刻区块时，customSpawners 仍通过
  // tickChunks 的提前返回路径执行（幻翼是唯一不依赖自然刷怪注册表的产出）。
  {
    World world(-64, 320);
    world.spawnRegistries = nullptr;
    world.setDifficulty(Difficulty::Normal);
    world.rules.spawnPatrols = false;
    world.rules.spawnWanderingTraders = false;
    world.rules.spawnPhantoms = true;
    world.rules.randomTickSpeed = 0;
    world.skyDarken = 10;
    prepareArea(world, 0, 1, 0, 1, 69, Blocks::STONE);
    for (int cx = 0; cx <= 1; ++cx)
      for (int cz = 0; cz <= 1; ++cz)
        setChunkSkyLight(world, cx, cz, 15);
    auto player = spawnPlayer(world, {12.5, 70.0, 12.5});
    player->timeSinceRest = 1000000;
    for (int i = 0; i < 200; ++i) {
      world.customSpawners().phantom.setNextTickForTesting(0);
      runTicks(world, 1);
    }
    require(world.customSpawners().stats.phantomAttempts > 0,
            "phantom attempts must run when randomTickSpeed == 0");
    require(countMobs(world, "minecraft:phantom") > 0,
            "tickChunks early-return path must still spawn phantoms");
  }
  std::cout << "[S5-gates] rules and tickChunks early-return path ok"
            << std::endl;
}

// ===========================================================================
// WanderingTraderSpawner
// ===========================================================================
void testWanderingTrader() {
  // (a) 计时门控 + 成功生成 + 2 羊驼 + despawn 计时。
  {
    World world(-64, 320);
    world.spawnRegistries = gRegistries;
    world.setDifficulty(Difficulty::Normal);
    prepareArea(world, 0, 6, 0, 6, 69, Blocks::GRASS_BLOCK);
    auto player = spawnPlayer(world, {56.5, 70.0, 56.5});
    // 在玩家附近放一个 meeting POI：referencePos 应为该 POI，而不是玩家脚下。
    world.pois().addWithTickets(PoiPos{80, 70, 80}, PoiTypeId::Meeting, 0);
    world.rules.spawnPatrols = false;
    world.rules.spawnPhantoms = false;
    auto &spawner = world.customSpawners().wanderingTrader;
    spawner = WanderingTraderSpawner(0);
    require(spawner.tickDelay() == 1200 && spawner.spawnDelay() == 24000 &&
                spawner.spawnChance() == 25,
            "trader spawner must start at 1200/24000/25");
    std::size_t trader = 0;
    for (int i = 0; i < 300 && trader == 0; ++i) {
      spawner.setTickDelayForTesting(1);
      spawner.setSpawnDelayForTesting(1200);
      spawner.setSpawnChanceForTesting(100);
      world.tickCustomSpawners(false);
      trader = countMobs(world, "minecraft:wandering_trader");
    }
    const auto &stats = world.customSpawners().stats;
    require(stats.traderTimerTicks > 0, "trader timer must tick");
    require(stats.traderDelayAttempts > 0,
            "trader spawn delay must reach its chance check");
    require(stats.traderSpawnAttempts > 0,
            "trader must pass the 1/10 spawn gate eventually");
    require(stats.traderSuccesses >= 1, "trader spawn must succeed");
    require(trader == 1,
            "exactly one wandering trader must be present, got " +
                std::to_string(trader));
    require(countMobs(world, "minecraft:trader_llama") == 2,
            "a wandering trader must bring exactly two trader llamas");
    Mob *traderMob = mobsOfType(world, "minecraft:wandering_trader").front();
    const double dx = std::floor(traderMob->position.x) - 80.0;
    const double dz = std::floor(traderMob->position.z) - 80.0;
    require(std::abs(dx) <= 48.5 && std::abs(dz) <= 48.5,
            "trader must spawn within 48 blocks (per axis) of the meeting POI");
    require(traderMob->getDespawnDelay() == 48000,
            "trader must record the 48000 tick despawn delay");
    for (Mob *llama : mobsOfType(world, "minecraft:trader_llama"))
      require(llama->isLeashed(), "trader llamas must be marked leashed");
    // despawn 计时：归零后 discard。
    traderMob->setDespawnDelay(1);
    traderMob->tick(world);
    require(traderMob->isRemoved(),
            "wandering trader must despawn when the delay reaches zero");
  }
  // (b) 无玩家：原版 spawn() 返回 true 但绝不生成实体；计数可见。
  {
    World world(-64, 320);
    world.setDifficulty(Difficulty::Normal);
    prepareArea(world, 0, 0, 0, 0, 69, Blocks::STONE);
    auto &spawner = world.customSpawners().wanderingTrader;
    for (int i = 0; i < 200; ++i) {
      spawner.setTickDelayForTesting(1);
      spawner.setSpawnDelayForTesting(1200);
      spawner.setSpawnChanceForTesting(100);
      world.tickCustomSpawners(false);
    }
    require(world.customSpawners().stats.traderSkippedNoPlayer > 0,
            "no-player trader attempts must be counted");
    require(countMobs(world, "minecraft:wandering_trader") == 0,
            "no player must never produce a trader");
  }
  // (c) 有玩家但找不到合法地表位置：延后并计数。
  {
    World world(-64, 320);
    world.setDifficulty(Difficulty::Normal);
    spawnPlayer(world, {8.5, 100.0, 8.5});
    WanderingTraderSpawner spawner(3);
    spawner.setTickDelayForTesting(1);
    spawner.setSpawnDelayForTesting(1200);
    spawner.setSpawnChanceForTesting(100);
    CustomSpawnerStats stats;
    world.random.setSeed(25);
    Random expected(25);
    (void)expected.nextInt(1);
    spawner.tick(world, false, stats);
    require(stats.traderSkippedNoPosition == 1,
            "failed position search must be counted");
    require(world.random.nextInt() == expected.nextInt(),
            "only player selection may use world RNG on a failed probe");
    require(countMobs(world, "minecraft:wandering_trader") == 0,
            "no valid position must never produce a trader");
  }
  std::cout << "[S5-trader] timer/position/llamas/despawn ok" << std::endl;
}

// ===========================================================================
// PatrolSpawner
// ===========================================================================
void testPatrol() {
  // (a) 周期门控：首次成功后 nextTick 落入 [12000, 13200)。
  {
    World world(-64, 320);
    world.spawnRegistries = nullptr;
    world.setDifficulty(Difficulty::Normal);
    world.setDayTime(125000); // Overworld day 5+ gate (PatrolSpawner.java)
    world.skyDarken = 0; // isBrightOutside
    prepareArea(world, -1, 8, -1, 8, 69, Blocks::STONE);
    spawnPlayer(world, {56.5, 70.0, 56.5});
    world.rules.spawnPhantoms = false;
    world.rules.spawnWanderingTraders = false;
    auto &patrol = world.customSpawners().patrol;
    patrol.setNextTickForTesting(1);
    world.tickCustomSpawners(true);
    require(patrol.nextTick() >= 12000 && patrol.nextTick() < 13200,
            "patrol timer must reset to 12000..13199, got " +
                std::to_string(patrol.nextTick()));
    const std::uint64_t groups = world.customSpawners().stats.patrolGroupSpawned;
    for (int i = 0; i < 50; ++i)
      world.tickCustomSpawners(true);
    require(world.customSpawners().stats.patrolGroupSpawned == groups,
            "patrol must not re-attempt before its 12000 tick period");
  }
  // (b) 概率收敛 + 2..5 名掠夺者 + 位置范围。
  for (const Difficulty difficulty :
       {Difficulty::Easy, Difficulty::Normal, Difficulty::Hard}) {
    World world(-64, 320);
    world.spawnRegistries = nullptr;
    world.setDifficulty(difficulty);
    world.setDayTime(125000); // Overworld day 5+ gate (PatrolSpawner.java)
    world.skyDarken = 0;
    prepareArea(world, -1, 8, -1, 8, 69, Blocks::STONE);
    auto player = spawnPlayer(world, {56.5, 70.0, 56.5});
    world.rules.spawnPhantoms = false;
    world.rules.spawnWanderingTraders = false;
    auto &patrol = world.customSpawners().patrol;
    std::vector<int> groupSizes;
    std::uint64_t lastPillagers = 0;
    std::uint64_t lastGroups = 0;
    for (int i = 0; i < 400; ++i) {
      patrol.setNextTickForTesting(1);
      world.tickCustomSpawners(true);
      const auto &stats = world.customSpawners().stats;
      if (stats.patrolGroupSpawned > lastGroups) {
        groupSizes.push_back(static_cast<int>(stats.patrolPillagers -
                                              lastPillagers));
        lastGroups = stats.patrolGroupSpawned;
      }
      lastPillagers = stats.patrolPillagers;
    }
    const auto &stats = world.customSpawners().stats;
    require(stats.patrolAttempts == 400, "each forced tick is one attempt");
    const double rate =
        static_cast<double>(stats.patrolGroupSpawned) / 400.0;
    require(rate > 0.12 && rate < 0.30,
            "patrol 1/5 chance must converge, got rate " +
                std::to_string(rate));
    require(!groupSizes.empty(), "patrol must spawn at least one group");
    const int expected =
        static_cast<int>(std::ceil(world.currentDifficultyAt(Pos{56, 70, 56})
                                       .getEffectiveDifficulty())) +
        1;
    for (int size : groupSizes) {
      require(size >= 2 && size <= 5,
              "patrol group size must stay in 2..5, got " +
                  std::to_string(size));
      require(size == expected,
              "flat-platform patrol group must equal ceil(effective)+1 = " +
                  std::to_string(expected) + ", got " + std::to_string(size));
    }
    for (Mob *pillager : mobsOfType(world, "minecraft:pillager")) {
      const double dx = std::abs(pillager->position.x - player->position.x);
      const double dz = std::abs(pillager->position.z - player->position.z);
      require(dx <= 70.0 && dz <= 70.0,
              "patrol member must stay near the player (<= 48 + drift)");
    }
    std::cout << "[S5-patrol] difficulty=" << static_cast<int>(difficulty)
              << " rate=" << rate << " groups=" << stats.patrolGroupSpawned
              << " expected_group=" << expected << std::endl;
  }
  // (c) spawnEnemies=false / PEACEFUL：0 产出。
  {
    World world(-64, 320);
    world.spawnRegistries = nullptr;
    world.setDifficulty(Difficulty::Normal);
    world.setDayTime(125000); // Overworld day 5+ gate (PatrolSpawner.java)
    world.skyDarken = 0;
    prepareArea(world, 0, 1, 0, 1, 69, Blocks::STONE);
    spawnPlayer(world, {12.5, 70.0, 12.5});
    world.rules.spawnMonsters = false;
    for (int i = 0; i < 200; ++i) {
      world.customSpawners().patrol.setNextTickForTesting(1);
      world.tickCustomSpawners(false);
    }
    require(world.customSpawners().stats.patrolAttempts == 0,
            "spawnEnemies=false must not even advance the patrol timer");
    require(countMobs(world, "minecraft:pillager") == 0,
            "spawnEnemies=false must never spawn pillagers");
    world.rules.spawnMonsters = true;
    world.setDifficulty(Difficulty::Peaceful);
    for (int i = 0; i < 200; ++i) {
      world.customSpawners().patrol.setNextTickForTesting(1);
      world.tickCustomSpawners(false);
    }
    require(countMobs(world, "minecraft:pillager") == 0,
            "PEACEFUL must never spawn pillagers");
  }
  std::cout << "[S5-patrol] period/chance/group/gates ok" << std::endl;
}

// ===========================================================================
// PhantomSpawner
// ===========================================================================
void testPhantom() {
  // (a) TIME_SINCE_REST 阈值前后 + 1..4 只 + 高度范围。
  {
    World world(-64, 320);
    world.spawnRegistries = nullptr;
    world.setDifficulty(Difficulty::Normal);
    world.skyDarken = 10;
    prepareArea(world, 0, 2, 0, 2, 69, Blocks::STONE);
    for (int cx = 0; cx <= 2; ++cx)
      for (int cz = 0; cz <= 2; ++cz)
        setChunkSkyLight(world, cx, cz, 15);
    auto player = spawnPlayer(world, {24.5, 70.0, 24.5});
    world.rules.spawnPatrols = false;
    world.rules.spawnWanderingTraders = false;
    player->timeSinceRest = 72000; // nextInt(72000) < 72000 恒真 -> 永不生成
    for (int i = 0; i < 200; ++i) {
      world.customSpawners().phantom.setNextTickForTesting(0);
      world.tickCustomSpawners(true);
    }
    require(world.customSpawners().stats.phantomTimeSinceRestRejected > 0,
            "TIME_SINCE_REST <= 72000 must reject with a counter");
    require(countMobs(world, "minecraft:phantom") == 0,
            "TIME_SINCE_REST <= 72000 must spawn 0 phantoms");

    player->timeSinceRest = 1000000;
    world.random.setSeed(1);
    auto &phantomSpawner = world.customSpawners().phantom;
    auto &spawnerStats = world.customSpawners().stats;
    phantomSpawner.setNextTickForTesting(0);
    phantomSpawner.tick(world, true, spawnerStats);
    const auto seededGroup = mobsOfType(world, "minecraft:phantom");
    require(!seededGroup.empty(), "seeded phantom attempt must spawn a group");
    for (Mob *phantom : seededGroup) {
      require(phantom->blockPosition() == Pos{34, 93, 27},
              "phantom must draw Y before X and Z");
    }

    std::vector<int> groupSizes;
    std::uint64_t lastSpawned = spawnerStats.phantomSpawned;
    std::uint64_t lastGroups = spawnerStats.phantomGroupSpawned;
    for (int i = 0; i < 400; ++i) {
      world.customSpawners().phantom.setNextTickForTesting(0);
      world.tickCustomSpawners(true);
      const auto &stats = world.customSpawners().stats;
      if (stats.phantomGroupSpawned > lastGroups) {
        groupSizes.push_back(
            static_cast<int>(stats.phantomSpawned - lastSpawned));
        lastGroups = stats.phantomGroupSpawned;
      }
      lastSpawned = stats.phantomSpawned;
    }
    const auto &stats = world.customSpawners().stats;
    require(stats.phantomGroupSpawned > 0,
            "TIME_SINCE_REST above 72000 must eventually spawn phantoms");
    require(!groupSizes.empty(), "phantom group sizes must be observable");
    for (int size : groupSizes)
      require(size >= 1 && size <= 4,
              "phantom group size must be 1..4, got " + std::to_string(size));
    for (Mob *phantom : mobsOfType(world, "minecraft:phantom")) {
      const double dy = phantom->position.y - player->position.y;
      require(dy >= 20.0 && dy <= 34.0,
              "phantom must spawn 20..34 blocks above the player, got " +
                  std::to_string(dy));
      require(std::abs(phantom->position.x - player->position.x) <= 10.5 &&
                  std::abs(phantom->position.z - player->position.z) <= 10.5,
              "phantom must spawn within +-10 blocks horizontally");
    }
    std::cout << "[S5-phantom] groups=" << stats.phantomGroupSpawned
              << " spawned=" << stats.phantomSpawned << std::endl;
  }
  // (b) 白天（skyDarken < 5 且有天空光）拒绝。
  {
    World world(-64, 320);
    world.setDifficulty(Difficulty::Normal);
    world.skyDarken = 0;
    prepareArea(world, 0, 0, 0, 0, 69, Blocks::STONE);
    setChunkSkyLight(world, 0, 0, 15);
    auto player = spawnPlayer(world, {8.5, 70.0, 8.5});
    player->timeSinceRest = 1000000;
    for (int i = 0; i < 100; ++i) {
      world.customSpawners().phantom.setNextTickForTesting(0);
      world.tickCustomSpawners(true);
    }
    require(world.customSpawners().stats.phantomSkyRejected > 0,
            "daylight must be counted as phantom sky rejection");
    require(countMobs(world, "minecraft:phantom") == 0,
            "daylight must spawn 0 phantoms");
  }
  // (c) 玩家在地表以下（无天空暴露）拒绝。
  {
    World world(-64, 320);
    world.setDifficulty(Difficulty::Normal);
    world.skyDarken = 10;
    prepareArea(world, 0, 0, 0, 0, 39, Blocks::STONE);
    setChunkSkyLight(world, 0, 0, 0);
    auto player = spawnPlayer(world, {8.5, 40.0, 8.5});
    player->timeSinceRest = 1000000;
    for (int i = 0; i < 100; ++i) {
      world.customSpawners().phantom.setNextTickForTesting(0);
      world.tickCustomSpawners(true);
    }
    require(world.customSpawners().stats.phantomExposureRejected > 0,
            "below-sea-level player must be counted as exposure rejection");
    require(countMobs(world, "minecraft:phantom") == 0,
            "non-exposed player must spawn 0 phantoms");
  }
  // (d) 入睡归零 timeSinceRest。
  {
    World world(-64, 320);
    world.setDayTime(14000);
    prepareArea(world, 0, 1, 0, 1, 69, Blocks::GRASS_BLOCK);
    auto player = spawnPlayer(world, {8.5, 70.0, 8.5});
    world.rawSetBlock(Pos{8, 70, 7}, Blocks::RED_BED.defaultState());
    world.primeHeightmaps(0, 0);
    player->timeSinceRest = 500000;
    require(player->sleepInBedAt(world, Pos{8, 70, 7}),
            "player must be able to sleep in the bed");
    require(player->timeSinceRest == 0,
            "successful sleep must reset timeSinceRest (TIME_SINCE_REST)");
    player->stopSleeping();
    player->tick(world);
    require(player->timeSinceRest == 1,
            "awake player must increment timeSinceRest every tick");
  }
  std::cout << "[S5-phantom] time/day/exposure/sleep ok" << std::endl;
}

// ===========================================================================
// CatSpawner 与 VillageSiege（显式未实现）
// ===========================================================================
void testCatAndSiege() {
  // (a) 无村庄/小屋：不生成，只计数。
  {
    World world(-64, 320);
    world.spawnRegistries = nullptr;
    world.setDifficulty(Difficulty::Normal);
    prepareArea(world, -2, 4, -2, 4, 69, Blocks::STONE);
    spawnPlayer(world, {24.5, 70.0, 24.5});
    world.rules.spawnPatrols = false;
    world.rules.spawnPhantoms = false;
    world.rules.spawnWanderingTraders = false;
    for (int i = 0; i < 200; ++i) {
      world.customSpawners().cat.setNextTickForTesting(1);
      world.tickCustomSpawners(true);
    }
    require(world.customSpawners().stats.catAttempts > 0,
            "cat spawner must keep attempting every 1200 ticks");
    require(world.customSpawners().stats.catNotVillageOrHut > 0,
            "no village/hut must be counted as a cat rejection");
    require(countMobs(world, "minecraft:cat") == 0,
            "no village/hut must never spawn a cat");
  }
  // (b) 村庄（5x5 已占用床 POI 网格）：真实 POI 判定后生成猫。
  {
    World world(-64, 320);
    world.spawnRegistries = nullptr;
    world.setDifficulty(Difficulty::Normal);
    prepareArea(world, -2, 4, -2, 4, 69, Blocks::STONE);
    auto player = spawnPlayer(world, {24.5, 70.0, 24.5});
    for (int x = 8; x <= 40; x += 8)
      for (int z = 8; z <= 40; z += 8)
        world.pois().addWithTickets(PoiPos{x, 70, z}, PoiTypeId::Home, 0);
    world.rules.spawnPatrols = false;
    world.rules.spawnPhantoms = false;
    world.rules.spawnWanderingTraders = false;
    std::vector<std::shared_ptr<Mob>> catsAtUpperEdge;
    for (int i = 0; i < 5; ++i) {
      auto cat = createMob(world, "minecraft:cat");
      require(cat != nullptr, "cat cap fixture requires a cat");
      cat->setPos(24.5, 78.5, 24.5);
      world.addEntity(cat);
      catsAtUpperEdge.push_back(std::move(cat));
    }
    for (int i = 0; i < 50; ++i) {
      world.customSpawners().cat.setNextTickForTesting(1);
      world.tickCustomSpawners(true);
    }
    require(world.customSpawners().stats.catVillageRejected > 0 &&
                world.customSpawners().stats.catSpawned == 0,
            "cats in the uppermost block of the inflated AABB count toward the cap");
    for (const auto &cat : catsAtUpperEdge)
      cat->discard();
    for (int i = 0; i < 50; ++i) {
      world.customSpawners().cat.setNextTickForTesting(1);
      world.tickCustomSpawners(true);
    }
    require(world.customSpawners().stats.catSpawned > 0,
            "occupied village beds must allow cat spawning");
    for (Mob *cat : mobsOfType(world, "minecraft:cat")) {
      require(std::abs(cat->position.x - player->position.x) <= 32.0 &&
                  std::abs(cat->position.z - player->position.z) <= 32.0,
              "cat must spawn within the 8..31 block ring around the player");
    }
    std::cout << "[S5-cat] spawned="
              << world.customSpawners().stats.catSpawned << std::endl;
  }
  // (c) VillageSiege：显式未实现，计数但绝不生成僵尸。
  {
    World world(-64, 320);
    world.spawnRegistries = nullptr; // 自然刷怪不参与，任何僵尸都只能来自围攻
    world.setDifficulty(Difficulty::Normal);
    world.skyDarken = 10;
    prepareArea(world, 0, 2, 0, 2, 69, Blocks::STONE);
    spawnPlayer(world, {24.5, 70.0, 24.5});
    world.rules.spawnPatrols = false;
    world.rules.spawnPhantoms = false;
    world.rules.spawnWanderingTraders = false;
    world.customSpawners().cat.setNextTickForTesting(1000000);
    for (int i = 0; i < 50; ++i)
      runTicks(world, 1);
    require(world.customSpawners().stats.villageSiegeUnimplemented > 0,
            "VillageSiege must be counted as explicitly unimplemented");
    require(countMobs(world, "minecraft:zombie") == 0,
            "explicitly-unimplemented VillageSiege must never spawn zombies");
  }
  std::cout << "[S5-cat/siege] village gate and explicit-unimplemented ok"
            << std::endl;
}

// ===========================================================================
// finalizeSpawn
// ===========================================================================
void testFinalizeSpawn() {
  // (a) AgeableMob 5% 幼体（groupSize > 0 才判定）。
  {
    Random random(1234567);
    auto cow = createMob("minecraft:cow");
    require(cow != nullptr, "cow must be supported");
    int babies = 0;
    for (int i = 0; i < 2000; ++i) {
      cow->setBaby(false);
      SpawnGroupData group;
      group.provided = true;
      group.groupSize = 1;
      const SpawnGroupData result =
          cow->finalizeSpawn(random, 0.0f, group, EntitySpawnReason::Natural);
      require(result.groupSize == 2,
              "finalizeSpawn must increment AgeableMob group size");
      if (cow->isBaby())
        ++babies;
    }
    require(babies >= 60 && babies <= 140,
            "AgeableMob baby rate must converge to 5%, got " +
                std::to_string(babies) + "/2000");
    // groupSize == 0：即使概率为 1 也不生成幼体（源码语义）。
    cow->setBaby(false);
    SpawnGroupData first;
    first.provided = true;
    first.groupSize = 0;
    first.babySpawnChance = 1.0f;
    cow->finalizeSpawn(random, 0.0f, first, EntitySpawnReason::Natural);
    require(!cow->isBaby(),
            "first group member must never be a baby (groupSize == 0)");
    // 组数据可指定概率 1.0 / 0.0。
    cow->setBaby(false);
    SpawnGroupData forced;
    forced.provided = true;
    forced.groupSize = 1;
    forced.babySpawnChance = 1.0f;
    cow->finalizeSpawn(random, 0.0f, forced, EntitySpawnReason::Natural);
    require(cow->isBaby(), "babySpawnChance=1.0 must force a baby");
    cow->setBaby(false);
    SpawnGroupData never;
    never.provided = true;
    never.groupSize = 1;
    never.babySpawnChance = 0.0f;
    cow->finalizeSpawn(random, 0.0f, never, EntitySpawnReason::Natural);
    require(!cow->isBaby(), "babySpawnChance=0.0 must force an adult");
  }
  // (b) Slime/MagmaCube 尺寸 1/2/4 与生命、碰撞箱同步。
  {
    Random random(987654);
    auto slime = createMob("minecraft:slime");
    std::set<int> sizes;
    for (int i = 0; i < 2000; ++i) {
      slime->finalizeSpawn(random, 0.0f, SpawnGroupData{},
                           EntitySpawnReason::Natural);
      const int size = slime->getSize();
      sizes.insert(size);
      require(size == 1 || size == 2 || size == 4,
              "slime size must be 1/2/4 (1 << nextInt(3)), got " +
                  std::to_string(size));
      require(std::abs(slime->health() -
                       static_cast<float>(size * size)) < 1e-4f,
              "slime health must equal size*size");
      require(std::abs(slime->maxHealth() -
                       static_cast<float>(size * size)) < 1e-4f,
              "slime max health must equal size*size");
      const EntityDimensions dims = slime->getDimensions(Pose::Standing);
      require(std::abs(dims.width - 0.52f * static_cast<float>(size)) < 1e-4f,
              "slime width must scale with size");
    }
    require(sizes.size() == 3, "all three slime sizes must appear");
    auto magma = createMob("minecraft:magma_cube");
    magma->finalizeSpawn(random, 0.0f, SpawnGroupData{},
                         EntitySpawnReason::Natural);
    require(magma->getSize() >= 1 && magma->getSize() <= 4,
            "magma cube must receive a slime size");
  }
  // (c) Zombie 幼体 5% + 0.25% 鸡骑士（World 版本才会生成乘客）。
  {
    World world(-64, 320);
    world.setDifficulty(Difficulty::Normal);
    Random random(555);
    world.random.setSeed(555);
    int babies = 0;
    int jockeys = 0;
    for (int i = 0; i < 6000; ++i) {
      auto zombie = createMob(world, "minecraft:zombie");
      zombie->finalizeSpawn(world, SpawnGroupData{},
                            EntitySpawnReason::Natural);
      if (zombie->isBaby())
        ++babies;
      const std::shared_ptr<Entity> vehicle = zombie->getVehicle();
      if (vehicle && vehicle->typeName() == "minecraft:chicken") {
        ++jockeys;
        require(zombie->isBaby(),
                "chicken jockey zombie must be a baby");
        require(vehicle->typeName() == "minecraft:chicken",
                "chicken jockey vehicle must be a chicken");
      }
    }
    require(babies >= 200 && babies <= 400,
            "zombie baby rate must converge to 5%, got " +
                std::to_string(babies) + "/6000");
    require(jockeys >= 1 && jockeys <= 80,
            "chicken jockey rate must converge near 0.25%, got " +
                std::to_string(jockeys) + "/6000");
    std::cout << "[S5-zombie] babies=" << babies << " jockeys=" << jockeys
              << std::endl;
  }
  // (d) Spider 1% 骷髅骑士。
  {
    World world(-64, 320);
    world.setDifficulty(Difficulty::Normal);
    world.random.setSeed(777);
    int jockeys = 0;
    for (int i = 0; i < 3000; ++i) {
      auto spider = createMob(world, "minecraft:spider");
      spider->finalizeSpawn(world, SpawnGroupData{},
                            EntitySpawnReason::Natural);
      const auto passengers = spider->getPassengers();
      if (passengers.empty())
        continue;
      ++jockeys;
      require(passengers[0]->typeName() == "minecraft:skeleton",
              "spider jockey passenger must be a skeleton");
    }
    require(jockeys >= 5 && jockeys <= 80,
            "spider skeleton jockey rate must converge near 1%, got " +
                std::to_string(jockeys) + "/3000");
    std::cout << "[S5-spider] jockeys=" << jockeys << std::endl;
  }
  // (e) 幼体尺寸 + 存档往返（Age / Size 字段）。
  {
    auto chicken = createMob("minecraft:chicken");
    chicken->setBaby(true);
    const EntityDimensions dims = chicken->getDimensions(Pose::Standing);
    require(std::abs(dims.width - 0.3f) < 1e-4f &&
                std::abs(dims.height - 0.4f) < 1e-4f,
            "baby chicken dimensions must be 0.3 x 0.4");
    auto cow = createMob("minecraft:cow");
    cow->setBaby(true);
    const EntityDimensions cowDims = cow->getDimensions(Pose::Standing);
    require(std::abs(cowDims.width - 0.45f) < 1e-4f &&
                std::abs(cowDims.height - 0.7f) < 1e-4f,
            "baby cow dimensions must be adult * 0.5");
    require(std::abs(cowDims.eyeHeight - 0.665f) < 1e-4f,
            "baby cow eye height must follow AbstractCow.BABY_DIMENSIONS");

    World world(-64, 320);
    auto zombie = createMob(world, "minecraft:zombie");
    zombie->setPos({1.5, 70.0, 1.5});
    zombie->setBaby(true);
    zombie->uuid = {11, 12, 13, 14};
    std::string error;
    nbt::Tag tag = entity_codec::encodeEntityNbt(*zombie, error);
    require(tag.isCompound(), "baby zombie must encode: " + error);
    entity_codec::DecodedGeneralEntity decoded =
        entity_codec::decodeEntityNbt(world, tag);
    require(decoded.status == entity_codec::DecodeStatus::Ok,
            "baby zombie must decode: " + decoded.detail);
    auto *decodedMob = dynamic_cast<Mob *>(decoded.entity.get());
    require(decodedMob != nullptr && decodedMob->isBaby(),
            "Age/IsBaby must survive the NBT round trip");

    auto slime = createMob(world, "minecraft:slime");
    slime->setPos({2.5, 70.0, 2.5});
    slime->setSize(4, true);
    slime->uuid = {21, 22, 23, 24};
    nbt::Tag slimeTag = entity_codec::encodeEntityNbt(*slime, error);
    require(slimeTag.isCompound(), "sized slime must encode: " + error);
    entity_codec::DecodedGeneralEntity decodedSlime =
        entity_codec::decodeEntityNbt(world, slimeTag);
    require(decodedSlime.status == entity_codec::DecodeStatus::Ok,
            "sized slime must decode: " + decodedSlime.detail);
    auto *decodedSlimeMob = dynamic_cast<Mob *>(decodedSlime.entity.get());
    require(decodedSlimeMob != nullptr && decodedSlimeMob->getSize() == 4,
            "slime Size must survive the NBT round trip");
  }
  std::cout << "[S5-finalize] baby/slime/jockeys/dimensions/NBT ok"
            << std::endl;
}

void testOverworldOnlyGating() {
  for (const char *dimId : {"minecraft:the_nether", "minecraft:the_end"}) {
    DimensionTypeSpec spec = (std::string_view(dimId) == "minecraft:the_nether")
                                 ? netherDimensionType()
                                 : endDimensionType();
    World world(spec, 1000000, dimId);
    world.spawnRegistries = gRegistries;
    world.setDifficulty(Difficulty::Normal);
    world.skyDarken = 11;
    prepareArea(world, 0, 0, 0, 0, 69, Blocks::STONE);
    auto player = spawnPlayer(world, {8.5, 70.0, 8.5});
    player->timeSinceRest = 1000000;
    resetTimers(world);
    runTicks(world, 5);
    require(world.customSpawners().stats.ticks == 0,
            std::string("custom spawners must be gated off in ") + dimId);
    require(countMobs(world, "minecraft:phantom") == 0,
            std::string("no phantom in ") + dimId);
    require(countMobs(world, "minecraft:wandering_trader") == 0,
            std::string("no wandering trader in ") + dimId);
  }
  std::cout << "[S5-gating] Overworld-only CustomSpawner gating ok" << std::endl;
}

} // namespace

int main(int argc, char **argv) {
  try {
    if (argc < 2) {
      std::cerr << "usage: custom_spawner_tests <worldgen26_1>" << '\n';
      return 1;
    }
    const WorldgenRegistries registries =
        WorldgenRegistries::loadFromDirectory(argv[1]);
    gRegistries = &registries;

    testRulePersistence();
    testRuleGates();
    testWanderingTrader();
    testPatrol();
    testPhantom();
    testCatAndSiege();
    testFinalizeSpawn();
    testOverworldOnlyGating();
    std::cout << "custom spawner tests passed" << std::endl;
    return 0;
  } catch (const std::exception &error) {
    std::cerr << "custom spawner test failure: " << error.what() << '\n';
    return 1;
  }
}
