#include "tuff/core/allocator.hpp"
#include "tuff/world/level/world.hpp"
#include "tuff/world/level/world_diagnostics.hpp"
#include "tuff/world/level/world_observers.hpp"
#include "tuff/world/chunk/storage.hpp"
#include "tuff/world/chunk/terrain_codec.hpp"

#include <algorithm>
#include <array>
#include <charconv>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <stdexcept>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

#ifdef __linux__
#include <cerrno>
#include <sched.h>
#include <system_error>
#include <time.h>
#endif

using namespace tuff;
using Clock = std::chrono::steady_clock;

namespace {

struct Options {
  std::filesystem::path worldDir = "validation/random_tick_bench/runtime/world_master";
  int chunkCount = 9000;
  int warmupTicks = 100;
  int measureTicks = 1000;
  int randomTickSpeed = 3;
  bool diag = false;
  bool memReport = false;
  bool loadBiomes = false;
  bool compactAfterLoad = false;
};

int parseIntArg(std::string_view value, const char *flag) {
  int parsed = 0;
  const auto *begin = value.data();
  const auto *end = begin + value.size();
  const auto [ptr, ec] = std::from_chars(begin, end, parsed);
  if (ec != std::errc{} || ptr != end || parsed < 0) {
    throw std::runtime_error(std::string("Invalid integer for ") + flag + ": " +
                             std::string(value));
  }
  return parsed;
}

Options parseArgs(int argc, char **argv) {
  Options opt;
  for (int i = 1; i < argc; ++i) {
    const std::string_view arg = argv[i];
    auto needValue = [&](const char *flag) -> std::string_view {
      if (i + 1 >= argc)
        throw std::runtime_error(std::string("Missing value for ") + flag);
      return argv[++i];
    };
    if (arg == "--world") {
      opt.worldDir = needValue("--world");
    } else if (arg == "--chunks") {
      opt.chunkCount = parseIntArg(needValue("--chunks"), "--chunks");
    } else if (arg == "--warmup") {
      opt.warmupTicks = parseIntArg(needValue("--warmup"), "--warmup");
    } else if (arg == "--ticks") {
      opt.measureTicks = parseIntArg(needValue("--ticks"), "--ticks");
    } else if (arg == "--speed") {
      opt.randomTickSpeed = parseIntArg(needValue("--speed"), "--speed");
    } else if (arg == "--diag") {
      opt.diag = true;
    } else if (arg == "--mem-report") {
      opt.memReport = true;
    } else if (arg == "--load-biomes") {
      opt.loadBiomes = true;
    } else if (arg == "--compact") {
      opt.compactAfterLoad = true;
    } else {
      throw std::runtime_error("Unknown option: " + std::string(arg));
    }
  }
  if (opt.chunkCount <= 0 || opt.measureTicks <= 0) {
    throw std::runtime_error("--chunks and --ticks must be positive");
  }
  return opt;
}

std::vector<std::pair<int, int>> buildChunkTargets(int count) {
  constexpr int kRadius = 47; // (2 * 47 + 1)^2 = 9025 >= 9000
  std::vector<std::pair<int, int>> out;
  out.reserve(static_cast<std::size_t>(count));
  for (int cz = -kRadius; cz <= kRadius && static_cast<int>(out.size()) < count;
       ++cz) {
    for (int cx = -kRadius; cx <= kRadius && static_cast<int>(out.size()) < count;
         ++cx) {
      out.emplace_back(cx, cz);
    }
  }
  return out;
}

struct Stats {
  double totalMs = 0.0;
  double meanMs = 0.0;
  double medianMs = 0.0;
  double p95Ms = 0.0;
  double p99Ms = 0.0;
  double maxMs = 0.0;
};

Stats summarize(std::vector<std::int64_t> samples) {
  std::sort(samples.begin(), samples.end());
  const std::size_t n = samples.size();
  double sum = 0.0;
  for (std::int64_t ns : samples) {
    sum += static_cast<double>(ns);
  }
  const double totalMs = sum / 1.0e6;
  const double meanMs = totalMs / static_cast<double>(n);
  const double medianMs =
      (n % 2 == 1
           ? static_cast<double>(samples[n / 2])
           : (static_cast<double>(samples[n / 2 - 1]) +
              static_cast<double>(samples[n / 2])) /
                 2.0) /
      1.0e6;
  const std::size_t p95Idx = std::min(
      n - 1, static_cast<std::size_t>(std::floor(0.95 * static_cast<double>(n - 1))));
  const std::size_t p99Idx = std::min(
      n - 1, static_cast<std::size_t>(std::floor(0.99 * static_cast<double>(n - 1))));
    return Stats{
      .totalMs = totalMs,
      .meanMs = meanMs,
      .medianMs = medianMs,
      .p95Ms = static_cast<double>(samples[p95Idx]) / 1.0e6,
      .p99Ms = static_cast<double>(samples[p99Idx]) / 1.0e6,
      .maxMs = static_cast<double>(samples.back()) / 1.0e6,
  };
}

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

#ifdef TUFF_USE_JEMALLOC
std::size_t jemallocStat(const char *name) {
  std::uint64_t epoch = 1;
  std::size_t epochLen = sizeof(epoch);
  je_mallctl("epoch", &epoch, &epochLen, &epoch, epochLen);
  std::size_t value = 0;
  std::size_t len = sizeof(value);
  if (je_mallctl(name, &value, &len, nullptr, 0) != 0)
    return 0;
  return value;
}
#endif

void printMemBreakdown(const World &world, const char *phase) {
  const auto &index = world.chunkMap().worldIndex();
  const std::size_t nChunks = index.size();

  std::size_t blockHeapByBits[17]{};
  std::size_t blockCountByBits[17]{};
  std::size_t biomeHeapByBits[17]{};
  std::size_t biomeCountByBits[17]{};
  std::size_t persistedLightVecBytes = 0;
  std::size_t persistedLightSections = 0;
  std::size_t persistedBlockLightHeapBytes = 0;
  std::size_t persistedSkyLightHeapBytes = 0;
  std::size_t persistedBlockUniform = 0;
  std::size_t persistedBlockMixed = 0;
  std::size_t persistedSkyUniform = 0;
  std::size_t persistedSkyMixed = 0;
  std::size_t blockLightLayerHeap = 0;
  std::size_t skyLightLayerHeap = 0;
  std::size_t blockEntitiesBuckets = 0;
  std::size_t totalBlockEntities = 0;

  for (const auto &[key, chunk] : index) {
    (void)key;
    if (!chunk)
      continue;
    const int secCount = chunk->sectionCount();
    for (int s = 0; s < secCount; ++s) {
      const BlockSection &sec = chunk->sections[static_cast<std::size_t>(s)];
      const std::uint8_t b = sec.blocks.bits();
      if (b <= 16) {
        ++blockCountByBits[b];
        blockHeapByBits[b] += sec.blocks.heapBytes();
      }
      blockLightLayerHeap += sec.blockLight.heapBytes();
      skyLightLayerHeap += sec.skyLight.heapBytes();

      const BiomePalettedContainer &bio =
          chunk->biomeSections[static_cast<std::size_t>(s)];
      const std::uint8_t bb = bio.bits();
      if (bb <= 16) {
        ++biomeCountByBits[bb];
        biomeHeapByBits[bb] += bio.heapBytes();
      }
    }
    if (chunk->persistedLight) {
      const auto &pl = *chunk->persistedLight;
      persistedLightVecBytes += pl.sections.capacity() * sizeof(PersistedLightSection);
      persistedLightSections += pl.sections.size();
      for (const auto &ps : pl.sections) {
        if (ps.blockLight.isUniform()) {
          ++persistedBlockUniform;
        } else if (ps.blockLight.isMixed()) {
          ++persistedBlockMixed;
          persistedBlockLightHeapBytes += ps.blockLight.heapBytes();
        }
        if (ps.skyLight.isUniform()) {
          ++persistedSkyUniform;
        } else if (ps.skyLight.isMixed()) {
          ++persistedSkyMixed;
          persistedSkyLightHeapBytes += ps.skyLight.heapBytes();
        }
      }
    }
    blockEntitiesBuckets += chunk->blockEntities.bucket_count();
    totalBlockEntities += chunk->blockEntities.size();
  }

  const std::size_t chunkStructBytes = nChunks * sizeof(WorldChunk);
  const std::size_t sectionsInlineBytes =
      nChunks * sizeof(std::declval<WorldChunk>().sections);
  const std::size_t biomesInlineBytes =
      nChunks * sizeof(std::declval<WorldChunk>().biomeSections);
  const std::size_t heightmapsInlineBytes =
      nChunks * sizeof(std::declval<WorldChunk>().heightmaps);
  const std::size_t persistedLightIndexInlineBytes =
      nChunks * sizeof(std::declval<WorldChunk>().persistedLightSectionIndex);
  const std::size_t otherChunkInlineBytes =
      chunkStructBytes - sectionsInlineBytes - biomesInlineBytes -
      heightmapsInlineBytes - persistedLightIndexInlineBytes;

  std::size_t totalBlockHeap = 0;
  std::size_t totalBiomeHeap = 0;
  for (int b : {0, 1, 2, 4, 8, 16}) {
    totalBlockHeap += blockHeapByBits[b];
    totalBiomeHeap += biomeHeapByBits[b];
  }
  const std::size_t persistedLightTotalBytes =
      persistedLightVecBytes + persistedBlockLightHeapBytes +
      persistedSkyLightHeapBytes;
  const std::size_t holderBytes =
      world.chunkMap().holderCount() * sizeof(ChunkHolder);
  const std::size_t accountedChunkTotal =
      chunkStructBytes + totalBlockHeap + totalBiomeHeap +
      persistedLightTotalBytes + blockLightLayerHeap + skyLightLayerHeap +
      holderBytes;

  const long rssKb = statusKb("VmRSS:");
  const long hwmKb = statusKb("VmHWM:");
  const double rssBytes = static_cast<double>(rssKb) * 1024.0;
  auto line = [&](const char *label, std::size_t bytes) {
    std::printf("  %-36s %8.2f MB  (%5.1f%% RSS)\n", label,
                bytes / 1048576.0,
                rssBytes > 0.0 ? 100.0 * static_cast<double>(bytes) / rssBytes
                               : 0.0);
  };

  std::printf("\n=== Memory Breakdown [%s] (chunks=%zu) ===\n", phase, nChunks);
  std::printf("  Struct sizes: WorldChunk=%zu B (sections=%zu B, BlockSection=%zu B, "
              "biomeSections=%zu B, heightmaps=%zu B, ChunkHolder=%zu B, "
              "PersistedLightSection=%zu B)\n",
              sizeof(WorldChunk),
              sizeof(std::declval<WorldChunk>().sections), sizeof(BlockSection),
              sizeof(std::declval<WorldChunk>().biomeSections),
              sizeof(std::declval<WorldChunk>().heightmaps),
              sizeof(ChunkHolder), sizeof(PersistedLightSection));
  std::printf("  OS RSS=%.2f MB  Peak(VmHWM)=%.2f MB\n", rssKb / 1024.0,
              hwmKb / 1024.0);
#ifdef TUFF_USE_JEMALLOC
  const std::size_t jeAlloc = jemallocStat("stats.allocated");
  const std::size_t jeActive = jemallocStat("stats.active");
  const std::size_t jeResident = jemallocStat("stats.resident");
  const std::size_t jeMapped = jemallocStat("stats.mapped");
  const std::size_t jeMeta = jemallocStat("stats.metadata");
  std::printf("  jemalloc: allocated=%.2f MB  active=%.2f MB  resident=%.2f MB  "
              "mapped=%.2f MB  metadata=%.2f MB\n",
              jeAlloc / 1048576.0, jeActive / 1048576.0, jeResident / 1048576.0,
              jeMapped / 1048576.0, jeMeta / 1048576.0);
#endif
  line("1. WorldChunk structs (total)", chunkStructBytes);
  line("   - inline BlockSection[24]", sectionsInlineBytes);
  line("   - inline BiomePaletted[24]", biomesInlineBytes);
  line("   - inline ChunkHeightmaps(4)", heightmapsInlineBytes);
  line("   - inline persistedLightIdx[24]", persistedLightIndexInlineBytes);
  line("   - other WorldChunk fields", otherChunkInlineBytes);
  line("2. Block PalettedContainer heap", totalBlockHeap);
  for (int b : {0, 1, 2, 4, 8, 16}) {
    char buf[64];
    std::snprintf(buf, sizeof(buf), "   - blocks %2d-bit (n=%zu)", b,
                  blockCountByBits[b]);
    line(buf, blockHeapByBits[b]);
  }
  line("3. Biome PalettedContainer heap", totalBiomeHeap);
  for (int b : {0, 1, 2, 4, 16}) {
    if (biomeCountByBits[b] == 0)
      continue;
    char buf[64];
    std::snprintf(buf, sizeof(buf), "   - biomes %2d-bit (n=%zu)", b,
                  biomeCountByBits[b]);
    line(buf, biomeHeapByBits[b]);
  }
  line("4. PersistedChunkLight (total)", persistedLightTotalBytes);
  line("   - sections vector headers", persistedLightVecBytes);
  line("   - blockLight mixed heap", persistedBlockLightHeapBytes);
  line("   - skyLight mixed heap", persistedSkyLightHeapBytes);
  std::printf("     (sections=%zu, block: uniform=%zu mixed=%zu, sky: uniform=%zu mixed=%zu)\n",
              persistedLightSections, persistedBlockUniform, persistedBlockMixed,
              persistedSkyUniform, persistedSkyMixed);
  line("5. Section LightLayer heap", blockLightLayerHeap + skyLightLayerHeap);
  line("6. ChunkHolder structs", holderBytes);
  line("ACCOUNTED CHUNK + HOLDER TOTAL", accountedChunkTotal);
  const std::size_t rssTotal = rssKb > 0 ? static_cast<std::size_t>(rssKb) * 1024 : 0;
  line("OTHER (registries/maps/jemalloc)",
       rssTotal > accountedChunkTotal ? rssTotal - accountedChunkTotal : 0);
  std::printf("  (blockEntities=%zu, beBuckets=%zu, per-chunk avg RSS=%.2f KB, "
              "accounted=%.2f KB)\n",
              totalBlockEntities, blockEntitiesBuckets,
              nChunks ? (rssBytes / 1024.0) / static_cast<double>(nChunks) : 0.0,
              nChunks ? (static_cast<double>(accountedChunkTotal) / 1024.0) /
                            static_cast<double>(nChunks)
                      : 0.0);
  std::fflush(stdout);
}

} // namespace

