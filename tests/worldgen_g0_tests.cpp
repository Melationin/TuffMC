#include "tuff/world/level/world.hpp"
#include "tuff/world/light/service.hpp"
#include "tuff/core/nbt.hpp"
#include "tuff/world/chunk/region.hpp"
#include "tuff/world/chunk/terrain_codec.hpp"
#include "tuff/world/levelgen/worldgen.hpp"

#include <cassert>
#include <filesystem>
#include <iostream>
#include <sstream>
#include <stdexcept>
#include <string>
#include <vector>

namespace {

void require(bool cond, const char *msg) {
  if (!cond)
    throw std::runtime_error(msg);
}

using namespace tuff;
using namespace tuff::worldgen;

class TestTerrainGenerator final : public ChunkGenerator {
public:
  void createBiomes(WorldGenRegion &region, ProtoChunk &chunk,
                    std::int64_t) override {
    // Reject writes during BIOMES (blockStateWriteRadius == -1).
    require(!region.ensureCanWrite(chunk.pos().x << 4, 64, chunk.pos().z << 4),
            "BIOMES step must disallow block writes");

    const std::string biome = ((chunk.pos().x + chunk.pos().z) & 1) == 0
                                  ? "minecraft:plains"
                                  : "minecraft:desert";
    const int minQy = chunk.minY() >> 2;
    const int maxQy = (chunk.maxY() >> 2) - 1;
    for (int qy = minQy; qy <= maxQy; ++qy) {
      for (int qz = 0; qz < 4; ++qz) {
        for (int qx = 0; qx < 4; ++qx) {
          chunk.setNoiseBiome((chunk.pos().x << 2) + qx, qy,
                              (chunk.pos().z << 2) + qz, biome);
        }
      }
    }
  }

  void fillFromNoise(WorldGenRegion &region, ProtoChunk &chunk,
                     std::int64_t) override {
    const int wx0 = chunk.pos().x << 4;
    const int wz0 = chunk.pos().z << 4;
    // Neighbor outside writeRadius=0 must reject block write.
    require(!region.setBlockState(wx0 + 16, 64, wz0, defaultState("stone")),
            "NOISE step must reject writes outside chunk");
    // Neighbor chunk biome within r=1 is readable.
    (void)region.getNoiseBiome((chunk.pos().x + 1) << 2, 16,
                               chunk.pos().z << 2);

    const BlockState bedrock = defaultState("bedrock");
    const BlockState stone = defaultState("stone");
    for (int lx = 0; lx < 16; ++lx) {
      for (int lz = 0; lz < 16; ++lz) {
        require(region.setBlockState(wx0 + lx, -64, wz0 + lz, bedrock),
                "bedrock fill");
        for (int y = -63; y <= 62; ++y) {
          require(region.setBlockState(wx0 + lx, y, wz0 + lz, stone),
                  "stone fill");
        }
      }
    }
  }

  void buildSurface(WorldGenRegion &region, ProtoChunk &chunk,
                    std::int64_t) override {
    const int wx0 = chunk.pos().x << 4;
    const int wz0 = chunk.pos().z << 4;
    const std::string_view biome =
        chunk.getNoiseBiome(chunk.pos().x << 2, 16, chunk.pos().z << 2);
    const BlockState top =
        biome == "minecraft:desert" ? defaultState("sand") : defaultState("grass_block");
    for (int lx = 0; lx < 16; ++lx) {
      for (int lz = 0; lz < 16; ++lz)
        region.setBlockState(wx0 + lx, 63, wz0 + lz, top);
    }
  }

  void applyCarvers(WorldGenRegion &region, ProtoChunk &chunk,
                    std::int64_t) override {
    if (chunk.pos().x == 0 && chunk.pos().z == 0) {
      chunk.getOrCreateCarvingMask().set(4, 10, 7);
      region.setBlockState(4, 10, 7, BlockState{});
    }
  }

