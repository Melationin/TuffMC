// S-4：运行期自然刷怪（NaturalSpawner）回归测试，覆盖 N-01 ~ N-07。
// 口径遵循 docs/spawn/mob_spawning_testing_plan.md 第 1 节：
//   * 硬不变量（禁刷/上限/24 格圈/门控）用确定性断言；
//   * 随机行为用「同夹具多刻统计收敛」验证，不锁随机序列。
#include "redstone/world/level/engine.hpp"
#include "redstone/world/entity/entity.hpp"
#include "redstone/world/entity/mob.hpp"
#include "redstone/world/entity/player.hpp"
#include "redstone/world/light/service.hpp"
#include "redstone/world/light/snapshot.hpp"
#include "redstone/world/levelgen/worldgen.hpp"
#include "redstone/world/level/spawning/mobs_at.hpp"
#include "redstone/world/levelgen/proto_chunk.hpp"
#include "redstone/world/level/spawning/spawn_placement.hpp"
#include "redstone/world/levelgen/structure.hpp"
#include "redstone/world/chunk/terrain_codec.hpp"
#include "redstone/world/chunk/region.hpp"
#include "redstone/world/level/world_chunk_manager.hpp"
#include "redstone/world/level/server_worlds.hpp"
#include "redstone/world/level/world_diagnostics.hpp"
#include "redstone/world/level/world_observers.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iostream>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <stdexcept>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

namespace {

using namespace redstone;
using namespace redstone::worldgen;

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

std::shared_ptr<Mob> spawnMobAt(World &world, const char *typeId, Vec3 pos) {
  auto mob = createMob(world, typeId);
  require(mob != nullptr, std::string("createMob failed for ") + typeId);
  mob->setPos(pos);
  mob->setYHeadRot(mob->yaw);
  world.addEntity(mob);
  return mob;
}

// 铺一层方块作为地面，并重建该区块的四张终态高度图。
void buildPlatform(World &world, int chunkX, int chunkZ, int y,
                   const Block &block) {
  world.loadChunk(chunkX, chunkZ);
  for (int x = chunkX * 16; x < chunkX * 16 + 16; ++x)
    for (int z = chunkZ * 16; z < chunkZ * 16 + 16; ++z)
      world.rawSetBlock(Pos{x, y, z}, block.defaultState());
  world.primeHeightmaps(chunkX, chunkZ);
}

// 把整个区块柱面的所有区段设为同一群系（rough biome 按 Y 取区段）。
void setBiomeAllSections(World &world, int chunkX, int chunkZ,
                         const char *biomeId) {
  for (int sectionY = world.minY() >> 4; sectionY <= (world.maxY() - 1) >> 4;
       ++sectionY) {
    auto biomes = std::make_shared<SectionBiomes>();
    biomes->palette = {std::string(biomeId)};
    biomes->indices.fill(0);
    world.setSectionBiomes(chunkX, sectionY, chunkZ, std::move(biomes));
  }
}

void prepareChunks(World &world, const std::vector<std::pair<int, int>> &chunks,
                   int floorY, const Block &floor, const char *biomeId) {
  for (const auto &[chunkX, chunkZ] : chunks) {
    buildPlatform(world, chunkX, chunkZ, floorY, floor);
    setBiomeAllSections(world, chunkX, chunkZ, biomeId);
  }
}

void runTicks(World &world, int ticks) {
  for (int i = 0; i < ticks; ++i)
    world.tick();
}

std::size_t countMobs(World &world,
                      const std::function<bool(const Entity &)> &predicate = {}) {
  std::size_t count = 0;
  for (const auto &entity : world.entities) {
    if (!entity || entity->isRemoved())
      continue;
    if (dynamic_cast<Mob *>(entity.get()) == nullptr)
      continue;
    if (entity->type().category == MobCategory::Misc)
      continue;
    if (predicate && !predicate(*entity))
      continue;
    ++count;
  }
  return count;
}

std::size_t countMobsByCategory(World &world, MobCategory category) {
  return countMobs(world, [category](const Entity &entity) {
    return entity.type().category == category;
  });
}

std::size_t countMobsInXRange(World &world, double minX, double maxX) {
  return countMobs(world, [minX, maxX](const Entity &entity) {
    return entity.position.x >= minX && entity.position.x < maxX;
  });
}

std::uint64_t categorySpawnCount(World &world, MobCategory category) {
  return world.diagnostics()
      .naturalSpawnStats
      .categorySpawns[static_cast<std::size_t>(category)];
}

// 可控持久化光照夹具（与 S-2 的 P-03 夹具同构）：按 Anvil 半字节格式写入
// PersistedChunkLight，经 World::setChunkPersistedLight 生效，不伪造合成亮度。
class LightMap {
public:
  void set(Pos pos, int blockLight, int skyLight) {
    Section &section = sectionFor(pos.y >> 4);
    const std::size_t index = lightIndex(pos);
    writeNibble(section.block, index, clampLight(blockLight));
    writeNibble(section.sky, index, clampLight(skyLight));
  }

