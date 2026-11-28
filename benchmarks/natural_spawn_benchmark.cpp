// S-6 运行期自然刷怪开销基准（不发包、不落盘、不启动官方服务端）。
//
// 口径（docs/spawn/mob_spawning_testing_plan.md 第 3 节）：
//   * 有玩家：暗室平板 + 1 名非旁观者玩家，预热到全局上限后统计稳态 N（默认 1000）
//     刻的 World::naturalSpawnStats.lastTickNs —— 该值只覆盖
//     World::tickNaturalSpawning 本身（createState + 候选区块 + spawnForChunk），
//     不含方块刻/随机刻/实体刻；门槛为单刻 < 0.3 ms。
//   * 无玩家：同一平板去掉玩家跑 N 刻，验证 0 次 SpawnState 构建、0 个候选区块、
//     0 只刷出，并记录刷怪段均值，作为「无玩家零开销」的回归证据。
//
// 夹具与 tests/natural_spawner_tests.cpp 的 N-01 一致：7 个区块的石头地面
// （y=-63）+ plains 群系 + 玩家 (8.5,-62,8.5)；单人 spawnableChunkCount=289，
// MONSTER 全局上限 = 70 * 289 / 289 = 70。夹具没有 LightService，亮度按原版
// 「未照明 = 0」处理（S-2 语义），因此暗室可以直接刷怪。
//
// 所有输出都是实测值；未达标时只打印 FAIL 与数值，绝不为达标调整夹具或跳过计时。
#include "redstone/world/block/block.hpp"
#include "redstone/world/level/engine.hpp"
#include "redstone/world/level/world_diagnostics.hpp"
#include "redstone/world/entity/entity.hpp"
#include "redstone/world/entity/mob.hpp"
#include "redstone/world/entity/player.hpp"
#include "redstone/world/levelgen/worldgen.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <memory>
#include <numeric>
#include <string>
#include <utility>
#include <vector>

namespace {

using namespace redstone;
using namespace redstone::worldgen;

const WorldgenRegistries *gRegistries = nullptr;

[[noreturn]] void fatal(const std::string &message) {
  std::fprintf(stderr, "natural_spawn_benchmark: %s\n", message.c_str());
  std::exit(1);
}

void require(bool condition, const std::string &message) {
  if (!condition)
    fatal(message);
}

std::shared_ptr<ServerPlayer> spawnPlayer(World &world, Vec3 pos,
                                          const char *name = "Tester",
                                          bool spectator = false) {
  auto player = std::make_shared<ServerPlayer>(world, pos, name);
  player->setSpectator(spectator);
  world.addEntity(player);
  return player;
}

// 铺一层方块作为地面，并重建该区块的四张终态高度图（同 N-01 夹具）。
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

constexpr int kPlateChunks = 7;
constexpr int kPlateFloorY = -63;
constexpr int kMonsterCap = 70;

std::size_t countMobsByCategory(World &world, MobCategory category) {
  std::size_t count = 0;
  for (const auto &entity : world.entities) {
    if (!entity || entity->isRemoved())
      continue;
    if (dynamic_cast<Mob *>(entity.get()) == nullptr)
      continue;
    if (entity->type().category != category)
      continue;
    ++count;
  }
  return count;
}

double percentileFromSorted(const std::vector<double> &sorted, double p) {
  if (sorted.empty())
    return 0.0;
  const double idx = p * static_cast<double>(sorted.size() - 1);
  const auto lo = static_cast<std::size_t>(std::floor(idx));
  const auto hi = static_cast<std::size_t>(std::ceil(idx));
  if (lo == hi)
    return sorted[lo];
  const double frac = idx - static_cast<double>(lo);
  return sorted[lo] * (1.0 - frac) + sorted[hi] * frac;
}

// 每刻的 World::naturalSpawnStats.lastTickNs 采样 + 该窗口内的累计计数增量。
struct TickWindow {
  std::vector<double> samplesNs;
  std::vector<double> candidateSamples;
  std::uint64_t ticks = 0;
  std::uint64_t stateBuilds = 0;
  std::uint64_t spawned = 0;
  std::uint64_t chunksVisited = 0;
  std::uint64_t skippedNoPlayers = 0;
  std::uint64_t skippedNoLight = 0;
  std::uint64_t skippedNotEntityTicking = 0;
  std::uint64_t spawnableChunkCount = 0;
  std::uint64_t candidatesLast = 0;
  std::uint64_t candidatesMax = 0;
  std::size_t monstersAtStart = 0;
  std::size_t monstersAtEnd = 0;

