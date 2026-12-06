// 200x200 区块区域内多名（默认 10 名）10 视距玩家来回移动的驻留与内存释放基准。
// 使用真实 World + WorldChunkManager + WorldGenScheduler + LightService + 磁盘 Anvil 区域存储，
// 观测：新生成 → 卸载落盘 → 返程从磁盘重载 → 再次往返 → 全员离线的完整内存曲线与释放能力。

#include "tuff/core/allocator.hpp"
#include "tuff/core/periodic_cleanup.hpp"
#include "tuff/world/chunk/terrain_codec.hpp"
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
  const double lightScratchMb =
      world.lightService()
          ? static_cast<double>(
                world.lightService()->scratchTaskQueueBytesForTesting()) /
                1048576.0
          : 0.0;

  std::printf(
      "[%-14s step=%3d] loaded=%4zu holders=%4zu mgd=%4zu rdy=%4zu "
      "gen_cache=%4zu ent=%4zu | +inst=%5zu -evict=%5zu | "
      "chunk=%6.1fMB(blk=%5.1f bio=%4.1f pl=%5.1f) other=%6.1fMB(lscr=%5.1f) | "
      "je_alloc=%6.1fMB je_res=%6.1fMB RSS=%6.1fMB HWM=%6.1fMB\n",
      tag, step, cm.chunks, world.chunkMap().holderCount(),
      manager.lifecycleCoordinateCountForTest(),
      manager.readinessCacheSizeForTest(), gs.cachedChunks,
      world.entities.size(), totalInstalled, totalEvicted, chunkMb, blockMb,
      biomeMb, plightMb, otherAllocMb, lightScratchMb, je.allocMb, je.residentMb,
      rssMb, hwmMb);
  std::fflush(stdout);
}