  void apply(World &world, int chunkX, int chunkZ) {
    PersistedChunkLight persisted;
    persisted.isLightOn = true;
    for (auto &[sectionY, section] : sections_) {
      PersistedLightSection out;
      out.sectionY = sectionY;
      out.blockLight = section.block;
      out.skyLight = section.sky;
      persisted.sections.push_back(std::move(out));
    }
    world.setChunkPersistedLight(chunkX, chunkZ, std::move(persisted));
    sections_.clear();
  }

private:
  struct Section {
    std::array<std::uint8_t, 2048> block{};
    std::array<std::uint8_t, 2048> sky{};
  };
  static std::uint8_t clampLight(int value) {
    return static_cast<std::uint8_t>(std::max(0, std::min(15, value)));
  }
  static std::size_t lightIndex(Pos pos) {
    return (static_cast<std::size_t>(pos.y & 15) << 8) |
           (static_cast<std::size_t>(pos.z & 15) << 4) |
           static_cast<std::size_t>(pos.x & 15);
  }
  static void writeNibble(std::array<std::uint8_t, 2048> &data,
                          std::size_t index, std::uint8_t value) {
    std::uint8_t &byteValue = data[index >> 1];
    if ((index & 1u) != 0)
      byteValue = static_cast<std::uint8_t>((byteValue & 0x0fu) | (value << 4));
    else
      byteValue = static_cast<std::uint8_t>((byteValue & 0xf0u) | value);
  }
  Section &sectionFor(int sectionY) { return sections_[sectionY]; }
  std::map<int, Section> sections_;
};

// ===========================================================================
// N-01：全局上限（max * chunks / 289）与持久化怪不计入
// ===========================================================================
void testN01GlobalCap() {
  // (a) 暗室平板：持续 tick 到上限后停刷。
  {
    World world(-64, 320);
    // S-5：本测试只断言 NaturalSpawner；CustomSpawner 有独立 CTest。
    world.rules.spawnPatrols = false;
    world.rules.spawnPhantoms = false;
    world.rules.spawnWanderingTraders = false;
    world.spawnRegistries = gRegistries;
    world.setDifficulty(Difficulty::Normal);
    std::vector<std::pair<int, int>> chunks;
    for (int chunkX = 0; chunkX <= 6; ++chunkX)
      chunks.emplace_back(chunkX, 0);
    prepareChunks(world, chunks, -63, Blocks::STONE, "minecraft:plains");
    spawnPlayer(world, {8.5, -62.0, 8.5});
    require(world.spawnableChunkCount() == 289,
            "single player must provide the 17x17 spawnable chunk count");
    runTicks(world, 200);
    const std::size_t monsters = countMobsByCategory(world, MobCategory::Monster);
    require(monsters > 0, "dark platform must spawn monsters");
    // 原版 canSpawnForCategoryGlobal 每 tick 只在类别过滤时检查一次，随后单个区块
    // 的一次 spawnCategoryForPosition 还能再生成一簇（默认簇上限 4）。因此允许
    // 「单批余量」内的超出，但绝不能继续增长：下面的稳定性断言会固定这一点。
    require(monsters <= 70 + 4,
            "monster count must stay within the batch overshoot of "
            "max * chunks / 289 = 70 (+4 cluster), got " +
                std::to_string(monsters));
    require(monsters >= 70,
            "the dark platform must converge to the global cap, got " +
                std::to_string(monsters));
    require(world.diagnostics().naturalSpawnStats.stateBuilds >= 1,
            "spawn state must be built while a player is online");
    require(world.diagnostics().naturalSpawnStats.categories > 0,
            "filtered spawning categories must be observable");
    const std::size_t cappedMonsters = monsters;
    const std::uint64_t cappedSpawns = categorySpawnCount(world, MobCategory::Monster);
    std::uint64_t spawnTickNs = 0;
    for (int tick = 0; tick < 60; ++tick) {
      world.tick();
      spawnTickNs += world.diagnostics().naturalSpawnStats.lastTickNs;
    }
    require(categorySpawnCount(world, MobCategory::Monster) == cappedSpawns,
            "at the global cap the MONSTER category must stop spawning");
    require(countMobsByCategory(world, MobCategory::Monster) == cappedMonsters,
            "no monster may be added after the global cap is reached");
    std::cout << "[N-01a] monsters=" << monsters << " spawned="
              << world.diagnostics().naturalSpawnStats.spawned << " avg_spawn_tick_us="
              << (spawnTickNs / 60) / 1000.0 << std::endl;
  }
  // (b) 预置满上限：0 新增。
  {
    World world(-64, 320);
    // S-5：本测试只断言 NaturalSpawner；CustomSpawner 有独立 CTest。
    world.rules.spawnPatrols = false;
    world.rules.spawnPhantoms = false;
    world.rules.spawnWanderingTraders = false;
    world.spawnRegistries = gRegistries;
    world.setDifficulty(Difficulty::Normal);
    std::vector<std::pair<int, int>> chunks;
    for (int chunkX = 0; chunkX <= 2; ++chunkX)
      chunks.emplace_back(chunkX, 0);
    prepareChunks(world, chunks, -63, Blocks::STONE, "minecraft:plains");
    spawnPlayer(world, {8.5, -62.0, 8.5});
    for (int i = 0; i < 70; ++i) {
      spawnMobAt(world, "minecraft:zombie",
                 {8.5 + static_cast<double>(i % 40), -62.0,
                  8.5 + static_cast<double>(i / 40)});
    }
    require(countMobsByCategory(world, MobCategory::Monster) == 70,
            "prefill must place exactly 70 monsters");
    world.diagnostics().naturalSpawnStats.reset();
    runTicks(world, 100);
    require(world.diagnostics().naturalSpawnStats.spawned == 0,
            "a prefilled MONSTER cap must reject every new spawn");
    require(countMobsByCategory(world, MobCategory::Monster) == 70,
            "prefilled monsters must stay at 70");
  }
  // (c) 持久化怪不计入全局上限。
  {
    World world(-64, 320);
    // S-5：本测试只断言 NaturalSpawner；CustomSpawner 有独立 CTest。
    world.rules.spawnPatrols = false;
    world.rules.spawnPhantoms = false;
    world.rules.spawnWanderingTraders = false;
    world.spawnRegistries = gRegistries;
    world.setDifficulty(Difficulty::Normal);
    std::vector<std::pair<int, int>> chunks;
    for (int chunkX = 0; chunkX <= 6; ++chunkX)
      chunks.emplace_back(chunkX, 0);
    prepareChunks(world, chunks, -63, Blocks::STONE, "minecraft:plains");
    spawnPlayer(world, {8.5, -62.0, 8.5});
    for (int i = 0; i < 70; ++i) {
      auto mob = spawnMobAt(world, "minecraft:zombie",
                            {40.5 + static_cast<double>(i % 40), -62.0,
                             40.5 + static_cast<double>(i / 40)});
      mob->setPersistenceRequired();
    }
    runTicks(world, 120);
    const std::size_t nonPersistent = countMobs(
        world, [](const Entity &entity) {
          const auto *mob = dynamic_cast<const Mob *>(&entity);
          return entity.type().category == MobCategory::Monster &&
                 mob != nullptr && !mob->isPersistenceRequired();
        });
    require(nonPersistent > 0,
            "persistent monsters must not consume the global MONSTER cap");
    require(nonPersistent <= 70 + 4,
            "non-persistent monsters must still respect the cap (+4 batch)");
  }
  std::cout << "[N-01] global cap holds" << std::endl;
}

// ===========================================================================
// N-02：多人局域上限（LocalMobCapCalculator）
// ===========================================================================
void testN02LocalCap() {
  World world(-64, 320);
  // S-5：本测试只断言 NaturalSpawner；CustomSpawner 有独立 CTest。
  world.rules.spawnPatrols = false;
  world.rules.spawnPhantoms = false;
  world.rules.spawnWanderingTraders = false;
  world.spawnRegistries = gRegistries;
  world.setDifficulty(Difficulty::Normal);
  std::vector<std::pair<int, int>> chunks;
  for (int chunkX = 0; chunkX <= 6; ++chunkX)
    chunks.emplace_back(chunkX, 0);
  for (int chunkX = 10; chunkX <= 18; ++chunkX)
    chunks.emplace_back(chunkX, 0);
  for (int chunkX = 23; chunkX <= 27; ++chunkX)
    chunks.emplace_back(chunkX, 0);
  prepareChunks(world, chunks, -63, Blocks::STONE, "minecraft:plains");
  spawnPlayer(world, {8.5, -62.0, 8.5}, "A");
  spawnPlayer(world, {208.5, -62.0, 8.5}, "B");
  spawnPlayer(world, {408.5, -62.0, 8.5}, "Spectator", /*spectator=*/true);

  // 把 A 周围（区块 0..2、距 A < 128）预置到 70 只普通怪。
  for (int i = 0; i < 70; ++i)
    spawnMobAt(world, "minecraft:zombie",
               {8.5 + static_cast<double>(i % 30), -62.0,
                8.5 + static_cast<double>(i / 30)});
  require(countMobsInXRange(world, 0.0, 160.0) == 70,
          "A region must hold 70 monsters");

  LocalMobCapCalculator localCap(world);
  SpawnState state = createState(world, world.spawnableChunkCount(),
                                 *gRegistries, localCap);
  require(!state.canSpawnForCategoryLocal(MobCategory::Monster, 2, 0),
          "A-side chunk must be locally capped at 70");
  require(state.canSpawnForCategoryLocal(MobCategory::Monster, 16, 0),
          "B-side chunk must still accept monsters");
  require(!state.canSpawnForCategoryLocal(MobCategory::Monster, 25, 0),
          "spectator-only area must never spawn locally");

  world.diagnostics().naturalSpawnStats.reset();
  runTicks(world, 200);
  // 「A 旁」只统计 A 专属且不会被 overlap 区块漂移污染的 x < 64。
  // 区块 0..3 的中心距 B > 128（A 专属，且 A 满额），区块 4 也 A 专属；
  // 区块 5 起进入 A/B 128 格交集（B 未满即可刷怪），其 spawnCategoryForPosition
  // 的组内漂移最多把 x=80 的起点降到 65，因此 x < 64 不会计入 overlap 漂移。
  const std::size_t newNearA = countMobsInXRange(world, 0.0, 64.0) - 70;
  const std::size_t newNearB = countMobsInXRange(world, 160.0, 400.0);
  const std::size_t newNearC = countMobsInXRange(world, 400.0, 600.0);
  require(newNearA == 0,
          "A side must stay capped at 70, got " + std::to_string(newNearA) +
              " extra");
  require(newNearB > 0, "B side must keep spawning monsters");
  require(newNearC == 0,
          "spectator-only area must spawn 0 monsters, got " +
              std::to_string(newNearC));
  require(world.diagnostics().naturalSpawnStats.spawned > 0,
          "session must spawn monsters");
  std::cout << "[N-02] A extra=" << newNearA << " B=" << newNearB
            << " spectator=" << newNearC << std::endl;
}

// ===========================================================================
// N-03：势能电荷（PotentialCalculator / SpawnState::canSpawn）
// ===========================================================================
void testN03Potential() {
  // (a) 纯计算：同点 +INF、近距压制、拉开恢复、0 电荷短路。
  {
    PotentialCalculator potential;
    potential.addCharge({0, 0, 0}, 0.7);
    require(potential.chargeCount() == 1, "one non-zero charge is recorded");
    potential.addCharge({0, 0, 0}, 0.0);
    require(potential.chargeCount() == 1, "zero charge must be dropped");
    require(potential.getPotentialEnergyChange({0, 0, 0}, 0.0) == 0.0,
            "zero query charge returns 0");
    require(std::isinf(potential.getPotentialEnergyChange({0, 0, 0}, 0.7)),
            "same point must report +INF");
    const double atOne = potential.getPotentialEnergyChange({0, 0, 1}, 0.7);
    const double atFour = potential.getPotentialEnergyChange({0, 0, 4}, 0.7);
    require(std::abs(atOne - 0.49) < 1e-12, "distance 1 energy");
    require(std::abs(atFour - 0.1225) < 1e-12, "distance 4 energy");
    require(atOne > 0.15 && atFour <= 0.15,
            "energy budget 0.15 separates distance 1 from distance 4");
  }
  // (b) 灵魂沙峡谷群系：createState 记录现存 enderman 的电荷。
  {
    World world(-64, 320);
    // S-5：本测试只断言 NaturalSpawner；CustomSpawner 有独立 CTest。
    world.rules.spawnPatrols = false;
    world.rules.spawnPhantoms = false;
    world.rules.spawnWanderingTraders = false;
    world.spawnRegistries = gRegistries;
    world.setDifficulty(Difficulty::Normal);
    std::vector<std::pair<int, int>> chunks = {{2, 2}};
    prepareChunks(world, chunks, -63, Blocks::STONE,
                  "minecraft:soul_sand_valley");
    spawnPlayer(world, {8.5, -62.0, 8.5});
    spawnMobAt(world, "minecraft:enderman", {40.5, -62.0, 40.5});

    LocalMobCapCalculator localCap(world);
    SpawnState state = createState(world, world.spawnableChunkCount(),
                                   *gRegistries, localCap);
    require(state.mobCategoryCount(MobCategory::Monster) == 1,
            "existing enderman must be counted");
    require(state.spawnPotential().chargeCount() == 1,
            "soul_sand_valley must add the enderman charge");
    const EntityType &enderman = *entityType("minecraft:enderman");
    // 同点：+INF -> 拒绝。
    require(!state.canSpawn(enderman, {40, -62, 40}, 2, 2),
            "same-point charge must reject spawning");
    // 近距高密度：0.49 / 2 * 0.7 = 0.245 > 0.15 -> 拒绝。
    require(!state.canSpawn(enderman, {42, -62, 40}, 2, 2),
            "near high density must suppress spawning");
    // 距离 4：0.49 / 4 * 0.7 = 0.1225 <= 0.15 -> 恢复。
    require(state.canSpawn(enderman, {44, -62, 40}, 2, 2),
            "spawning must recover once the charge density drops");
    // afterSpawn 在同点追加电荷后，同点再次拒绝。
    auto spawned = createMob(world, "minecraft:enderman");
    require(spawned != nullptr, "enderman factory");
    spawned->setPos({44.5, -62.0, 40.5});
    state.afterSpawn(*spawned, 2, 2);
    require(state.mobCategoryCount(MobCategory::Monster) == 2,
            "afterSpawn increments the category count");
    require(!state.canSpawn(enderman, {44, -62, 40}, 2, 2),
            "afterSpawn must add the charge at the mob position");
  }
  // (c) 无 spawn_costs 的群系（plains）不受势能预算限制。
  {
    World world(-64, 320);
    // S-5：本测试只断言 NaturalSpawner；CustomSpawner 有独立 CTest。
    world.rules.spawnPatrols = false;
    world.rules.spawnPhantoms = false;
    world.rules.spawnWanderingTraders = false;
    world.spawnRegistries = gRegistries;
    std::vector<std::pair<int, int>> chunks = {{2, 2}};
    prepareChunks(world, chunks, -63, Blocks::STONE, "minecraft:plains");
    spawnPlayer(world, {8.5, -62.0, 8.5});
    spawnMobAt(world, "minecraft:enderman", {40.5, -62.0, 40.5});
    LocalMobCapCalculator localCap(world);
    SpawnState state = createState(world, world.spawnableChunkCount(),
                                   *gRegistries, localCap);
    require(state.spawnPotential().empty(),
            "plains configures no spawn_costs");
    require(state.canSpawn(*entityType("minecraft:enderman"),
                           {40, -62, 40}, 2, 2),
            "a biome without spawn_costs allows same-point spawning");
  }
  std::cout << "[N-03] potential calculator enforces energy budget"
            << std::endl;
}

// ===========================================================================
// N-04：400 tick 周期与难度/规则门控
// ===========================================================================
bool categoryIncluded(const std::vector<MobCategory> &categories,
                      MobCategory category) {
  return std::find(categories.begin(), categories.end(), category) !=
         categories.end();
}

void testN04CategoryGating() {
  World world(-64, 320);
  // S-5：本测试只断言 NaturalSpawner；CustomSpawner 有独立 CTest。
  world.rules.spawnPatrols = false;
  world.rules.spawnPhantoms = false;
  world.rules.spawnWanderingTraders = false;
  world.spawnRegistries = gRegistries;
  world.setDifficulty(Difficulty::Normal);
  prepareChunks(world, {{0, 0}}, -63, Blocks::STONE, "minecraft:plains");
  spawnPlayer(world, {8.5, -62.0, 8.5});
  LocalMobCapCalculator localCap(world);
  SpawnState state =
      createState(world, 289, *gRegistries, localCap);

  const auto ordinary = getFilteredSpawningCategories(state, true, true, false);
  require(!categoryIncluded(ordinary, MobCategory::Creature),
          "CREATURE must be excluded outside the 400-tick persistent window");
  require(categoryIncluded(ordinary, MobCategory::Monster),
          "MONSTER must be included with spawnEnemies=true");
  require(!categoryIncluded(ordinary, MobCategory::Misc),
          "MISC must never be a spawning category");

  const auto periodic = getFilteredSpawningCategories(state, true, true, true);
  require(categoryIncluded(periodic, MobCategory::Creature),
          "CREATURE must be included on gameTime % 400 == 0");

  const auto noEnemies =
      getFilteredSpawningCategories(state, true, false, true);
  require(!categoryIncluded(noEnemies, MobCategory::Monster),
          "spawnEnemies=false must drop MONSTER");
  require(categoryIncluded(noEnemies, MobCategory::Creature),
          "spawnEnemies=false must keep friendly categories");

  // 全局上限：预置 70 只后 MONSTER 从类别表消失。
  for (int i = 0; i < 70; ++i)
    spawnMobAt(world, "minecraft:zombie",
               {0.5 + static_cast<double>(i % 15), -62.0,
                0.5 + static_cast<double>(i / 15)});
  LocalMobCapCalculator cappedLocalCap(world);
  SpawnState cappedState =
      createState(world, 289, *gRegistries, cappedLocalCap);
  require(!cappedState.canSpawnForCategoryGlobal(MobCategory::Monster),
          "global cap must exclude MONSTER");
  const auto capped =
      getFilteredSpawningCategories(cappedState, true, true, true);
  require(!categoryIncluded(capped, MobCategory::Monster),
          "capped MONSTER must be filtered out of the category list");
  std::cout << "[N-04] category gating (400 tick / difficulty / rules)"
            << std::endl;
}

void testN04RuleAndDifficultyGates() {
  World world(-64, 320);
  // S-5：本测试只断言 NaturalSpawner；CustomSpawner 有独立 CTest。
  world.rules.spawnPatrols = false;
  world.rules.spawnPhantoms = false;
  world.rules.spawnWanderingTraders = false;
  world.spawnRegistries = gRegistries;
  std::vector<std::pair<int, int>> chunks;
  for (int chunkX = 0; chunkX <= 6; ++chunkX)
    chunks.emplace_back(chunkX, 0);
  prepareChunks(world, chunks, -63, Blocks::STONE, "minecraft:plains");
  spawnPlayer(world, {8.5, -62.0, 8.5});

  // (a) PEACEFUL：敌对类别 0 怪。
  world.setDifficulty(Difficulty::Peaceful);
  world.diagnostics().naturalSpawnStats.reset();
  runTicks(world, 100);
  require(categorySpawnCount(world, MobCategory::Monster) == 0,
          "PEACEFUL must not spawn monsters");
  require(countMobsByCategory(world, MobCategory::Monster) == 0,
          "PEACEFUL must have no monster entity");

  // (b) spawnMonsters=false：敌对类别 0 怪。
  world.setDifficulty(Difficulty::Normal);
  world.rules.spawnMonsters = false;
  world.diagnostics().naturalSpawnStats.reset();
  runTicks(world, 100);
  require(categorySpawnCount(world, MobCategory::Monster) == 0,
          "spawnMonsters=false must not spawn monsters");
  world.rules.spawnMonsters = true;

  // (c) spawnMobs=false：全类别 0 刷出，且不构建 SpawnState。
  world.rules.spawnMobs = false;
  world.diagnostics().naturalSpawnStats.reset();
  runTicks(world, 20);
  require(world.diagnostics().naturalSpawnStats.spawned == 0,
          "spawnMobs=false must spawn nothing");
  require(world.diagnostics().naturalSpawnStats.stateBuilds == 0,
          "spawnMobs=false must not build a spawn state");
  require(world.diagnostics().naturalSpawnStats.skippedDisabled == 20,
          "spawnMobs=false must be observable per tick");
  require(world.diagnostics().naturalSpawnStats.categories == 0,
          "spawnMobs=false must expose an empty category list");
  world.rules.spawnMobs = true;
  std::cout << "[N-04] difficulty/rule gates hold" << std::endl;
}

void testN04CreaturePeriod() {
  World world(-64, 320);
  // S-5：本测试只断言 NaturalSpawner；CustomSpawner 有独立 CTest。
  world.rules.spawnPatrols = false;
  world.rules.spawnPhantoms = false;
  world.rules.spawnWanderingTraders = false;
  world.spawnRegistries = gRegistries;
  world.setDifficulty(Difficulty::Normal);
  std::vector<std::pair<int, int>> chunks;
  for (int chunkZ = 0; chunkZ <= 7; ++chunkZ)
    for (int chunkX = 0; chunkX <= 7; ++chunkX)
      chunks.emplace_back(chunkX, chunkZ);
  prepareChunks(world, chunks, -63, Blocks::GRASS_BLOCK, "minecraft:plains");
  // 给地表以上区段写入 sky=15 的持久化光照：动物规则要求 rawBrightness > 8，
  // 而照明后的亮度也会让怪物规则 fail-closed（N-04 的 CREATURE 周期断言因此干净）。
  for (const auto &[chunkX, chunkZ] : chunks) {
    LightMap light;
    for (int x = chunkX * 16; x < chunkX * 16 + 16; ++x)
      for (int z = chunkZ * 16; z < chunkZ * 16 + 16; ++z)
        for (int y = -64; y <= -48; ++y)
          light.set(Pos{x, y, z}, 0, 15);
    light.apply(world, chunkX, chunkZ);
  }
  spawnPlayer(world, {8.5, -62.0, 8.5});

  world.setGameTime(395);
  std::uint64_t creatureAtPeriodTick = 0;
  for (int step = 0; step < 10; ++step) {
    const std::uint64_t before =
        categorySpawnCount(world, MobCategory::Creature);
    world.tick();
    const std::uint64_t after =
        categorySpawnCount(world, MobCategory::Creature);
    const std::int64_t currentTime = world.gameTime();
    if (currentTime % 400 == 0)
      creatureAtPeriodTick += after - before;
    else
      require(after == before,
              "CREATURE must only spawn when gameTime % 400 == 0, tick " +
                  std::to_string(currentTime));
  }
  // 单个 400 tick 有可能因随机取点落空；直接在 gameTime=400 上多跑几次
  // tickNaturalSpawning 取得统计收敛（仍只在周期点放行 CREATURE）。
  for (int attempt = 0;
       attempt < 40 &&
       categorySpawnCount(world, MobCategory::Creature) == 0;
       ++attempt) {
    world.setGameTime(400);
    world.tickNaturalSpawning();
  }
  require(categorySpawnCount(world, MobCategory::Creature) > 0,
          "CREATURE must spawn on gameTime % 400 == 0 (got " +
              std::to_string(creatureAtPeriodTick) + ")");
  require(countMobsByCategory(world, MobCategory::Creature) > 0,
          "at least one creature entity must exist");
  std::cout << "[N-04] CREATURE periodic spawns="
            << categorySpawnCount(world, MobCategory::Creature) << std::endl;
}

// ===========================================================================
// N-05：24 格禁刷圈、世界出生点、非 EntityTicking 区块
// ===========================================================================
void testN05Rings() {
  // (a) 玩家 24 格内恒不刷；加载 28 格外区块后恢复。
  {
    World world(-64, 320);
    // S-5：本测试只断言 NaturalSpawner；CustomSpawner 有独立 CTest。
    world.rules.spawnPatrols = false;
    world.rules.spawnPhantoms = false;
    world.rules.spawnWanderingTraders = false;
    world.spawnRegistries = gRegistries;
    world.setDifficulty(Difficulty::Normal);
    prepareChunks(world, {{0, 0}}, -63, Blocks::STONE, "minecraft:plains");
    spawnPlayer(world, {8.5, -62.0, 8.5});
    world.diagnostics().naturalSpawnStats.reset();
    runTicks(world, 300);
    require(world.diagnostics().naturalSpawnStats.spawned == 0,
            "positions within 24 blocks of the player must never spawn");
    require(countMobs(world) == 0, "24-block ring must hold 0 mobs");

    prepareChunks(world, {{2, 0}}, -63, Blocks::STONE, "minecraft:plains");
    world.diagnostics().naturalSpawnStats.reset();
    runTicks(world, 200);
    require(world.diagnostics().naturalSpawnStats.spawned > 0,
            "a chunk 28+ blocks away must spawn again");
  }
  // (b) 世界出生点 24 格内不刷；移走后恢复。
  {
    World world(-64, 320);
    // S-5：本测试只断言 NaturalSpawner；CustomSpawner 有独立 CTest。
    world.rules.spawnPatrols = false;
    world.rules.spawnPhantoms = false;
    world.rules.spawnWanderingTraders = false;
    world.spawnRegistries = gRegistries;
    world.setDifficulty(Difficulty::Normal);
    prepareChunks(world, {{2, 0}}, -63, Blocks::STONE, "minecraft:plains");
    spawnPlayer(world, {8.5, -62.0, 8.5});
    world.setWorldSpawn({40, -62, 8});
    world.diagnostics().naturalSpawnStats.reset();
    runTicks(world, 300);
    require(world.diagnostics().naturalSpawnStats.spawned == 0,
            "positions within 24 blocks of world spawn must never spawn");
    world.setWorldSpawn({2000, 64, 2000});
    world.diagnostics().naturalSpawnStats.reset();
    runTicks(world, 200);
    require(world.diagnostics().naturalSpawnStats.spawned > 0,
            "moving world spawn away must restore spawning");
  }
  // (c) 非 EntityTicking 区块不刷（entityTickPositionReady 的票据等价物）。
  {
    World world(-64, 320);
    // S-5：本测试只断言 NaturalSpawner；CustomSpawner 有独立 CTest。
    world.rules.spawnPatrols = false;
    world.rules.spawnPhantoms = false;
    world.rules.spawnWanderingTraders = false;
    world.spawnRegistries = gRegistries;
    world.setDifficulty(Difficulty::Normal);
    std::vector<std::pair<int, int>> chunks;
    for (int chunkX = 0; chunkX <= 7; ++chunkX)
      chunks.emplace_back(chunkX, 0);
    prepareChunks(world, chunks, -63, Blocks::STONE, "minecraft:plains");
    spawnPlayer(world, {8.5, -62.0, 8.5});
    world.observers().entityTickPositionReady = [](Pos pos) {
      const int chunkX = pos.x >> 4;
      const int chunkZ = pos.z >> 4;
      return !(chunkX == 2 && chunkZ == 0);
    };
    int spawnedInNonTickingChunk = 0;
    world.observers().entityAddedObserver = [&](const Entity &entity) {
      if (dynamic_cast<const Mob *>(&entity) == nullptr)
        return;
      const int cx = static_cast<int>(std::floor(entity.position.x)) >> 4;
      const int cz = static_cast<int>(std::floor(entity.position.z)) >> 4;
      if (cx == 2 && cz == 0)
        ++spawnedInNonTickingChunk;
    };
    world.diagnostics().naturalSpawnStats.reset();
    runTicks(world, 300);
    world.observers().entityAddedObserver = nullptr;
    require(world.diagnostics().naturalSpawnStats.skippedNotEntityTicking > 0,
            "non entity-ticking chunk must be observed and skipped");
    require(spawnedInNonTickingChunk == 0,
            "non entity-ticking chunk must spawn 0 mobs");
    require(countMobs(world) > 0, "other chunks must still spawn");
  }
  std::cout << "[N-05] 24-block ring / world spawn / entity-ticking gates"
            << std::endl;
}

// ===========================================================================
// N-06：阶段序（刷怪先于实体刻）与无玩家零开销
// ===========================================================================
void testN06OrderAndNoPlayer() {
  // (a) 刷怪在 tickChunks 最前面：同一 tick 内新增的 Mob 已被 tickEntities 推进。
  {
    World world(-64, 320);
    // S-5：本测试只断言 NaturalSpawner；CustomSpawner 有独立 CTest。
    world.rules.spawnPatrols = false;
    world.rules.spawnPhantoms = false;
    world.rules.spawnWanderingTraders = false;
    world.spawnRegistries = gRegistries;
    world.setDifficulty(Difficulty::Normal);
    std::vector<std::pair<int, int>> chunks;
    for (int chunkX = 0; chunkX <= 7; ++chunkX)
      chunks.emplace_back(chunkX, 0);
    prepareChunks(world, chunks, -63, Blocks::STONE, "minecraft:plains");
    spawnPlayer(world, {8.5, -62.0, 8.5});
    world.rules.randomTickSpeed = 0;
    bool sawSpawn = false;
    for (int tick = 0; tick < 60 && !sawSpawn; ++tick) {
      std::set<int> before;
      for (const auto &entity : world.entities)
        if (entity)
          before.insert(entity->id);
      world.tick();
      for (const auto &entity : world.entities) {
        if (!entity || before.contains(entity->id))
          continue;
        const auto *mob = dynamic_cast<const Mob *>(entity.get());
        if (mob == nullptr)
          continue;
        sawSpawn = true;
        require(mob->tickCount == 1,
                "a mob spawned in tickChunks must be ticked by the same "
                "tick's tickEntities (got tickCount " +
                    std::to_string(mob->tickCount) + ")");
        require(mob->noActionTime >= 1,
                "same-tick Mob.serverAiStep must have advanced noActionTime");
      }
    }
    require(sawSpawn, "N-06 fixture must produce at least one spawn");
    require(world.diagnostics().randomTickStats.chunksVisited == 0,
            "spawn must run before the random-tick early return "
            "(randomTickSpeed=0)");
    std::cout << "[N-06] spawn precedes entity ticks" << std::endl;
  }
  // (b) 无玩家：0 次候选、0 次 state 构建、0 刷出。
  {
    World world(-64, 320);
    // S-5：本测试只断言 NaturalSpawner；CustomSpawner 有独立 CTest。
    world.rules.spawnPatrols = false;
    world.rules.spawnPhantoms = false;
    world.rules.spawnWanderingTraders = false;
    world.spawnRegistries = gRegistries;
    world.setDifficulty(Difficulty::Normal);
    prepareChunks(world, {{0, 0}}, -63, Blocks::STONE, "minecraft:plains");
    auto &nsStats = world.diagnostics().naturalSpawnStats;
    nsStats.reset();
    std::uint64_t offlineTickNs = 0;
    for (int tick = 0; tick < 1000; ++tick) {
      world.tick();
      offlineTickNs += nsStats.lastTickNs;
    }
    require(nsStats.ticks == 1000,
            "each tick must be observed");
    require(nsStats.skippedNoPlayers == 1000,
            "no-player worlds must take the early return");
    require(nsStats.stateBuilds == 0,
            "no-player worlds must not build a spawn state");
    require(nsStats.candidates == 0,
            "no-player worlds must not collect candidate chunks");
    require(nsStats.spawned == 0,
            "no-player worlds must spawn nothing");
    std::cout << "[N-06] no-player path builds nothing, avg_spawn_tick_ns="
              << offlineTickNs / 1000 << std::endl;
  }
}

// ===========================================================================
// N-07：与默认异步光照协作
// ===========================================================================
struct DarkRoomLightFixture {
  World world{-64, 320};
  static constexpr int kChunkX = 2;
  static constexpr int kChunkZ = 2;
  static constexpr int kFloorY = -63;
  static constexpr int kCeilingY = -57;
  static constexpr int kInteriorMinX = 33;
  static constexpr int kInteriorMaxX = 46;
  static constexpr int kInteriorMinZ = 33;
  static constexpr int kInteriorMaxZ = 46;