int main(int argc, char **argv) {
  try {
    const Options opt = parseArgs(argc, argv);
    const std::filesystem::path regionDir = defaultRegionDirectory(opt.worldDir);
    const auto targets = buildChunkTargets(opt.chunkCount);
    if (static_cast<int>(targets.size()) != opt.chunkCount) {
      throw std::runtime_error("Target grid smaller than requested chunkCount");
    }

    const auto loadStart = Clock::now();
    World world(-64, 320);
    terrain::DecodeOptions decodeOpt;
    decodeOpt.allowUnimplementedBlocks = true;

    std::size_t nonAirBlocks = 0;
    std::size_t unsupportedPaletteCells = 0;
    for (const auto [cx, cz] : targets) {
      terrain::DecodedChunk decoded =
          terrain::decodeChunkAt(regionDir, cx, cz, decodeOpt);
      if (decoded.status != terrain::DecodeStatus::Ok) {
        throw std::runtime_error("Failed to decode chunk (" + std::to_string(cx) +
                                 ", " + std::to_string(cz) + "): " +
                                 decoded.detail);
      }
      world.loadChunk(cx, cz);

      PersistedChunkLight persisted;
      persisted.isLightOn = decoded.isLightOn;
      if (decoded.isLightOn) {
        std::size_t lightSecCount = 0;
        for (const terrain::Section &sec : decoded.sections) {
          if (sec.blockLight || sec.skyLight)
            ++lightSecCount;
        }
        persisted.sections.reserve(lightSecCount);
      }

      for (const terrain::Section &sec : decoded.sections) {
        if (decoded.isLightOn && (sec.blockLight || sec.skyLight)) {
          persisted.sections.push_back(PersistedLightSection{
              .sectionY = sec.y,
              .blockLight = sec.blockLight,
              .skyLight = sec.skyLight,
          });
        }
        if (opt.loadBiomes && sec.biomes && !sec.biomes->palette.empty()) {
          const auto &srcBiomes = *sec.biomes;
          if (srcBiomes.palette.size() == 1) {
            world.setSectionBiomes(
                cx, static_cast<int>(sec.y), cz,
                makeUniformSectionBiomes(srcBiomes.palette.front()));
          } else {
            std::array<BiomeId, 64> palIds{};
            const std::size_t palCount =
                std::min<std::size_t>(srcBiomes.palette.size(), palIds.size());
            for (std::size_t p = 0; p < palCount; ++p)
              palIds[p] = internBiomeId(srcBiomes.palette[p]);
            std::array<BiomeId, 64> cells{};
            for (std::size_t i = 0; i < 64; ++i) {
              const std::size_t cellVal = srcBiomes.cell(i);
              cells[i] = cellVal < palCount ? palIds[cellVal] : palIds[0];
            }
            world.setSectionBiomes(cx, static_cast<int>(sec.y), cz,
                                   BiomePalettedContainer::fromValues(cells));
          }
        }
        if (!sec.blockStates) {
          continue;
        }
        const auto &packed = *sec.blockStates;
        const int baseY = static_cast<int>(sec.y) * 16;
        if (packed.bitsPerEntry == 0) {
          const auto &entry = packed.palette[0];
          if (entry.state.isAir()) {
            continue;
          }
          for (int i = 0; i < 4096; ++i) {
            const int y = baseY + (i >> 8);
            if (y < world.minY() || y >= world.maxY())
              continue;
            const int x = cx * 16 + (i & 15);
            const int z = cz * 16 + ((i >> 4) & 15);
            world.rawSetBlock(Pos{x, y, z}, entry.state);
            ++nonAirBlocks;
            if (!entry.supported)
              ++unsupportedPaletteCells;
          }
          continue;
        }
        for (int i = 0; i < 4096; ++i) {
          const std::size_t pIdx = packed.cell(static_cast<std::size_t>(i));
          if (pIdx >= packed.palette.size()) {
            throw std::runtime_error("Invalid palette index in chunk (" +
                                     std::to_string(cx) + ", " +
                                     std::to_string(cz) + ")");
          }
          const auto &entry = packed.palette[pIdx];
          if (entry.state.isAir())
            continue;
          const int y = baseY + (i >> 8);
          if (y < world.minY() || y >= world.maxY())
            continue;
          const int x = cx * 16 + (i & 15);
          const int z = cz * 16 + ((i >> 4) & 15);
          world.rawSetBlock(Pos{x, y, z}, entry.state);
          ++nonAirBlocks;
          if (!entry.supported)
            ++unsupportedPaletteCells;
        }
      }

      if (decoded.isLightOn) {
        world.setChunkPersistedLight(cx, cz, std::move(persisted));
      }
    }

    world.primeHeightmaps();
    world.rules.randomTickSpeed = opt.randomTickSpeed;
    const auto loadEnd = Clock::now();
    const double loadMs =
        std::chrono::duration<double, std::milli>(loadEnd - loadStart).count();

    if (opt.memReport) {
      printMemBreakdown(world, "after_load_before_compact");
    }
    if (opt.compactAfterLoad) {
      while (world.compactDirtyBlockSections(4096) > 0) {
      }
      if (opt.memReport) {
        printMemBreakdown(world, "after_compact");
      }
    }

    for (int i = 0; i < opt.warmupTicks; ++i) {
      world.tick();
    }

    world.diagnostics().randomTickStats.reset();
    std::unordered_map<std::string, std::uint64_t> unsupportedCounts;
    if (opt.diag) {
      world.observers().unsupportedRandomTickObserver =
          [&](Pos pos, BlockState state, bool isFluid) {
        std::string key = (isFluid ? "fluid:" : "block:") +
                          std::string(state.block().name());
        if (!isFluid && state.is(Blocks::GRASS_BLOCK)) {
          key += " (above=" +
                 std::string(world.getBlock(pos.relative(Direction::Up))
                                 .block()
                                 .name()) +
                 ")";
        }
        ++unsupportedCounts[std::move(key)];
      };
    }
    std::vector<std::int64_t> fullTickNs;
    std::vector<std::int64_t> randomTickNs;
    fullTickNs.reserve(static_cast<std::size_t>(opt.measureTicks));
    randomTickNs.reserve(static_cast<std::size_t>(opt.measureTicks));
    for (int i = 0; i < opt.measureTicks; ++i) {
      const auto t0 = Clock::now();
      world.tick();
      const auto t1 = Clock::now();
      fullTickNs.push_back(
          std::chrono::duration_cast<std::chrono::nanoseconds>(t1 - t0).count());
      randomTickNs.push_back(
          static_cast<std::int64_t>(world.diagnostics().randomTickStats.lastTickNs));
    }

    const Stats fullStats = summarize(std::move(fullTickNs));
    const Stats randomStats = summarize(std::move(randomTickNs));
    const auto &rt = world.diagnostics().randomTickStats;
    std::printf(
        "CPP_RTBENCH_RESULT allocator=%s ticks=%d chunks=%d speed=%d load_ms=%.3f "
        "non_air=%zu unsupported_cells=%zu "
        "randomtick_total_ms=%.3f randomtick_mean_ms=%.4f randomtick_median_ms=%.4f randomtick_p95_ms=%.4f randomtick_p99_ms=%.4f randomtick_max_ms=%.4f "
        "full_total_ms=%.3f full_mean_ms=%.4f full_median_ms=%.4f full_p95_ms=%.4f full_p99_ms=%.4f full_max_ms=%.4f "
        "chunks_visited=%llu sections_visited=%llu sections_sparse=%llu sections_dense=%llu "
        "positions_probed=%llu blocks_ticked=%llu fluids_ticked=%llu ticks_applied=%llu ticks_unsupported=%llu\n",
        memory::backend(), opt.measureTicks, opt.chunkCount, opt.randomTickSpeed,
        loadMs, nonAirBlocks, unsupportedPaletteCells,
        randomStats.totalMs, randomStats.meanMs, randomStats.medianMs,
        randomStats.p95Ms, randomStats.p99Ms, randomStats.maxMs,
        fullStats.totalMs, fullStats.meanMs, fullStats.medianMs,
        fullStats.p95Ms, fullStats.p99Ms, fullStats.maxMs,
        static_cast<unsigned long long>(rt.chunksVisited),
        static_cast<unsigned long long>(rt.sectionsVisited),
        static_cast<unsigned long long>(rt.sectionsSparsePath),
        static_cast<unsigned long long>(rt.sectionsDensePath),
        static_cast<unsigned long long>(rt.positionsProbed),
        static_cast<unsigned long long>(rt.blocksTicked),
        static_cast<unsigned long long>(rt.fluidsTicked),
        static_cast<unsigned long long>(rt.ticksApplied),
        static_cast<unsigned long long>(rt.ticksUnsupported));
    if (opt.diag && !unsupportedCounts.empty()) {
      std::vector<std::pair<std::uint64_t, std::string>> sorted;
      sorted.reserve(unsupportedCounts.size());
      for (const auto &[k, v] : unsupportedCounts) {
        sorted.emplace_back(v, k);
      }
      std::sort(sorted.begin(), sorted.end(),
                [](const auto &a, const auto &b) { return a.first > b.first; });
      std::printf("--- Unsupported RandomTick Breakdown (%zu kinds) ---\n",
                  sorted.size());
      for (const auto &[cnt, name] : sorted) {
        std::printf("  %10llu  %s\n", static_cast<unsigned long long>(cnt),
                    name.c_str());
      }
    }
    if (opt.memReport) {
      printMemBreakdown(world, "after_1000_ticks");
    }
    return 0;
  } catch (const std::exception &ex) {
    std::fprintf(stderr, "random_tick_benchmark error: %s\n", ex.what());
    return 1;
  }
}