  void applyBiomeDecoration(WorldGenRegion &region, ProtoChunk &chunk,
                            std::int64_t) override {
    if (chunk.pos().x == 0 && chunk.pos().z == 0) {
      // Write a stone marker + water spring into neighboring chunk (1, 0) within writeRadius=1.
      require(region.setBlockState(16, 64, 5, defaultState("water")),
              "FEATURES step must allow r=1 neighbor write");
    }
  }
};

void testStatusAndPyramid() {
  const auto &list = ChunkStatus::statusList();
  require(list.size() == 12, "ChunkStatus must have 12 statuses");
  require(list[0] == &ChunkStatus::empty() &&
              list[11] == &ChunkStatus::full(),
          "status list order");
  require(ChunkStatus::empty().chunkType() == ChunkType::ProtoChunk &&
              ChunkStatus::spawn().chunkType() == ChunkType::ProtoChunk &&
              ChunkStatus::full().chunkType() == ChunkType::LevelChunk,
          "ChunkType mapping");
  require(ChunkStatus::byName("minecraft:carvers") == &ChunkStatus::carvers() &&
              ChunkStatus::byName("biomes") == &ChunkStatus::biomes() &&
              ChunkStatus::byName("minecraft:missing") == nullptr,
          "ChunkStatus::byName");

  // Heightmap masks per ChunkStatus.
  require(ChunkStatus::surface().heightmapsAfter().size() == 2 &&
              ChunkStatus::carvers().heightmapsAfter().size() == 4,
          "heightmapsAfter transition at Carvers");

  // Cross-check ChunkPyramid::generationPyramid against ticket_levels.
  for (int level = 30; level <= 46; ++level) {
    const auto fromPyramid = generationStatusForLevel(level);
    const auto fromTickets = ticket_levels::generationStatus(level);
    require(fromPyramid == fromTickets,
            "generationStatusForLevel must match ticket_levels::generationStatus");
  }
  const ChunkStep &noiseStep =
      ChunkPyramid::generationPyramid().getStepTo(ChunkStatusId::Noise);
  require(noiseStep.blockStateWriteRadius() == 0 &&
              noiseStep.directDependencies().getRadius() == 8 &&
              noiseStep.directDependencies().get(0) == ChunkStatusId::Biomes &&
              noiseStep.directDependencies().get(1) == ChunkStatusId::Biomes &&
              noiseStep.directDependencies().get(8) ==
                  ChunkStatusId::StructureStarts,
          "NOISE directDependencies");

  const ChunkStep &featStep =
      ChunkPyramid::generationPyramid().getStepTo(ChunkStatusId::Features);
  require(featStep.blockStateWriteRadius() == 1 &&
              featStep.directDependencies().get(1) == ChunkStatusId::Carvers &&
              featStep.directDependencies().get(8) ==
                  ChunkStatusId::StructureStarts,
          "FEATURES directDependencies");

  const ChunkStep &loadLight =
      ChunkPyramid::loadingPyramid().getStepTo(ChunkStatusId::Light);
  require(loadLight.directDependencies().getRadius() == 1 &&
              loadLight.directDependencies().get(1) ==
                  ChunkStatusId::InitializeLight,
          "LOADING_PYRAMID Light radius=1");

  // Pin full 12-element accumulatedDependencies of FULL against official server-26.1.jar probe.
  const ChunkStep &genFull =
      ChunkPyramid::generationPyramid().getStepTo(ChunkStatusId::Full);
  const std::vector<ChunkStatusId> expectedGenFullAcc{
      ChunkStatusId::Spawn,
      ChunkStatusId::InitializeLight,
      ChunkStatusId::Carvers,
      ChunkStatusId::Biomes,
      ChunkStatusId::StructureStarts,
      ChunkStatusId::StructureStarts,
      ChunkStatusId::StructureStarts,
      ChunkStatusId::StructureStarts,
      ChunkStatusId::StructureStarts,
      ChunkStatusId::StructureStarts,
      ChunkStatusId::StructureStarts,
      ChunkStatusId::StructureStarts,
  };
  require(genFull.accumulatedDependencies().asList() == expectedGenFullAcc,
          "GENERATION_PYRAMID FULL accumulatedDependencies must match server-26.1.jar");

  const ChunkStep &loadFull =
      ChunkPyramid::loadingPyramid().getStepTo(ChunkStatusId::Full);
  const std::vector<ChunkStatusId> expectedLoadFullAcc{
      ChunkStatusId::Spawn,
      ChunkStatusId::InitializeLight,
  };
  require(loadFull.accumulatedDependencies().asList() == expectedLoadFullAcc,
          "LOADING_PYRAMID FULL accumulatedDependencies must match server-26.1.jar");
}

void testBiomeContainerAndCarvingMask() {
  for (int count : {1, 2, 4, 8, 16, 64}) {
    BiomePalettedContainer boxStorage;
    BiomePaletteContainer box(boxStorage, "minecraft:plains");
    for (int qy = 0; qy < 4; ++qy) {
      for (int qz = 0; qz < 4; ++qz) {
        for (int qx = 0; qx < 4; ++qx) {
          const int cell = (qy << 4) | (qz << 2) | qx;
          const int id = cell % count;
          box.set(qx, qy, qz, "minecraft:biome_" + std::to_string(id));
        }
      }
    }
    std::vector<std::string> palette;
    std::vector<std::uint64_t> data;
    int bits = 0;
    box.pack(palette, data, bits);
    if (count == 1)
      require(bits == 0 && data.empty(), "single biome 0 bits");
    else if (count == 2)
      require(bits == 1, "2 biomes -> 1 bit");
    else if (count == 4)
      require(bits == 2, "4 biomes -> 2 bits");
    else if (count == 8)
      require(bits == 3, "8 biomes -> 3 bits");
    else if (count == 16)
      require(bits == 4, "16 biomes -> 4 bits");
    else if (count == 64)
      require(bits == 6, "64 biomes -> 6 bits");

    BiomePalettedContainer restoredStorage;
    BiomePaletteContainer restored(restoredStorage, "minecraft:plains");
    std::string err;
    require(restored.unpack(palette, data, err), err.c_str());
    for (int qy = 0; qy < 4; ++qy) {
      for (int qz = 0; qz < 4; ++qz) {
        for (int qx = 0; qx < 4; ++qx) {
          require(restored.get(qx, qy, qz) == box.get(qx, qy, qz),
                  "biome round-trip mismatch");
        }
      }
    }
  }

  CarvingMask mask(-64, 384);
  mask.set(0, -64, 0);
  mask.set(15, -1, 15);
  mask.set(7, 319, 3);
  const auto words = mask.toLongArray();
  const CarvingMask restored = CarvingMask::fromLongArray(words, -64, 384);
  require(restored.get(0, -64, 0) && restored.get(15, -1, 15) &&
              restored.get(7, 319, 3) && !restored.get(1, -64, 0),
          "CarvingMask round-trip");
}

void testProtoChunkPersistenceAndPipeline(
    const std::filesystem::path &scratchDir) {
  std::filesystem::remove_all(scratchDir);
  std::filesystem::create_directories(scratchDir);
  RegionFileStore store(scratchDir);

  TestTerrainGenerator generator;
  {
    ChunkGenerationPipeline partial(generator, 123456789LL, &store);
    // Loading level 35 maps to ChunkStatusId::Carvers in 26.1.
    BaseChunk *carvedAccess = partial.ensureForLoadingLevel({0, 0}, 35);
    require(carvedAccess != nullptr &&
                chunkPersistedStatus(*carvedAccess) == ChunkStatusId::Carvers,
            "level 35 generates to Carvers");
    auto protoOpt = partial.takeProtoChunk({0, 0});
    require(protoOpt != nullptr, "take ProtoChunk at Carvers");

    ProtoChunk &proto = *protoOpt;
    require(proto.getBlockState(0, 63, 0) == defaultState("grass_block"),
            "chunk (0,0) surface is grass_block");
    require(proto.getBlockState(4, 10, 7).isAir(),
            "chunk (0,0) carved cell is air");
    require(proto.carvingMask() && proto.carvingMask()->get(4, 10, 7),
            "chunk (0,0) carving mask bit recorded");
    require(proto.getHeight(HeightmapType::WorldSurface, 0, 0) == 63,
            "chunk (0,0) WORLD_SURFACE height");

    const nbt::RootTag nbtRoot = encodeProtoChunkToNbt(proto, 42);
    const std::vector<std::uint8_t> rawBytes = nbt::writeRoot(nbtRoot);

    // Default terrain decode must still preserve strict requireFullStatus=true.
    terrain::DecodedChunk strictCheck = terrain::decodeChunkNbt(rawBytes);
    require(strictCheck.status == terrain::DecodeStatus::Unsupported &&
                strictCheck.detail.find("not full") != std::string::npos,
            "strict decode rejects non-full protochunk");

    // Store partial ProtoChunk into real .mca file.
    const auto wr = store.writeChunk({0, 0}, rawBytes, 100);
    require(wr.wrote, "write ProtoChunk to .mca");
  }

  // Reload from .mca in a fresh pipeline, verify state & biomes, and finish to FULL -> World!
  World world;
  TestTerrainGenerator resumedGen;
  ChunkGenerationPipeline resumed(resumedGen, 123456789LL, &store, &world);
  require(resumed.generateAndInstallIntoWorld({0, 0}, world),
          "resume from .mca and install FULL into World");
  require(resumed.stats().chunksLoadedFromStore >= 1,
          "resumed loaded persisted ProtoChunk from store");
  require(world.isChunkLoaded(0, 0) &&
              world.getBlock({0, 63, 0}) == defaultState("grass_block") &&
              world.getBlock({4, 10, 7}).isAir(),
          "World received resumed chunk terrain");

  // Also test generating neighbor chunk (1, 0) directly and verify post-processing scheduled water!
  require(resumed.generateAndInstallIntoWorld({1, 0}, world),
          "install neighbor chunk (1, 0)");
  // Verify ChunkStatusId::Light leaves lightCorrect=false when no LightService is attached.
  require(world.getBlock({16, 64, 5}) == defaultState("water"),
          "Features writeRadius=1 water landed in (1, 0)");

  // WorldChunk remaps *WG heightmaps directly without ImposterProtoChunk.
  WorldChunk *wc0 = world.chunkMap().findWorldChunk(0, 0);
  require(wc0 != nullptr &&
              chunkPersistedStatus(*wc0) == ChunkStatusId::Full &&
              wc0->getHeight(HeightmapType::WorldSurfaceWG, 0, 0) == 63,
          "WorldChunk & WG heightmap remap");

  std::filesystem::remove_all(scratchDir);
}

void testPipelineWithLightService() {
  World world(-64, 320);
  LightWorkerOptions opts;
  opts.batchWindowMs = 0;
  world.enableLighting(opts);

  TestTerrainGenerator gen;
  auto lightContext = std::make_shared<LightOpticalContext>();
  lightContext->set(world.lightService()->opticalTable(),
                    world.lightService()->skyLightEnabled());
  GeneratedLightQueue lightQueue;
  ChunkGenerationPipeline pipe(gen, 123456789LL, nullptr, &world, lightContext,
                               &lightQueue, /*asyncWorldGenLight=*/false);
  BaseChunk &litChunk = pipe.ensureStatus({0, 0}, ChunkStatusId::Light);
  // Light 阶段完成并行 3x3 初始光照计算并产出 PrecomputedChunkLight。
  require(litChunk.isLightCorrect(),
          "ChunkStatusId::Light completes parallel initial light computation");

  // 生成期只投递纯值输入；LightService 的提交在主线程 pump 里完成。
  require(lightQueue.size() > 0, "pipeline queued generation-time light work");
  for (GeneratedLightWork &work : lightQueue.drain()) {
    if (work.compute) {
      require(world.requestGeneratedChunkLightCompute(work.position.x,
                                                      work.position.z) != 0,
              "compute request accepted");
    } else {
      require(world.submitGeneratedChunkLight(std::move(work.input)) != 0,
              "geometry submission accepted");
    }
  }

  auto *proto =
      litChunk.isProtoChunk() ? static_cast<ProtoChunk *>(&litChunk) : nullptr;
  require(proto != nullptr, "chunk before Full must be ProtoChunk");
  const int topSecIdx = proto->sectionIndex(64);
  require(world.lightService() != nullptr, "light service is attached");

  // 流水线已经继续往下走了，这里才回头等引擎把这一块算完。
  world.lightService()->flushAndWait();
  world.drainLightPublications();
  require(world.lightService()->isChunkSettled(0, 0),
          "async light reaches complete after the pipeline moved on");
  require(world.lightService()->latestLayerChunk(LightLayer::Sky, 0, 0) !=
              nullptr,
          "Light engine publishes sky layer for the generated chunk");
  (void)topSecIdx;

  require(pipe.generateAndInstallIntoWorld({0, 0}, world),
          "install lit Full chunk into World");
  world.lightService()->flushAndWait();
  world.drainLightPublications();

  // Open sky at y=64 above grass_block at y=63 has sky light 15; underground carved cave (4,10,7) has 0.
  require(world.getBrightness({0, 64, 0}, 0) == 15,
          "sky brightness above generated surface must be 15");
  require(world.getBrightness({4, 10, 7}, 0) == 0,
          "carved underground cave brightness must be 0");
}

void testBiomeRegistryAndUniformSharing() {
  static_assert(kMaxWorldHeight == TUFF_MAX_WORLD_HEIGHT);
  static_assert(kSectionCapacity == kMaxWorldHeight / 16);

  auto &reg = BiomeRegistry::instance();
  require(reg.count() >= kVanillaBiomeCount,
          "BiomeRegistry pre-registers all 65 vanilla 26.1 biomes");
  require(BiomeRegistry::findVanilla("minecraft:badlands") == 0u &&
              BiomeRegistry::findVanilla("badlands") == 0u,
          "badlands has vanilla id 0");
  require(BiomeRegistry::findVanilla("minecraft:plains") == kDefaultBiomeId &&
              BiomeRegistry::findVanilla("plains") == 40u,
          "plains has vanilla id 40");
  require(BiomeRegistry::findVanilla("minecraft:wooded_badlands") == 64u,
          "wooded_badlands has vanilla id 64");
  for (BiomeId id = 0; id < kVanillaBiomeCount; ++id) {
    const std::string_view n = reg.name(id);
    require(BiomeRegistry::findVanilla(n) == id && reg.find(n) == id,
            "vanilla biome round-trip matches id");
  }

  // Dynamic custom biome interning
  const BiomeId customA = reg.intern("test:crystal_cavern");
  const BiomeId customB = reg.intern("test:crystal_cavern");
  require(customA >= kVanillaBiomeCount && customA == customB,
          "custom biome interning is stable");
  require(reg.name(customA) == "test:crystal_cavern",
          "custom biome name round-trips");

  // Uniform section zero-heap representation + CoW isolation on shared packed storage
  auto s1 = makeUniformSectionBiomes("minecraft:forest");
  auto s2 = makeUniformSectionBiomes(static_cast<BiomeId>(VanillaBiomeId::Forest));
  require(s1.isSingle() && s2.isSingle() && s1.storage() == nullptr &&
              s2.storage() == nullptr &&
              s1.singleValue() == s2.singleValue(),
          "uniform forest sections use zero-heap SingleValue storage");
  BiomePaletteContainer view(s1, kDefaultBiomeId);
  require(view.get(2, 2, 2) == "minecraft:forest",
          "uniform view reads forest");
  view.set(1, 1, 1, "minecraft:desert");
  require(!s1.isSingle() && s1.bits() == 1 && s2.isSingle(),
          "writing to uniform section allocates 1-bit storage without affecting copies");
  BiomePalettedContainer sharedCopy = s1;
  require(sharedCopy.storage() == s1.storage(),
          "copying mixed BiomePalettedContainer shares underlying storage");
  BiomePaletteContainer viewCopy(sharedCopy, kDefaultBiomeId);
  viewCopy.set(0, 0, 0, "minecraft:taiga");
  require(sharedCopy.storage() != s1.storage(),
          "writing to shared mixed section triggers copy-on-write");
  require(s1.get(0) == static_cast<BiomeId>(VanillaBiomeId::Forest) &&
              s1.get(BiomePaletteContainer::index(1, 1, 1)) ==
                  static_cast<BiomeId>(VanillaBiomeId::Desert),
          "original section remains untouched after CoW");
  require(viewCopy.get(0, 0, 0) == "minecraft:taiga" &&
              viewCopy.get(1, 1, 1) == "minecraft:desert",
          "mutated CoW copy preserves updated and untouched cells");
}

} // namespace

int main(int argc, char **argv) {
  const std::filesystem::path scratchDir =
      argc > 1 ? std::filesystem::path(argv[1])
               : std::filesystem::temp_directory_path() /
                     "redstone-worldgen-g0-test";
  testBiomeRegistryAndUniformSharing();
  testStatusAndPyramid();
  testBiomeContainerAndCarvingMask();
  testProtoChunkPersistenceAndPipeline(scratchDir);
  testPipelineWithLightService();
  std::cout << "worldgen_g0 tests passed\n";
  return 0;
}