  bool pumpUntilComplete(int timeoutMs) {
    const auto deadline =
        std::chrono::steady_clock::now() + std::chrono::milliseconds(timeoutMs);
    for (;;) {
      if (world.lightService())
        world.lightService()->flushAndWait(std::chrono::milliseconds(50));
      world.drainLightPublications();
      bool allComplete = true;
      for (int chunkX = 1; chunkX <= 3 && allComplete; ++chunkX) {
        for (int chunkZ = 1; chunkZ <= 3 && allComplete; ++chunkZ) {
          const auto status =
              world.lightService()->chunkStatus(chunkX, chunkZ);
          if (!status.loaded || !status.complete || status.pending)
            allComplete = false;
        }
      }
      if (allComplete)
        return true;
      if (std::chrono::steady_clock::now() >= deadline)
        return false;
      std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
  }

  void build(LightWorkerOptions options) {
    // Use world.seed = 1 (without reseeding world.random) so chunk (2, 2) at
    // y=-62 (< 40) is not a slime chunk (seed 0 makes (2, 2) a slime chunk
    // where slimes ignore torch light).
    world.seed = 1;
    world.spawnRegistries = gRegistries;
    world.setDifficulty(Difficulty::Normal);
    world.enableLighting(options);
    for (int chunkX = 1; chunkX <= 3; ++chunkX)
      for (int chunkZ = 1; chunkZ <= 3; ++chunkZ) {
        world.loadChunk(chunkX, chunkZ);
        setBiomeAllSections(world, chunkX, chunkZ, "minecraft:plains");
      }
    const BlockState stone = Blocks::STONE.defaultState();
    for (int x = 32; x <= 47; ++x)
      for (int z = 32; z <= 47; ++z)
        world.rawSetBlock(Pos{x, kFloorY, z}, stone);
    for (int x = 32; x <= 47; ++x)
      for (int z = 32; z <= 47; ++z)
        world.rawSetBlock(Pos{x, kCeilingY, z}, stone);
    for (int y = kFloorY; y <= kCeilingY; ++y) {
      for (int z = 32; z <= 47; ++z) {
        world.rawSetBlock(Pos{32, y, z}, stone);
        world.rawSetBlock(Pos{47, y, z}, stone);
      }
      for (int x = 32; x <= 47; ++x) {
        world.rawSetBlock(Pos{x, y, 32}, stone);
        world.rawSetBlock(Pos{x, y, 47}, stone);
      }
    }
    for (int chunkX = 1; chunkX <= 3; ++chunkX)
      for (int chunkZ = 1; chunkZ <= 3; ++chunkZ) {
        // rawSetBlock 不维护高度图；刷怪取点依赖 WORLD_SURFACE，因此必须重建。
        world.primeHeightmaps(chunkX, chunkZ);
        world.reloadChunkLight(chunkX, chunkZ);
      }
    spawnPlayer(world, {8.5, -62.0, 8.5});
  }
};

void testN07AsyncLight() {
  DarkRoomLightFixture fixture;
  LightWorkerOptions paused;
  paused.batchWindowMs = 0;
  paused.startPausedForTesting = true;
  fixture.build(paused);

  // (a) 光照尚未发布：区块被跳过并计数，0 刷出、不崩溃。
  fixture.world.diagnostics().naturalSpawnStats.reset();
  runTicks(fixture.world, 5);
  require(fixture.world.diagnostics().naturalSpawnStats.skippedNoLight > 0,
          "unpublished light chunks must be skipped and counted");
  require(fixture.world.diagnostics().naturalSpawnStats.spawned == 0,
          "unpublished light must not spawn anything");
  require(countMobs(fixture.world) == 0,
          "no mob may exist before light publication");

  // (b) 恢复光照：暗室可刷怪。
  fixture.world.lightService()->resumeForTesting();
  require(fixture.pumpUntilComplete(20000),
          "light must converge after resume");
  require(fixture.world.skyBrightness({40, -62, 40}).value_or(-1) == 0,
          "dark room sky light must be 0 after publication");
  require(fixture.world.blockBrightness({40, -62, 40}).value_or(-1) == 0,
          "dark room block light must be 0 after publication");
  fixture.world.diagnostics().naturalSpawnStats.reset();
  runTicks(fixture.world, 200);
  require(fixture.world.diagnostics().naturalSpawnStats.spawned > 0,
          "lit dark room must spawn monsters");
  const auto insideRoom = [](const Vec3 &pos) {
    return pos.x >= 33.0 && pos.x < 47.0 && pos.z >= 33.0 && pos.z < 47.0 &&
           pos.y >= -62.5 && pos.y < -57.5;
  };
  std::size_t insideRoomMobs = 0;
  for (const auto &entity : fixture.world.entities) {
    if (!entity || entity->isRemoved())
      continue;
    if (dynamic_cast<Mob *>(entity.get()) != nullptr &&
        entity->type().category != MobCategory::Misc &&
        insideRoom(entity->position))
      ++insideRoomMobs;
  }
  require(insideRoomMobs > 0,
          "at least one monster must be inside the dark room volume");

  // (c) 插火把：14x14 的暗室需要四个角各一支火把（光照按 6 邻域每格衰减 1，
  // 单支火把的曼哈顿半径只有 14），几何/光照重算后立刻停刷。
  const std::array<Pos, 4> torchPositions = {Pos{36, -62, 36}, Pos{43, -62, 36},
                                             Pos{36, -62, 43}, Pos{43, -62, 43}};
  for (const Pos torchPos : torchPositions) {
    require(fixture.world.setBlock(torchPos, BlockState("minecraft:torch")),
            "torch placement must succeed");
    require(fixture.world.blockBrightness(torchPos).value_or(0) >= 13 ||
                fixture.world.lightService() != nullptr,
            "torch must publish a block light source");
  }
  fixture.world.reloadChunkLight(DarkRoomLightFixture::kChunkX,
                                 DarkRoomLightFixture::kChunkZ);
  require(fixture.pumpUntilComplete(20000),
          "light must converge after the torches are placed");
  for (const Pos torchPos : torchPositions)
    require(fixture.world.blockBrightness(torchPos).value_or(0) >= 13,
            "torch must publish block light 14 at its own position");
  // 火把必须覆盖整个暗室（角点也受光），否则「停刷」可能只是随机取点落空。
  for (const Pos probe : {Pos{33, -62, 33}, Pos{46, -62, 46},
                          Pos{33, -62, 46}, Pos{46, -62, 33},
                          Pos{39, -62, 39}}) {
    require(fixture.world.maxLocalRawBrightness(probe) > 0,
            "torch light must cover room probe at " +
                std::to_string(probe.x) + "," + std::to_string(probe.z));
  }
  std::set<int> idsBeforeTorch;
  for (const auto &entity : fixture.world.entities)
    if (entity)
      idsBeforeTorch.insert(entity->id);
  runTicks(fixture.world, 40);
  // 只断言暗室体积内 0 新增：屋顶上表面属于露天世界表面，26.1 的史莱姆谓词
  //（slime chunk + y < 40）本来就不做光照检查，因此屋顶刷史莱姆是原版行为，
  // 不能拿它来判定「火把停刷」。
  for (const auto &entity : fixture.world.entities) {
    if (!entity || idsBeforeTorch.contains(entity->id))
      continue;
    if (dynamic_cast<Mob *>(entity.get()) == nullptr)
      continue;
    require(!insideRoom(entity->position),
            "a torch must stop spawning inside the dark room, got " +
                entity->typeName() + " at " +
                std::to_string(entity->position.x) + "," +
                std::to_string(entity->position.y) + "," +
                std::to_string(entity->position.z));
  }
  std::cout << "[N-07] async light: skipped->spawn->torch-stop, spawned="
            << fixture.world.diagnostics().naturalSpawnStats.spawned << std::endl;
}

void testBugFixesAndStructurePersistence() {
  // 1. getRandomPosWithin: never exceeds highestTaken + 1.
  {
    World world(-64, 320);
    buildPlatform(world, 0, 0, 63, Blocks::STONE);
    const int highest = world.height(HeightmapType::WorldSurface, 4, 4);
    require(highest == 63, "highestTaken must be 63");
    for (int i = 0; i < 400; ++i) {
      const Pos p = getRandomPosWithin(world, 0, 0);
      require(p.y >= world.minY() && p.y <= 64,
              "getRandomPosWithin must stay within [minY, highestTaken + 1]");
    }
  }

  // 2. spawnCategoryForPosition: isRedstoneConductor vs non-conductor full block (OAK_LEAVES).
  {
    World world(-64, 320);
    world.rules.spawnPatrols = false;
    world.rules.spawnPhantoms = false;
    world.rules.spawnWanderingTraders = false;
    world.spawnRegistries = gRegistries;
    world.setDifficulty(Difficulty::Normal);
    prepareChunks(world, {{2, 0}}, 63, Blocks::STONE, "minecraft:plains");
    world.rawSetBlock(Pos{40, 64, 8}, Blocks::OAK_LEAVES.defaultState());
    world.rawSetBlock(Pos{40, 65, 8}, Blocks::STONE.defaultState());
    spawnPlayer(world, {8.5, 64.0, 8.5});
    LocalMobCapCalculator localCap;
    SpawnState state = createState(world, 289, *gRegistries, localCap);
    // Starting on OAK_LEAVES (not a redstone conductor) is NOT skipped, while STONE IS skipped.
    require(!isRedstoneConductor(Blocks::OAK_LEAVES.defaultState()),
            "oak_leaves must not be a redstone conductor");
    require(isRedstoneConductor(Blocks::STONE.defaultState()),
            "stone must be a redstone conductor");
    spawnCategoryForPosition(world, MobCategory::Monster, 2, 0, Pos{40, 65, 8},
                             state, *gRegistries);
    require(countMobsByCategory(world, MobCategory::Monster) == 0,
            "redstone conductor start position must skip spawning");
  }

  // 3. isRightDistanceToPlayerAndSpawnPoint: Nether ignores Overworld worldSpawn 24-block exclusion.
  {
    World nether(netherDimensionType(), 1000000, "minecraft:the_nether");
    nether.setWorldSpawn(Pos{0, 64, 0});
    nether.setWorldSpawnDimension("minecraft:overworld");
    require(isRightDistanceToPlayerAndSpawnPoint(nether, 0, 0, Pos{0, 64, 0},
                                                 1000.0),
            "Nether must not apply Overworld worldSpawn 24-block exclusion");
    World overworld(-64, 320);
    overworld.setWorldSpawn(Pos{0, 64, 0});
    overworld.setWorldSpawnDimension("minecraft:overworld");
    require(!isRightDistanceToPlayerAndSpawnPoint(overworld, 0, 0, Pos{0, 64, 0},
                                                  1000.0),
            "Overworld must apply worldSpawn 24-block exclusion");
  }

  // 4. Bat heightmap off-by-1: SHORT_GRASS at y=63 (WorldSurface=63 -> firstAvailable=64) allows y=63.
  {
    World world(-64, 320);
    buildPlatform(world, 0, 0, 62, Blocks::STONE);
    world.rawSetBlock(Pos{4, 63, 4}, Blocks::SHORT_GRASS.defaultState());
    world.primeHeightmaps(0, 0);
    require(world.height(HeightmapType::WorldSurface, 4, 4) == 63,
            "WorldSurface highestTaken is 63");
    int passedAt63 = 0;
    for (int i = 0; i < 200; ++i) {
      if (SpawnPlacements::instance().checkSpawnRules(
              *entityType("minecraft:bat"), world, gRegistries,
              EntitySpawnReason::Natural, Pos{4, 63, 4}, world.random)) {
        ++passedAt63;
      }
      require(!SpawnPlacements::instance().checkSpawnRules(
                  *entityType("minecraft:bat"), world, gRegistries,
                  EntitySpawnReason::Natural, Pos{4, 64, 4}, world.random),
              "Bat at y == firstAvailable (64) must fail");
    }
    require(passedAt63 > 0, "Bat at y == highestTaken (63 < firstAvailable 64) must pass");
  }

  // 5. parseMobSpawnerData weight/count validation via WorldgenRegistries::loadFromDirectory.
  {
    namespace fs = std::filesystem;
    const fs::path wgDir = fs::current_path() / "spawner-bounds-scratch";
    fs::remove_all(wgDir);
    fs::create_directories(wgDir / "biome");
    {
      std::ofstream out(wgDir / "biome" / "bounds_test.json");
      out << R"({
        "has_precipitation": false,
        "temperature": 0.5,
        "downfall": 0.5,
        "spawners": {
          "monster": [{"type": "minecraft:zombie", "weight": 10, "minCount": 4, "maxCount": 2}]
        },
        "spawn_costs": {}
      })";
    }
    const WorldgenRegistries reg = WorldgenRegistries::loadFromDirectory(wgDir);
    const BiomeSpawnSettings *bs =
        reg.findBiomeSpawnSettings("minecraft:bounds_test");
    require(bs != nullptr, "bounds_test biome loaded");
    const auto &monsters = bs->spawns(MobCategory::Monster);
    require(monsters.size() == 1 && monsters[0].minCount == 4 &&
                monsters[0].maxCount == 4,
            "parseMobSpawnerData must clamp maxCount >= minCount");