  void sortSamples() {
    std::sort(samplesNs.begin(), samplesNs.end());
    std::sort(candidateSamples.begin(), candidateSamples.end());
  }
  double meanNs() const {
    if (samplesNs.empty())
      return 0.0;
    double sum = 0.0;
    for (double value : samplesNs)
      sum += value;
    return sum / static_cast<double>(samplesNs.size());
  }
  double medianNs() const { return percentileFromSorted(samplesNs, 0.50); }
  double p95Ns() const { return percentileFromSorted(samplesNs, 0.95); }
  double maxNs() const { return samplesNs.empty() ? 0.0 : samplesNs.back(); }
  double candidatesMedian() const {
    return percentileFromSorted(candidateSamples, 0.50);
  }
};

TickWindow measure(World &world, int ticks) {
  TickWindow window;
  window.samplesNs.reserve(static_cast<std::size_t>(ticks));
  window.candidateSamples.reserve(static_cast<std::size_t>(ticks));
  window.monstersAtStart = countMobsByCategory(world, MobCategory::Monster);
  const NaturalSpawnStats before = world.diagnostics().naturalSpawnStats;
  for (int i = 0; i < ticks; ++i) {
    world.tick();
    const auto &stats = world.diagnostics().naturalSpawnStats;
    window.samplesNs.push_back(static_cast<double>(stats.lastTickNs));
    window.candidateSamples.push_back(static_cast<double>(stats.candidates));
    window.candidatesLast = stats.candidates;
    window.candidatesMax = std::max(window.candidatesMax, stats.candidates);
    window.spawnableChunkCount = stats.spawnableChunkCount;
  }
  const NaturalSpawnStats &after = world.diagnostics().naturalSpawnStats;
  window.ticks = after.ticks - before.ticks;
  window.stateBuilds = after.stateBuilds - before.stateBuilds;
  window.spawned = after.spawned - before.spawned;
  window.chunksVisited = after.chunksVisited - before.chunksVisited;
  window.skippedNoPlayers = after.skippedNoPlayers - before.skippedNoPlayers;
  window.skippedNoLight = after.skippedNoLight - before.skippedNoLight;
  window.skippedNotEntityTicking =
      after.skippedNotEntityTicking - before.skippedNotEntityTicking;
  window.monstersAtEnd = countMobsByCategory(world, MobCategory::Monster);
  window.sortSamples();
  return window;
}

// 无玩家 / 有玩家的暗室平板夹具：每次调用都从空世界重建，避免跨组污染。
struct PlateFixture {
  World world{overworldDimensionType().minY,
              overworldDimensionType().minY + overworldDimensionType().height};

  PlateFixture() {
    world.spawnRegistries = gRegistries;
    world.setDifficulty(Difficulty::Normal);
    for (int chunkX = 0; chunkX < kPlateChunks; ++chunkX) {
      buildPlatform(world, chunkX, 0, kPlateFloorY, Blocks::STONE);
      setBiomeAllSections(world, chunkX, 0, "minecraft:plains");
    }
  }
};

void printRunLine(int run, bool withPlayer, const TickWindow &w,
                  std::uint64_t warmupTicks, std::size_t warmupMonsters) {
  std::printf(
      "run=%d players=%d ticks=%llu warmup_ticks=%llu warmup_monsters=%zu "
      "monsters_start=%zu monsters_end=%zu spawnable_chunks=%llu "
      "mean_us=%.4f median_us=%.4f p95_us=%.4f max_us=%.4f "
      "state_builds=%llu candidates_last=%llu candidates_median=%.0f "
      "candidates_max=%llu chunks_visited=%llu spawned=%llu "
      "skipped_no_players=%llu skipped_no_light=%llu "
      "skipped_not_entity_ticking=%llu\n",
      run, withPlayer ? 1 : 0, static_cast<unsigned long long>(w.ticks),
      static_cast<unsigned long long>(warmupTicks), warmupMonsters,
      w.monstersAtStart, w.monstersAtEnd,
      static_cast<unsigned long long>(w.spawnableChunkCount), w.meanNs() / 1000.0,
      w.medianNs() / 1000.0, w.p95Ns() / 1000.0, w.maxNs() / 1000.0,
      static_cast<unsigned long long>(w.stateBuilds),
      static_cast<unsigned long long>(w.candidatesLast),
      w.candidatesMedian(),
      static_cast<unsigned long long>(w.candidatesMax),
      static_cast<unsigned long long>(w.chunksVisited),
      static_cast<unsigned long long>(w.spawned),
      static_cast<unsigned long long>(w.skippedNoPlayers),
      static_cast<unsigned long long>(w.skippedNoLight),
      static_cast<unsigned long long>(w.skippedNotEntityTicking));
  std::fflush(stdout);
}

} // namespace

