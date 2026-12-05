// 200x200 区块区域内多名（默认 10 名）10 视距玩家来回移动的驻留与内存释放基准。
// 使用真实 World + WorldChunkManager + WorldGenScheduler + LightService + 磁盘 Anvil 区域存储，
// 观测：新生成 → 卸载落盘 → 返程从磁盘重载 → 再次往返 → 全员离线的完整内存曲线与释放能力。

#include "tuff/core/allocator.hpp"
#include "tuff/core/periodic_cleanup.hpp"
#include "tuff/world/level/dimension.hpp"
#include "tuff/world/level/world.hpp"
#include "tuff/world/level/world_chunk_manager.hpp"
#include "tuff/world/levelgen/worldgen.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <memory>
#include <stdexcept>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

using namespace tuff;
using namespace tuff::worldgen;
using Clock = std::chrono::steady_clock;

namespace {

#ifdef __linux__
long statusKb(const char *field) {
  FILE *file = std::fopen("/proc/self/status", "r");
  if (!file)
    return -1;
  const std::size_t fieldLen = std::strlen(field);
  char line[256];
  long value = -1;
  while (std::fgets(line, sizeof(line), file)) {
    if (std::strncmp(line, field, fieldLen) == 0) {
      std::sscanf(line + fieldLen, "%ld", &value);
      break;
    }
  }
  std::fclose(file);
  return value;
}
#else
long statusKb(const char *) { return -1; }
#endif

struct JeStats {
  double allocMb = 0.0;
  double activeMb = 0.0;
  double residentMb = 0.0;
  double mappedMb = 0.0;
  double metaMb = 0.0;
};

JeStats readJeStats() {
  JeStats s;
#ifdef TUFF_USE_JEMALLOC
  std::uint64_t epoch = 1;
  std::size_t epochLen = sizeof(epoch);
  je_mallctl("epoch", &epoch, &epochLen, &epoch, epochLen);
  auto get = [](const char *name) -> double {
    std::size_t v = 0;
    std::size_t len = sizeof(v);
    if (je_mallctl(name, &v, &len, nullptr, 0) != 0)
      return 0.0;
    return static_cast<double>(v) / 1048576.0;
  };
  s.allocMb = get("stats.allocated");
  s.activeMb = get("stats.active");
  s.residentMb = get("stats.resident");
  s.mappedMb = get("stats.mapped");
  s.metaMb = get("stats.metadata");
#endif
  return s;
}

void purgeJemalloc() {
#ifdef TUFF_USE_JEMALLOC
  unsigned narenas = 0;
  std::size_t len = sizeof(narenas);
  if (je_mallctl("arenas.narenas", &narenas, &len, nullptr, 0) == 0) {
    for (unsigned i = 0; i < narenas; ++i) {
      char cmd[64];
      std::snprintf(cmd, sizeof(cmd), "arena.%u.purge", i);
      je_mallctl(cmd, nullptr, nullptr, nullptr, 0);
    }
  }
  je_mallctl("thread.tcache.flush", nullptr, nullptr, nullptr, 0);
#endif
}

struct ChunkMemTotals {
  std::size_t chunks = 0;
  std::size_t structBytes = 0;
  std::size_t blockHeap = 0;
  std::size_t biomeHeap = 0;
  std::size_t persistedLightBytes = 0;
  std::size_t sectionLightBytes = 0;
  std::size_t holderBytes = 0;
  std::size_t total() const noexcept {
    return structBytes + blockHeap + biomeHeap + persistedLightBytes +
           sectionLightBytes + holderBytes;
  }
};

ChunkMemTotals measureChunkMem(const World &world) {
  ChunkMemTotals m;
  const auto &idx = world.chunkMap().worldIndex();
  m.chunks = idx.size();
  m.structBytes = m.chunks * sizeof(WorldChunk);
  m.holderBytes = world.chunkMap().holderCount() * sizeof(ChunkHolder);
  for (const auto &[key, chunk] : idx) {
    (void)key;
    if (!chunk)
      continue;
    const int secCount = chunk->sectionCount();
    for (int s = 0; s < secCount; ++s) {
      const BlockSection &sec = chunk->sections[static_cast<std::size_t>(s)];
      m.blockHeap += sec.blocks.heapBytes();
      m.sectionLightBytes +=
          sec.blockLight.heapBytes() + sec.skyLight.heapBytes();
      m.biomeHeap += chunk->biomeSections[static_cast<std::size_t>(s)].heapBytes();
    }
    if (chunk->persistedLight) {
      const auto &pl = *chunk->persistedLight;
      m.persistedLightBytes +=
          pl.sections.capacity() * sizeof(PersistedLightSection);
      for (const auto &ps : pl.sections) {
        m.persistedLightBytes +=
            ps.blockLight.heapBytes() + ps.skyLight.heapBytes();
      }
    }
  }
  return m;
}

void printSnapshot(const char *tag, int step, const World &world,
                   const WorldChunkManager &manager,
                   std::size_t totalInstalled, std::size_t totalEvicted) {
  const ChunkMemTotals cm = measureChunkMem(world);
  const ChunkGenerationStats gs = manager.generationStats();
  const JeStats je = readJeStats();
  const double rssMb = static_cast<double>(statusKb("VmRSS:")) / 1024.0;
  const double hwmMb = static_cast<double>(statusKb("VmHWM:")) / 1024.0;
  const double chunkMb = static_cast<double>(cm.total()) / 1048576.0;
  const double blockMb = static_cast<double>(cm.blockHeap) / 1048576.0;
  const double biomeMb = static_cast<double>(cm.biomeHeap) / 1048576.0;
  const double plightMb = static_cast<double>(cm.persistedLightBytes) / 1048576.0;
  const double otherAllocMb = std::max(0.0, je.allocMb - chunkMb);

  std::printf(
      "[%-14s step=%3d] loaded=%4zu holders=%4zu mgd=%4zu rdy=%4zu "
      "gen_cache=%4zu ent=%4zu | +inst=%5zu -evict=%5zu | "
      "chunk=%6.1fMB(blk=%5.1f bio=%4.1f pl=%5.1f) other=%6.1fMB | "
      "je_alloc=%6.1fMB je_res=%6.1fMB RSS=%6.1fMB HWM=%6.1fMB\n",
      tag, step, cm.chunks, world.chunkMap().holderCount(),
      manager.lifecycleCoordinateCountForTest(),
      manager.readinessCacheSizeForTest(), gs.cachedChunks,
      world.entities.size(), totalInstalled, totalEvicted, chunkMb, blockMb,
      biomeMb, plightMb, otherAllocMb, je.allocMb, je.residentMb, rssMb, hwmMb);
  std::fflush(stdout);
}

void waitForPlayerWindowsReady(WorldChunkManager &manager, World &world,
                               const std::vector<ChunkTicketPos> &players,
                               int vd, int maxWaitMs = 120000) {
  const auto deadline = Clock::now() + std::chrono::milliseconds(maxWaitMs);
  int ticks = 0;
  while (Clock::now() < deadline) {
    manager.serverTick(true, true);
    ++ticks;
    bool allLoaded = true;
    for (const ChunkTicketPos &p : players) {
      for (int dz = -vd; dz <= vd && allLoaded; ++dz) {
        for (int dx = -vd; dx <= vd; ++dx) {
          if (!world.chunkMap().findWorldChunk(
                  packChunkKey(p.x + dx, p.z + dz))) {
            allLoaded = false;
            break;
          }
        }
      }
      if (!allLoaded)
        break;
    }
    if (allLoaded)
      return;
    if ((ticks & 3) == 0)
      std::this_thread::sleep_for(std::chrono::milliseconds(1));
  }
}

void pumpAndSettle(WorldChunkManager &manager, World &world, int extraTicks,
                   int sleepMs = 1) {
  for (int i = 0; i < extraTicks; ++i) {
    manager.serverTick(true, true);
    if (sleepMs > 0)
      std::this_thread::sleep_for(std::chrono::milliseconds(sleepMs));
  }
  if (world.lightService()) {
    world.lightService()->flushAndWait();
    world.drainLightPublications();
  }
}

} // namespace