void printMemoryBreakdown(const char *tag, World &world,
                          const WorldChunkManager &manager,
                          double staticBaselineMb) {
  if (world.lightService()) {
    world.lightService()->flushAndWait();
    world.drainLightPublications();
  }
  const JeStats je = readJeStats();
  const ChunkMemTotals cm = measureChunkMem(world);
  const auto lm = world.lightService()
                      ? world.lightService()->memoryBreakdownForTesting()
                      : LightService::MemoryBreakdown{};
  const auto lcm = manager.lifecycleMemoryBreakdownForTest();

  std::size_t protoCount = 0;
  std::size_t worldHolderCount = 0;
  std::size_t emptyHolderCount = 0;
  std::size_t genStateCount = 0;
  ProtoChunkMemoryUsage protoSum{};
  world.chunkMap().holders().for_each([&](const auto &kv) {
    const auto &holder = kv.second;
    if (!holder)
      return;
    if (holder->genState() != nullptr)
      ++genStateCount;
    const HeldChunkKind kind = holder->heldKind();
    if (kind == HeldChunkKind::Proto) {
      ++protoCount;
      if (auto p = holder->protoShared())
        protoSum.add(p->memoryUsage());
    } else if (kind == HeldChunkKind::World) {
      ++worldHolderCount;
    } else {
      ++emptyHolderCount;
    }
  });
  const std::size_t genStateBytes =
      genStateCount * sizeof(ChunkHolder::GenTaskState);

  const auto toMb = [](std::size_t bytes) {
    return static_cast<double>(bytes) / 1048576.0;
  };
  const double worldChunkMb = toMb(cm.structBytes + cm.blockHeap + cm.biomeHeap +
                                   cm.sectionLightBytes + cm.persistedLightBytes);
  const double holderAndGenMb = toMb(cm.holderBytes + genStateBytes);
  const double protoTotalMb = toMb(protoSum.total());
  const double lightTotalMb = toMb(lm.totalBytes());
  const double lifecycleTmplMb = toMb(lcm.totalPayloadBytes());
  const double accountedMb = staticBaselineMb + worldChunkMb + holderAndGenMb +
                             protoTotalMb + lightTotalMb + lifecycleTmplMb;
  const double unaccountedMb = je.allocMb - accountedMb;
  const auto pct = [&](double mb) {
    return je.allocMb > 0.0 ? (100.0 * mb / je.allocMb) : 0.0;
  };

  std::printf(
      "\n  === Memory Breakdown [%s] (je_alloc=%.1fMB, je_res=%.1fMB, RSS=%.1fMB, "
      "je_meta=%.1fMB) ===\n"
      "    1. WorldChunk (%zu chunks, sizeof=%zuB):         %6.1f MB (%5.1f%%)\n"
      "       - struct=%.1fMB  blocks=%.1fMB  biomes=%.1fMB  secLight=%.1fMB  persLight=%.1fMB\n"
      "    2. Buffer ProtoChunk (%zu protos):               %6.1f MB (%5.1f%%)\n"
      "       - obj+sec=%.1fMB  blocks=%.1fMB  biomes=%.1fMB  hm=%.1fMB  carve=%.1fMB  "
      "structRef=%.1fMB  ticks+pp=%.1fMB  ent/be=%.1fMB  light=%.1fMB\n"
      "    3. ChunkHolder+GenState (%zu holders, %zu gen):  %6.1f MB (%5.1f%%)\n"
      "       - worldHolders=%zu  protoHolders=%zu  emptyHolders=%zu  "
      "(holder=%.1fMB, genState=%.1fMB)\n"
      "    4. LightService (dir=%zu latB/S=%zu/%zu wrkB/S=%zu/%zu): %6.1f MB (%5.1f%%)\n"
      "       - blkPages=%zu (%.1fMB)  skyPages=%zu (%.1fMB)  shells=%zu/%zu (%.1fMB)\n"
      "       - skyCol=%.1fMB  scratch=%.1fMB  maps=%.1fMB\n"
      "    5. Lifecycle LZ4 Templates (t=%zu et=%zu):       %6.1f MB (%5.1f%%)\n"
      "       - terrainLz4=%.1fMB (raw=%.1fMB)  entityLz4=%.1fMB  active=%zu  ledger=%zu\n"
      "    6. Static Baseline (reg+gen+world+proc):         %6.1f MB (%5.1f%%)\n"
      "    7. Unaccounted (entities/BE/ticks/WCM/misc):     %6.1f MB (%5.1f%%)\n\n",
      tag, je.allocMb, je.residentMb,
      static_cast<double>(statusKb("VmRSS:")) / 1024.0, je.metaMb, cm.chunks,
      sizeof(WorldChunk), worldChunkMb, pct(worldChunkMb), toMb(cm.structBytes),
      toMb(cm.blockHeap), toMb(cm.biomeHeap), toMb(cm.sectionLightBytes),
      toMb(cm.persistedLightBytes), protoCount, protoTotalMb, pct(protoTotalMb),
      toMb(protoSum.chunkObject + protoSum.sectionsArray),
      toMb(protoSum.paletteIndexWords + protoSum.paletteEntries),
      toMb(protoSum.biomePaletteVectors + protoSum.biomeStrings),
      toMb(protoSum.heightmapObjects + protoSum.heightmapData),
      toMb(protoSum.carvingMask), toMb(protoSum.structureReferences),
      toMb(protoSum.ticks + protoSum.postProcessing),
      toMb(protoSum.entities + protoSum.blockEntities + protoSum.movingPistons),
      toMb(protoSum.lightLayerBuffers), world.chunkMap().holderCount(),
      genStateCount, holderAndGenMb, pct(holderAndGenMb), worldHolderCount,
      protoCount, emptyHolderCount, toMb(cm.holderBytes), toMb(genStateBytes),
      lm.directChunkCount, lm.latestBlockChunks, lm.latestSkyChunks,
      lm.workerBlockChunks, lm.workerSkyChunks, lightTotalMb, pct(lightTotalMb),
      lm.uniqueBlockPages, toMb(lm.packedBlockPageBytes), lm.uniqueSkyPages,
      toMb(lm.packedSkyPageBytes), lm.uniqueSnapshots, lm.uniqueSections,
      toMb(lm.snapshotShellBytes), toMb(lm.skyColumnSourceBytes),
      toMb(lm.scratchBytes), toMb(lm.mapOverheadBytes), lcm.templateCount,
      lcm.entityTemplateCount, lifecycleTmplMb, pct(lifecycleTmplMb),
      toMb(lcm.templateCompressedBytes), toMb(lcm.templateOriginalBytes),
      toMb(lcm.entityTemplateCompressedBytes), lcm.activeEntryCount,
      lcm.workerLedgerCount, staticBaselineMb, pct(staticBaselineMb),
      unaccountedMb, pct(unaccountedMb));
  std::fflush(stdout);
}