int main(int argc, char **argv) {
  if (argc < 2) {
    std::fprintf(stderr,
                 "usage: natural_spawn_benchmark <assets/worldgen26_1> "
                 "[--ticks N] [--warmup-max N] [--repeat N]\n"
                 "       ticks/warmup-max/repeat default to 1000/800/3.\n");
    return 2;
  }
  const std::string assetsDir(argv[1]);
  int ticks = 1000;
  int warmupMax = 800;
  int repeat = 3;
  for (int i = 2; i < argc; ++i) {
    const std::string arg(argv[i]);
    if (arg == "--ticks" && i + 1 < argc) {
      ticks = std::stoi(argv[++i]);
    } else if (arg == "--warmup-max" && i + 1 < argc) {
      warmupMax = std::stoi(argv[++i]);
    } else if (arg == "--repeat" && i + 1 < argc) {
      repeat = std::stoi(argv[++i]);
    } else {
      std::fprintf(stderr, "unknown argument: %s\n", argv[i]);
      return 2;
    }
  }
  if (ticks <= 0 || warmupMax <= 0 || repeat <= 0) {
    std::fprintf(stderr, "ticks/warmup-max/repeat must be positive\n");
    return 2;
  }

  const WorldgenRegistries registries =
      WorldgenRegistries::loadFromDirectory(assetsDir);
  gRegistries = &registries;

  std::printf("natural_spawn_benchmark assets=%s ticks=%d warmup_max=%d "
              "repeat=%d plate_chunks=%d floor_y=%d category=MONSTER cap=%d "
              "target_us=300.0\n",
              assetsDir.c_str(), ticks, warmupMax, repeat, kPlateChunks,
              kPlateFloorY, kMonsterCap);
  std::fflush(stdout);

  std::vector<double> playerMeans;
  std::vector<double> idleMeans;
  bool ok = true;

  for (int run = 1; run <= repeat; ++run) {
    // ---- 有玩家：预热到全局上限，再测稳态 ----
    {
      PlateFixture fixture;
      World &world = fixture.world;
      spawnPlayer(world, {8.5, static_cast<double>(kPlateFloorY + 1), 8.5});
      require(world.spawnableChunkCount() == 289,
              "single non-spectator player must yield 289 spawnable chunks");
      std::uint64_t warmupTicks = 0;
      while (warmupTicks < static_cast<std::uint64_t>(warmupMax)) {
        world.tick();
        ++warmupTicks;
        if (countMobsByCategory(world, MobCategory::Monster) >= kMonsterCap)
          break;
      }
      const std::size_t warmupMonsters =
          countMobsByCategory(world, MobCategory::Monster);
      require(warmupMonsters >= kMonsterCap,
              "warmup failed to reach the MONSTER global cap within "
              "--warmup-max ticks (got " +
                  std::to_string(warmupMonsters) + ")");
      // 上限已到；再跑 20 刻让单批簇余量收敛，随后才是稳态窗口。
      for (int i = 0; i < 20; ++i)
        world.tick();
      const TickWindow window = measure(world, ticks);
      printRunLine(run, true, window, warmupTicks + 20, warmupMonsters);
      playerMeans.push_back(window.meanNs() / 1000.0);
      if (window.meanNs() / 1000.0 >= 300.0) {
        std::printf("FAIL run=%d players=1 mean_us=%.4f exceeds target 300.0\n",
                    run, window.meanNs() / 1000.0);
        ok = false;
      }
      require(window.stateBuilds == static_cast<std::uint64_t>(ticks),
              "with a player every tick must build exactly one spawn state");
    }

    // ---- 无玩家：0 分配 / 0 state / 0 候选 / 0 刷出 ----
    {
      PlateFixture fixture;
      World &world = fixture.world;
      const TickWindow window = measure(world, ticks);
      printRunLine(run, false, window, 0, 0);
      idleMeans.push_back(window.meanNs() / 1000.0);
      require(window.stateBuilds == 0,
              "no-player spawn segment must not build a spawn state");
      require(window.candidatesMax == 0,
              "no-player spawn segment must not collect candidate chunks");
      require(window.spawned == 0, "no-player spawn segment must not spawn");
      require(window.chunksVisited == 0,
              "no-player spawn segment must not visit chunks");
      require(window.skippedNoPlayers == static_cast<std::uint64_t>(ticks),
              "no-player ticks must all be counted as skippedNoPlayers");
    }
  }

  const auto summarize = [](const char *label,
                            std::vector<double> values) {
    std::sort(values.begin(), values.end());
    const double mean =
        values.empty()
            ? 0.0
            : std::accumulate(values.begin(), values.end(), 0.0) /
                  static_cast<double>(values.size());
    std::printf(
        "summary %s runs=%zu mean_us=%.4f median_us=%.4f max_us=%.4f\n",
        label, values.size(), mean, percentileFromSorted(values, 0.50),
        values.empty() ? 0.0 : values.back());
    std::fflush(stdout);
  };
  summarize("players=1", playerMeans);
  summarize("players=0", idleMeans);

  std::printf("verdict players=1 target_us=300.0 %s\n", ok ? "PASS" : "FAIL");
  std::fflush(stdout);
  return ok ? 0 : 1;
}