    {
      std::ofstream out(wgDir / "biome" / "bounds_test.json");
      out << R"({
        "has_precipitation": false,
        "temperature": 0.5,
        "downfall": 0.5,
        "spawners": {
          "monster": [{"type": "minecraft:zombie", "weight": -1, "minCount": 1, "maxCount": 2}]
        },
        "spawn_costs": {}
      })";
    }
    bool threw = false;
    try {
      (void)WorldgenRegistries::loadFromDirectory(wgDir);
    } catch (const std::exception &) {
      threw = true;
    }
    require(threw, "parseMobSpawnerData must reject negative weight");
    fs::remove_all(wgDir);
  }

  // 6. ChunkStructureData .mca save/reload round-trip preserving fortress & swamp_hut mobsAt.
  {
    namespace fs = std::filesystem;
    const fs::path regionDir = fs::current_path() / "structure-roundtrip-scratch";
    fs::remove_all(regionDir);
    fs::create_directories(regionDir);

    ProtoChunk proto(ChunkTicketPos{0, 0}, -64, 384);
    proto.setPersistedStatus(ChunkStatusId::Full);
    for (int i = 0; i < proto.sectionCount(); ++i)
      proto.section(i).setSectionY(static_cast<std::int8_t>(proto.minSectionY() + i));
    proto.setBlockState(4, 64, 4, Blocks::NETHER_BRICKS.defaultState());

    StructureStart fortress;
    fortress.structureId = "minecraft:fortress";
    fortress.chunkPos = {0, 0};
    StructurePiece piece;
    piece.boundingBox = BoundingBox{0, 60, 0, 15, 80, 15};
    piece.templateId = "minecraft:fortress_corridor";
    fortress.pieces.push_back(piece);
    setStructureStart(proto, fortress);
    addStructureReference(proto, "minecraft:fortress", ChunkTicketPos{0, 0});

    StructureStart hut;
    hut.structureId = "minecraft:swamp_hut";
    hut.chunkPos = {0, 0};
    StructurePiece hutPiece;
    hutPiece.boundingBox = BoundingBox{2, 64, 2, 10, 72, 10};
    hut.pieces.push_back(hutPiece);
    setStructureStart(proto, hut);
    addStructureReference(proto, "minecraft:swamp_hut", ChunkTicketPos{0, 0});

    const nbt::RootTag root = encodeProtoChunkToNbt(proto, 0);
    const std::vector<std::uint8_t> nbtBytes = terrain::encodeChunkNbt(root);
    const region::WriteResult wr = region::writeChunkNbt(regionDir, 0, 0, nbtBytes, 1);
    require(wr.wrote, "region writeChunkNbt must succeed");

    World reloaded(-64, 320);
    {
      WorldChunkManager manager(reloaded, regionDir, 4, 4);
      manager.setForced(ChunkTicketPos{0, 0}, true);
      for (int i = 0; i < 100 && !reloaded.isChunkLoaded(0, 0); ++i) {
        manager.serverTick(false, false);
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
      }
      require(reloaded.isChunkLoaded(0, 0),
              "chunk (0,0) must load via WorldChunkManager");

      const WeightedSpawnList list = mobsAt(
          reloaded, *gRegistries, MobCategory::Monster, Pos{4, 65, 4},
          "minecraft:nether_wastes");
      require(list.contains(MobSpawnerData{"minecraft:blaze", 2, 3, 10}),
              "reloaded fortress chunk must preserve mobsAt(blaze)");
      require(
          structureWithPieceAt(reloaded, Pos{5, 66, 5}, "minecraft:swamp_hut")
              .has_value(),
          "reloaded swamp_hut chunk must preserve piece bounding box");
    }
    fs::remove_all(regionDir);
  }

  // 7. skyDarken day/night computation from Overworld WorldClock.
  {
    require(overworldSkyDarkenForTicks(1000) == 0, "day skyDarken == 0");
    require(overworldSkyDarkenForTicks(6000) == 0, "noon skyDarken == 0");
    require(overworldSkyDarkenForTicks(13000) >= 5, "night skyDarken >= 5");
    require(overworldSkyDarkenForTicks(18000) == 11, "midnight skyDarken == 11");
  }
  std::cout << "[Pass2-regressions] all regressions passed" << std::endl;
}

} // namespace

int main(int argc, char **argv) {
  try {
    if (argc < 2) {
      std::cerr << "usage: natural_spawner_tests <worldgen26_1>" << '\n';
      return 1;
    }
    const WorldgenRegistries registries =
        WorldgenRegistries::loadFromDirectory(argv[1]);
    gRegistries = &registries;

    testN01GlobalCap();
    testN02LocalCap();
    testN03Potential();
    testN04CategoryGating();
    testN04RuleAndDifficultyGates();
    testN04CreaturePeriod();
    testN05Rings();
    testN06OrderAndNoPlayer();
    testN07AsyncLight();
    testBugFixesAndStructurePersistence();
    std::cout << "natural spawner tests passed" << std::endl;
    return 0;
  } catch (const std::exception &error) {
    std::cerr << "natural spawner test failure: " << error.what() << '\n';
    return 1;
  }
}