bool waitForPlayerWindowsReady(WorldChunkManager &manager, World &world,
                               const std::vector<ChunkTicketPos> &players,
                               int vd, int maxWaitMs = 120000,
                               bool tickChunks = true) {
  const auto deadline = Clock::now() + std::chrono::milliseconds(maxWaitMs);
  int ticks = 0;
  while (Clock::now() < deadline) {
    if (!tickChunks && world.lightService()) {
      world.lightService()->flushAndWait(std::chrono::seconds(60));
      world.drainLightPublications();
    }
    manager.serverTick(tickChunks, true);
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
      return true;
    if ((ticks & 3) == 0)
      std::this_thread::sleep_for(std::chrono::milliseconds(1));
  }
  return false;
}

void pumpAndSettle(WorldChunkManager &manager, World &world, int extraTicks,
                   int sleepMs = 1, double *tickSecOut = nullptr,
                   double *lightSecOut = nullptr) {
  const auto tTick0 = Clock::now();
  for (int i = 0; i < extraTicks; ++i) {
    manager.serverTick(true, true);
    if (sleepMs > 0)
      std::this_thread::sleep_for(std::chrono::milliseconds(sleepMs));
  }
  const auto tTick1 = Clock::now();
  if (tickSecOut)
    *tickSecOut += std::chrono::duration<double>(tTick1 - tTick0).count();
  if (world.lightService()) {
    world.lightService()->flushAndWait();
    world.drainLightPublications();
  }
  const auto tLight1 = Clock::now();
  if (lightSecOut)
    *lightSecOut += std::chrono::duration<double>(tLight1 - tTick1).count();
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
    std::string compression = "deflate";
    bool keepDir = false;
    bool pregen = false;
    bool noWorldgenRoam = false;
    bool reuseDir = false;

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
      else if (arg == "--compression" && i + 1 < argc)
        compression = argv[++i];
      else if (arg == "--keep-dir")
        keepDir = true;
      else if (arg == "--pregen")
        pregen = true;
      else if (arg == "--no-worldgen-roam")
        noWorldgenRoam = true;
      else if (arg == "--reuse-dir")
        reuseDir = true;
    }

    if (!region::configureCompression(compression))
      throw std::runtime_error("unsupported --compression: " + compression);

    std::error_code ec;
    if (!reuseDir) {
      std::filesystem::remove_all(workDir, ec);
      std::filesystem::create_directories(workDir / "region");
    } else {
      std::filesystem::create_directories(workDir / "region");
    }

    std::printf("=== %d-Player Roam Memory Benchmark (200x200 arena, VD=%d, "
                "sweep=%d, stride=%d, threads=%d, comp=%s, pregen=%d, "
                "roam_worldgen=%d) ===\n",
                playerCount, viewDistance, sweepSteps, stepStride, genThreads,
                compression.c_str(), pregen ? 1 : 0,
                noWorldgenRoam ? 0 : 1);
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

    const int xMin = -(sweepSteps / 2);
    const int xMax = sweepSteps / 2;
    const int zMin = -90;
    const int zMax = 90;
    const int numMovesPerLeg = std::max(1, sweepSteps / stepStride);

    if (pregen && !reuseDir) {
      const auto tPre0 = Clock::now();
      auto preWorld = std::make_unique<World>(overworldDimensionType());
      preWorld->setSeed(849201745213LL);
      LightWorkerOptions preLight;
      // 预生成阶段不推迟外圈边界算光，确保竞技场外缘区块也能在落盘前收敛到 isLightOn=1。
      preLight.deferUntilNeighborsReady = false;
      preLight.batchWindowMs = 0;
      preWorld->enableLighting(preLight);
      auto preMgr = std::make_unique<WorldChunkManager>(
          *preWorld, workDir / "region", viewDistance, viewDistance,
          EntityChunkDataProbe{}, std::shared_ptr<RawEntityStore>{}, generator);
      preMgr->setGenerationThreads(genThreads);
      // 预生成阶段使用生成线程同步内联算光，确保常驻区块与外圈缓冲 ProtoChunk 落盘均携带 isLightOn=1。
      preMgr->setAsyncWorldGenLight(false);
      preMgr->setSaveOnlyOnUnload(true);

      std::vector<ChunkTicketPos> prePlayers;
      std::vector<int> preDirs;
      for (int i = 0; i < playerCount; ++i) {
        const int laneZ =
            playerCount == 1
                ? 0
                : zMin + (i * (zMax - zMin)) / (playerCount - 1);
        const bool forward = (i % 2 == 0);
        prePlayers.push_back(ChunkTicketPos{forward ? xMin : xMax, laneZ});
        preDirs.push_back(forward ? +1 : -1);
      }
      std::size_t pregenInstalled = 0;
      phmap::flat_hash_set<ChunkTicketPos, ChunkTicketPosHash>
          pregenTargetCoords;
      preMgr->managedChunkInstalled = [&](const ChunkTicketPos &pos) {
        ++pregenInstalled;
        pregenTargetCoords.insert(pos);
      };
      auto settlePregenLight = [&]() {
        if (preWorld->lightService()) {
          if (!preWorld->lightService()->flushAndWait(
                  std::chrono::seconds(60))) {
            throw std::runtime_error(
                "pregen timed out waiting for LightService flushAndWait");
          }
          preWorld->drainLightPublications();
        }
        preMgr->pump();
      };
      const int preFullRadius = viewDistance + 2;
      for (std::size_t i = 0; i < prePlayers.size(); ++i)
        (void)preMgr->addPlayer(static_cast<PlayerTicketId>(i + 1),
                                prePlayers[i]);
      if (!waitForPlayerWindowsReady(*preMgr, *preWorld, prePlayers,
                                     preFullRadius, 120000, false)) {
        throw std::runtime_error(
            "pregen timed out waiting for initial player windows");
      }
      settlePregenLight();
      for (int m = 1; m <= numMovesPerLeg; ++m) {
        for (std::size_t i = 0; i < prePlayers.size(); ++i) {
          prePlayers[i].x =
              std::clamp(prePlayers[i].x + preDirs[i] * stepStride, xMin, xMax);
          (void)preMgr->movePlayer(static_cast<PlayerTicketId>(i + 1),
                                   prePlayers[i]);
        }
        if (!waitForPlayerWindowsReady(*preMgr, *preWorld, prePlayers,
                                       preFullRadius, 60000, false)) {
          throw std::runtime_error(
              "pregen timed out waiting for player windows at move step " +
              std::to_string(m));
        }
        // 每一步移动后都在下一次驱逐前排空光照并发布，确保预生成区块落盘时携带 isLightOn=1。
        settlePregenLight();
        for (int t = 0; t < 2; ++t) {
          preMgr->serverTick(false, true);
          settlePregenLight();
        }
      }
      for (int t = 0; t < 5; ++t) {
        preMgr->serverTick(false, true);
        settlePregenLight();
      }
      for (std::size_t i = 0; i < prePlayers.size(); ++i)
        (void)preMgr->removePlayer(static_cast<PlayerTicketId>(i + 1));
      const auto preDeadline = Clock::now() + std::chrono::seconds(60);
      while (Clock::now() < preDeadline) {
        settlePregenLight();
        preMgr->serverTick(false, true);
        if (preWorld->chunkMap().worldIndex().empty() &&
            preMgr->lifecycleCoordinateCountForTest() == 0)
          break;
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
      }
      const auto preClose = preMgr->close();
      preMgr.reset();
      preWorld->disableLighting();
      preWorld.reset();
      purgeJemalloc();
      if (!preClose.complete) {
        throw std::runtime_error(
            "pregen close failed: unsaved=" +
            std::to_string(preClose.unsavedChunks.size()) +
            (preClose.fatalError.empty() ? ""
                                         : (" fatal=" + preClose.fatalError)));
      }
      // 关服后回读预生成目标区块，核验磁盘 Anvil 区块确实携带 isLightOn=1。
      terrain::DecodeOptions verifyOpts;
      verifyOpts.allowUnimplementedBlocks = true;
      verifyOpts.requireFullStatus = true;
      std::size_t verifiedCount = 0;
      std::size_t verifiedLightOn = 0;
      std::string firstBadDetail;
      const std::filesystem::path regionDir = workDir / "region";
      const std::size_t verifyStride =
          std::max<std::size_t>(1, pregenTargetCoords.size() / 256);
      std::size_t idx = 0;
      for (const ChunkTicketPos &pos : pregenTargetCoords) {
        const bool shouldCheck = (idx % verifyStride) == 0;
        ++idx;
        if (!shouldCheck)
          continue;
        ++verifiedCount;
        const terrain::DecodedChunk diskChunk =
            terrain::decodeChunkAt(regionDir, pos.x, pos.z, verifyOpts);
        if (diskChunk.status == terrain::DecodeStatus::Ok &&
            diskChunk.isLightOn) {
          ++verifiedLightOn;
        } else if (firstBadDetail.empty()) {
          firstBadDetail =
              "(" + std::to_string(pos.x) + "," + std::to_string(pos.z) +
              ") status=" + std::to_string(static_cast<int>(diskChunk.status)) +
              " isLightOn=" + std::to_string(diskChunk.isLightOn ? 1 : 0) +
              (diskChunk.detail.empty() ? "" : (" detail=" + diskChunk.detail));
        }
      }
      std::printf(
          "  [PREGEN] generated=%zu chunks (unique=%zu, verified_light_on=%zu/%zu) "
          "in %.2fs (close_ok=%d unsaved=%zu)\n",
          pregenInstalled, pregenTargetCoords.size(), verifiedLightOn,
          verifiedCount,
          std::chrono::duration<double>(Clock::now() - tPre0).count(),
          preClose.complete ? 1 : 0, preClose.unsavedChunks.size());
      std::fflush(stdout);
      if (verifiedCount == 0 || verifiedLightOn != verifiedCount) {
        throw std::runtime_error(
            "pregen disk verification failed: verified_light_on=" +
            std::to_string(verifiedLightOn) + "/" +
            std::to_string(verifiedCount) + " first_bad=" + firstBadDetail);
      }
    }

    if (noWorldgenRoam) {
      generator.reset();
      registries.reset();
      purgeJemalloc();
    }

    auto worldPtr = std::make_unique<World>(overworldDimensionType());
    World &world = *worldPtr;
    world.setSeed(849201745213LL);
    LightWorkerOptions lightOpt;
    lightOpt.deferUntilNeighborsReady = true;
    lightOpt.batchWindowMs = 0;
    world.enableLighting(lightOpt);

    auto manager = std::make_unique<WorldChunkManager>(
        world, workDir / "region", viewDistance, viewDistance,
        EntityChunkDataProbe{}, std::shared_ptr<RawEntityStore>{},
        noWorldgenRoam ? std::shared_ptr<ChunkGenerator>{} : generator);
    if (!noWorldgenRoam) {
      manager->setGenerationThreads(genThreads);
      manager->setAsyncWorldGenLight(true);
    }
    manager->setSaveOnlyOnUnload(true);

    std::size_t totalInstalled = 0;
    std::size_t totalEvicted = 0;
    manager->managedChunkInstalled = [&](const ChunkTicketPos &) {
      ++totalInstalled;
    };
    manager->managedChunkRemoved = [&](const ChunkTicketPos &) {
      ++totalEvicted;
    };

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

    purgeJemalloc();
    const double staticBaselineMb = readJeStats().allocMb;
    printSnapshot("0_empty", 0, world, *manager, totalInstalled, totalEvicted);

    for (std::size_t i = 0; i < players.size(); ++i)
      (void)manager->addPlayer(static_cast<PlayerTicketId>(i + 1), players[i]);

    const auto t0 = Clock::now();
    if (!waitForPlayerWindowsReady(*manager, world, players, viewDistance,
                                   120000)) {
      throw std::runtime_error(
          "benchmark timed out waiting for initial player windows");
    }
    const auto tSpawnReady = Clock::now();
    double spawnTickSec = 0.0, spawnLightSec = 0.0;
    pumpAndSettle(*manager, world, 20, 1, &spawnTickSec, &spawnLightSec);
    std::printf("  [TIMING 1_spawned] wait=%.2fs settle_ticks=%.2fs settle_light=%.2fs\n",
                std::chrono::duration<double>(tSpawnReady - t0).count(),
                spawnTickSec, spawnLightSec);
    printSnapshot("1_spawned", 0, world, *manager, totalInstalled, totalEvicted);
    printMemoryBreakdown("1_spawned", world, *manager, staticBaselineMb);

    auto runLeg = [&](const char *legName, bool reverseDirs) {
      double waitSec = 0.0, moveTickSec = 0.0, settleTickSec = 0.0,
             settleLightSec = 0.0;
      const auto tLeg0 = Clock::now();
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
        const auto tw0 = Clock::now();
        if (!waitForPlayerWindowsReady(*manager, world, players, viewDistance,
                                       60000)) {
          throw std::runtime_error(
              std::string("benchmark timed out waiting for player windows in ") +
              legName + " at step " + std::to_string(m));
        }
        const auto tw1 = Clock::now();
        waitSec += std::chrono::duration<double>(tw1 - tw0).count();
        // 模拟玩家移动间隙的几个游戏刻，让淘汰、落盘与周期性清理充分推进。
        for (int t = 0; t < 5; ++t)
          manager->serverTick(true, true);
        const auto tw2 = Clock::now();
        moveTickSec += std::chrono::duration<double>(tw2 - tw1).count();
        if (m % sampleEvery == 0 || m == numMovesPerLeg) {
          printSnapshot(legName, m, world, *manager, totalInstalled,
                        totalEvicted);
        }
      }
      // 每段结束多跑 100 刻触发一次完整的 PeriodicCleanupManager 周期。
      pumpAndSettle(*manager, world, 110, 1, &settleTickSec, &settleLightSec);
      manager->requestGenerationCacheTrimForTest();
      pumpAndSettle(*manager, world, 20, 2, &settleTickSec, &settleLightSec);
      std::printf(
          "  [TIMING %s] total=%.2fs (wait_ready=%.2fs move_ticks=%.2fs "
          "settle_ticks=%.2fs settle_light=%.2fs)\n",
          legName, std::chrono::duration<double>(Clock::now() - tLeg0).count(),
          waitSec, moveTickSec, settleTickSec, settleLightSec);
      printSnapshot((std::string(legName) + "_settle").c_str(), numMovesPerLeg,
                    world, *manager, totalInstalled, totalEvicted);
    };

    // Leg 1: sweep across the 200x200 arena generating brand-new chunks
    runLeg("2_leg1_gen", false);
    // Leg 2: reverse direction -> reload from Anvil disk & unload behind
    runLeg("3_leg2_back", true);
    // Leg 3: sweep forward again -> verify steady-state flat memory
    runLeg("4_leg3_fwd", true);
    printMemoryBreakdown("4_leg3_fwd_settle", world, *manager, staticBaselineMb);

    // Phase 5: Remove all players and verify full memory release!
    const auto tUnload0 = Clock::now();
    for (std::size_t i = 0; i < players.size(); ++i)
      (void)manager->removePlayer(static_cast<PlayerTicketId>(i + 1));

    const auto unloadDeadline = Clock::now() + std::chrono::seconds(60);
    int unloadTicks = 0;
    while (Clock::now() < unloadDeadline) {
      manager->serverTick(true, true);
      ++unloadTicks;
      if (world.chunkMap().worldIndex().empty() &&
          manager->lifecycleCoordinateCountForTest() == 0) {
        break;
      }
      std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    const auto tUnload1 = Clock::now();
    if (!world.chunkMap().worldIndex().empty()) {
      int shown = 0;
      for (const auto &[key, chunk] : world.chunkMap().worldIndex()) {
        if (!chunk || shown >= 5)
          continue;
        const ChunkTicketPos pos = unpackChunkKey(key);
        const auto lc = manager->lifecycleStatus(pos);
        std::printf(
            "  [STUCK_CHUNK (%d,%d)] ticks=%zu lc_state=%d demand=%d "
            "dirty=%llu saved=%llu detail='%s'\n",
            pos.x, pos.z, world.chunkTickCount(pos.x, pos.z),
            lc ? static_cast<int>(lc->state) : -1, lc ? (lc->demand ? 1 : 0) : -1,
            static_cast<unsigned long long>(lc ? lc->dirtyVersion : 0),
            static_cast<unsigned long long>(lc ? lc->savedDirtyVersion : 0),
            lc ? lc->detail.c_str() : "");
        ++shown;
      }
      std::fflush(stdout);
    }
    double unloadSettleTickSec = 0.0, unloadSettleLightSec = 0.0;
    manager->requestGenerationCacheTrimForTest();
    pumpAndSettle(*manager, world, 120, 2, &unloadSettleTickSec,
                  &unloadSettleLightSec);
    std::printf(
        "  [TIMING 5_unloaded] unload_loop=%.2fs (ticks=%d) settle_ticks=%.2fs "
        "settle_light=%.2fs\n",
        std::chrono::duration<double>(tUnload1 - tUnload0).count(), unloadTicks,
        unloadSettleTickSec, unloadSettleLightSec);
    printSnapshot("5_unloaded", 0, world, *manager, totalInstalled,
                  totalEvicted);

    purgeJemalloc();
    printSnapshot("6_post_purge", 0, world, *manager, totalInstalled,
                  totalEvicted);

    const auto tClose0 = Clock::now();
    const auto closeRes = manager->close();
    const auto tClose1 = Clock::now();
    std::printf("  [TIMING close] manager_close=%.2fs\n",
                std::chrono::duration<double>(tClose1 - tClose0).count());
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

    if (!keepDir && !reuseDir)
      std::filesystem::remove_all(workDir, ec);
    if (!closeRes.complete) {
      std::fprintf(stderr,
                   "player_roam_benchmark close failed: unsaved=%zu fatal=%s\n",
                   closeRes.unsavedChunks.size(), closeRes.fatalError.c_str());
      return 1;
    }
    return 0;
  } catch (const std::exception &ex) {
    std::fprintf(stderr, "player_roam_benchmark error: %s\n", ex.what());
    return 1;
  }
}