int main(int argc, char **argv) {
  try {
    std::filesystem::path assetsDir = "assets/worldgen26_1";
    std::filesystem::path workDir = "/tmp/tuff_roam_200x200_bench";
    int playerCount = 10;
    int viewDistance = 10;
    int sweepSteps = 160; // x from -80 to +80 inside [-100, 99] (200x200 box)
    int stepStride = 2;   // move 2 chunks per movement phase -> 80 move steps per leg
    int genThreads = 8;
    int sampleEvery = 20;
    bool keepDir = false;

    for (int i = 1; i < argc; ++i) {
      const std::string_view arg(argv[i]);
      if (arg == "--assets" && i + 1 < argc)
        assetsDir = argv[++i];
      else if (arg == "--workdir" && i + 1 < argc)
        workDir = argv[++i];
      else if (arg == "--players" && i + 1 < argc)
        playerCount = std::max(1, std::stoi(argv[++i]));
      else if (arg == "--vd" && i + 1 < argc)
        viewDistance = std::stoi(argv[++i]);
      else if (arg == "--sweep" && i + 1 < argc)
        sweepSteps = std::stoi(argv[++i]);
      else if (arg == "--stride" && i + 1 < argc)
        stepStride = std::stoi(argv[++i]);
      else if (arg == "--threads" && i + 1 < argc)
        genThreads = std::stoi(argv[++i]);
      else if (arg == "--sample-every" && i + 1 < argc)
        sampleEvery = std::stoi(argv[++i]);
      else if (arg == "--keep-dir")
        keepDir = true;
    }

    std::error_code ec;
    std::filesystem::remove_all(workDir, ec);
    std::filesystem::create_directories(workDir / "region");

    std::printf("=== %d-Player Roam Memory Benchmark (200x200 arena, VD=%d, "
                "sweep=%d, stride=%d, threads=%d) ===\n",
                playerCount, viewDistance, sweepSteps, stepStride, genThreads);
    std::fflush(stdout);

    auto registries = std::make_unique<WorldgenRegistries>(
        WorldgenRegistries::loadFromDirectory(assetsDir));
    const auto *settings = registries->findNoiseSettings("minecraft:overworld");
    if (!settings)
      throw std::runtime_error("missing minecraft:overworld noise settings");
    auto generator = std::make_shared<NoiseBasedChunkGenerator>(
        *registries, *settings,
        std::make_shared<MultiNoiseBiomeSource>(
            MultiNoiseBiomeSource::createOverworld()),
        overworldDimensionType().minY, overworldDimensionType().height);

    auto worldPtr = std::make_unique<World>(overworldDimensionType());
    World &world = *worldPtr;
    world.setSeed(849201745213LL);
    LightWorkerOptions lightOpt;
    lightOpt.deferUntilNeighborsReady = true;
    lightOpt.batchWindowMs = 0;
    world.enableLighting(lightOpt);

    auto manager = std::make_unique<WorldChunkManager>(
        world, workDir / "region", viewDistance, viewDistance,
        EntityChunkDataProbe{}, std::shared_ptr<RawEntityStore>{}, generator);
    manager->setGenerationThreads(genThreads);
    manager->setAsyncWorldGenLight(true);
    manager->setSaveOnlyOnUnload(true);

    std::size_t totalInstalled = 0;
    std::size_t totalEvicted = 0;
    manager->managedChunkInstalled = [&](const ChunkTicketPos &) {
      ++totalInstalled;
    };
    manager->managedChunkRemoved = [&](const ChunkTicketPos &) {
      ++totalEvicted;
    };

    const int xMin = -(sweepSteps / 2);
    const int xMax = sweepSteps / 2;
    const int zMin = -90;
    const int zMax = 90;
    std::vector<ChunkTicketPos> players;
    std::vector<int> dirs;
    players.reserve(static_cast<std::size_t>(playerCount));
    dirs.reserve(static_cast<std::size_t>(playerCount));
    for (int i = 0; i < playerCount; ++i) {
      const int laneZ =
          playerCount == 1
              ? 0
              : zMin + (i * (zMax - zMin)) / (playerCount - 1);
      const bool forward = (i % 2 == 0);
      players.push_back(ChunkTicketPos{forward ? xMin : xMax, laneZ});
      dirs.push_back(forward ? +1 : -1);
    }

    printSnapshot("0_empty", 0, world, *manager, totalInstalled, totalEvicted);

    for (std::size_t i = 0; i < players.size(); ++i)
      (void)manager->addPlayer(static_cast<PlayerTicketId>(i + 1), players[i]);

    const auto t0 = Clock::now();
    waitForPlayerWindowsReady(*manager, world, players, viewDistance, 120000);
    pumpAndSettle(*manager, world, 20, 1);
    printSnapshot("1_spawned", 0, world, *manager, totalInstalled, totalEvicted);

    const int numMovesPerLeg = std::max(1, sweepSteps / stepStride);
    auto runLeg = [&](const char *legName, bool reverseDirs) {
      if (reverseDirs) {
        for (int &d : dirs)
          d = -d;
      }
      for (int m = 1; m <= numMovesPerLeg; ++m) {
        for (std::size_t i = 0; i < players.size(); ++i) {
          players[i].x =
              std::clamp(players[i].x + dirs[i] * stepStride, xMin, xMax);
          (void)manager->movePlayer(static_cast<PlayerTicketId>(i + 1),
                                    players[i]);
        }
        waitForPlayerWindowsReady(*manager, world, players, viewDistance, 60000);
        // 模拟玩家移动间隙的几个游戏刻，让淘汰、落盘与周期性清理充分推进。
        for (int t = 0; t < 5; ++t)
          manager->serverTick(true, true);
        if (m % sampleEvery == 0 || m == numMovesPerLeg) {
          printSnapshot(legName, m, world, *manager, totalInstalled,
                        totalEvicted);
        }
      }
      // 每段结束多跑 100 刻触发一次完整的 PeriodicCleanupManager 周期。
      pumpAndSettle(*manager, world, 110, 1);
      manager->requestGenerationCacheTrimForTest();
      pumpAndSettle(*manager, world, 20, 2);
      printSnapshot((std::string(legName) + "_settle").c_str(), numMovesPerLeg,
                    world, *manager, totalInstalled, totalEvicted);
    };

    // Leg 1: 3 players sweep across the 200x200 arena generating brand-new chunks
    runLeg("2_leg1_gen", false);
    // Leg 2: reverse direction -> reload from Anvil disk & unload behind
    runLeg("3_leg2_back", true);
    // Leg 3: sweep forward again -> verify steady-state flat memory
    runLeg("4_leg3_fwd", true);

    // Phase 5: Remove all 3 players and verify full memory release!
    for (std::size_t i = 0; i < players.size(); ++i)
      (void)manager->removePlayer(static_cast<PlayerTicketId>(i + 1));

    const auto unloadDeadline = Clock::now() + std::chrono::seconds(60);
    while (Clock::now() < unloadDeadline) {
      manager->serverTick(true, true);
      if (world.chunkMap().worldIndex().empty() &&
          manager->lifecycleCoordinateCountForTest() == 0) {
        break;
      }
      std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    manager->requestGenerationCacheTrimForTest();
    pumpAndSettle(*manager, world, 120, 2);
    printSnapshot("5_unloaded", 0, world, *manager, totalInstalled,
                  totalEvicted);

    purgeJemalloc();
    printSnapshot("6_post_purge", 0, world, *manager, totalInstalled,
                  totalEvicted);

    const auto closeRes = manager->close();
    manager.reset();
    if (world.lightService()) {
      world.lightService()->flushAndWait();
      world.drainLightPublications();
    }
    purgeJemalloc();
    auto printStage = [&](const char *label) {
      const JeStats je = readJeStats();
      const double rssMb = static_cast<double>(statusKb("VmRSS:")) / 1024.0;
      std::printf("[%-18s] je_alloc=%6.1fMB je_active=%6.1fMB je_res=%6.1fMB RSS=%6.1fMB\n",
                  label, je.allocMb, je.activeMb, je.residentMb, rssMb);
      std::fflush(stdout);
    };
    {
      const double elapsedSec =
          std::chrono::duration<double>(Clock::now() - t0).count();
      const auto ls = world.lightService() ? world.lightService()->stats()
                                           : LightService::Stats{};
      const std::size_t scratchBytes =
          world.lightService()
              ? world.lightService()->scratchTaskQueueBytesForTesting()
              : 0;
      std::printf("  close_ok=%d unsaved=%zu world_chunks=%zu holders=%zu ent=%zu "
                  "light_q=%zu light_scratch=%.1fMB elapsed=%.1fs\n",
                  closeRes.complete ? 1 : 0, closeRes.unsavedChunks.size(),
                  world.chunkMap().worldIndex().size(),
                  world.chunkMap().holderCount(), world.entities.size(),
                  ls.lightQueueEntries,
                  static_cast<double>(scratchBytes) / 1048576.0,
                  elapsedSec);
    }
    printStage("7_after_mgr_close");
    world.disableLighting();
    purgeJemalloc();
    printStage("8_after_light_off");
    generator.reset();
    purgeJemalloc();
    printStage("9_after_gen_reset");
    worldPtr.reset();
    purgeJemalloc();
    printStage("10_after_world_del");
    registries.reset();
    purgeJemalloc();
    printStage("11_after_reg_del");

    if (!keepDir)
      std::filesystem::remove_all(workDir, ec);
    return 0;
  } catch (const std::exception &ex) {
    std::fprintf(stderr, "player_roam_benchmark error: %s\n", ex.what());
    return 1;
  }
}
