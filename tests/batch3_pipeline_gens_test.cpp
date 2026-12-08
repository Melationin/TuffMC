#include "tuff/world/block/block.hpp"
#include "tuff/world/block/entity/piston.hpp"
#include "tuff/world/chunk/storage.hpp"
#include "tuff/world/entity/entity.hpp"
#include "tuff/world/level/chunk_map.hpp"
#include "tuff/world/level/server_worlds.hpp"
#include "tuff/world/level/world.hpp"
#include "tuff/world/levelgen/biome_source.hpp"
#include "tuff/world/levelgen/chunk_generator.hpp"
#include "tuff/world/levelgen/chunk_status.hpp"
#include "tuff/world/levelgen/generator_factory.hpp"
#include "tuff/world/levelgen/noise_router.hpp"
#include "tuff/world/levelgen/proto_chunk.hpp"
#include "tuff/world/levelgen/worldgen_scheduler.hpp"

#include <cassert>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

using namespace tuff;
using namespace tuff::worldgen;

namespace {

nbt::Tag compound() { return nbt::Tag::makeCompound(); }

void putTag(nbt::Tag &c, std::string k, nbt::Tag v) {
  c.put(std::move(k), std::move(v));
}

nbt::Tag makeEntityTag(std::string id, double x, double y, double z,
                       std::int32_t u0, std::int32_t u1, std::int32_t u2,
                       std::int32_t u3) {
  nbt::Tag tag = compound();
  putTag(tag, "id", nbt::Tag::makeString(std::move(id)));
  putTag(tag, "Pos",
         nbt::Tag::makeList(6, {nbt::Tag::makeDouble(x),
                                nbt::Tag::makeDouble(y),
                                nbt::Tag::makeDouble(z)}));
  putTag(tag, "UUID", nbt::Tag::makeIntArray({u0, u1, u2, u3}));
  return tag;
}

nbt::Tag makeBlockEntityTag(std::string id, int x, int y, int z) {
  nbt::Tag tag = compound();
  putTag(tag, "id", nbt::Tag::makeString(std::move(id)));
  putTag(tag, "x", nbt::Tag::makeInt(x));
  putTag(tag, "y", nbt::Tag::makeInt(y));
  putTag(tag, "z", nbt::Tag::makeInt(z));
  return tag;
}

void writeGzipNbt(const std::filesystem::path &path, const nbt::RootTag &root) {
  std::filesystem::create_directories(path.parent_path());
  const auto raw = nbt::writeRoot(root);
  const auto gz = nbt::compress(raw, 31);
  std::ofstream out(path, std::ios::binary | std::ios::trunc);
  assert(out.good());
  out.write(reinterpret_cast<const char *>(gz.data()),
            static_cast<std::streamsize>(gz.size()));
  assert(out.good());
}

void testFlatLevelSource() {
  FlatLevelGeneratorSettings settings;
  settings.biomeId = "minecraft:desert";
  settings.layersInfo = {
      {1, "minecraft:bedrock", {}},
      {2, "minecraft:dirt", {}},
      {1, "minecraft:grass_block", {}},
      {1, "minecraft:water", {}},
  };
  settings.lakes = false;
  settings.features = false;
  settings.structureOverrides = std::vector<std::string>{};

  FlatLevelSource flatGen(settings, -64, 384, nullptr);
  assert(flatGen.minY() == -64);
  assert(flatGen.height() == 384);
  assert(flatGen.seaLevel() == -63);
  assert(flatGen.getSpawnHeight(-64, 384) == -59);

  ChunkGenerationPipeline pipeline(flatGen, 12345);
  BaseChunk &base = pipeline.ensureStatus({0, 0}, ChunkStatusId::Full);
  assert(base.isProtoChunk());
  auto &proto = static_cast<ProtoChunk &>(base);
  assert(proto.persistedStatus() == ChunkStatusId::Full);

  assert(proto.getBlockState(0, -64, 0).is(Blocks::BEDROCK));
  assert(proto.getBlockState(15, -63, 15).is(Blocks::DIRT));
  assert(proto.getBlockState(7, -62, 9).is(Blocks::DIRT));
  assert(proto.getBlockState(3, -61, 12).is(Blocks::GRASS_BLOCK));
  assert(proto.getBlockState(4, -60, 4).is(Blocks::WATER));
  assert(proto.getBlockState(4, -59, 4).isAir());
  assert(proto.getNoiseBiome(0, 0, 0) == "minecraft:desert");
  assert(proto.getNoiseBiome(3, 10, 3) == "minecraft:desert");
}

void testDebugLevelSource() {
  const auto &states = DebugLevelSource::allStates();
  assert(!states.empty());
  assert(DebugLevelSource::gridWidth() > 0);
  assert(DebugLevelSource::gridHeight() > 0);
  assert(DebugLevelSource::getBlockStateFor(2, 2).isAir());
  assert(DebugLevelSource::getBlockStateFor(-1, 1).isAir());
  assert(DebugLevelSource::getBlockStateFor(1, 3) == states[1]);

  DebugLevelSource debugGen(0, 384);
  ChunkGenerationPipeline pipeline(debugGen, 999);
  BaseChunk &base = pipeline.ensureStatus({0, 0}, ChunkStatusId::Full);
  assert(base.isProtoChunk());
  auto &proto = static_cast<ProtoChunk &>(base);
  assert(proto.getBlockState(0, 60, 0).is(Blocks::BARRIER));
  assert(proto.getBlockState(15, 60, 15).is(Blocks::BARRIER));
  assert(proto.getBlockState(1, 70, 1) == DebugLevelSource::getBlockStateFor(1, 1));
  assert(proto.getBlockState(1, 70, 3) == DebugLevelSource::getBlockStateFor(1, 3));
  assert(proto.getBlockState(2, 70, 2).isAir());
  assert(proto.getNoiseBiome(0, 16, 0) == "minecraft:plains");
}

void testCheckerboardColumnBiomeSource() {
  CheckerboardColumnBiomeSource cb(
      {"minecraft:plains", "minecraft:desert", "minecraft:badlands"}, 0);
  const ClimateSampler sampler{};
  assert(cb.possibleBiomes().size() == 3);
  // scale = 0 -> bitShift = 2 -> 4-quart (16-block) cells
  assert(cb.getNoiseBiome(0, 0, 0, sampler) == "minecraft:plains");
  assert(cb.getNoiseBiome(3, 5, 3, sampler) == "minecraft:plains");
  assert(cb.getNoiseBiome(4, -3, 0, sampler) == "minecraft:desert");
  assert(cb.getNoiseBiome(8, 12, 0, sampler) == "minecraft:badlands");
  assert(cb.getNoiseBiome(12, 0, 0, sampler) == "minecraft:plains");
  // Negative coordinate floorMod wrapping: (-1 >> 2) == -1 -> (-1 mod 3) == 2
  assert(cb.getNoiseBiome(-1, 0, 0, sampler) == "minecraft:badlands");
  assert(cb.getNoiseBiome(4, 99, 0, sampler) ==
         cb.getNoiseBiome(4, -50, 0, sampler));

  CheckerboardColumnBiomeSource scaled(
      {"minecraft:forest", "minecraft:taiga"}, 2);
  // scale = 2 -> bitShift = 4 -> 16-quart cells
  assert(scaled.getNoiseBiome(15, 0, 0, sampler) == "minecraft:forest");
  assert(scaled.getNoiseBiome(16, 0, 0, sampler) == "minecraft:taiga");
}

void testLevelStemGeneratorAndCustomDimensions(
    const std::filesystem::path &worldDir,
    const std::filesystem::path &worldgenDir) {
  std::error_code ec;
  std::filesystem::remove_all(worldDir, ec);
  assert(ensureWorldDirectory(worldDir, 77777));

  nbt::Tag dims = compound();
  {
    nbt::Tag ow = compound();
    putTag(ow, "type", nbt::Tag::makeString("minecraft:overworld"));
    nbt::Tag gen = compound();
    putTag(gen, "type", nbt::Tag::makeString("minecraft:flat"));
    nbt::Tag settings = compound();
    putTag(settings, "biome", nbt::Tag::makeString("minecraft:plains"));
    putTag(settings, "lakes", nbt::Tag::makeByte(0));
    putTag(settings, "features", nbt::Tag::makeByte(0));
    putTag(settings, "structure_overrides", nbt::Tag::makeList(8));
    nbt::Tag layer0 = compound();
    putTag(layer0, "block", nbt::Tag::makeString("minecraft:stone"));
    putTag(layer0, "height", nbt::Tag::makeInt(3));
    putTag(settings, "layers", nbt::Tag::makeList(10, {std::move(layer0)}));
    putTag(gen, "settings", std::move(settings));
    putTag(ow, "generator", std::move(gen));
    putTag(dims, "minecraft:overworld", std::move(ow));
  }
  {
    nbt::Tag dbg = compound();
    putTag(dbg, "type", nbt::Tag::makeString("minecraft:overworld"));
    nbt::Tag gen = compound();
    putTag(gen, "type", nbt::Tag::makeString("minecraft:debug"));
    putTag(dbg, "generator", std::move(gen));
    putTag(dims, "custom:debug_dim", std::move(dbg));
  }
  const bool haveAssets =
      !worldgenDir.empty() && std::filesystem::exists(worldgenDir);
  if (haveAssets) {
    nbt::Tag customNoise = compound();
    putTag(customNoise, "type", nbt::Tag::makeString("minecraft:overworld"));
    nbt::Tag gen = compound();
    putTag(gen, "type", nbt::Tag::makeString("minecraft:noise"));
    putTag(gen, "settings", nbt::Tag::makeString("minecraft:overworld"));
    nbt::Tag bs = compound();
    putTag(bs, "type", nbt::Tag::makeString("minecraft:checkerboard"));
    putTag(bs, "scale", nbt::Tag::makeInt(0));
    putTag(bs, "biomes",
           nbt::Tag::makeList(8, {nbt::Tag::makeString("minecraft:plains"),
                                  nbt::Tag::makeString("minecraft:desert")}));
    putTag(gen, "biome_source", std::move(bs));
    putTag(customNoise, "generator", std::move(gen));
    putTag(dims, "custom:checker_noise", std::move(customNoise));
  }

  nbt::RootTag settingsRoot;
  settingsRoot.name = "";
  settingsRoot.value = compound();
  putTag(settingsRoot.value, "DataVersion", nbt::Tag::makeInt(4786));
  nbt::Tag settingsData = compound();
  putTag(settingsData, "seed", nbt::Tag::makeLong(77777));
  putTag(settingsData, "generate_features", nbt::Tag::makeByte(0));
  putTag(settingsData, "dimensions", std::move(dims));
  putTag(settingsRoot.value, "data", std::move(settingsData));
  writeGzipNbt(worldDir / "data" / "minecraft" / "world_gen_settings.dat",
               settingsRoot);

  ServerWorldOptions openOpts;
  if (haveAssets)
    openOpts.worldgenDirectory = worldgenDir;

  ServerWorldSet worldSet = ServerWorldSet::open(worldDir, openOpts);
  DimensionLevel *owLevel = worldSet.find("minecraft:overworld");
  assert(owLevel != nullptr);
  assert(owLevel->generator != nullptr);
  assert(!owLevel->generator->generateStructuresEnabled());
  {
    ChunkGenerationPipeline pipe(*owLevel->generator, 77777);
    BaseChunk &c = pipe.ensureStatus({0, 0}, ChunkStatusId::Full);
    assert(c.getBlockState(0, -64, 0).is(Blocks::STONE));
    assert(c.getBlockState(0, -62, 0).is(Blocks::STONE));
    assert(c.getBlockState(0, -61, 0).isAir());
  }

  DimensionLevel *dbgLevel = worldSet.find("custom:debug_dim");
  assert(dbgLevel != nullptr);
  assert(dbgLevel->generator != nullptr);
  {
    ChunkGenerationPipeline pipe(*dbgLevel->generator, 77777);
    BaseChunk &c = pipe.ensureStatus({0, 0}, ChunkStatusId::Full);
    assert(c.getBlockState(0, 60, 0).is(Blocks::BARRIER));
    assert(c.getBlockState(1, 70, 1) == DebugLevelSource::getBlockStateFor(1, 1));
  }

  if (haveAssets) {
    DimensionLevel *checkerLevel = worldSet.find("custom:checker_noise");
    assert(checkerLevel != nullptr);
    assert(checkerLevel->generator != nullptr);
    assert(!checkerLevel->generator->generateStructuresEnabled());
    ChunkGenerationPipeline pipe(*checkerLevel->generator, 77777);
    BaseChunk &b0 = pipe.ensureStatus({0, 0}, ChunkStatusId::Biomes);
    BaseChunk &b1 = pipe.ensureStatus({1, 0}, ChunkStatusId::Biomes);
    assert(b0.getNoiseBiome(0, 0, 0) == "minecraft:plains");
    assert(b1.getNoiseBiome(4, 0, 0) == "minecraft:desert");
  }

  std::filesystem::remove_all(worldDir, ec);
}

void testWorldGenRegionIsolationAndDependencies() {
  // 1. Carvers matches 26.1 ChunkPyramid.GENERATION_PYRAMID (StructureStarts at radius 1..8),
  //    while Surface depends on Biomes at radius 1 so edge 3D biome lookup reads neighbor Biomes.
  const ChunkStep &carversStep =
      ChunkPyramid::generationPyramid().getStepTo(ChunkStatusId::Carvers);
  assert(carversStep.directDependencies().getRadius() == 8);
  assert(carversStep.directDependencies().get(1) ==
         ChunkStatusId::StructureStarts);

  {
    const ChunkStep &surfaceStep =
        ChunkPyramid::generationPyramid().getStepTo(ChunkStatusId::Surface);
    assert(surfaceStep.directDependencies().get(1) == ChunkStatusId::Biomes);

    ProtoChunk center({0, 0}, -64, 384);
    center.setPersistedStatus(ChunkStatusId::Noise);
    for (int s = 0; s < center.sectionCount(); ++s)
      center.biomes(s, "minecraft:plains").fill("minecraft:plains");

    ProtoChunk east({1, 0}, -64, 384);
    east.setPersistedStatus(ChunkStatusId::Biomes);
    for (int s = 0; s < east.sectionCount(); ++s)
      east.biomes(s, "minecraft:desert").fill("minecraft:desert");

    const int r = surfaceStep.directDependencies().getRadius();
    const int stride = r * 2 + 1;
    std::vector<BaseChunk *> cache(static_cast<std::size_t>(stride) * stride,
                                   nullptr);
    cache[static_cast<std::size_t>(r) * stride + static_cast<std::size_t>(r)] =
        &center;
    cache[static_cast<std::size_t>(r) * stride +
          static_cast<std::size_t>(r + 1)] = &east;

    WorldGenRegion region(surfaceStep, center, std::move(cache), r, 42);
    assert(region.getNoiseBiome(4, 16, 0) == "minecraft:desert");
  }

  // 2. Features writeRadius=1 writes into writable neighbor ProtoChunk, blocks Full disk chunks.
  const ChunkStep &featuresStep =
      ChunkPyramid::generationPyramid().getStepTo(ChunkStatusId::Features);
  assert(featuresStep.blockStateWriteRadius() == 1);
  {
    ProtoChunk center({0, 0}, -64, 384);
    center.setPersistedStatus(ChunkStatusId::Carvers);

    ProtoChunk eastWritable({1, 0}, -64, 384);
    eastWritable.setPersistedStatus(ChunkStatusId::Carvers);

    ProtoChunk westReadOnlyFull({-1, 0}, -64, 384);
    westReadOnlyFull.setPersistedStatus(ChunkStatusId::Full);
    westReadOnlyFull.setBlockState(-5, 64, 5, Blocks::DIAMOND_BLOCK.defaultState());

    const int r = featuresStep.directDependencies().getRadius();
    const int stride = r * 2 + 1;
    std::vector<BaseChunk *> cache(static_cast<std::size_t>(stride) * stride,
                                   nullptr);
    std::vector<std::uint8_t> roCache(static_cast<std::size_t>(stride) * stride,
                                      0);
    const auto idx = [&](int dx, int dz) {
      return static_cast<std::size_t>(dz + r) * stride +
             static_cast<std::size_t>(dx + r);
    };
    cache[idx(0, 0)] = &center;
    cache[idx(1, 0)] = &eastWritable;
    cache[idx(-1, 0)] = &westReadOnlyFull;
    roCache[idx(-1, 0)] = 1;

    WorldGenRegion region(featuresStep, center, std::move(cache), r, 42, {},
                          true, nullptr, {}, std::move(roCache));
    assert(region.isChunkReadOnly(-1, 0));
    assert(!region.isChunkReadOnly(1, 0));

    // Writable neighbor block/BE/entity writes land on eastWritable!
    assert(region.setBlockState(17, 64, 5, Blocks::CHEST.defaultState(), 2));
    assert(eastWritable.getBlockState(17, 64, 5).is(Blocks::CHEST));
    assert(region.addPendingBlockEntity(
        makeBlockEntityTag("minecraft:chest", 17, 64, 5)));
    assert(eastWritable.pendingBlockEntities().size() == 1);
    assert(center.pendingBlockEntities().empty());

    std::string entityErr;
    assert(region.addFreshEntity(
        makeEntityTag("minecraft:pig", 17.5, 65.0, 5.5, 1, 2, 3, 4),
        &entityErr));
    assert(eastWritable.entities().size() == 1);
    assert(center.entities().empty());

    // Read-only Full neighbor refuses block, BE, and entity mutations!
    assert(!region.setBlockState(-5, 64, 5, Blocks::STONE.defaultState(), 2));
    assert(westReadOnlyFull.getBlockState(-5, 64, 5).is(Blocks::DIAMOND_BLOCK));
    assert(!region.addPendingBlockEntity(
        makeBlockEntityTag("minecraft:chest", -5, 64, 5)));
    assert(westReadOnlyFull.pendingBlockEntities().empty());
    entityErr.clear();
    assert(!region.addFreshEntity(
        makeEntityTag("minecraft:pig", -5.5, 65.0, 5.5, 5, 6, 7, 8),
        &entityErr));
    assert(westReadOnlyFull.entities().empty());
  }

  // 3. Spawn step writeRadius=-1 keeps addFreshEntity restricted to center chunk.
  const ChunkStep &spawnStep =
      ChunkPyramid::generationPyramid().getStepTo(ChunkStatusId::Spawn);
  assert(spawnStep.blockStateWriteRadius() == -1);
  {
    ProtoChunk center({0, 0}, -64, 384);
    center.setPersistedStatus(ChunkStatusId::Light);
    ProtoChunk east({1, 0}, -64, 384);
    east.setPersistedStatus(ChunkStatusId::Biomes);

    const int r = spawnStep.directDependencies().getRadius();
    const int stride = r * 2 + 1;
    std::vector<BaseChunk *> cache(static_cast<std::size_t>(stride) * stride,
                                   nullptr);
    cache[static_cast<std::size_t>(r) * stride + static_cast<std::size_t>(r)] =
        &center;
    cache[static_cast<std::size_t>(r) * stride +
          static_cast<std::size_t>(r + 1)] = &east;

    WorldGenRegion region(spawnStep, center, std::move(cache), r, 42);
    std::string err;
    assert(region.addFreshEntity(
        makeEntityTag("minecraft:cow", 4.5, 65.0, 4.5, 9, 10, 11, 12), &err));
    assert(center.entities().size() == 1);
    assert(!region.addFreshEntity(
        makeEntityTag("minecraft:cow", 17.5, 65.0, 4.5, 13, 14, 15, 16),
        &err));
    assert(east.entities().empty());
  }

  // 4. WorldGenScheduler isolates persisted Full disk chunk against neighbor Features writes.
  class NeighborMutatingGenerator final : public ChunkGenerator {
  public:
    int minY() const noexcept override { return -64; }
    int height() const noexcept override { return 384; }
    void applyBiomeDecoration(WorldGenRegion &region, ProtoChunk &chunk,
                              std::int64_t worldSeed) override {
      (void)worldSeed;
      if (chunk.pos() == ChunkTicketPos{0, 0}) {
        (void)region.setBlockState(17, 64, 5, Blocks::COBBLESTONE.defaultState(), 2);
      }
    }
  };
  struct MemoryRawStore final : RawChunkStore {
    StoreReadResult readChunk(const ChunkTicketPos &position) override {
      std::lock_guard<std::mutex> lock(mutex);
      auto it = map.find(position);
      if (it == map.end())
        return {StoreReadStatus::Missing, {}, "missing", {}};
      return {StoreReadStatus::Found, it->second, {}, {}};
    }
    StoreWriteResult writeChunk(const ChunkTicketPos &position,
                                std::span<const std::uint8_t> bytes,
                                int) override {
      std::lock_guard<std::mutex> lock(mutex);
      map[position].assign(bytes.begin(), bytes.end());
      return {true, false, {}};
    }
    std::mutex mutex;
    std::map<ChunkTicketPos, std::vector<std::uint8_t>> map;
  };
  {
    MemoryRawStore store;
    ProtoChunk diskFull({1, 0}, -64, 384);
    diskFull.setBlockState(17, 64, 5, Blocks::EMERALD_BLOCK.defaultState());
    diskFull.setPersistedStatus(ChunkStatusId::Full);
    store.writeChunk({1, 0}, terrain::encodeChunkNbt(encodeProtoChunkToNbt(diskFull)),
                     0);

    NeighborMutatingGenerator gen;
    World world(-64, 320);
    WorldGenSchedulerConfig cfg;
    cfg.threadCount = 2;
    WorldGenScheduler scheduler(gen, 100, &store, &world, cfg);
    BaseChunk &done = scheduler.ensureStatus({0, 0}, ChunkStatusId::Full);
    assert(chunkPersistedStatus(done) == ChunkStatusId::Full);

    // Neighbor (1, 0) in chunkMap and in store stays untouched at EMERALD_BLOCK!
    BaseChunk *neighborHeld = scheduler.findChunk({1, 0});
    assert(neighborHeld != nullptr);
    assert(neighborHeld->getBlockState(17, 64, 5).is(Blocks::EMERALD_BLOCK));
    auto neighborStored = store.readChunk({1, 0});
    assert(neighborStored.status == StoreReadStatus::Found);
    std::string decodeErr;
    auto decoded = decodeProtoChunkNbt(neighborStored.nbt, -64, 384, decodeErr);
    assert(decoded.has_value());
    assert(decoded->getBlockState(17, 64, 5).is(Blocks::EMERALD_BLOCK));
  }
}

void testInstallGeneratedProtoChunkTicksAndPostProcess() {
  World world(-64, 320);
  world.setGameTime(100);

  // Neighbor chunk (1, 0) already installed with solid stone at (16, 64, 5).
  {
    auto eastProto = std::make_shared<ProtoChunk>(ChunkTicketPos{1, 0}, -64, 384);
    eastProto->setBlockState(16, 64, 5, Blocks::STONE.defaultState());
    eastProto->setPersistedStatus(ChunkStatusId::Full);
    assert(world.installGeneratedProtoChunk(eastProto));
  }

  // Generate/populate chunk (0, 0) via WorldGenRegion::setBlockState so
  // needsPostProcess marks oak_fence at chunk border (15, 64, 5) and water at (14, 64, 5).
  auto centerProto = std::make_shared<ProtoChunk>(ChunkTicketPos{0, 0}, -64, 384);
  centerProto->setPersistedStatus(ChunkStatusId::Carvers);
  {
    const ChunkStep &featuresStep =
        ChunkPyramid::generationPyramid().getStepTo(ChunkStatusId::Features);
    const int r = featuresStep.directDependencies().getRadius();
    const int stride = r * 2 + 1;
    std::vector<BaseChunk *> cache(static_cast<std::size_t>(stride) * stride,
                                   nullptr);
    cache[static_cast<std::size_t>(r) * stride + static_cast<std::size_t>(r)] =
        centerProto.get();
    WorldGenRegion region(featuresStep, *centerProto, std::move(cache), r, 42);
    assert(region.setBlockState(15, 64, 5, Blocks::OAK_FENCE.defaultState(), 2));
    assert(region.setBlockState(14, 64, 5, Blocks::WATER.defaultState(), 2));
  }
  std::size_t totalMarked = 0;
  for (const auto &secList : centerProto->postProcessing())
    totalMarked += secList.size();
  assert(totalMarked >= 2);
  centerProto->blockTicks().push_back(
      terrain::SavedTick{"minecraft:repeater", 5, 64, 5, 4, 0});
  centerProto->fluidTicks().push_back(
      terrain::SavedTick{"minecraft:water", 6, 64, 5, 3, 0});
  centerProto->setPersistedStatus(ChunkStatusId::Full);

  assert(world.installGeneratedProtoChunk(centerProto));

  // Verify post-processing ran Block::updateFromNeighbourShapes on border oak_fence!
  const BlockState fenceAfter = world.getBlock({15, 64, 5});
  assert(fenceAfter.is(Blocks::OAK_FENCE));
  assert(fenceAfter.getView("east") == "true");

  // Verify water post-processing scheduled a fluid tick AND saved block/fluid ticks transferred!
  const FluidRef waterFluid("minecraft:water");
  assert(world.hasFluidTick({14, 64, 5}, waterFluid));
  assert(world.hasScheduledTick({5, 64, 5}, BlockRef("minecraft:repeater")));
  assert(world.hasFluidTick({6, 64, 5}, waterFluid));
}

} // namespace

int main(int argc, char **argv) {
  std::filesystem::path worldgenDir;
  if (argc > 1 && argv[1] && argv[1][0] != '\0')
    worldgenDir = argv[1];
  std::filesystem::path scratchDir =
      std::filesystem::temp_directory_path() / "tuff_batch3_pipeline_gens_test";
  if (argc > 2 && argv[2] && argv[2][0] != '\0')
    scratchDir = argv[2];

  testFlatLevelSource();
  testDebugLevelSource();
  testCheckerboardColumnBiomeSource();
  testLevelStemGeneratorAndCustomDimensions(scratchDir / "custom_dims_world",
                                            worldgenDir);
  testWorldGenRegionIsolationAndDependencies();
  testInstallGeneratedProtoChunkTicksAndPostProcess();

  std::cout << "batch3_pipeline_gens_test PASSED" << std::endl;
  return 0;
}
