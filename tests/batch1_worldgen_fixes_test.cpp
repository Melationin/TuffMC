#include "tuff/core/nbt.hpp"
#include "tuff/world/block/block.hpp"
#include "tuff/world/chunk/storage.hpp"
#include "tuff/world/entity/entity.hpp"
#include "tuff/world/entity/player.hpp"
#include "tuff/world/fluid/fluid.hpp"
#include "tuff/world/level/dimension.hpp"
#include "tuff/world/level/poi.hpp"
#include "tuff/world/level/raid.hpp"
#include "tuff/world/level/saved_data.hpp"
#include "tuff/world/level/server_worlds.hpp"
#include "tuff/world/level/world.hpp"
#include "tuff/world/levelgen/generator_factory.hpp"
#include "tuff/world/levelgen/worldgen.hpp"

#include <algorithm>
#include <atomic>
#include <cassert>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <limits>
#include <map>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

namespace {

using namespace tuff;
using namespace tuff::worldgen;

struct TempDir {
  std::filesystem::path path;
  explicit TempDir(const std::filesystem::path &base, const std::string &name) {
    path = base / name;
    std::error_code ec;
    std::filesystem::remove_all(path, ec);
    std::filesystem::create_directories(path);
  }
  ~TempDir() {
    std::error_code ec;
    std::filesystem::remove_all(path, ec);
  }
};

nbt::Tag compoundTag(std::initializer_list<std::pair<const char *, nbt::Tag>> entries) {
  nbt::Tag t = nbt::Tag::makeCompound();
  for (const auto &[k, v] : entries) {
    t.put(k, v);
  }
  return t;
}

void writeMinimalLevelDat(const std::filesystem::path &worldDir,
                          std::int64_t gameTime) {
  nbt::Tag root = compoundTag({
      {"Data",
       compoundTag({
           {"DataVersion", nbt::Tag::makeInt(4786)},
           {"Time", nbt::Tag::makeLong(gameTime)},
           {"LevelName", nbt::Tag::makeString("batch1_test")},
           {"Difficulty", nbt::Tag::makeByte(2)},
       })},
  });
  saved_data::writeGzipNbtAtomic(worldDir / "level.dat", nbt::RootTag{"", root});
}

void writeWorldGenSettings(const std::filesystem::path &worldDir,
                           std::int64_t seed) {
  nbt::Tag customType = compoundTag({
      {"has_fixed_time", nbt::Tag::makeByte(1)},
      {"has_skylight", nbt::Tag::makeByte(1)},
      {"has_ceiling", nbt::Tag::makeByte(0)},
      {"has_ender_dragon_fight", nbt::Tag::makeByte(0)},
      {"coordinate_scale", nbt::Tag::makeDouble(1.0)},
      {"min_y", nbt::Tag::makeInt(0)},
      {"height", nbt::Tag::makeInt(128)},
      {"logical_height", nbt::Tag::makeInt(128)},
      {"infiniburn", nbt::Tag::makeString("#minecraft:infiniburn_overworld")},
      {"ambient_light", nbt::Tag::makeFloat(0.0f)},
  });
  nbt::Tag wgs = compoundTag({
      {"DataVersion", nbt::Tag::makeInt(4786)},
      {"data",
       compoundTag({
           {"seed", nbt::Tag::makeLong(seed)},
           {"dimensions",
            compoundTag({
                {"minecraft:overworld",
                 compoundTag({{"type", nbt::Tag::makeString("minecraft:overworld")}})},
                {"minecraft:the_nether",
                 compoundTag({{"type", nbt::Tag::makeString("minecraft:the_nether")}})},
                {"minecraft:the_end",
                 compoundTag({{"type", nbt::Tag::makeString("minecraft:the_end")}})},
                {"custom:arena", compoundTag({{"type", customType}})},
            })},
       })},
  });
  saved_data::writeGzipNbtAtomic(
      worldDir / "data" / "minecraft" / "world_gen_settings.dat",
      nbt::RootTag{"", wgs});
}

NoiseGeneratorSettings makeSyntheticNoiseSettings(int minY, int height,
                                                  int seaLevel,
                                                  bool aquifersEnabled,
                                                  bool oreVeinsEnabled) {
  NoiseGeneratorSettings s;
  s.id = "custom:test";
  s.minY = minY;
  s.height = height;
  s.sizeHorizontal = 1;
  s.sizeVertical = 2;
  s.seaLevel = seaLevel;
  s.defaultBlockName = "minecraft:stone";
  s.defaultFluidName = "minecraft:water";
  s.defaultBlockState = Blocks::STONE.defaultState();
  s.defaultFluidState = Blocks::WATER.defaultState();
  s.aquifersEnabled = aquifersEnabled;
  s.oreVeinsEnabled = oreVeinsEnabled;
  s.disableMobGeneration = true;
  s.noiseRouter.barrierNoise = density_functions::constant(0.0);
  s.noiseRouter.fluidLevelFloodednessNoise = density_functions::constant(0.0);
  s.noiseRouter.fluidLevelSpreadNoise = density_functions::constant(0.0);
  s.noiseRouter.lavaNoise = density_functions::constant(0.0);
  s.noiseRouter.temperature = density_functions::constant(0.0);
  s.noiseRouter.vegetation = density_functions::constant(0.0);
  s.noiseRouter.continents = density_functions::constant(0.0);
  s.noiseRouter.erosion = density_functions::constant(0.0);
  s.noiseRouter.depth = density_functions::constant(0.0);
  s.noiseRouter.ridges = density_functions::constant(0.0);
  s.noiseRouter.preliminarySurfaceLevel = density_functions::constant(64.0);
  s.noiseRouter.finalDensity = density_functions::constant(-1.0);
  s.noiseRouter.veinToggle = density_functions::constant(0.0);
  s.noiseRouter.veinRidged = density_functions::constant(0.0);
  s.noiseRouter.veinGap = density_functions::constant(0.0);
  return s;
}

// -----------------------------------------------------------------------------
// Fix 1: Dimension seed equality across Overworld/Nether/End/custom + Raids.dat
// -----------------------------------------------------------------------------
void testDimensionSeedEqualityAndRaidsSavedData(
    const std::filesystem::path &scratchRoot) {
  constexpr std::int64_t kSeed = -1234567890123LL;
  const std::uint64_t uSeed = static_cast<std::uint64_t>(kSeed);

  assert(deriveDimensionSeed(uSeed, "minecraft:overworld") == uSeed);
  assert(deriveDimensionSeed(uSeed, "minecraft:the_nether") == uSeed);
  assert(deriveDimensionSeed(uSeed, "minecraft:the_end") == uSeed);
  assert(deriveDimensionSeed(uSeed, "custom:arena") == uSeed);

  TempDir tmp(scratchRoot, "seed_and_raids");
  writeMinimalLevelDat(tmp.path, 100);
  writeWorldGenSettings(tmp.path, kSeed);

  ServerWorldOptions opts;
  opts.withChunkManagers = false;

  {
    ServerWorldSet worlds = ServerWorldSet::open(tmp.path, opts);
    assert(worlds.levels().size() == 4);
    DimensionLevel *ow = worlds.find("minecraft:overworld");
    DimensionLevel *nether = worlds.find("minecraft:the_nether");
    DimensionLevel *end = worlds.find("minecraft:the_end");
    DimensionLevel *custom = worlds.find("custom:arena");
    assert(ow && nether && end && custom);

    assert(ow->seed == uSeed && ow->world->seed == uSeed);
    assert(nether->seed == uSeed && nether->world->seed == uSeed);
    assert(end->seed == uSeed && end->world->seed == uSeed);
    assert(custom->seed == uSeed && custom->world->seed == uSeed);

    // Clean raids should not write an empty raids.dat before any raid occurs.
    const std::filesystem::path owRaidsPath =
        resolveDimensionDataDirectory(ow->regionDirectory) / "data" /
        "minecraft" / "raids.dat";
    assert(!std::filesystem::exists(owRaidsPath));

    // Create a raid in the Overworld so Raids becomes dirty, then save.
    ow->world->setDifficulty(Difficulty::Normal);
    ow->world->loadChunk(0, 0);
    ow->world->pois().addWithTickets(PoiPos{8, 64, 8}, PoiTypeId::Home, 0);
    auto player = std::make_shared<ServerPlayer>(
        *ow->world, Vec3{8.5, 64.0, 8.5}, "RaiderTarget");
    player->addEffect(MobEffectInstance{MobEffectId::RaidOmen, 100, 2});
    ow->world->addEntity(player);
    Raid *created =
        ow->world->raids().createOrExtendRaid(*ow->world, *player, Pos{8, 64, 8});
    assert(created != nullptr);
    assert(created->raidOmenLevel() == 3);
    assert(ow->world->raids().dirty());

    worlds.saveMetadataAndTickets();
    assert(std::filesystem::exists(owRaidsPath));
    assert(!ow->world->raids().dirty());
  }

  // Reopen ServerWorldSet and verify Raids::loadFile restored the raid state.
  {
    ServerWorldSet reopened = ServerWorldSet::open(tmp.path, opts);
    DimensionLevel *ow = reopened.find("minecraft:overworld");
    assert(ow != nullptr && ow->world != nullptr);
    assert(ow->world->raids().activeRaidCount() == 1);
    const Raid *loaded = ow->world->getRaidAt(Pos{8, 64, 8});
    assert(loaded != nullptr);
    assert(loaded->raidOmenLevel() == 3);
    assert(loaded->center() == (Pos{8, 64, 8}));
  }
}

// -----------------------------------------------------------------------------
// Fix 2: Aquifer::shouldScheduleFluidUpdate() checked per voxel in both paths
// -----------------------------------------------------------------------------
void testAquiferFluidPostprocessingPerVoxel(const WorldgenRegistries &reg) {
  auto biomes = std::make_shared<FixedBiomeSource>("minecraft:plains");

  auto verifyLavaWaterBorderMarks = [&](bool interpolatedPath) {
    NoiseGeneratorSettings settings =
        makeSyntheticNoiseSettings(-64, 128, 63, /*aquifersEnabled=*/true,
                                   /*oreVeinsEnabled=*/false);
    settings.noiseRouter.preliminarySurfaceLevel =
        density_functions::constant(64.0);
    settings.noiseRouter.fluidLevelFloodednessNoise =
        density_functions::constant(1.0);
    settings.noiseRouter.finalDensity = density_functions::marker(
        MarkerKind::Interpolated, density_functions::constant(-1.0));
    if (interpolatedPath) {
      // Adding an Interpolated marker to barrierNoise puts it in
      // [postDensityInterpStart_, eagerPostInterpEnd_), forcing the
      // interpolated-cell loop instead of fastCell.
      settings.noiseRouter.barrierNoise = density_functions::marker(
          MarkerKind::Interpolated,
          density_functions::yClampedGradient(-64, 64, -1.0, 1.0));
    }

    NoiseBasedChunkGenerator gen(reg, settings, biomes);
    ChunkGenerationPipeline pipe(gen, 424242LL);
    BaseChunk &base =
        pipe.ensureStatus(ChunkTicketPos{0, 0}, ChunkStatusId::Noise);
    assert(base.isProtoChunk());
    auto &proto = static_cast<ProtoChunk &>(base);

    // Check NoiseChunk mode matches the intended branch.
    RandomState &rs = gen.randomStateForSeed(424242LL);
    auto nc = NoiseChunk::forChunk(proto, rs, settings,
                                   NoiseBasedChunkGenerator::createFluidPicker(
                                       settings));
    assert(nc->hasPostDensityInterpolators() == interpolatedPath);

    // At y = -54 (just above global lava cutoff -54), water sits directly above
    // lava at y = -55, so Aquifer::computeSubstance returns WATER and sets
    // shouldScheduleFluidUpdate_ = true for those border water voxels.
    bool sawWaterAtMinus54 = false;
    bool sawMarkedWaterAtMinus54 = false;
    bool sawMarkedAtMinus40 = false;

    const int secMinus40 = proto.sectionIndex(-40);
    for (std::size_t s = 0; s < proto.postProcessing().size(); ++s) {
      const int secY = proto.minSectionY() + static_cast<int>(s);
      for (std::int16_t packed : proto.postProcessing()[s]) {
        const Pos p = ProtoChunk::unpackOffsetCoordinates(packed, proto.pos(), secY);
        assert(blockStateHasFluid(proto.getBlockState(p.x, p.y, p.z).id()));
        if (p.y == -54) {
          assert(proto.getBlockState(p.x, p.y, p.z).is(Blocks::WATER));
          sawMarkedWaterAtMinus54 = true;
        }
        if (static_cast<int>(s) == secMinus40 && p.y == -40) {
          sawMarkedAtMinus40 = true;
        }
      }
    }

    for (int lx = 0; lx < 16; ++lx) {
      for (int lz = 0; lz < 16; ++lz) {
        if (proto.getBlockState(lx, -54, lz).is(Blocks::WATER)) {
          sawWaterAtMinus54 = true;
        }
      }
    }
    assert(sawWaterAtMinus54);
    assert(sawMarkedWaterAtMinus54);
    assert(!sawMarkedAtMinus40);
  };

  verifyLavaWaterBorderMarks(/*interpolatedPath=*/false);
  verifyLavaWaterBorderMarks(/*interpolatedPath=*/true);

  // Also test real vanilla Overworld Noise stage on a chunk with aquifer borders.
  const NoiseGeneratorSettings *owSettings =
      reg.findNoiseSettings("minecraft:overworld");
  assert(owSettings != nullptr);
  auto owBiomes = std::make_shared<MultiNoiseBiomeSource>(
      MultiNoiseBiomeSource::createOverworld());
  NoiseBasedChunkGenerator owGen(reg, *owSettings, owBiomes);
  ChunkGenerationPipeline owPipe(owGen, 123456789LL);
  BaseChunk &owChunk =
      owPipe.ensureStatus(ChunkTicketPos{0, 0}, ChunkStatusId::Noise);
  assert(owChunk.isProtoChunk());
  const auto &owProto = static_cast<const ProtoChunk &>(owChunk);
  std::size_t totalMarked = 0;
  for (const auto &secList : owProto.postProcessing()) {
    totalMarked += secList.size();
  }
  assert(totalMarked > 0);
}

// -----------------------------------------------------------------------------
// Fix 3: CacheOnceState::isYIndependent() & NoiseChunk post-density interpolators
// -----------------------------------------------------------------------------
void testNoiseChunkCacheOnceAndPostDensityInterpolators(
    const WorldgenRegistries &reg) {
  // 3a. CacheOnceState::isYIndependent()
  {
    NoiseGeneratorSettings settings =
        makeSyntheticNoiseSettings(-64, 128, 63, false, false);
    RandomState rs = RandomState::create(settings, reg, 111LL);
    ProtoChunk proto(ChunkTicketPos{0, 0}, -64, 128);
    auto nc = NoiseChunk::forChunkBiomes(proto, rs, settings);

    DensityNodePtr cacheOnceYDep = density_functions::marker(
        MarkerKind::CacheOnce,
        density_functions::yClampedGradient(-64, 64, 0.0, 1.0));
    DensityNodePtr wrappedYDep = nc->wrap(cacheOnceYDep);
    assert(wrappedYDep && wrappedYDep->kind == DensityNodeKind::Custom &&
           wrappedYDep->custom);
    assert(!wrappedYDep->custom->isYIndependent());
    assert(density_functions::dependsOnY(wrappedYDep.get()));

    DensityNodePtr cacheOnceYIndep = density_functions::marker(
        MarkerKind::CacheOnce, density_functions::constant(5.0));
    DensityNodePtr wrappedYIndep = nc->wrap(cacheOnceYIndep);
    assert(wrappedYIndep && wrappedYIndep->kind == DensityNodeKind::Custom &&
           wrappedYIndep->custom);
    assert(wrappedYIndep->custom->isYIndependent());
    assert(!density_functions::dependsOnY(wrappedYIndep.get()));

    NoiseRouter router = settings.noiseRouter;
    router.depth = cacheOnceYDep;
    ClimateSampler sampler = nc->cachedClimateSampler(router, {});
    assert((sampler.yDependentMask & (1u << 4u)) != 0);
  }

  // 3b. Post-density interpolator boundaries & OreVeinifier fast-path separation
  {
    // Case 1: Only veinToggle is Interpolated -> hasPostDensityInterpolators() stays false.
    NoiseGeneratorSettings veinOnlySettings =
        makeSyntheticNoiseSettings(-64, 128, 63, /*aquifersEnabled=*/true,
                                   /*oreVeinsEnabled=*/true);
    veinOnlySettings.noiseRouter.finalDensity = density_functions::marker(
        MarkerKind::Interpolated, density_functions::constant(1.0));
    veinOnlySettings.noiseRouter.veinToggle = density_functions::marker(
        MarkerKind::Interpolated, density_functions::constant(0.8));

    RandomState rsVein = RandomState::create(veinOnlySettings, reg, 222LL);
    ProtoChunk protoVein(ChunkTicketPos{0, 0}, -64, 128);
    auto ncVein = NoiseChunk::forChunk(
        protoVein, rsVein, veinOnlySettings,
        NoiseBasedChunkGenerator::createFluidPicker(veinOnlySettings));
    assert(!ncVein->hasPostDensityInterpolators());
    assert(ncVein->hasDirectFinalCellCache());

    // Case 2: barrierNoise uses Interpolated -> hasPostDensityInterpolators() is
    // true and updateForY/X/Z updates it per voxel!
    // If updateForY/X/Z were skipped, the interpolator value would stay at 0.0,
    // making barrier=+10.0 and barrier=-10.0 produce identical stone counts.
    auto runWithInterpolatedBarrier = [&](double barrierVal) -> int {
      NoiseGeneratorSettings aqSettings =
          makeSyntheticNoiseSettings(0, 64, 63, /*aquifersEnabled=*/true,
                                     /*oreVeinsEnabled=*/false);
      aqSettings.noiseRouter.preliminarySurfaceLevel =
          density_functions::constant(80.0);
      aqSettings.noiseRouter.finalDensity = density_functions::marker(
          MarkerKind::Interpolated, density_functions::constant(-0.5));
      aqSettings.noiseRouter.fluidLevelFloodednessNoise =
          density_functions::constant(0.6);
      aqSettings.noiseRouter.fluidLevelSpreadNoise =
          density_functions::yClampedGradient(0, 1, 1.0, -1.0);
      aqSettings.noiseRouter.barrierNoise = density_functions::marker(
          MarkerKind::Interpolated,
          density_functions::yClampedGradient(0, 64, barrierVal, barrierVal));

      auto biomes = std::make_shared<FixedBiomeSource>("minecraft:plains");
      NoiseBasedChunkGenerator gen(reg, aqSettings, biomes);
      RandomState &rsAq = gen.randomStateForSeed(333LL);
      ProtoChunk protoAq(ChunkTicketPos{0, 0}, 0, 64);
      auto ncAq = NoiseChunk::forChunk(
          protoAq, rsAq, aqSettings,
          NoiseBasedChunkGenerator::createFluidPicker(aqSettings));
      assert(ncAq->hasPostDensityInterpolators());

      const ChunkStep &noiseStep =
          ChunkPyramid::generationPyramid().getStepTo(ChunkStatusId::Noise);
      std::vector<BaseChunk *> squareCache(1, &protoAq);
      WorldGenRegion region(noiseStep, protoAq, squareCache, 0, 333LL);
      gen.fillFromNoise(region, protoAq, 333LL);

      int stoneCount = 0;
      for (int y = 0; y < 64; ++y) {
        for (int lx = 0; lx < 16; ++lx) {
          for (int lz = 0; lz < 16; ++lz) {
            if (protoAq.getBlockState(lx, y, lz).is(Blocks::STONE))
              ++stoneCount;
          }
        }
      }
      return stoneCount;
    };

    const int stoneWithPositiveBarrier = runWithInterpolatedBarrier(10.0);
    const int stoneWithNegativeBarrier = runWithInterpolatedBarrier(-10.0);
    assert(stoneWithPositiveBarrier > stoneWithNegativeBarrier);
    assert(stoneWithPositiveBarrier > 0);
  }
}

// -----------------------------------------------------------------------------
// Fix 4: NoiseBasedChunkGenerator height clamping against levelMinY_/levelHeight_
// -----------------------------------------------------------------------------
void testNoiseBasedChunkGeneratorHeightClamping(const WorldgenRegistries &reg) {
  auto biomes = std::make_shared<FixedBiomeSource>("minecraft:plains");

  // 4a. getBaseHeight clamped to [levelMinY_, levelMinY_ + levelHeight_)
  {
    NoiseGeneratorSettings solidSettings =
        makeSyntheticNoiseSettings(-64, 384, 63, false, false);
    solidSettings.noiseRouter.finalDensity = density_functions::constant(1.0);
    NoiseBasedChunkGenerator narrowSolid(reg, solidSettings, biomes,
                                         /*levelMinY=*/0, /*levelHeight=*/128);
    assert(narrowSolid.getBaseHeight(4, 4, HeightmapType::WorldSurfaceWG, 1LL) ==
           128);

    NoiseGeneratorSettings airSettings =
        makeSyntheticNoiseSettings(-64, 384, -100, false, false);
    airSettings.noiseRouter.finalDensity = density_functions::constant(-1.0);
    NoiseBasedChunkGenerator narrowAir(reg, airSettings, biomes,
                                       /*levelMinY=*/16, /*levelHeight=*/64);
    assert(narrowAir.getBaseHeight(4, 4, HeightmapType::WorldSurfaceWG, 1LL) ==
           16);
  }

  // 4b. buildSurface clamps vertical anchors to [levelMinY_, levelHeight_]
  {
    NoiseGeneratorSettings surfSettings =
        makeSyntheticNoiseSettings(-64, 384, 63, false, false);
    surfSettings.noiseRouter.finalDensity = density_functions::constant(1.0);
    // Place gold_block above (belowTop(5)):
    // In unclamped settings [-64, 384], belowTop(5) = 320 - 1 - 5 = 314.
    // In clamped [0, 128], belowTop(5) = 128 - 1 - 5 = 122.
    surfSettings.surfaceRule = surface_rules::condition(
        surface_rules::yAbove(VerticalAnchor::belowTop(5), 0, false),
        surface_rules::block(Blocks::GOLD_BLOCK.defaultState()));

    NoiseBasedChunkGenerator narrowSurfGen(reg, surfSettings, biomes,
                                           /*levelMinY=*/0, /*levelHeight=*/128);
    ProtoChunk proto(ChunkTicketPos{0, 0}, 0, 128);
    for (int y = 0; y < 128; ++y) {
      for (int x = 0; x < 16; ++x) {
        for (int z = 0; z < 16; ++z) {
          proto.setBlockState(x, y, z, Blocks::STONE.defaultState(), 0);
        }
      }
    }
    const std::array<HeightmapType, 2> hmTypes{
        HeightmapType::WorldSurfaceWG, HeightmapType::OceanFloorWG};
    proto.primeHeightmaps(hmTypes);
    const ChunkStep &surfStep =
        ChunkPyramid::generationPyramid().getStepTo(ChunkStatusId::Surface);
    std::vector<BaseChunk *> cache(1, &proto);
    WorldGenRegion region(surfStep, proto, cache, 0, 777LL);
    narrowSurfGen.buildSurface(region, proto, 777LL);
    assert(proto.getBlockState(0, 122, 0).is(Blocks::GOLD_BLOCK));
    assert(proto.getBlockState(0, 121, 0).is(Blocks::STONE));
  }

  // 4c. applyCarvers clamps CarvingMask range in narrow custom dimension
  {
    const NoiseGeneratorSettings *owSettings =
        reg.findNoiseSettings("minecraft:overworld");
    assert(owSettings != nullptr);
    auto owBiomes = std::make_shared<MultiNoiseBiomeSource>(
        MultiNoiseBiomeSource::createOverworld());
    NoiseBasedChunkGenerator narrowCarverGen(reg, *owSettings, owBiomes,
                                             /*levelMinY=*/0,
                                             /*levelHeight=*/64);
    ChunkGenerationPipeline pipe(narrowCarverGen, 123456789LL);
    BaseChunk &carved =
        pipe.ensureStatus(ChunkTicketPos{0, 0}, ChunkStatusId::Carvers);
    assert(carved.isProtoChunk());
    auto &proto = static_cast<ProtoChunk &>(carved);
    assert(proto.minY() == 0 && proto.height() == 64);
    assert(proto.carvingMask() != nullptr);
  }

  // 4d. applyBiomeDecoration writableArea in Nether reaches y=255 (not clipped at 127)
  //     and structureStartsAt clamps NetherFossil height to level bounds.
  {
    WorldgenRegistries customReg = reg;
    // Verify Nether writableArea using a Nether generator (settings [0, 128], level [0, 256])
    // and a real Nether structure/feature or a custom WorldgenRegistries?
    // Since WorldgenRegistries members are private without mutators, we can test
    // real assets/worldgen26_1 Nether chunks & Overworld narrow structure clamping directly!
    const NoiseGeneratorSettings *netherSettings =
        customReg.findNoiseSettings("minecraft:nether");
    assert(netherSettings != nullptr);
    assert(netherSettings->minY == 0 && netherSettings->height == 128);
    auto netherBiomes = std::make_shared<MultiNoiseBiomeSource>(
        MultiNoiseBiomeSource::createNether());
    NoiseBasedChunkGenerator netherGen(customReg, *netherSettings, netherBiomes,
                                       /*levelMinY=*/0, /*levelHeight=*/256);
    assert(netherGen.minY() == 0 && netherGen.height() == 128);
    assert(netherGen.chunkMinY() == 0 && netherGen.chunkHeight() == 256);

    // Check Nether Fortress / Ruined Portal / Nether generation up to Features runs cleanly
    // with levelHeight=256 (chunks have 256 height).
    ChunkGenerationPipeline netherPipe(netherGen, 123456789LL);
    BaseChunk &netherChunk =
        netherPipe.ensureStatus(ChunkTicketPos{0, 0}, ChunkStatusId::Features);
    assert(netherChunk.minY() == 0 && netherChunk.height() == 256);

    // Also test structureStartsAt clamping on a narrow Overworld generator (0..128):
    // generateStructureStart for NetherFossil uses passed (minY, height) directly!
    const StructureDefinition *fossilDef =
        customReg.findStructure("minecraft:nether_fossil");
    if (fossilDef != nullptr) {
      NoiseGeneratorSettings narrowSettings =
          makeSyntheticNoiseSettings(-64, 384, -100, false, false);
      auto soulSandBiomes =
          std::make_shared<FixedBiomeSource>("minecraft:soul_sand_valley");
      NoiseBasedChunkGenerator narrowGen(customReg, narrowSettings,
                                         soulSandBiomes, /*levelMinY=*/0,
                                         /*levelHeight=*/128);
      assert(netherChunk.isProtoChunk());
      narrowGen.createStructures(
          static_cast<ProtoChunk &>(netherChunk), 987654321LL);
      // Verify generateStructureStart respects clamped bounds [0, 128]
      RandomState &rs = narrowGen.randomStateForSeed(987654321LL);
      auto &st = narrowGen.structureStateForSeed(987654321LL);
      for (int cx = -10; cx <= 10; ++cx) {
        for (int cz = -10; cz <= 10; ++cz) {
          auto start = generateStructureStart(*fossilDef, narrowGen, rs, st,
                                              987654321LL, {cx, cz}, 0, 128);
          if (start && start->isValid()) {
            const BoundingBox bb = start->calculateBoundingBox();
            assert(bb.minY >= 0 && bb.minY < 128);
            break;
          }
        }
      }
    }
  }
}

// -----------------------------------------------------------------------------
// Fix 5: High-dimension (>384 blocks) POI storage, query, and encode/decode
// -----------------------------------------------------------------------------
void requirePoi(bool cond, const char *msg) {
  if (!cond) {
    std::cerr << "FAIL testHighDimensionPoiAbove384: " << msg << '\n';
    std::exit(1);
  }
}

void testHighDimensionPoiAbove384() {
  // 512-block tall dimension: [-64, 448) -> 32 sections (exceeds old 24-section cap)
  {
    PoiStorage pois(-64, 448);
    requirePoi(pois.sectionCount() == 32, "512-block dimension must have 32 sections");

    const PoiPos bedPos{3, 400, 5};     // sectionIndex = (400 + 64) / 16 = 29 (> 23)
    const PoiPos lecternPos{4, 430, 6}; // sectionIndex = 30
    const PoiPos portalPos{2, 442, 2};  // sectionIndex = 31

    requirePoi(pois.add(bedPos, PoiTypeId::Home), "add bed at y=400");
    requirePoi(pois.add(lecternPos, PoiTypeId::Librarian), "add lectern at y=430");
    requirePoi(pois.add(portalPos, PoiTypeId::NetherPortal), "add portal at y=442");

    requirePoi(pois.getType(bedPos) == PoiTypeId::Home, "getType bed");
    requirePoi(pois.getType(lecternPos) == PoiTypeId::Librarian, "getType lectern");
    requirePoi(pois.getType(portalPos) == PoiTypeId::NetherPortal, "getType portal");
    requirePoi(pois.exists(bedPos, poiTypeMask(PoiTypeId::Home)), "exists bed");

    const PoiChunkColumn *col = pois.findColumn(0, 0);
    requirePoi(col != nullptr, "column exists");
    requirePoi(col->hasCandidateSection(poiTypeMask(PoiTypeId::Home), 29), "sec 29 mask");
    requirePoi(col->hasCandidateSection(poiTypeMask(PoiTypeId::Librarian), 30), "sec 30 mask");
    requirePoi(col->hasCandidateSection(poiTypeMask(PoiTypeId::NetherPortal), 31), "sec 31 mask");
    requirePoi(pois.isSectionValid(0, 0, 29), "sec 29 valid");
    requirePoi(pois.isSectionValid(0, 0, 30), "sec 30 valid");
    requirePoi(pois.isSectionValid(0, 0, 31), "sec 31 valid");

    std::vector<PoiMatch> matches;
    pois.collectInChunk(0, 0, kAllPoiMask, PoiOccupancy::Any, matches);
    requirePoi(matches.size() == 3, "collectInChunk 3 matches");
    requirePoi(pois.countInRange(bedPos, 64, kAllPoiMask, PoiOccupancy::Any) == 3,
               "countInRange 3 matches");
    requirePoi(pois.findFirst(bedPos, 16, poiTypeMask(PoiTypeId::Home),
                              PoiOccupancy::HasSpace) == bedPos,
               "findFirst bed");
    requirePoi(pois.findClosest(PoiPos{3, 401, 5}, 16, kVillagePoiMask,
                                PoiOccupancy::HasSpace) == bedPos,
               "findClosest bed");
    requirePoi(pois.findClosestPortal(PoiPos{2, 440, 2}, 16) == portalPos,
               "findClosestPortal");

    // Ticket occupancy and village distance above y=384
    requirePoi(pois.acquireTicket(bedPos), "acquireTicket bed");
    requirePoi(pois.freeTickets(bedPos) == 0, "bed freeTickets == 0");
    requirePoi(pois.sectionsToVillage(bedPos) == 0, "sectionsToVillage == 0 at y=400");

    // Encode -> decode -> reload round-trip preserves all >384 POIs
    const std::vector<std::uint8_t> encoded =
        encodePoiChunk(0, 0, pois.minSectionY(), pois.sectionCount(), *col);
    const DecodedPoiChunk decoded = decodePoiChunk(
        encoded, pois.minSectionY(), pois.minSectionY() + pois.sectionCount() - 1);
    requirePoi(decoded.status == DecodedPoiChunk::Status::Ok, "decode 512-tall chunk");
    requirePoi(decoded.sections.size() == 3, "decoded 3 sections");

    PoiStorage reloaded(-64, 448);
    reloaded.applyDecodedChunk(0, 0, decoded);
    requirePoi(reloaded.getType(bedPos) == PoiTypeId::Home, "reloaded bed");
    requirePoi(reloaded.freeTickets(bedPos) == 0, "reloaded bed tickets");
    requirePoi(reloaded.getType(lecternPos) == PoiTypeId::Librarian, "reloaded lectern");
    requirePoi(reloaded.getType(portalPos) == PoiTypeId::NetherPortal, "reloaded portal");
    requirePoi(reloaded.findClosestPortal(PoiPos{2, 440, 2}, 16) == portalPos,
               "reloaded findClosestPortal");
    requirePoi(reloaded.sectionsToVillage(bedPos) == 0, "reloaded sectionsToVillage");
  }

  // Max-height 4096-block dimension ([-2048, 2048) -> 256 sections):
  // explicitly covers 64-bit word boundaries (secIdx 63, 64) and highest valid index (255).
  {
    PoiStorage maxTall(-2048, 2048);
    requirePoi(maxTall.sectionCount() == static_cast<int>(kPoiMaxSections),
               "maxTall sectionCount must equal kPoiMaxSections (256)");
    const int highestIdx = maxTall.sectionCount() - 1; // 255
    const PoiPos sec63Pos{2, -2048 + 63 * 16 + 5, 3};   // sectionIndex = 63 (word 0 MSB)
    const PoiPos sec64Pos{4, -2048 + 64 * 16 + 7, 5};   // sectionIndex = 64 (word 1 LSB)
    const PoiPos topPos{7, -2048 + highestIdx * 16 + 15, 9}; // sectionIndex = 255 (word 3 MSB)

    requirePoi(maxTall.add(sec63Pos, PoiTypeId::Home), "add at secIdx 63");
    requirePoi(maxTall.add(sec64Pos, PoiTypeId::Librarian), "add at secIdx 64");
    requirePoi(maxTall.add(topPos, PoiTypeId::NetherPortal), "add at highest secIdx 255");

    requirePoi(maxTall.getType(sec63Pos) == PoiTypeId::Home, "getType secIdx 63");
    requirePoi(maxTall.getType(sec64Pos) == PoiTypeId::Librarian, "getType secIdx 64");
    requirePoi(maxTall.getType(topPos) == PoiTypeId::NetherPortal, "getType secIdx 255");

    const PoiChunkColumn *col = maxTall.findColumn(0, 0);
    requirePoi(col != nullptr, "maxTall column exists");
    requirePoi(col->hasCandidateSection(poiTypeMask(PoiTypeId::Home), 63),
               "hasCandidateSection secIdx 63");
    requirePoi(col->hasCandidateSection(poiTypeMask(PoiTypeId::Librarian), 64),
               "hasCandidateSection secIdx 64");
    requirePoi(col->hasCandidateSection(poiTypeMask(PoiTypeId::NetherPortal), highestIdx),
               "hasCandidateSection secIdx 255");
    requirePoi(maxTall.isSectionValid(0, 0, 63) &&
                   maxTall.isSectionValid(0, 0, 64) &&
                   maxTall.isSectionValid(0, 0, highestIdx),
               "isSectionValid at 63/64/255");

    requirePoi(maxTall.findClosest(PoiPos{sec63Pos.x, sec63Pos.y + 1, sec63Pos.z},
                                   16, poiTypeMask(PoiTypeId::Home),
                                   PoiOccupancy::HasSpace) == sec63Pos,
               "findClosest at secIdx 63");
    requirePoi(maxTall.findClosest(PoiPos{sec64Pos.x, sec64Pos.y + 1, sec64Pos.z},
                                   16, poiTypeMask(PoiTypeId::Librarian),
                                   PoiOccupancy::HasSpace) == sec64Pos,
               "findClosest at secIdx 64");
    requirePoi(maxTall.findClosestPortal(PoiPos{topPos.x, topPos.y - 1, topPos.z},
                                         16) == topPos,
               "findClosestPortal at highest secIdx 255");

    std::vector<PoiMatch> allMatches;
    maxTall.collectInChunk(0, 0, kAllPoiMask, PoiOccupancy::Any, allMatches);
    requirePoi(allMatches.size() == 3, "collectInChunk must return all 3 across words 0/1/3");

    const std::vector<std::uint8_t> encoded =
        encodePoiChunk(0, 0, maxTall.minSectionY(), maxTall.sectionCount(), *col);
    const DecodedPoiChunk decoded = decodePoiChunk(
        encoded, maxTall.minSectionY(),
        maxTall.minSectionY() + maxTall.sectionCount() - 1);
    requirePoi(decoded.status == DecodedPoiChunk::Status::Ok, "decode 4096-tall chunk");
    requirePoi(decoded.sections.size() == 3, "decoded 3 high sections");

    PoiStorage reloaded(-2048, 2048);
    reloaded.applyDecodedChunk(0, 0, decoded);
    requirePoi(reloaded.getType(sec63Pos) == PoiTypeId::Home, "reloaded secIdx 63");
    requirePoi(reloaded.getType(sec64Pos) == PoiTypeId::Librarian, "reloaded secIdx 64");
    requirePoi(reloaded.getType(topPos) == PoiTypeId::NetherPortal, "reloaded secIdx 255");
    requirePoi(reloaded.findClosestPortal(PoiPos{topPos.x, topPos.y - 1, topPos.z},
                                          16) == topPos,
               "reloaded findClosestPortal at secIdx 255");
  }
}

// -----------------------------------------------------------------------------
// S4A-P0-2 helper: encodeBlendingDataTag / decodeBlendingDataTag round-trip
// -----------------------------------------------------------------------------
void testBlendingDataTagRoundTrip() {
  BlendingData bd(-4, 24);
  bd.heights[0] = 64.5;
  bd.heights[7] = 71.25;
  bd.heights[15] = 63.0;

  const nbt::Tag encoded = encodeBlendingDataTag(bd);
  assert(encoded.isCompound());
  assert(encoded.get("min_section")->asNumber() == -4);
  assert(encoded.get("max_section")->asNumber() == 20);
  assert(encoded.get("heights") != nullptr && encoded.get("heights")->isList());

  auto decoded = decodeBlendingDataTag(encoded);
  assert(decoded != nullptr);
  assert(decoded->minSectionY == -4);
  assert(decoded->sectionCount == 24);
  assert(decoded->heights[0] == 64.5);
  assert(decoded->heights[7] == 71.25);
  assert(decoded->heights[15] == 63.0);
  assert(decoded->heights[3] == BlendingData::kNoValue);

  // Without any heights, "heights" field is omitted and decodes back cleanly.
  BlendingData emptyBd(0, 16);
  const nbt::Tag encodedEmpty = encodeBlendingDataTag(emptyBd);
  assert(encodedEmpty.get("heights") == nullptr);
  auto decodedEmpty = decodeBlendingDataTag(encodedEmpty);
  assert(decodedEmpty != nullptr && decodedEmpty->minSectionY == 0 &&
         decodedEmpty->sectionCount == 16);

  // Wrong-length heights list fails validation (BlendingData.Packed.validateArraySize).
  nbt::Tag badTag = encodedEmpty;
  badTag.put("heights", nbt::Tag::makeList(6, {nbt::Tag::makeDouble(64.0)}));
  assert(decodeBlendingDataTag(badTag) == nullptr);
}

// -----------------------------------------------------------------------------
// S4A-P0-1: BelowZeroRetrogen preserves Y>=0 terrain/biomes, replaces old
// bedrock, applies bedrock mask, and skips generation-time mob spawning.
// -----------------------------------------------------------------------------
void testBelowZeroRetrogenUpgrade(const WorldgenRegistries &reg) {
  const auto *owSettings = reg.findNoiseSettings("minecraft:overworld");
  assert(owSettings != nullptr);
  auto owBiomes = std::make_shared<MultiNoiseBiomeSource>(
      MultiNoiseBiomeSource::createOverworld());
  NoiseBasedChunkGenerator gen(reg, *owSettings, owBiomes);

  ProtoChunk proto(ChunkTicketPos{0, 0}, -64, 384, "minecraft:badlands");
  BelowZeroRetrogen bzr;
  bzr.targetStatus = ChunkStatusId::Full;
  bzr.setBedrockHole(3, 5);
  proto.setBelowZeroRetrogen(bzr);
  proto.setPersistedStatus(ChunkStatusId::StructureReferences);

  // Populate Y>=0 with legacy terrain: bedrock at Y=0..4, stone at Y=5..60,
  // and a distinctive diamond block at (2, 10, 2).
  for (int lx = 0; lx < 16; ++lx) {
    for (int lz = 0; lz < 16; ++lz) {
      for (int y = 0; y <= 4; ++y)
        proto.setBlockState(lx, y, lz, Blocks::BEDROCK.defaultState());
      for (int y = 5; y <= 60; ++y)
        proto.setBlockState(lx, y, lz, Blocks::STONE.defaultState());
    }
  }
  proto.setBlockState(2, 10, 2, Blocks::DIAMOND_BLOCK.defaultState());
  for (int secIdx = 0; secIdx < proto.sectionCount(); ++secIdx) {
    if (proto.section(secIdx).sectionY() >= 0) {
      proto.biomes(secIdx, proto.defaultBiome()).fill("minecraft:badlands");
    }
  }
  proto.flushDirtyHeightmaps();

  // NBT round-trip for below_zero_retrogen
  {
    const nbt::RootTag root = encodeProtoChunkToNbt(proto, 123);
    assert(root.value.get("below_zero_retrogen") != nullptr);
    const std::vector<std::uint8_t> bytes = terrain::encodeChunkNbt(root);
    std::string err;
    auto reloaded = decodeProtoChunkNbt(bytes, -64, 384, err);
    assert(reloaded.has_value() && err.empty());
    assert(reloaded->isUpgrading());
    assert(reloaded->belowZeroRetrogen()->targetStatus == ChunkStatusId::Full);
    assert(reloaded->belowZeroRetrogen()->hasBedrockHole(3, 5));
    assert(!reloaded->belowZeroRetrogen()->hasBedrockHole(0, 0));
  }

  auto runStage = [&](ChunkStatusId st) {
    const ChunkStep &step = ChunkPyramid::generationPyramid().getStepTo(st);
    const int radius = step.directDependencies().getRadius();
    const int stride = radius * 2 + 1;
    std::vector<BaseChunk *> cache(static_cast<std::size_t>(stride * stride),
                                   nullptr);
    cache[static_cast<std::size_t>(radius * stride + radius)] = &proto;
    WorldGenRegion region(step, proto, std::move(cache), radius, 123456789LL);
    executeChunkGenerationStep(gen, region, proto, st, 123456789LL);
  };

  runStage(ChunkStatusId::Biomes);
  runStage(ChunkStatusId::Noise);
  runStage(ChunkStatusId::Surface);
  runStage(ChunkStatusId::Carvers);
  runStage(ChunkStatusId::Spawn);

  // Y >= 0 blocks must NOT be overwritten (except old bedrock Y=0..4 -> deepslate).
  assert(proto.getBlockState(2, 10, 2).is(Blocks::DIAMOND_BLOCK));
  assert(proto.getBlockState(7, 40, 7).is(Blocks::STONE));
  assert(proto.getBlockState(7, 0, 7).is(Blocks::DEEPSLATE));
  assert(proto.getBlockState(7, 4, 7).is(Blocks::DEEPSLATE));

  // Bedrock hole column (3, 5) in Y in [-64, -1] must be cleared to air.
  for (int y = -64; y < 0; ++y) {
    assert(proto.getBlockState(3, y, 5).isAir());
  }
  // Non-hole columns below zero must have real generated blocks (e.g. bedrock/deepslate).
  int nonAirBelowZero = 0;
  for (int lx = 0; lx < 16; ++lx) {
    for (int lz = 0; lz < 16; ++lz) {
      if (lx == 3 && lz == 5)
        continue;
      for (int y = -64; y < 0; ++y) {
        if (!proto.getBlockState(lx, y, lz).isAir())
          ++nonAirBelowZero;
      }
    }
  }
  assert(nonAirBelowZero > 1000);

  // Y >= 0 biomes must remain badlands; Y < 0 biomes must be badlands or a retained cave biome.
  assert(proto.getNoiseBiome(0, 0, 0) == "minecraft:badlands");
  assert(proto.getNoiseBiome(2, 10, 2) == "minecraft:badlands");
  for (int qy = -16; qy < 0; ++qy) {
    const std::string_view b = proto.getNoiseBiome(0, qy, 0);
    assert(b == "minecraft:badlands" ||
           BelowZeroRetrogen::isRetainedRetrogenBiome(b));
  }

  // Spawn must skip mob spawning when upgrading.
  assert(proto.entities().empty());

  // S4A-P0-1: WorldGenRegion write clipping rejects Y >= 0 on upgrading chunks,
  // while permitting writes inside [-64, -1].
  {
    const ChunkStep &featStep =
        ChunkPyramid::generationPyramid().getStepTo(ChunkStatusId::Features);
    const int radius = featStep.directDependencies().getRadius();
    const int stride = radius * 2 + 1;
    std::vector<BaseChunk *> cache(static_cast<std::size_t>(stride * stride),
                                   nullptr);
    cache[static_cast<std::size_t>(radius * stride + radius)] = &proto;
    WorldGenRegion region(featStep, proto, std::move(cache), radius, 123456789LL);
    assert(!region.ensureCanWrite(2, 0, 2));
    assert(!region.ensureCanWrite(2, 10, 2));
    assert(!region.setBlockState(2, 10, 2, Blocks::AIR.defaultState()));
    assert(proto.getBlockState(2, 10, 2).is(Blocks::DIAMOND_BLOCK));

    assert(region.ensureCanWrite(2, -10, 2));
    assert(region.setBlockState(2, -10, 2, Blocks::EMERALD_BLOCK.defaultState()));
    assert(proto.getBlockState(2, -10, 2).is(Blocks::EMERALD_BLOCK));
  }

  // S4A-P0-1: Features stage on an upgrading chunk preserves Y >= 0 terrain.
  {
    const ChunkStep &featStep =
        ChunkPyramid::generationPyramid().getStepTo(ChunkStatusId::Features);
    const int radius = featStep.directDependencies().getRadius();
    const int stride = radius * 2 + 1;
    std::vector<std::unique_ptr<ProtoChunk>> nbOwned;
    std::vector<BaseChunk *> cache(static_cast<std::size_t>(stride * stride),
                                   nullptr);
    for (int dz = -radius; dz <= radius; ++dz) {
      for (int dx = -radius; dx <= radius; ++dx) {
        const std::size_t idx =
            static_cast<std::size_t>((dz + radius) * stride + (dx + radius));
        if (dx == 0 && dz == 0) {
          cache[idx] = &proto;
        } else {
          auto nb = std::make_unique<ProtoChunk>(
              ChunkTicketPos{dx, dz}, -64, 384, "minecraft:badlands");
          nb->setPersistedStatus(ChunkStatusId::Carvers);
          cache[idx] = nb.get();
          nbOwned.push_back(std::move(nb));
        }
      }
    }
    WorldGenRegion region(featStep, proto, std::move(cache), radius, 123456789LL);
    gen.applyBiomeDecoration(region, proto, 123456789LL);
    assert(proto.getBlockState(2, 10, 2).is(Blocks::DIAMOND_BLOCK));
    assert(proto.getBlockState(7, 40, 7).is(Blocks::STONE));
  }

  // S4A-P0-1: Structure starts exceeding [-64, -1] are rejected on upgrading chunks,
  // while starts contained inside [-64, -1] are accepted (`ProtoChunk.setStartForStructure`).
  {
    StructureStart aboveZeroStart;
    aboveZeroStart.structureId = "custom:above_zero";
    aboveZeroStart.chunkPos = ChunkTicketPos{0, 0};
    StructurePiece abovePiece;
    abovePiece.kind = StructurePiece::Kind::SimpleBoxFill;
    abovePiece.boundingBox = BoundingBox{0, -10, 0, 15, 5, 15};
    aboveZeroStart.pieces.push_back(abovePiece);
    assert(!setStructureStart(proto, aboveZeroStart));

    StructureStart belowZeroStart;
    belowZeroStart.structureId = "custom:below_zero";
    belowZeroStart.chunkPos = ChunkTicketPos{0, 0};
    StructurePiece belowPiece;
    belowPiece.kind = StructurePiece::Kind::SimpleBoxFill;
    belowPiece.boundingBox = BoundingBox{0, -50, 0, 15, -10, 15};
    belowZeroStart.pieces.push_back(belowPiece);
    assert(setStructureStart(proto, belowZeroStart));
    const ChunkStructureData *csd = findChunkStructureData(proto);
    assert(csd != nullptr);
    assert(!csd->starts.contains("custom:above_zero"));
    assert(csd->starts.contains("custom:below_zero"));
  }

  // S4A-P0-1: Reaching `target_status` clears `belowZeroRetrogen`, removes it from
  // serialized NBT, and decoding a chunk whose Status >= target_status also clears it.
  {
    assert(proto.isUpgrading());
    proto.setPersistedStatus(ChunkStatusId::Full);
    assert(!proto.isUpgrading());
    assert(proto.belowZeroRetrogen() == nullptr);
    const nbt::RootTag clearedRoot = encodeProtoChunkToNbt(proto, 456);
    assert(clearedRoot.value.get("below_zero_retrogen") == nullptr);

    // Manually inject below_zero_retrogen with target_status=minecraft:full onto a
    // Status=minecraft:full NBT and verify decodeProtoChunkNbt clears it.
    nbt::RootTag alreadyFullRoot = clearedRoot;
    BelowZeroRetrogen staleBzr;
    staleBzr.targetStatus = ChunkStatusId::Full;
    alreadyFullRoot.value.put("below_zero_retrogen",
                              encodeBelowZeroRetrogenTag(staleBzr));
    const std::vector<std::uint8_t> staleBytes =
        terrain::encodeChunkNbt(alreadyFullRoot);
    std::string staleErr;
    auto staleReloaded = decodeProtoChunkNbt(staleBytes, -64, 384, staleErr);
    assert(staleReloaded.has_value() && staleErr.empty());
    assert(!staleReloaded->isUpgrading());
    assert(staleReloaded->belowZeroRetrogen() == nullptr);
  }
}

// -----------------------------------------------------------------------------
// S4A-P0-3: Standalone Light stage computes real sky/block light & sets isLightOn
// -----------------------------------------------------------------------------
void testStandaloneLightStageComputesRealLighting() {
  FlatLevelGeneratorSettings flat;
  flat.layersInfo = {{1, "minecraft:bedrock", {}}, {3, "minecraft:stone", {}}};
  flat.biomeId = "minecraft:plains";
  FlatLevelSource flatGen(flat, -64, 384, nullptr);
  flatGen.setSpawnContext(SpawnContext{false, false, -63, true});

  // 1. Synchronous ChunkGenerationPipeline reaches Light with real light arrays & isLightOn.
  {
    ChunkGenerationPipeline pipe(flatGen, 101LL);
    BaseChunk &base = pipe.ensureStatus(ChunkTicketPos{0, 0}, ChunkStatusId::Light);
    assert(base.isProtoChunk());
    auto &proto = static_cast<ProtoChunk &>(base);
    assert(proto.isLightCorrect());
    // Above the flat floor (Y = -60..319), sky light must be 15.
    const int topSecIdx = proto.sectionIndex(0);
    assert(proto.section(topSecIdx).skyLight.has_value());
    const auto &skyBytes = *proto.section(topSecIdx).skyLight;
    const std::size_t idx = lightIndex(8, 0, 8);
    const std::uint8_t skyVal =
        static_cast<std::uint8_t>((skyBytes[idx >> 1] >> ((idx & 1) * 4)) & 15u);
    assert(skyVal == 15);
  }

  // 2. Direct executeChunkGenerationStep(Light) with a torch computes real block light.
  {
    ProtoChunk proto(ChunkTicketPos{0, 0}, -64, 384);
    for (int lx = 0; lx < 16; ++lx) {
      for (int lz = 0; lz < 16; ++lz)
        proto.setBlockState(lx, 0, lz, Blocks::STONE.defaultState());
    }
    proto.setBlockState(8, 1, 8, Blocks::TORCH.defaultState());
    proto.setPersistedStatus(ChunkStatusId::InitializeLight);
    const ChunkStep &step =
        ChunkPyramid::generationPyramid().getStepTo(ChunkStatusId::Light);
    const int radius = step.directDependencies().getRadius();
    const int stride = radius * 2 + 1;
    std::vector<BaseChunk *> cache(static_cast<std::size_t>(stride * stride),
                                   nullptr);
    cache[static_cast<std::size_t>(radius * stride + radius)] = &proto;
    WorldGenRegion region(step, proto, std::move(cache), radius, 101LL);
    executeChunkGenerationStep(flatGen, region, proto, ChunkStatusId::Light,
                               101LL);
    assert(proto.isLightCorrect());
    const int secIdx = proto.sectionIndex(1);
    assert(proto.section(secIdx).blockLight.has_value());
    const auto &blkBytes = *proto.section(secIdx).blockLight;
    const std::size_t torchIdx = lightIndex(8, 1, 8);
    const std::uint8_t torchLight = static_cast<std::uint8_t>(
        (blkBytes[torchIdx >> 1] >> ((torchIdx & 1) * 4)) & 15u);
    assert(torchLight == 14);
  }

  // 3. Standalone WorldGenScheduler (residentWorld == nullptr) computes real lighting.
  {
    WorldGenSchedulerConfig cfg;
    cfg.threadCount = 2;
    WorldGenScheduler sched(flatGen, 202LL, nullptr, nullptr, cfg);
    BaseChunk &base = sched.ensureStatus(ChunkTicketPos{0, 0}, ChunkStatusId::Full);
    assert(base.isProtoChunk());
    auto &proto = static_cast<ProtoChunk &>(base);
    assert(proto.isLightCorrect());
    const int topSecIdx = proto.sectionIndex(0);
    assert(proto.section(topSecIdx).skyLight.has_value());
    const auto &skyBytes = *proto.section(topSecIdx).skyLight;
    const std::size_t idx = lightIndex(8, 0, 8);
    const std::uint8_t skyVal =
        static_cast<std::uint8_t>((skyBytes[idx >> 1] >> ((idx & 1) * 4)) & 15u);
    assert(skyVal == 15);
  }

  // 4. S4A-P0-3: Incomplete lighting (`res.ok && !res.complete`) must NOT advance
  //    a chunk to `ChunkStatusId::Light` with `isLightCorrect == false` in
  //    standalone step execution, ChunkGenerationPipeline, or WorldGenScheduler.
  {
    const BlockState unsupported("custom:unmodeled_light_blocker");

    // 4a. Direct executeChunkGenerationStep(Light) throws and keeps status < Light.
    {
      ProtoChunk proto(ChunkTicketPos{0, 0}, -64, 384);
      proto.setBlockState(8, 1, 8, unsupported);
      proto.setPersistedStatus(ChunkStatusId::InitializeLight);
      const ChunkStep &step =
          ChunkPyramid::generationPyramid().getStepTo(ChunkStatusId::Light);
      const int radius = step.directDependencies().getRadius();
      const int stride = radius * 2 + 1;
      std::vector<BaseChunk *> cache(static_cast<std::size_t>(stride * stride),
                                     nullptr);
      cache[static_cast<std::size_t>(radius * stride + radius)] = &proto;
      WorldGenRegion region(step, proto, std::move(cache), radius, 303LL);
      bool threw = false;
      try {
        executeChunkGenerationStep(flatGen, region, proto, ChunkStatusId::Light,
                                   303LL);
      } catch (const std::runtime_error &) {
        threw = true;
      }
      assert(threw);
      assert(!proto.isLightCorrect());
      assert(proto.persistedStatus() == ChunkStatusId::InitializeLight);
    }

    // 4b. ChunkGenerationPipeline & WorldGenScheduler both reject incomplete light.
    struct UnsupportedBlockGen final : ChunkGenerator {
      BlockState block;
      explicit UnsupportedBlockGen(BlockState b) : block(b) {
        setSpawnContext(SpawnContext{false, false, 0, true});
      }
      int minY() const noexcept override { return -64; }
      int height() const noexcept override { return 128; }
      void fillFromNoise(WorldGenRegion &, ProtoChunk &chunk,
                         std::int64_t) override {
        chunk.setBlockState((chunk.pos().x << 4) + 8, 1,
                            (chunk.pos().z << 4) + 8, block);
      }
    };

    UnsupportedBlockGen badGen(unsupported);
    {
      ChunkGenerationPipeline pipe(badGen, 404LL);
      bool threw = false;
      try {
        (void)pipe.ensureStatus(ChunkTicketPos{0, 0}, ChunkStatusId::Light);
      } catch (const std::runtime_error &) {
        threw = true;
      }
      assert(threw);
      BaseChunk *ch = pipe.findChunk(ChunkTicketPos{0, 0});
      assert(ch != nullptr);
      assert(chunkPersistedStatus(*ch) == ChunkStatusId::InitializeLight);
      assert(!ch->isLightCorrect());
    }

    {
      WorldGenSchedulerConfig cfg;
      cfg.threadCount = 2;
      WorldGenScheduler sched(badGen, 505LL, nullptr, nullptr, cfg);
      bool threw = false;
      try {
        (void)sched.ensureStatus(ChunkTicketPos{0, 0}, ChunkStatusId::Light);
      } catch (const std::runtime_error &) {
        threw = true;
      }
      assert(threw);
      BaseChunk *ch = sched.findChunk(ChunkTicketPos{0, 0});
      assert(ch != nullptr);
      assert(static_cast<int>(chunkPersistedStatus(*ch)) <
             static_cast<int>(ChunkStatusId::Light));
      assert(!ch->isLightCorrect());
    }
  }
}

// -----------------------------------------------------------------------------
// S4A-P0-4 & S4A-P0-5: Superflat stronghold rings use seed 0 (not worldSeed),
// while RandomSpread uses worldSeed, and decoration uses WorldgenRandom.
// -----------------------------------------------------------------------------
void testSuperflatRingsAndDecoration(const WorldgenRegistries &reg) {
  FlatLevelGeneratorSettings flat;
  flat.layersInfo = {{1, "minecraft:bedrock", {}},
                     {2, "minecraft:dirt", {}},
                     {1, "minecraft:grass_block", {}}};
  flat.biomeId = "minecraft:plains";
  flat.features = true;
  flat.lakes = false;

  FlatLevelSource flatGen(flat, -64, 384, &reg);
  const StructureSetDefinition *strongholds =
      reg.findStructureSet("minecraft:strongholds");
  assert(strongholds != nullptr);

  auto &st1 = flatGen.structureStateForSeed(111111LL);
  auto &st2 = flatGen.structureStateForSeed(999999999LL);
  const auto *rings1 = st1.getRingPositionsFor(*strongholds);
  const auto *rings2 = st2.getRingPositionsFor(*strongholds);
  assert(rings1 != nullptr && rings2 != nullptr && !rings1->empty());
  assert(*rings1 == *rings2);

  // Non-ring placement still depends on levelSeed.
  const StructureSetDefinition *villages =
      reg.findStructureSet("minecraft:villages");
  assert(villages != nullptr);
  assert(st1.levelSeed() == 111111LL && st2.levelSeed() == 999999999LL);
  bool anyVillageDiff = false;
  for (int cx = 0; cx < 128 && !anyVillageDiff; ++cx) {
    for (int cz = 0; cz < 128 && !anyVillageDiff; ++cz) {
      if (st1.isStructureChunk(*villages, cx, cz) !=
          st2.isStructureChunk(*villages, cx, cz)) {
        anyVillageDiff = true;
      }
    }
  }
  assert(anyVillageDiff);

  // Decoration succeeds deterministically with WorldgenRandom stream.
  ChunkGenerationPipeline pipe(flatGen, 4242LL);
  BaseChunk &chunk = pipe.ensureStatus(ChunkTicketPos{0, 0}, ChunkStatusId::Features);
  assert(chunk.getBlockState(0, -64, 0).is(Blocks::BEDROCK));
  assert(chunk.getBlockState(0, -61, 0).is(Blocks::GRASS_BLOCK));
}

// -----------------------------------------------------------------------------
// S4A-P0-6: Inline NoiseGeneratorSettings Compound NBT is parsed in full
// -----------------------------------------------------------------------------
void testInlineNoiseSettingsCompound(const WorldgenRegistries &reg) {
  auto makeBlockTag = [](const char *name) {
    return compoundTag({{"Name", nbt::Tag::makeString(name)}});
  };
  nbt::Tag routerTag = compoundTag({
      {"barrier", nbt::Tag::makeDouble(0.0)},
      {"fluid_level_floodedness", nbt::Tag::makeDouble(0.0)},
      {"fluid_level_spread", nbt::Tag::makeDouble(0.0)},
      {"lava", nbt::Tag::makeDouble(0.0)},
      {"temperature", nbt::Tag::makeDouble(0.0)},
      {"vegetation", nbt::Tag::makeDouble(0.0)},
      {"continents", nbt::Tag::makeDouble(0.0)},
      {"erosion", nbt::Tag::makeDouble(0.0)},
      {"depth", nbt::Tag::makeDouble(0.0)},
      {"ridges", nbt::Tag::makeDouble(0.0)},
      {"preliminary_surface_level", nbt::Tag::makeDouble(64.0)},
      {"final_density",
       compoundTag({
           {"type", nbt::Tag::makeString("minecraft:y_clamped_gradient")},
           {"from_y", nbt::Tag::makeInt(0)},
           {"to_y", nbt::Tag::makeInt(64)},
           {"from_value", nbt::Tag::makeDouble(1.0)},
           {"to_value", nbt::Tag::makeDouble(-1.0)},
       })},
      {"vein_toggle", nbt::Tag::makeDouble(0.0)},
      {"vein_ridged", nbt::Tag::makeDouble(0.0)},
      {"vein_gap", nbt::Tag::makeDouble(0.0)},
  });

  nbt::Tag inlineSettings = compoundTag({
      {"noise",
       compoundTag({
           {"min_y", nbt::Tag::makeInt(0)},
           {"height", nbt::Tag::makeInt(128)},
           {"size_horizontal", nbt::Tag::makeInt(2)},
           {"size_vertical", nbt::Tag::makeInt(1)},
       })},
      {"default_block", makeBlockTag("minecraft:deepslate")},
      {"default_fluid", makeBlockTag("minecraft:lava")},
      {"noise_router", std::move(routerTag)},
      {"surface_rule",
       compoundTag({
           {"type", nbt::Tag::makeString("minecraft:condition")},
           {"if_true",
            compoundTag({
                {"type", nbt::Tag::makeString("minecraft:stone_depth")},
                {"offset", nbt::Tag::makeInt(0)},
                {"add_surface_depth", nbt::Tag::makeByte(0)},
                {"secondary_depth_range", nbt::Tag::makeInt(0)},
                {"surface_type", nbt::Tag::makeString("floor")},
            })},
           {"then_run",
            compoundTag({
                {"type", nbt::Tag::makeString("minecraft:block")},
                {"result_state", makeBlockTag("minecraft:gold_block")},
            })},
       })},
      {"spawn_target", nbt::Tag::makeList(0)},
      {"sea_level", nbt::Tag::makeInt(91)},
      {"disable_mob_generation", nbt::Tag::makeByte(1)},
      {"aquifers_enabled", nbt::Tag::makeByte(0)},
      {"ore_veins_enabled", nbt::Tag::makeByte(0)},
      {"legacy_random_source", nbt::Tag::makeByte(1)},
  });

  nbt::Tag genTag = compoundTag({
      {"type", nbt::Tag::makeString("minecraft:noise")},
      {"settings", std::move(inlineSettings)},
      {"biome_source",
       compoundTag({
           {"type", nbt::Tag::makeString("minecraft:fixed")},
           {"biome", nbt::Tag::makeString("minecraft:desert")},
       })},
  });

  const auto specOpt = parseGeneratorCompound(genTag);
  assert(specOpt.has_value());
  assert(specOpt->noiseSettingsId.empty());
  assert(specOpt->inlineNoiseSettingsTag.has_value());

  DimensionTypeSpec dimType = overworldDimensionType();
  dimType.minY = 0;
  dimType.height = 128;
  auto gen = createChunkGenerator(&reg, "minecraft:overworld", dimType, *specOpt,
                                  false);
  assert(gen != nullptr);
  auto *noiseGen = dynamic_cast<NoiseBasedChunkGenerator *>(gen.get());
  assert(noiseGen != nullptr);
  assert(noiseGen->seaLevel() == 91);
  assert(noiseGen->minY() == 0 && noiseGen->height() == 128);
  assert(noiseGen->settings().sizeHorizontal == 2 &&
         noiseGen->settings().sizeVertical == 1);
  assert(noiseGen->settings().defaultBlockState.is(Blocks::DEEPSLATE));
  assert(noiseGen->settings().defaultFluidState.is(Blocks::LAVA));
  assert(!noiseGen->settings().aquifersEnabled);
  assert(!noiseGen->settings().oreVeinsEnabled);
  assert(noiseGen->settings().disableMobGeneration);
  assert(noiseGen->settings().legacyRandomSource);

  ChunkGenerationPipeline pipe(*noiseGen, 777LL);
  BaseChunk &chunk = pipe.ensureStatus(ChunkTicketPos{0, 0}, ChunkStatusId::Surface);
  assert(chunk.getBlockState(4, 10, 4).is(Blocks::DEEPSLATE));
  assert(chunk.getBlockState(4, 50, 4).is(Blocks::LAVA));
  bool foundGoldSurface = false;
  for (int y = 0; y < 64; ++y) {
    if (chunk.getBlockState(4, y, 4).is(Blocks::GOLD_BLOCK)) {
      foundGoldSurface = true;
      break;
    }
  }
  assert(foundGoldSurface);

  // S4A-P0-6: `spawn_target` intervals accept numeric NBT arrays
  // (`TAG_Byte_Array`, `TAG_Int_Array`, `TAG_Long_Array`) matching Java `NbtOps.getStream`.
  {
    nbt::Tag spawnPoint = compoundTag({
        {"temperature", nbt::Tag::makeByteArray({-1, 1})},
        {"humidity", nbt::Tag::makeIntArray({-1, 1})},
        {"continentalness", nbt::Tag::makeLongArray({0, 1})},
        {"erosion",
         nbt::Tag::makeList(
             5, {nbt::Tag::makeFloat(-0.5f), nbt::Tag::makeFloat(0.5f)})},
        {"depth", nbt::Tag::makeFloat(0.0f)},
        {"weirdness", compoundTag({{"min", nbt::Tag::makeDouble(-0.25)},
                                   {"max", nbt::Tag::makeDouble(0.25)}})},
        {"offset", nbt::Tag::makeFloat(0.0f)},
    });
    nbt::Tag genTagWithArrays = genTag;
    genTagWithArrays.get("settings")->put(
        "spawn_target", nbt::Tag::makeList(10, {std::move(spawnPoint)}));
    const auto arrSpec = parseGeneratorCompound(genTagWithArrays);
    assert(arrSpec.has_value() && arrSpec->inlineNoiseSettingsTag.has_value());
    auto arrGen = createChunkGenerator(&reg, "minecraft:overworld", dimType,
                                       *arrSpec, false);
    assert(arrGen != nullptr);
    auto *arrNoiseGen = dynamic_cast<NoiseBasedChunkGenerator *>(arrGen.get());
    assert(arrNoiseGen != nullptr);
    assert(arrNoiseGen->settings().spawnTarget.size() == 1);
    const ClimateParameterPoint &pt = arrNoiseGen->settings().spawnTarget[0];
    assert(pt.temperature.min == quantizeClimateCoord(-1.0f) &&
           pt.temperature.max == quantizeClimateCoord(1.0f));
    assert(pt.humidity.min == quantizeClimateCoord(-1.0f) &&
           pt.humidity.max == quantizeClimateCoord(1.0f));
    assert(pt.continentalness.min == quantizeClimateCoord(0.0f) &&
           pt.continentalness.max == quantizeClimateCoord(1.0f));
    assert(pt.erosion.min == quantizeClimateCoord(-0.5f) &&
           pt.erosion.max == quantizeClimateCoord(0.5f));
    assert(pt.depth.min == 0 && pt.depth.max == 0);
    assert(pt.weirdness.min == quantizeClimateCoord(-0.25f) &&
           pt.weirdness.max == quantizeClimateCoord(0.25f));

    // Invalid array length or inverted bounds (min > max) must be rejected.
    for (const nbt::Tag &badTemp :
         {nbt::Tag::makeIntArray({-1, 0, 1}), nbt::Tag::makeIntArray({1, -1}),
          nbt::Tag::makeIntArray({-3, 1})}) {
      nbt::Tag badPoint = compoundTag({
          {"temperature", badTemp},
          {"humidity", nbt::Tag::makeIntArray({-1, 1})},
          {"continentalness", nbt::Tag::makeLongArray({0, 1})},
          {"erosion", nbt::Tag::makeFloat(0.0f)},
          {"depth", nbt::Tag::makeFloat(0.0f)},
          {"weirdness", nbt::Tag::makeFloat(0.0f)},
          {"offset", nbt::Tag::makeFloat(0.0f)},
      });
      nbt::Tag badGenTag = genTag;
      badGenTag.get("settings")->put(
          "spawn_target", nbt::Tag::makeList(10, {std::move(badPoint)}));
      const auto badSpec = parseGeneratorCompound(badGenTag);
      assert(badSpec.has_value());
      bool threw = false;
      try {
        (void)createChunkGenerator(&reg, "minecraft:overworld", dimType,
                                   *badSpec, false);
      } catch (const std::runtime_error &) {
        threw = true;
      }
      assert(threw);
    }
  }
}

// -----------------------------------------------------------------------------
// S4A-P0-7: 3D `shift` density function is marked Y-dependent in dependsOnY
// -----------------------------------------------------------------------------
void testShift3DDependsOnY(const WorldgenRegistries &reg) {
  auto shiftA = density_functions::shiftA("minecraft:offset");
  auto shiftB = density_functions::shiftB("minecraft:offset");
  auto shift3D = density_functions::shift("minecraft:offset");
  assert(!density_functions::dependsOnY(shiftA.get()));
  assert(!density_functions::dependsOnY(shiftB.get()));
  assert(density_functions::dependsOnY(shift3D.get()));

  // Verify a MultiNoiseBiomeSource using 3D `shift` in temperature varies across Y.
  NoiseGeneratorSettings s =
      makeSyntheticNoiseSettings(-64, 128, 63, false, false);
  s.noiseRouter.temperature = shift3D;
  auto biomes = std::make_shared<MultiNoiseBiomeSource>(
      MultiNoiseBiomeSource::createFromList({
          {ClimateParameterPoint::make(
               ClimateParameter::span(-10.0f, 0.0f),
               ClimateParameter::span(-10.0f, 10.0f),
               ClimateParameter::span(-10.0f, 10.0f),
               ClimateParameter::span(-10.0f, 10.0f),
               ClimateParameter::span(-10.0f, 10.0f),
               ClimateParameter::span(-10.0f, 10.0f), 0.0f),
           "minecraft:snowy_plains"},
          {ClimateParameterPoint::make(
               ClimateParameter::span(0.0f, 10.0f),
               ClimateParameter::span(-10.0f, 10.0f),
               ClimateParameter::span(-10.0f, 10.0f),
               ClimateParameter::span(-10.0f, 10.0f),
               ClimateParameter::span(-10.0f, 10.0f),
               ClimateParameter::span(-10.0f, 10.0f), 0.0f),
           "minecraft:desert"},
      }));
  NoiseBasedChunkGenerator gen(reg, s, biomes);
  ChunkGenerationPipeline pipe(gen, 12345LL);
  BaseChunk &chunk = pipe.ensureStatus(ChunkTicketPos{0, 0}, ChunkStatusId::Biomes);
  bool sawDifferentBiomesInColumn = false;
  for (int qx = 0; qx < 4 && !sawDifferentBiomesInColumn; ++qx) {
    for (int qz = 0; qz < 4 && !sawDifferentBiomesInColumn; ++qz) {
      const std::string_view first = chunk.getNoiseBiome(qx, -16, qz);
      for (int qy = -15; qy < 16; ++qy) {
        if (chunk.getNoiseBiome(qx, qy, qz) != first) {
          sawDifferentBiomesInColumn = true;
          break;
        }
      }
    }
  }
  assert(sawDifferentBiomesInColumn);
}

// -----------------------------------------------------------------------------
// S4A-P1-1: Scheduler StructureReferences & Features preserve saved neighbor starts
// -----------------------------------------------------------------------------
void testSchedulerSavedNeighborStructureStarts(const WorldgenRegistries &reg) {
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

  MemoryRawStore store;
  // Save chunk (3, 0) at Full with a custom StructureStart whose SimpleBoxFill
  // piece intersects chunk (0, 0) at (4..6, 70..72, 4..6).
  {
    ProtoChunk saved(ChunkTicketPos{3, 0}, -64, 384, "minecraft:plains");
    saved.setPersistedStatus(ChunkStatusId::Full);
    StructureStart customStart;
    customStart.structureId = "minecraft:desert_pyramid";
    customStart.chunkPos = ChunkTicketPos{3, 0};
    StructurePiece boxPiece;
    boxPiece.kind = StructurePiece::Kind::SimpleBoxFill;
    boxPiece.position = Pos{5, 71, 5};
    boxPiece.boundingBox = BoundingBox{4, 70, 4, 6, 72, 6};
    boxPiece.fillBlock = Blocks::EMERALD_BLOCK.defaultState();
    customStart.pieces.push_back(std::move(boxPiece));
    auto &sd = chunkStructureData(saved);
    sd.starts["minecraft:desert_pyramid"] = std::move(customStart);
    sd.startsPopulated = true;
    const nbt::RootTag root = encodeProtoChunkToNbt(saved, 0);
    store.writeChunk(ChunkTicketPos{3, 0}, terrain::encodeChunkNbt(root), 0);
  }

  NoiseGeneratorSettings settings =
      makeSyntheticNoiseSettings(-64, 384, 63, false, false);
  auto biomes = std::make_shared<FixedBiomeSource>("minecraft:plains");
  NoiseBasedChunkGenerator gen(reg, settings, biomes);
  gen.setConcentricRingsEnabled(false);

  WorldGenSchedulerConfig cfg;
  cfg.threadCount = 2;
  WorldGenScheduler sched(gen, 12345LL, &store, nullptr, cfg);

  BaseChunk &chunk00 = sched.ensureStatus(ChunkTicketPos{0, 0}, ChunkStatusId::Features);
  const ChunkStructureData *sd00 = findChunkStructureData(chunk00);
  assert(sd00 != nullptr);
  auto refIt = sd00->references.find("minecraft:desert_pyramid");
  assert(refIt != sd00->references.end());
  assert(std::find(refIt->second.begin(), refIt->second.end(),
                   ChunkTicketPos{3, 0}) != refIt->second.end());
  assert(chunk00.getBlockState(5, 71, 5).is(Blocks::EMERALD_BLOCK));
}

// -----------------------------------------------------------------------------
// S4A-P1-2: Carvers and Spawn exact ChunkPyramid neighbor dependencies
// -----------------------------------------------------------------------------
void testSchedulerCarversAndSpawnDependencies() {
  const ChunkStep &carversStep =
      ChunkPyramid::generationPyramid().getStepTo(ChunkStatusId::Carvers);
  assert(carversStep.directDependencies().get(0) == ChunkStatusId::Surface);
  assert(carversStep.directDependencies().get(1) == ChunkStatusId::StructureStarts);
  assert(carversStep.directDependencies().get(8) == ChunkStatusId::StructureStarts);

  const ChunkStep &spawnStep =
      ChunkPyramid::generationPyramid().getStepTo(ChunkStatusId::Spawn);
  assert(spawnStep.directDependencies().getRadius() == 1);
  assert(spawnStep.directDependencies().get(1) == ChunkStatusId::Biomes);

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
  struct NoopGen final : ChunkGenerator {
    int minY() const noexcept override { return -64; }
    int height() const noexcept override { return 384; }
  };

  // Resuming (0, 0) from Surface -> Carvers must NOT force neighbor (1, 0) to Biomes.
  {
    MemoryRawStore store;
    ProtoChunk p(ChunkTicketPos{0, 0}, -64, 384);
    p.setPersistedStatus(ChunkStatusId::Surface);
    store.writeChunk(ChunkTicketPos{0, 0},
                     terrain::encodeChunkNbt(encodeProtoChunkToNbt(p, 0)), 0);

    NoopGen gen;
    WorldGenSchedulerConfig cfg;
    cfg.threadCount = 2;
    WorldGenScheduler sched(gen, 7LL, &store, nullptr, cfg);
    BaseChunk &done = sched.ensureStatus(ChunkTicketPos{0, 0}, ChunkStatusId::Carvers);
    assert(chunkPersistedStatus(done) == ChunkStatusId::Carvers);
    BaseChunk *nb = sched.findChunk(ChunkTicketPos{1, 0});
    assert(nb == nullptr ||
           static_cast<int>(chunkPersistedStatus(*nb)) <
               static_cast<int>(ChunkStatusId::Biomes));
  }

  // Resuming (0, 0) from Light -> Spawn must only push neighbor (1, 0) to Biomes (NOT InitializeLight).
  {
    MemoryRawStore store;
    ProtoChunk p(ChunkTicketPos{0, 0}, -64, 384);
    p.setPersistedStatus(ChunkStatusId::Light);
    p.setLightCorrect(true);
    store.writeChunk(ChunkTicketPos{0, 0},
                     terrain::encodeChunkNbt(encodeProtoChunkToNbt(p, 0)), 0);

    NoopGen gen;
    WorldGenSchedulerConfig cfg;
    cfg.threadCount = 2;
    WorldGenScheduler sched(gen, 8LL, &store, nullptr, cfg);
    BaseChunk &done = sched.ensureStatus(ChunkTicketPos{0, 0}, ChunkStatusId::Spawn);
    assert(chunkPersistedStatus(done) == ChunkStatusId::Spawn);
    BaseChunk *nb = sched.findChunk(ChunkTicketPos{1, 0});
    assert(nb != nullptr);
    assert(chunkPersistedStatus(*nb) == ChunkStatusId::Biomes);
  }
}

// -----------------------------------------------------------------------------
// S4A-P1-3: FlatLevelSource::getBaseHeight & structure height override
// -----------------------------------------------------------------------------
void testSuperflatBaseHeightOverride(const WorldgenRegistries &reg) {
  FlatLevelGeneratorSettings flatSettings;
  flatSettings.biomeId = "minecraft:plains";
  flatSettings.layersInfo = {
      FlatLayerInfo{1, "minecraft:bedrock", {}},
      FlatLayerInfo{2, "minecraft:dirt", {}},
      FlatLayerInfo{1, "minecraft:grass_block", {}},
      FlatLayerInfo{1, "minecraft:oak_leaves", {}},
  };
  flatSettings.structureOverrides = std::vector<std::string>{"minecraft:villages"};

  FlatLevelSource flat(flatSettings, -64, 384, &reg);
  // Top oak_leaves is at layerIdx 4 -> y = -60 (firstAvailable = -59).
  assert(flat.getBaseHeight(0, 0, HeightmapType::WorldSurfaceWG) == -59);
  assert(flat.getBaseHeight(1234, -5678, HeightmapType::MotionBlocking) == -59);
  // MotionBlockingNoLeaves skips oak_leaves -> hits grass_block at layerIdx 3 -> -60.
  assert(flat.getBaseHeight(1234, -5678, HeightmapType::MotionBlockingNoLeaves) == -60);

  // Also test classic 4-layer superflat (bedrock + 2 dirt + grass_block -> top at -60)
  // and verify a generated plains village anchors at the flat surface (around -60),
  // NOT Overworld noise hills (~64+).
  FlatLevelGeneratorSettings classicSettings;
  classicSettings.biomeId = "minecraft:plains";
  classicSettings.layersInfo = {
      FlatLayerInfo{1, "minecraft:bedrock", {}},
      FlatLayerInfo{2, "minecraft:dirt", {}},
      FlatLayerInfo{1, "minecraft:grass_block", {}},
  };
  classicSettings.structureOverrides = std::vector<std::string>{"minecraft:villages"};
  FlatLevelSource classicFlat(classicSettings, -64, 384, &reg);
  assert(classicFlat.getBaseHeight(0, 0, HeightmapType::WorldSurfaceWG) == -60);

  constexpr std::int64_t kSeed = 123456LL;
  bool foundVillage = false;
  for (int cx = 0; cx < 40 && !foundVillage; ++cx) {
    for (int cz = 0; cz < 40 && !foundVillage; ++cz) {
      ProtoChunk pc(ChunkTicketPos{cx, cz}, -64, 384, "minecraft:plains");
      classicFlat.createStructures(pc, kSeed);
      if (const ChunkStructureData *sd = findChunkStructureData(pc)) {
        auto it = sd->starts.find("minecraft:village_plains");
        if (it != sd->starts.end() && it->second.isValid()) {
          const BoundingBox bb = it->second.calculateBoundingBox();
          const BoundingBox rootBb = it->second.pieces.front().boundingBox;
          // Root anchors at flat baseHeight (-60) minus groundLevelDelta (1) = -61,
          // while underground village pieces (e.g. well shafts) can dip below -64.
          assert(rootBb.minY == -61);
          assert(bb.maxY <= 0);
          foundVillage = true;
        }
      }
    }
  }
  assert(foundVillage);
}

// -----------------------------------------------------------------------------
// S4A-P1-4: WorldGenerationContext minY/genDepth separation for surface/carvers
// -----------------------------------------------------------------------------
void testWorldGenerationContextHeightAnchors(const WorldgenRegistries &reg) {
  // Dimension: minY = -64, height = 192 (chunk range [-64, 128)).
  // Noise settings: minY = 0, height = 256 (settings range [0, 256)).
  // Java WorldGenerationContext: minY = max(-64, 0) = 0, genDepth = min(192, 256) = 192.
  // VerticalAnchor::belowTop(70) = 0 + 192 - 1 - 70 = 121!
  // (Old clampHeightRange intersected [0, 128) -> height = 128 -> BelowTop(70) = 57!)
  NoiseGeneratorSettings settings =
      makeSyntheticNoiseSettings(/*minY=*/0, /*height=*/256, /*seaLevel=*/-100,
                                 /*aquifersEnabled=*/false,
                                 /*oreVeinsEnabled=*/false);
  settings.noiseRouter.finalDensity = density_functions::constant(1.0);
  settings.surfaceRule = surface_rules::condition(
      surface_rules::yAbove(VerticalAnchor::belowTop(70), 0, false),
      surface_rules::block(Blocks::GOLD_BLOCK.defaultState()));

  auto biomes = std::make_shared<FixedBiomeSource>("minecraft:plains");
  NoiseBasedChunkGenerator gen(reg, settings, biomes, /*levelMinY=*/-64,
                               /*levelHeight=*/192);
  ChunkGenerationPipeline pipe(gen, 99LL);
  BaseChunk &chunk = pipe.ensureStatus(ChunkTicketPos{0, 0}, ChunkStatusId::Carvers);
  assert(chunk.minY() == -64 && chunk.height() == 192);
  assert(chunk.getBlockState(4, 121, 4).is(Blocks::GOLD_BLOCK));
  assert(chunk.getBlockState(4, 120, 4).is(Blocks::STONE));
  assert(chunk.getBlockState(4, 60, 4).is(Blocks::STONE));
}

// -----------------------------------------------------------------------------
// S4A-P1-5: Biome carver tags loaded & expanded preserving declared order
// -----------------------------------------------------------------------------
void testBiomeCarverTagResolution(const std::filesystem::path &scratchRoot) {
  TempDir tmp(scratchRoot, "carver_tags_test");
  auto writeText = [](const std::filesystem::path &p, const std::string &txt) {
    std::filesystem::create_directories(p.parent_path());
    std::ofstream out(p, std::ios::binary);
    out << txt;
  };

  const std::string carverJson = R"json({
    "type": "minecraft:cave",
    "config": {
      "probability": 0.15,
      "y": { "type": "minecraft:uniform", "min_inclusive": { "above_bottom": 8 }, "max_inclusive": { "absolute": 180 } },
      "yScale": 0.5,
      "lava_level": { "above_bottom": 8 },
      "replaceable": "#minecraft:overworld_carver_replaceables",
      "horizontal_radius_multiplier": 1.0,
      "vertical_radius_multiplier": 1.0,
      "floor_level": -0.7
    }
  })json";

  writeText(tmp.path / "configured_carver" / "c1.json", carverJson);
  writeText(tmp.path / "configured_carver" / "c2.json", carverJson);
  writeText(tmp.path / "data" / "custom" / "worldgen" / "configured_carver" / "c3.json",
            carverJson);
  writeText(tmp.path / "tags" / "worldgen" / "configured_carver" / "sub.json",
            R"json({ "values": ["minecraft:c2"] })json");
  writeText(tmp.path / "tags" / "worldgen" / "configured_carver" / "all.json",
            R"json({ "values": ["minecraft:c1", "#minecraft:sub", "minecraft:c1"] })json");
  // S4A-P1-5: multi-namespace tag + stacked merge & `"replace": true`
  writeText(tmp.path / "data" / "custom" / "tags" / "worldgen" / "configured_carver" / "ns_tag.json",
            R"json({ "values": ["custom:c3"] })json");
  writeText(tmp.path / "tags" / "worldgen" / "configured_carver" / "stacked.json",
            R"json({ "values": ["minecraft:c1"] })json");
  writeText(tmp.path / "data" / "minecraft" / "tags" / "worldgen" / "configured_carver" / "stacked.json",
            R"json({ "replace": false, "values": ["minecraft:c2"] })json");
  writeText(tmp.path / "tags" / "worldgen" / "configured_carver" / "replaced.json",
            R"json({ "values": ["minecraft:c1"] })json");
  writeText(tmp.path / "data" / "minecraft" / "tags" / "worldgen" / "configured_carver" / "replaced.json",
            R"json({ "replace": true, "values": ["minecraft:c2"] })json");
  writeText(tmp.path / "biome" / "b_str.json",
            R"json({ "temperature": 0.8, "downfall": 0.4, "has_precipitation": true, "spawners": {}, "spawn_costs": {}, "carvers": "#all", "features": [] })json");
  writeText(tmp.path / "biome" / "b_list.json",
            R"json({ "temperature": 0.8, "downfall": 0.4, "has_precipitation": true, "spawners": {}, "spawn_costs": {}, "carvers": ["#minecraft:sub", "c1"], "features": [] })json");
  writeText(tmp.path / "biome" / "b_ns.json",
            R"json({ "temperature": 0.8, "downfall": 0.4, "has_precipitation": true, "spawners": {}, "spawn_costs": {}, "carvers": "#custom:ns_tag", "features": [] })json");

  WorldgenRegistries reg = WorldgenRegistries::loadFromDirectory(tmp.path);
  const auto *tagAll = reg.findCarverTag("minecraft:all");
  assert(tagAll != nullptr);
  assert(tagAll->size() == 2);
  assert((*tagAll)[0] == "minecraft:c1");
  assert((*tagAll)[1] == "minecraft:c2");

  // Namespaced tag preserved under `custom:` (not hardcoded `minecraft:`).
  assert(reg.findCarverTag("minecraft:ns_tag") == nullptr);
  const auto *nsTag = reg.findCarverTag("custom:ns_tag");
  assert(nsTag != nullptr && nsTag->size() == 1 && (*nsTag)[0] == "custom:c3");

  // Stacked tag files merge in load order and honor `"replace": true`.
  const auto *stackedTag = reg.findCarverTag("minecraft:stacked");
  assert(stackedTag != nullptr && stackedTag->size() == 2);
  assert((*stackedTag)[0] == "minecraft:c1");
  assert((*stackedTag)[1] == "minecraft:c2");
  const auto *replacedTag = reg.findCarverTag("minecraft:replaced");
  assert(replacedTag != nullptr && replacedTag->size() == 1);
  assert((*replacedTag)[0] == "minecraft:c2");

  const ConfiguredCarver *c1 = reg.findCarver("minecraft:c1");
  const ConfiguredCarver *c2 = reg.findCarver("minecraft:c2");
  const ConfiguredCarver *c3 = reg.findCarver("custom:c3");
  assert(c1 != nullptr && c2 != nullptr && c3 != nullptr);

  const BiomeGenerationSettings *bStr = reg.findBiomeGeneration("minecraft:b_str");
  assert(bStr != nullptr && bStr->resolvedCarvers.size() == 2);
  assert(bStr->resolvedCarvers[0] == c1);
  assert(bStr->resolvedCarvers[1] == c2);

  const BiomeGenerationSettings *bList = reg.findBiomeGeneration("minecraft:b_list");
  assert(bList != nullptr && bList->resolvedCarvers.size() == 2);
  assert(bList->resolvedCarvers[0] == c2);
  assert(bList->resolvedCarvers[1] == c1);

  const BiomeGenerationSettings *bNs = reg.findBiomeGeneration("minecraft:b_ns");
  assert(bNs != nullptr && bNs->resolvedCarvers.size() == 1);
  assert(bNs->resolvedCarvers[0] == c3);

  // Verify copy constructor preserves carver tags and resolved carvers.
  WorldgenRegistries copyReg = reg;
  assert(copyReg.findCarverTag("#minecraft:all") != nullptr);
  const BiomeGenerationSettings *bStrCopy =
      copyReg.findBiomeGeneration("minecraft:b_str");
  assert(bStrCopy != nullptr && bStrCopy->resolvedCarvers.size() == 2);
}

// -----------------------------------------------------------------------------
// S4A-P1-6: ClampedNormalInt truncates toward zero instead of rounding
// -----------------------------------------------------------------------------
void testClampedNormalIntTruncation() {
  LegacyRandomSource rng(12345LL);
  IntProvider pos;
  pos.kind = IntProviderKind::ClampedNormal;
  pos.mean = 1.9f;
  pos.deviation = 0.0f;
  pos.minInclusive = -5;
  pos.maxInclusive = 5;
  assert(pos.sample(rng) == 1);

  IntProvider neg = pos;
  neg.mean = -1.9f;
  assert(neg.sample(rng) == -1);

  IntProvider noisy;
  noisy.kind = IntProviderKind::ClampedNormal;
  noisy.mean = 0.25f;
  noisy.deviation = 2.5f;
  noisy.minInclusive = -3;
  noisy.maxInclusive = 4;

  LegacyRandomSource r1(987654321LL);
  LegacyRandomSource r2(987654321LL);
  for (int i = 0; i < 200; ++i) {
    const float expectedF = std::clamp(
        noisy.mean + static_cast<float>(r2.nextGaussian()) * noisy.deviation,
        static_cast<float>(noisy.minInclusive),
        static_cast<float>(noisy.maxInclusive));
    assert(noisy.sample(r1) == static_cast<int>(expectedF));
  }
}

// -----------------------------------------------------------------------------
// S4A-P1-7: Blender::generateBorderTicks marks border leaves and fluids in Features
// -----------------------------------------------------------------------------
void testBlenderGenerateBorderTicks() {
  const ChunkStep &featStep =
      ChunkPyramid::generationPyramid().getStepTo(ChunkStatusId::Features);
  std::vector<std::unique_ptr<ProtoChunk>> chunks;
  std::vector<BaseChunk *> grid(9, nullptr);
  ProtoChunk *center = nullptr;

  for (int dz = -1; dz <= 1; ++dz) {
    for (int dx = -1; dx <= 1; ++dx) {
      auto c = std::make_unique<ProtoChunk>(ChunkTicketPos{dx, dz}, -64, 128,
                                            "minecraft:plains");
      c->setPersistedStatus(ChunkStatusId::Carvers);
      // Center (0, 0) and N/S/W neighbors are OLD chunks; East neighbor (1, 0) is NEW.
      if (!(dx == 1 && dz == 0)) {
        auto bd = std::make_shared<BlendingData>(0, 4); // oldMinY = 0, oldMaxY = 63
        c->setBlendingDataRaw(std::move(bd));
      }
      grid[static_cast<std::size_t>((dz + 1) * 3 + (dx + 1))] = c.get();
      if (dx == 0 && dz == 0)
        center = c.get();
      chunks.push_back(std::move(c));
    }
  }
  assert(center != nullptr);

  // East border (x = 15) blocks facing NEW chunk (1, 0):
  const BlockState oakLeaves("minecraft:oak_leaves");
  const BlockState waterloggedLeaves("minecraft:oak_leaves",
                                     {{"waterlogged", "true"}});
  center->setBlockState(15, 20, 5, oakLeaves);
  center->setBlockState(15, 21, 5, Blocks::WATER.defaultState());
  center->setBlockState(15, 22, 5, Blocks::STONE.defaultState());
  center->setBlockState(15, 23, 5, waterloggedLeaves);
  // Interior block (should NOT be marked):
  center->setBlockState(8, 20, 5, oakLeaves);
  // Vertical old-gen boundary blocks (oldMinY - 1 = -1 and oldMaxY = 63):
  center->setBlockState(6, -1, 6, Blocks::LAVA.defaultState());
  center->setBlockState(6, 63, 6, oakLeaves);
  center->flushDirtyHeightmaps();

  struct NoopGen final : ChunkGenerator {
    int minY() const noexcept override { return -64; }
    int height() const noexcept override { return 128; }
  };
  NoopGen gen;
  WorldGenRegion region(featStep, *center, grid, 1, 42LL);
  executeChunkGenerationStep(gen, region, *center, ChunkStatusId::Features, 42LL);

  std::vector<Pos> marked;
  for (std::size_t s = 0; s < center->postProcessing().size(); ++s) {
    const int secY = center->minSectionY() + static_cast<int>(s);
    for (std::int16_t packed : center->postProcessing()[s]) {
      marked.push_back(
          ProtoChunk::unpackOffsetCoordinates(packed, center->pos(), secY));
    }
  }
  auto countPos = [&](int x, int y, int z) {
    return std::count(marked.begin(), marked.end(), Pos{x, y, z});
  };
  assert(countPos(15, 20, 5) == 1); // east border dry leaves -> once
  assert(countPos(15, 21, 5) == 1); // east border water -> once
  assert(countPos(15, 22, 5) == 0); // stone is NOT marked
  assert(countPos(15, 23, 5) == 2); // waterlogged leaves -> leaf + fluid (twice)
  assert(countPos(8, 20, 5) == 0);  // interior leaves NOT marked
  assert(countPos(6, -1, 6) == 1);  // vertical border oldMinY - 1 lava
  assert(countPos(6, 63, 6) == 1);  // vertical border oldMaxY leaves
}

// -----------------------------------------------------------------------------
// S4A-P1-9: FixedBiomeSource::findBiomeHorizontal matches Java 26.1
// -----------------------------------------------------------------------------
void testFixedBiomeSourceSearch() {
  FixedBiomeSource fixed("minecraft:plains");
  const BiomeSource &base = fixed;
  ClimateSampler sampler{};

  // Disallowed predicate -> nullopt without consuming RNG.
  {
    LegacyRandomSource rng1(555LL);
    LegacyRandomSource rng2(555LL);
    auto none = base.findBiomeHorizontal(
        13, 65, -7, 32, 1, [](std::string_view) { return false; }, rng1, false,
        sampler);
    assert(!none.has_value());
    assert(rng1.nextLong() == rng2.nextLong());
  }

  // findClosest = true -> exact block origin (NOT quart-snapped), no RNG draws.
  {
    LegacyRandomSource rng1(555LL);
    LegacyRandomSource rng2(555LL);
    auto closest = base.findBiomeHorizontal(
        13, 65, -7, 32, 1, [](std::string_view b) { return b == "minecraft:plains"; },
        rng1, true, sampler);
    assert(closest.has_value());
    assert(closest->pos == (Pos{13, 65, -7}));
    assert(closest->biomeId == "minecraft:plains");
    assert(rng1.nextLong() == rng2.nextLong());
  }

  // findClosest = false -> two block-coordinate draws in [-r, +r] (both overloads).
  {
    LegacyRandomSource rng1(7777LL);
    LegacyRandomSource rng2(7777LL);
    const int expectedX = 13 - 16 + rng2.nextInt(33);
    const int expectedZ = -7 - 16 + rng2.nextInt(33);
    auto found = base.findBiomeHorizontal(
        13, 65, -7, 16, [](std::string_view b) { return b == "minecraft:plains"; },
        rng1, sampler);
    assert(found.has_value());
    assert(found->pos == (Pos{expectedX, 65, expectedZ}));
    assert(found->biomeId == "minecraft:plains");
    assert(rng1.nextLong() == rng2.nextLong());
  }
}

// -----------------------------------------------------------------------------
// S4A-P1-10: FindTopSurface scans with empty blender (no BlendDensity)
// -----------------------------------------------------------------------------
void testFindTopSurfaceEmptyBlender(const WorldgenRegistries &reg) {
  auto bdata = std::make_shared<BlendingData>(0, 8);
  for (int qz = 0; qz <= 4; ++qz) {
    bdata->setColumnHeight(4, qz, 64.0);
    std::vector<double> col(16, 10.0); // strongly positive old density at all heights
    bdata->setColumnDensities(4, qz, col);
  }
  auto blender = std::make_shared<Blender>();
  blender->addChunkData(-1, 0, bdata, /*includeDensity=*/true);

  // Unblended density is positive for y < 32 and negative for y > 32.
  // With old density +1.0 blended in, density at y = 56..64 becomes positive!
  DensityNodePtr unblendedGrad =
      density_functions::yClampedGradient(0, 64, 1.0, -1.0);
  DensityNodePtr blendedInput = density_functions::blendDensity(unblendedGrad);
  DensityNodePtr topSurf = density_functions::findTopSurface(
      blendedInput, density_functions::constant(64.0), 0, 8);

  // Sanity check: blendedInput WITH active blender at (0, 56, 0) IS positive.
  const double blendedAt56 = blendedInput->compute(
      DensityFunctionContext{0, 56, 0, nullptr, nullptr, blender.get()});
  assert(blendedAt56 > 0.0);

  // Direct FindTopSurface compute with active blender must ignore blender inside scan.
  const double directTop = topSurf->compute(
      DensityFunctionContext{0, 0, 0, nullptr, nullptr, blender.get()});
  assert(directTop == 24.0);

  // Wrapped inside NoiseChunk with active blender:
  // 1) preliminarySurfaceLevel ignores BlendDensity (returns 24, NOT 64);
  // 2) finalDensity STILL applies BlendDensity during NoiseChunk evaluation!
  NoiseGeneratorSettings settings =
      makeSyntheticNoiseSettings(0, 64, -100, false, false);
  settings.noiseRouter.preliminarySurfaceLevel = topSurf;
  settings.noiseRouter.finalDensity = blendedInput;

  RandomState rs = RandomState::create(settings, reg, 101LL);
  ProtoChunk proto(ChunkTicketPos{0, 0}, 0, 64);
  auto nc = NoiseChunk::forChunk(
      proto, rs, settings,
      NoiseBasedChunkGenerator::createFluidPicker(settings), {}, blender);

  assert(nc->preliminarySurfaceLevel(0, 0) == 24);

  nc->initializeForFirstCellX();
  nc->advanceCellX(0);
  nc->selectCellYZ(7, 0); // cellY = 7 -> y = 56..63
  nc->updateForY(56, 0.0);
  nc->updateForX(0, 0.0);
  nc->updateForZ(0, 0.0);
  assert(nc->getInterpolatedDensity() > 0.0);
  nc->stopInterpolation();
}

// -----------------------------------------------------------------------------
// S4A-P2-1: CheckerboardColumnBiomeSource scales 30..62 Java 32-bit shift semantics
// -----------------------------------------------------------------------------
void testCheckerboardScaleShiftSemantics() {
  const std::vector<std::string> palette{"minecraft:plains", "minecraft:desert",
                                         "minecraft:forest"};
  ClimateSampler sampler{};

  // scale = 30 -> bitShift = 32 -> Java int shift (32 & 31) == 0.
  {
    CheckerboardColumnBiomeSource cb30(palette, 30);
    auto check = [&](int qx, int qz, std::string_view expected) {
      assert(cb30.getNoiseBiome(qx, 0, qz, sampler) == expected);
      assert(cb30.getNoiseBiomeId(qx, 0, qz, sampler) ==
             internBiomeId(expected));
    };
    check(0, 0, "minecraft:plains");
    check(1, 0, "minecraft:desert");
    check(2, 0, "minecraft:forest");
    check(0, 1, "minecraft:desert");
    check(-1, 0, "minecraft:forest"); // floorMod(-1, 3) == 2
    check(-2, 0, "minecraft:desert"); // floorMod(-2, 3) == 1
    check(5, -2, "minecraft:plains"); // floorMod(3, 3) == 0
  }

  // scale = 31 -> bitShift = 33 -> Java int shift (33 & 31) == 1.
  {
    CheckerboardColumnBiomeSource cb31(palette, 31);
    auto check = [&](int qx, int qz, std::string_view expected) {
      assert(cb31.getNoiseBiome(qx, 0, qz, sampler) == expected);
      assert(cb31.getNoiseBiomeId(qx, 0, qz, sampler) ==
             internBiomeId(expected));
    };
    check(0, 0, "minecraft:plains");
    check(1, 0, "minecraft:plains");  // (1 >> 1) == 0
    check(2, 0, "minecraft:desert");  // (2 >> 1) == 1
    check(4, 0, "minecraft:forest");  // (4 >> 1) == 2
    check(-1, 0, "minecraft:forest"); // (-1 >> 1) == -1 -> floorMod(-1, 3) == 2
    check(-2, 0, "minecraft:forest"); // (-2 >> 1) == -1 -> floorMod(-1, 3) == 2
    check(-3, 0, "minecraft:desert"); // (-3 >> 1) == -2 -> floorMod(-2, 3) == 1
  }

  // scale = 62 -> bitShift = 64 -> Java int shift (64 & 31) == 0; scale 63 rejected.
  {
    CheckerboardColumnBiomeSource cb62(palette, 62);
    assert(cb62.getNoiseBiome(0, 0, 0, sampler) == "minecraft:plains");
    assert(cb62.getNoiseBiome(1, 0, 0, sampler) == "minecraft:desert");
    assert(cb62.getNoiseBiome(-1, 0, 0, sampler) == "minecraft:forest");
    assert(cb62.getNoiseBiomeId(1, 0, 0, sampler) ==
           internBiomeId("minecraft:desert"));

    bool threw = false;
    try {
      CheckerboardColumnBiomeSource invalid(palette, 63);
      (void)invalid;
    } catch (const std::invalid_argument &) {
      threw = true;
    }
    assert(threw);
  }
}

// -----------------------------------------------------------------------------
// S4A-P2-2: Single-value ranges still consume bounded random draws
// -----------------------------------------------------------------------------
void testSingleValueRangeConsumesRandomDraws() {
  const WorldGenerationContext wgCtx{-64, 384};

  auto checkWithRng = [&](auto makeRng) {
    // 1. worldgen_math::randomBetweenInclusive(rng, 7, 7) consumes nextInt(1).
    {
      auto rng = makeRng(12345LL);
      auto oracle = makeRng(12345LL);
      auto untouched = makeRng(12345LL);
      assert(worldgen_math::randomBetweenInclusive(rng, 7, 7) == 7);
      (void)oracle.nextInt(1);
      const std::int64_t nextVal = rng.nextLong();
      assert(nextVal == oracle.nextLong());
      assert(nextVal != untouched.nextLong());
    }

    // 2. UniformInt [5, 5] consumes 1 draw (nextInt(1)).
    {
      IntProvider p;
      p.kind = IntProviderKind::Uniform;
      p.minInclusive = 5;
      p.maxInclusive = 5;
      auto rng = makeRng(23456LL);
      auto oracle = makeRng(23456LL);
      assert(p.sample(rng) == 5);
      (void)oracle.nextInt(1);
      assert(rng.nextLong() == oracle.nextLong());
    }

    // 3. BiasedToBottomInt [5, 5] consumes 2 draws: nextInt(1) then nextInt(1).
    {
      IntProvider p;
      p.kind = IntProviderKind::BiasedToBottom;
      p.minInclusive = 5;
      p.maxInclusive = 5;
      auto rng = makeRng(34567LL);
      auto oracle = makeRng(34567LL);
      assert(p.sample(rng) == 5);
      const int inner = oracle.nextInt(1);
      (void)oracle.nextInt(inner + 1);
      assert(rng.nextLong() == oracle.nextLong());
    }

    // 4. UniformHeight [12, 12] consumes 1 draw (nextInt(1)).
    {
      HeightProvider hp = HeightProvider::uniform(
          VerticalAnchor::absolute(12), VerticalAnchor::absolute(12));
      auto rng = makeRng(45678LL);
      auto oracle = makeRng(45678LL);
      assert(hp.sample(rng, wgCtx) == 12);
      (void)oracle.nextInt(1);
      assert(rng.nextLong() == oracle.nextLong());
    }

    // 5. TrapezoidHeight [12, 12] consumes 1 draw; [10, 11] plateau=0 consumes 2 draws.
    {
      HeightProvider hpEq;
      hpEq.kind = HeightProviderKind::Trapezoid;
      hpEq.minInclusive = VerticalAnchor::absolute(12);
      hpEq.maxInclusive = VerticalAnchor::absolute(12);
      hpEq.plateau = 0;
      auto rng = makeRng(56789LL);
      auto oracle = makeRng(56789LL);
      assert(hpEq.sample(rng, wgCtx) == 12);
      (void)oracle.nextInt(1);
      assert(rng.nextLong() == oracle.nextLong());

      HeightProvider hpStep = hpEq;
      hpStep.minInclusive = VerticalAnchor::absolute(10);
      hpStep.maxInclusive = VerticalAnchor::absolute(11);
      auto rng2 = makeRng(67890LL);
      auto oracle2 = makeRng(67890LL);
      const int got = hpStep.sample(rng2, wgCtx);
      const int expected = 10 + oracle2.nextInt(2) + oracle2.nextInt(1);
      assert(got == expected);
      assert(rng2.nextLong() == oracle2.nextLong());
    }

    // 6. VeryBiasedToBottomHeight uses Mth.nextInt (short-circuits on lo >= hi).
    {
      HeightProvider hp;
      hp.kind = HeightProviderKind::VeryBiasedToBottom;
      hp.minInclusive = VerticalAnchor::absolute(10);
      hp.maxInclusive = VerticalAnchor::absolute(11);
      hp.inner = 1;
      auto rng = makeRng(78901LL);
      auto untouched = makeRng(78901LL);
      assert(hp.sample(rng, wgCtx) == 10);
      assert(rng.nextLong() == untouched.nextLong());
    }

    // 7. Inverted ranges (min > max) return min without drawing.
    {
      auto rng = makeRng(89012LL);
      auto untouched = makeRng(89012LL);
      assert(worldgen_math::randomBetweenInclusive(rng, 10, 5) == 10);
      IntProvider biased;
      biased.kind = IntProviderKind::BiasedToBottom;
      biased.minInclusive = 10;
      biased.maxInclusive = 5;
      assert(biased.sample(rng) == 10);
      HeightProvider uh = HeightProvider::uniform(
          VerticalAnchor::absolute(10), VerticalAnchor::absolute(5));
      assert(uh.sample(rng, wgCtx) == 10);
      assert(rng.nextLong() == untouched.nextLong());
    }
  };

  checkWithRng([](std::int64_t seed) { return LegacyRandomSource(seed); });
  checkWithRng([](std::int64_t seed) { return XoroshiroRandomSource(seed); });
}

// -----------------------------------------------------------------------------
// S4A-P2-3: Preserve cave_air and void_air in mixed sections on ProtoChunk reload
// -----------------------------------------------------------------------------
void testProtoChunkReloadPreservesCaveAndVoidAir() {
  ProtoChunk proto(ChunkTicketPos{0, 0}, -64, 384);
  proto.setPersistedStatus(ChunkStatusId::Carvers);

  // Set cave_air and void_air BEFORE setting any non-air block in section Y=0,
  // then add stone so the section is mixed (!hasOnlyAir()).
  proto.setBlockState(1, 4, 2, Blocks::CAVE_AIR.defaultState());
  proto.setBlockState(2, 4, 2, Blocks::VOID_AIR.defaultState());
  proto.setBlockState(0, 4, 2, Blocks::STONE.defaultState());
  proto.setBlockState(3, 4, 2, Blocks::AIR.defaultState());

  assert(proto.getBlockState(0, 4, 2).is(Blocks::STONE));
  assert(proto.getBlockState(1, 4, 2).is(Blocks::CAVE_AIR));
  assert(proto.getBlockState(2, 4, 2).is(Blocks::VOID_AIR));
  assert(proto.getBlockState(3, 4, 2).is(Blocks::AIR));

  const nbt::RootTag root = encodeProtoChunkToNbt(proto, 0);
  const std::vector<std::uint8_t> bytes = terrain::encodeChunkNbt(root);
  std::string err;
  auto reloaded = decodeProtoChunkNbt(bytes, -64, 384, err);
  assert(reloaded.has_value() && err.empty());

  assert(reloaded->getBlockState(0, 4, 2).is(Blocks::STONE));
  assert(reloaded->getBlockState(1, 4, 2).is(Blocks::CAVE_AIR));
  assert(reloaded->getBlockState(2, 4, 2).is(Blocks::VOID_AIR));
  assert(reloaded->getBlockState(3, 4, 2).is(Blocks::AIR));

  // Also verify uniform (bitsPerEntry == 0) cave_air section decode preserves cave_air.
  terrain::DecodedChunk dec;
  dec.status = terrain::DecodeStatus::Ok;
  dec.chunkX = 0;
  dec.chunkZ = 0;
  dec.statusName = "minecraft:carvers";
  dec.root.value = nbt::Tag::makeCompound();
  terrain::Section sec;
  sec.y = 1; // y = 16..31
  terrain::PackedBlockStates pbs;
  pbs.bitsPerEntry = 0;
  terrain::PaletteEntry pe;
  pe.name = "minecraft:cave_air";
  pe.state = Blocks::CAVE_AIR.defaultState();
  pe.supported = true;
  pbs.palette.push_back(std::move(pe));
  sec.blockStates = std::move(pbs);
  dec.sections.push_back(std::move(sec));

  std::string err2;
  auto uniformReloaded = decodeProtoChunkFromDecoded(dec, -64, 384, err2);
  assert(uniformReloaded.has_value() && err2.empty());
  const int secIdx = uniformReloaded->sectionIndex(16);
  assert(uniformReloaded->section(secIdx).getBlockState(0, 0, 0).is(
      Blocks::CAVE_AIR));

  // S4A-P2-3: ProtoChunk writer (`encodeProtoChunkToNbt`) must only shortcut
  // uniform ordinary `minecraft:air` sections, preserving all-`cave_air`,
  // all-`void_air`, and air-only mixed (`air` + `cave_air`) sections.
  {
    ProtoChunk airOnly(ChunkTicketPos{0, 0}, -64, 384);
    airOnly.setPersistedStatus(ChunkStatusId::Carvers);
    const int caveSecIdx = airOnly.sectionIndex(16);  // section Y = 1
    const int voidSecIdx = airOnly.sectionIndex(32);  // section Y = 2
    const int mixedSecIdx = airOnly.sectionIndex(48); // section Y = 3
    const int ordSecIdx = airOnly.sectionIndex(64);   // section Y = 4

    for (int ly = 0; ly < 16; ++ly) {
      for (int lz = 0; lz < 16; ++lz) {
        for (int lx = 0; lx < 16; ++lx) {
          airOnly.section(caveSecIdx)
              .setBlockState(lx, ly, lz, Blocks::CAVE_AIR.defaultState());
          airOnly.section(voidSecIdx)
              .setBlockState(lx, ly, lz, Blocks::VOID_AIR.defaultState());
        }
      }
    }
    airOnly.section(mixedSecIdx)
        .setBlockState(5, 6, 7, Blocks::CAVE_AIR.defaultState());

    assert(airOnly.section(caveSecIdx).hasOnlyAir());
    assert(airOnly.section(voidSecIdx).hasOnlyAir());
    assert(airOnly.section(mixedSecIdx).hasOnlyAir());
    assert(airOnly.section(ordSecIdx).hasOnlyAir());

    const nbt::RootTag encodedRoot = encodeProtoChunkToNbt(airOnly, 0);
    const nbt::Tag *sectionsList = encodedRoot.value.get("sections");
    assert(sectionsList != nullptr && sectionsList->isList());
    bool checkedCave = false, checkedVoid = false, checkedMixed = false,
         checkedOrd = false;
    for (const nbt::Tag &secTag : sectionsList->asList()) {
      const int sy = static_cast<int>(secTag.get("Y")->asNumber());
      const nbt::Tag *pal = secTag.get("block_states")->get("palette");
      assert(pal != nullptr && pal->isList() && !pal->asList().empty());
      if (sy == 1) {
        assert(pal->asList().size() == 1);
        assert(pal->asList()[0].get("Name")->asStringView() ==
               "minecraft:cave_air");
        checkedCave = true;
      } else if (sy == 2) {
        assert(pal->asList().size() == 1);
        assert(pal->asList()[0].get("Name")->asStringView() ==
               "minecraft:void_air");
        checkedVoid = true;
      } else if (sy == 3) {
        assert(pal->asList().size() == 2);
        checkedMixed = true;
      } else if (sy == 4) {
        assert(pal->asList().size() == 1);
        assert(pal->asList()[0].get("Name")->asStringView() == "minecraft:air");
        checkedOrd = true;
      }
    }
    assert(checkedCave && checkedVoid && checkedMixed && checkedOrd);

    const std::vector<std::uint8_t> encodedBytes =
        terrain::encodeChunkNbt(encodedRoot);
    std::string roundErr;
    auto roundTripped = decodeProtoChunkNbt(encodedBytes, -64, 384, roundErr);
    assert(roundTripped.has_value() && roundErr.empty());
    assert(roundTripped->section(caveSecIdx)
               .getBlockState(0, 0, 0)
               .is(Blocks::CAVE_AIR));
    assert(roundTripped->section(voidSecIdx)
               .getBlockState(15, 15, 15)
               .is(Blocks::VOID_AIR));
    assert(roundTripped->section(mixedSecIdx)
               .getBlockState(5, 6, 7)
               .is(Blocks::CAVE_AIR));
    assert(roundTripped->section(mixedSecIdx)
               .getBlockState(0, 0, 0)
               .is(Blocks::AIR));
    assert(roundTripped->section(ordSecIdx)
               .getBlockState(0, 0, 0)
               .is(Blocks::AIR));
  }
}

// -----------------------------------------------------------------------------
// Batch R2 (Track 4-A P1/P2 residuals):
//   - S4A-P1-1: StructureReferences & Beardifier read saved starts when
//     generateStructuresEnabled() == false (both Noise & Flat)
//   - S4A-P1-3: NoiseBasedChunkGenerator::getBaseColumn & setBaseColumnOverride
//   - Below-zero retrogen carver top margin == 0 (Y = -7..-1 not clipped)
//   - Carver reseeding preserves spare Gaussian (`WorldgenRandom::legacy`)
//   - BlendingData density keeps Java signed remainder for negative surface height
//   - Generator holder-set `#tag` for checkerboard biomes & superflat structure_overrides
//   - ProtoChunk retains carving mask across Features..Spawn, clears only at Full
// -----------------------------------------------------------------------------
void testBatchR2WorldgenFixes(const WorldgenRegistries &reg,
                              const std::filesystem::path &scratchRoot) {
  auto writeText = [](const std::filesystem::path &p, const std::string &txt) {
    std::filesystem::create_directories(p.parent_path());
    std::ofstream out(p, std::ios::binary);
    out << txt;
  };

  // 1. S4A-P1-1: StructureReferences & Beardifier still read existing saved
  //    starts when generateStructuresEnabled() == false (without synthesizing new starts).
  {
    const ChunkStep &refStep =
        ChunkPyramid::generationPyramid().getStepTo(ChunkStatusId::StructureReferences);
    const ChunkStep &noiseStep =
        ChunkPyramid::generationPyramid().getStepTo(ChunkStatusId::Noise);
    constexpr int kRadius = 8;
    constexpr int kStride = kRadius * 2 + 1;

    std::vector<std::unique_ptr<ProtoChunk>> chunks;
    std::vector<BaseChunk *> grid(static_cast<std::size_t>(kStride * kStride), nullptr);
    ProtoChunk *center = nullptr;
    for (int dz = -kRadius; dz <= kRadius; ++dz) {
      for (int dx = -kRadius; dx <= kRadius; ++dx) {
        auto c = std::make_unique<ProtoChunk>(ChunkTicketPos{dx, dz}, 0, 64,
                                              "minecraft:plains");
        c->setPersistedStatus(ChunkStatusId::StructureStarts);
        if (dx == 2 && dz == 0) {
          StructureStart savedStart;
          savedStart.structureId = "minecraft:desert_pyramid";
          savedStart.chunkPos = ChunkTicketPos{2, 0};
          savedStart.terrainAdjustment = TerrainAdjustment::BeardBox;
          StructurePiece p;
          p.kind = StructurePiece::Kind::SimpleBoxFill;
          p.position = Pos{6, 20, 6};
          p.boundingBox = BoundingBox{2, 20, 2, 10, 24, 10};
          p.fillBlock = Blocks::STONE.defaultState();
          savedStart.pieces.push_back(std::move(p));
          auto &sd = chunkStructureData(*c);
          sd.starts["minecraft:desert_pyramid"] = std::move(savedStart);
          sd.startsPopulated = true;
        }
        grid[static_cast<std::size_t>((dz + kRadius) * kStride + (dx + kRadius))] =
            c.get();
        if (dx == 0 && dz == 0)
          center = c.get();
        chunks.push_back(std::move(c));
      }
    }
    assert(center != nullptr);

    NoiseGeneratorSettings settings =
        makeSyntheticNoiseSettings(0, 64, -100, false, false);
    // Negative base density so only Beardifier (+0.49 at (6, 19, 6)) makes solid stone.
    settings.noiseRouter.finalDensity = density_functions::constant(-0.2);
    auto biomes = std::make_shared<FixedBiomeSource>("minecraft:plains");
    NoiseBasedChunkGenerator gen(reg, settings, biomes);
    gen.setGenerateStructuresEnabled(false);

    WorldGenRegion refRegion(refStep, *center, grid, kRadius, 123LL);
    executeChunkGenerationStep(gen, refRegion, *center,
                               ChunkStatusId::StructureReferences, 123LL);
    const ChunkStructureData *sd0 = findChunkStructureData(*center);
    assert(sd0 != nullptr && sd0->referencesPopulated);
    auto itRef = sd0->references.find("minecraft:desert_pyramid");
    assert(itRef != sd0->references.end() &&
           std::find(itRef->second.begin(), itRef->second.end(),
                     ChunkTicketPos{2, 0}) != itRef->second.end());

    // Beardifier must still adapt terrain to the saved start when structures disabled.
    WorldGenRegion noiseRegion(noiseStep, *center, grid, kRadius, 123LL);
    executeChunkGenerationStep(gen, noiseRegion, *center, ChunkStatusId::Noise,
                               123LL);
    assert(center->getBlockState(6, 19, 6).is(Blocks::STONE));
    assert(center->getBlockState(15, 50, 15).isAir());

    // FlatLevelSource::createReferences also collects existing saved starts when disabled.
    FlatLevelGeneratorSettings flatCfg;
    flatCfg.biomeId = "minecraft:plains";
    flatCfg.layersInfo = {FlatLayerInfo{1, "minecraft:bedrock", {}}};
    FlatLevelSource flatGen(flatCfg, 0, 64, &reg);
    flatGen.setGenerateStructuresEnabled(false);
    ProtoChunk flatCenter(ChunkTicketPos{0, 0}, 0, 64, "minecraft:plains");
    flatCenter.setPersistedStatus(ChunkStatusId::StructureStarts);
    std::vector<BaseChunk *> flatGrid = grid;
    flatGrid[static_cast<std::size_t>(kRadius * kStride + kRadius)] = &flatCenter;
    WorldGenRegion flatRefRegion(refStep, flatCenter, flatGrid, kRadius, 123LL);
    executeChunkGenerationStep(flatGen, flatRefRegion, flatCenter,
                               ChunkStatusId::StructureReferences, 123LL);
    const ChunkStructureData *flatSd = findChunkStructureData(flatCenter);
    assert(flatSd != nullptr && flatSd->referencesPopulated);
    auto itFlatRef = flatSd->references.find("minecraft:desert_pyramid");
    assert(itFlatRef != flatSd->references.end() &&
           std::find(itFlatRef->second.begin(), itFlatRef->second.end(),
                     ChunkTicketPos{2, 0}) != itFlatRef->second.end());
  }

  // 2. S4A-P1-3: NoiseBasedChunkGenerator::getBaseColumn & setBaseColumnOverride
  {
    NoiseGeneratorSettings settings =
        makeSyntheticNoiseSettings(-64, 128, -100, false, false);
    settings.noiseRouter.finalDensity =
        density_functions::yClampedGradient(-64, 64, 1.0, -1.0);
    auto biomes = std::make_shared<FixedBiomeSource>("minecraft:plains");
    NoiseBasedChunkGenerator gen(reg, settings, biomes, -64, 128);

    const std::vector<BlockState> noiseCol = gen.getBaseColumn(0, 0, 7LL);
    assert(noiseCol.size() == 128);
    assert(noiseCol[0].is(Blocks::STONE));
    assert(noiseCol[127].isAir());

    gen.setBaseColumnOverride([](int, int) {
      std::vector<BlockState> col(128, Blocks::AIR.defaultState());
      col[0] = Blocks::BEDROCK.defaultState();
      col[1] = Blocks::GRASS_BLOCK.defaultState();
      return col;
    });
    const std::vector<BlockState> flatCol = gen.getBaseColumn(5, -3, 7LL);
    assert(flatCol.size() == 128);
    assert(flatCol[0].is(Blocks::BEDROCK));
    assert(flatCol[1].is(Blocks::GRASS_BLOCK));
    assert(flatCol[2].isAir());

    gen.setBaseColumnOverride({});
    assert(gen.getBaseColumn(0, 0, 7LL)[0].is(Blocks::STONE));
  }

  // 3. Track 4-A P1: Carver top margin == 0 during below-zero retrogen
  //    & carver reseeding preserves spare Gaussian (`WorldgenRandom::legacy`).
  {
    TempDir tmp(scratchRoot, "r2_carver_retrogen_rng");
    writeText(tmp.path / "configured_carver" / "top_cave.json", R"json({
      "type": "minecraft:cave",
      "config": {
        "probability": 1.0,
        "y": { "type": "minecraft:uniform", "min_inclusive": { "absolute": -4 }, "max_inclusive": { "absolute": -2 } },
        "yScale": 1.0,
        "lava_level": { "above_bottom": 0 },
        "replaceable": "#minecraft:overworld_carver_replaceables",
        "horizontal_radius_multiplier": {
          "type": "minecraft:clamped_normal",
          "value": { "mean": 2.0, "deviation": 0.25, "min": 1.5, "max": 2.5 }
        },
        "vertical_radius_multiplier": 2.0,
        "floor_level": -1.0
      }
    })json");
    writeText(tmp.path / "biome" / "carve_test.json", R"json({
      "temperature": 0.8,
      "downfall": 0.4,
      "has_precipitation": true,
      "spawners": {},
      "spawn_costs": {},
      "carvers": ["minecraft:top_cave"],
      "features": []
    })json");

    WorldgenRegistries carverReg = WorldgenRegistries::loadFromDirectory(tmp.path);
    NoiseGeneratorSettings settings =
        makeSyntheticNoiseSettings(-64, 128, -100, false, false);
    settings.noiseRouter.finalDensity = density_functions::constant(1.0);
    auto biomes = std::make_shared<FixedBiomeSource>("minecraft:carve_test");
    NoiseBasedChunkGenerator gen(carverReg, settings, biomes, -64, 128);

    const ChunkStep &carveStep =
        ChunkPyramid::generationPyramid().getStepTo(ChunkStatusId::Carvers);
    ProtoChunk upgrading(ChunkTicketPos{0, 0}, -64, 128, "minecraft:carve_test");
    BelowZeroRetrogen bzr;
    bzr.targetStatus = ChunkStatusId::Full;
    upgrading.setBelowZeroRetrogen(bzr);
    upgrading.setPersistedStatus(ChunkStatusId::Surface);
    for (int lx = 0; lx < 16; ++lx) {
      for (int lz = 0; lz < 16; ++lz) {
        for (int y = -64; y < 32; ++y) {
          upgrading.setBlockState(lx, y, lz, Blocks::STONE.defaultState());
        }
      }
    }
    std::vector<BaseChunk *> grid(17 * 17, nullptr);
    grid[8 * 17 + 8] = &upgrading;
    WorldGenRegion region(carveStep, upgrading, grid, 8, 42LL);
    gen.applyCarvers(region, upgrading, 42LL);

    int carvedInTop7 = 0;
    int carvedAtOrAboveZero = 0;
    for (int lx = 0; lx < 16; ++lx) {
      for (int lz = 0; lz < 16; ++lz) {
        for (int y = -7; y <= -1; ++y) {
          if (!upgrading.getBlockState(lx, y, lz).is(Blocks::STONE))
            ++carvedInTop7;
        }
        for (int y = 0; y < 32; ++y) {
          if (!upgrading.getBlockState(lx, y, lz).is(Blocks::STONE))
            ++carvedAtOrAboveZero;
        }
      }
    }
    // Without the fix (top margin 7), Y = -7..-1 was completely clipped out.
    assert(carvedInTop7 > 0);
    // Above-zero legacy terrain must remain untouched during below-zero retrogen.
    assert(carvedAtOrAboveZero == 0);

    // Verify `WorldgenRandom::legacy(0)` preserves spare Gaussian across
    // `setLargeFeatureSeed`, unlike bare `LegacyRandomSource`.
    WorldgenRandom wg = WorldgenRandom::legacy(0);
    LegacyRandomSource refPair(0);
    LegacyRandomSource bare(0);
    const double g0Wg = wg.nextGaussian();
    const double g0Ref = refPair.nextGaussian();
    const double g0Bare = bare.nextGaussian();
    assert(g0Wg == g0Ref && g0Wg == g0Bare);
    const double expectedSpare = refPair.nextGaussian();
    worldgen_random::setLargeFeatureSeed(wg, 777LL, 3, -5);
    worldgen_random::setLargeFeatureSeed(bare, 777LL, 3, -5);
    assert(wg.nextGaussian() == expectedSpare);
    assert(bare.nextGaussian() != expectedSpare);
  }

  // 4. Track 4-A P1: BlendingData density keeps Java signed remainder for
  //    negative surface heights (`(height + 0.5) % 8.0`).
  {
    const ChunkStep &noiseStep =
        ChunkPyramid::generationPyramid().getStepTo(ChunkStatusId::Noise);
    auto oldChunk = std::make_unique<ProtoChunk>(ChunkTicketPos{-1, 0}, -64,
                                                 128, "minecraft:plains");
    oldChunk->setPersistedStatus(ChunkStatusId::Full);
    // Old chunk surface at y = -5 (negative height).
    for (int lx = 0; lx < 16; ++lx) {
      for (int lz = 0; lz < 16; ++lz) {
        for (int y = -64; y <= -5; ++y) {
          oldChunk->setBlockState(-16 + lx, y, lz, Blocks::STONE.defaultState());
        }
      }
    }
    auto rawBd = std::make_shared<BlendingData>(-4, 8);
    oldChunk->setBlendingDataRaw(std::move(rawBd));

    auto newChunk = std::make_unique<ProtoChunk>(ChunkTicketPos{0, 0}, -64, 128,
                                                 "minecraft:plains");
    newChunk->setPersistedStatus(ChunkStatusId::Biomes);

    constexpr int kRadius = 8;
    constexpr int kStride = kRadius * 2 + 1;
    std::vector<BaseChunk *> grid(static_cast<std::size_t>(kStride * kStride), nullptr);
    grid[static_cast<std::size_t>(kRadius * kStride + kRadius)] = newChunk.get();
    grid[static_cast<std::size_t>(kRadius * kStride + (kRadius - 1))] = oldChunk.get();

    NoiseGeneratorSettings settings =
        makeSyntheticNoiseSettings(-64, 128, -100, false, false);
    settings.noiseRouter.finalDensity =
        density_functions::blendDensity(density_functions::constant(-0.1));
    auto biomes = std::make_shared<FixedBiomeSource>("minecraft:plains");
    NoiseBasedChunkGenerator gen(reg, settings, biomes, -64, 128);
    WorldGenRegion region(noiseStep, *newChunk, grid, kRadius, 11LL);
    gen.fillFromNoise(region, *newChunk, 11LL);

    // At y = -5, Java `(-5 + 0.5) % 8.0 = -4.5` yields positive density (+11.11)
    // in the surface+1 cell (y = 0), producing STONE at the seam (0, 0, 0).
    // (Adding +8.0 to mod yielded -4.0 density -> AIR.)
    assert(newChunk->getBlockState(0, 0, 0).is(Blocks::STONE));
  }

  // 5. Track 4-A P1: Holder-set `#tag` resolution for checkerboard `biomes`
  //    and superflat `structure_overrides`.
  {
    const nbt::Tag cbTag = compoundTag({
        {"type", nbt::Tag::makeString("minecraft:checkerboard")},
        {"biomes", nbt::Tag::makeString("#is_forest")},
        {"scale", nbt::Tag::makeInt(0)},
    });
    const auto bsSpec = parseBiomeSourceCompound(cbTag);
    assert(bsSpec.has_value());
    assert(bsSpec->checkerboardBiomes.size() == 1);
    assert(bsSpec->checkerboardBiomes[0] == "#minecraft:is_forest");

    LevelStemGeneratorSpec genSpec;
    genSpec.type = "minecraft:noise";
    genSpec.noiseSettingsId = "minecraft:overworld";
    genSpec.biomeSource = *bsSpec;
    auto created = createChunkGenerator(&reg, "minecraft:overworld",
                                        overworldDimensionType(), genSpec, false);
    assert(created != nullptr);
    auto *noiseGen = dynamic_cast<NoiseBasedChunkGenerator *>(created.get());
    assert(noiseGen != nullptr);
    const auto *forestTag = reg.findBiomeTag("#minecraft:is_forest");
    assert(forestTag != nullptr && !forestTag->empty());
    ClimateSampler sampler{};
    for (int qx = 0; qx < 8; ++qx) {
      const std::string_view b =
          noiseGen->biomeSource().getNoiseBiome(qx << 2, 0, 0, sampler);
      assert(b != "#minecraft:is_forest");
      assert(std::find(forestTag->begin(), forestTag->end(), b) !=
             forestTag->end());
    }

    // Unknown biome tag in checkerboard must NOT be treated as a literal biome.
    LevelStemGeneratorSpec badSpec = genSpec;
    badSpec.biomeSource->checkerboardBiomes = {"#minecraft:nonexistent_tag"};
    assert(createChunkGenerator(&reg, "minecraft:overworld",
                                overworldDimensionType(), badSpec, false) ==
           nullptr);

    // Superflat `structure_overrides` with `#tag` holder set.
    TempDir tmp(scratchRoot, "r2_flat_struct_override_tag");
    writeText(tmp.path / "biome" / "plains.json", R"json({
      "temperature": 0.8, "downfall": 0.4, "has_precipitation": true,
      "spawners": {}, "spawn_costs": {}, "carvers": [], "features": []
    })json");
    writeText(tmp.path / "structure" / "test_treasure.json", R"json({
      "type": "minecraft:buried_treasure",
      "biomes": "minecraft:plains",
      "spawn_overrides": {},
      "step": "underground_structures"
    })json");
    writeText(tmp.path / "structure_set" / "test_treasures.json", R"json({
      "placement": {
        "type": "minecraft:random_spread",
        "frequency": 1.0,
        "salt": 123,
        "separation": 0,
        "spacing": 1
      },
      "structures": [
        { "structure": "minecraft:test_treasure", "weight": 1 }
      ]
    })json");
    writeText(tmp.path / "data" / "custom" / "tags" / "worldgen" /
                  "structure_set" / "flat_sets.json",
              R"json({ "values": ["minecraft:test_treasures"] })json");
    writeText(tmp.path / "noise_settings" / "overworld.json", R"json({
      "aquifers_enabled": false,
      "default_block": { "Name": "minecraft:stone" },
      "default_fluid": { "Name": "minecraft:water" },
      "disable_mob_generation": false,
      "legacy_random_source": false,
      "noise": { "height": 64, "min_y": 0, "size_horizontal": 1, "size_vertical": 2 },
      "noise_router": {
        "barrier": 0.0, "continents": 0.0, "depth": 0.0, "erosion": 0.0,
        "final_density": 0.0, "fluid_level_floodedness": 0.0,
        "fluid_level_spread": 0.0, "lava": 0.0, "preliminary_surface_level": 0.0,
        "ridges": 0.0, "temperature": 0.0, "vegetation": 0.0,
        "vein_gap": 0.0, "vein_ridged": 0.0, "vein_toggle": 0.0
      },
      "ore_veins_enabled": false,
      "sea_level": 0,
      "spawn_target": [],
      "surface_rule": { "type": "minecraft:sequence", "sequence": [] }
    })json");

    WorldgenRegistries flatReg = WorldgenRegistries::loadFromDirectory(tmp.path);
    auto makeFlatTag = [](const char *overrideStr) {
      return compoundTag({
          {"type", nbt::Tag::makeString("minecraft:flat")},
          {"settings",
           compoundTag({
               {"biome", nbt::Tag::makeString("minecraft:plains")},
               {"layers",
                nbt::Tag::makeList(
                    10,
                    {compoundTag({{"block", nbt::Tag::makeString("minecraft:stone")},
                                  {"height", nbt::Tag::makeInt(4)}})})},
               {"structure_overrides", nbt::Tag::makeString(overrideStr)},
           })},
      });
    };

    const auto flatSpecOpt = parseGeneratorCompound(makeFlatTag("#custom:flat_sets"));
    assert(flatSpecOpt.has_value() && flatSpecOpt->flatSettings.has_value());
    assert(flatSpecOpt->flatSettings->structureOverrides.has_value());
    assert((*flatSpecOpt->flatSettings->structureOverrides)[0] ==
           "#custom:flat_sets");

    auto flatWithTag = createChunkGenerator(&flatReg, "minecraft:overworld",
                                            overworldDimensionType(),
                                            *flatSpecOpt, true);
    assert(flatWithTag != nullptr);
    ProtoChunk flatChunk(ChunkTicketPos{0, 0}, 0, 64, "minecraft:plains");
    flatWithTag->createStructures(flatChunk, 42LL);
    const ChunkStructureData *tagSd = findChunkStructureData(flatChunk);
    assert(tagSd != nullptr &&
           tagSd->starts.contains("minecraft:test_treasure"));

    // Unresolved `#tag` in structure_overrides must yield zero structures.
    const auto missingSpecOpt =
        parseGeneratorCompound(makeFlatTag("#custom:no_such_set_tag"));
    assert(missingSpecOpt.has_value());
    auto flatMissing = createChunkGenerator(&flatReg, "minecraft:overworld",
                                            overworldDimensionType(),
                                            *missingSpecOpt, true);
    assert(flatMissing != nullptr);
    ProtoChunk flatEmptyChunk(ChunkTicketPos{0, 0}, 0, 64, "minecraft:plains");
    flatMissing->createStructures(flatEmptyChunk, 42LL);
    const ChunkStructureData *emptySd = findChunkStructureData(flatEmptyChunk);
    assert(emptySd == nullptr || emptySd->starts.empty());
  }

  // 6. Track 4-A P2: ProtoChunk retains carving mask through Features..Spawn
  //    and releases it only at Full promotion.
  {
    struct NoopGen final : ChunkGenerator {
      int minY() const noexcept override { return 0; }
      int height() const noexcept override { return 64; }
    };
    NoopGen gen;
    ProtoChunk proto(ChunkTicketPos{0, 0}, 0, 64, "minecraft:plains");
    proto.setPersistedStatus(ChunkStatusId::Carvers);
    proto.getOrCreateCarvingMask().set(3, 20, 5);
    std::vector<BaseChunk *> grid = {&proto};

    for (ChunkStatusId st :
         {ChunkStatusId::Features, ChunkStatusId::InitializeLight,
          ChunkStatusId::Light, ChunkStatusId::Spawn}) {
      const ChunkStep &step = ChunkPyramid::generationPyramid().getStepTo(st);
      const int r = step.directDependencies().getRadius();
      const int stride = r * 2 + 1;
      std::vector<BaseChunk *> stepGrid(static_cast<std::size_t>(stride * stride),
                                        nullptr);
      stepGrid[static_cast<std::size_t>(r * stride + r)] = &proto;
      WorldGenRegion region(step, proto, stepGrid, r, 1LL);
      executeChunkGenerationStep(gen, region, proto, st, 1LL);
      assert(proto.carvingMask() != nullptr);
      assert(proto.carvingMask()->get(3, 20, 5));
    }

    const ChunkStep &fullStep =
        ChunkPyramid::generationPyramid().getStepTo(ChunkStatusId::Full);
    WorldGenRegion fullRegion(fullStep, proto, grid, 0, 1LL);
    executeChunkGenerationStep(gen, fullRegion, proto, ChunkStatusId::Full, 1LL);
    assert(proto.carvingMask() == nullptr);
  }
}

void testS4RP1CarverRetrogenDepthAndStructureRace(const WorldgenRegistries &reg) {
  // S4R-P1-3: Carver retrogen must NOT inflate genDepth by +7 (which shifted
  // below_top anchors and added 7 canyon width-factor RNG draws). Instead,
  // keep exact genDepth and remove the 7-block top margin only in carveEllipsoid.
  {
    const auto *owSettings = reg.findNoiseSettings("minecraft:overworld");
    assert(owSettings != nullptr);
    RandomState rs = RandomState::create(*owSettings, reg, 424242LL);
    BiomeManager bm(BiomeManager::obfuscateSeed(424242LL));
    auto biomeReader = [](int, int, int) -> std::string_view {
      return "minecraft:plains";
    };

    ConfiguredCarver canyon;
    canyon.id = "test:retrogen_canyon";
    canyon.kind = CarverKind::Canyon;
    canyon.probability = 1.0f;
    // below_top(2) with exact genCtx {-64, 64} resolves to -64 + 64 - 1 - 2 = -3.
    // If genDepth had been inflated by +7 (to 71), it would resolve to +4 instead!
    canyon.y = HeightProvider::uniform(VerticalAnchor::belowTop(2),
                                       VerticalAnchor::belowTop(2));
    canyon.yScale = FloatProvider::constant(2.0f);
    canyon.lavaLevel = VerticalAnchor::aboveBottom(1);
    canyon.verticalRotation = FloatProvider::constant(0.0f);
    canyon.canyonShape.distanceFactor = FloatProvider::constant(0.5f);
    canyon.canyonShape.thickness = FloatProvider::constant(3.0f);
    canyon.canyonShape.widthSmoothness = 3;
    canyon.canyonShape.horizontalRadiusFactor = FloatProvider::constant(1.0f);
    canyon.canyonShape.verticalRadiusDefaultFactor = 1.0f;
    canyon.canyonShape.verticalRadiusCenterFactor = 0.0f;

    auto makeFilledChunk = [&](bool upgrading) {
      ProtoChunk c(ChunkTicketPos{0, 0}, -64, 384, "minecraft:plains");
      if (upgrading) {
        BelowZeroRetrogen bzr;
        bzr.targetStatus = ChunkStatusId::Full;
        c.setBelowZeroRetrogen(bzr);
      }
      for (int x = 0; x < 16; ++x)
        for (int z = 0; z < 16; ++z)
          for (int y = -64; y < 16; ++y)
            c.setBlockState(x, y, z, Blocks::STONE.defaultState());
      return c;
    };

    ProtoChunk upgradingChunk = makeFilledChunk(true);
    ProtoChunk freshChunk = makeFilledChunk(false);
    const WorldGenerationContext exactGenCtx{-64, 64};

    auto ncUp = NoiseChunk::forChunk(
        upgradingChunk, rs, *owSettings,
        NoiseBasedChunkGenerator::createFluidPicker(*owSettings));
    auto ncFresh = NoiseChunk::forChunk(
        freshChunk, rs, *owSettings,
        NoiseBasedChunkGenerator::createFluidPicker(*owSettings));
    CarvingMask maskUp(-64, 384);
    CarvingMask maskFresh(-64, 384);
    LegacyRandomSource rngUp(987654321LL);
    LegacyRandomSource rngFresh(987654321LL);

    assert(canyon.carve(exactGenCtx, *owSettings, rs, bm, biomeReader, reg,
                        upgradingChunk, *ncUp, rngUp, ncUp->aquifer(),
                        ChunkTicketPos{0, 0}, maskUp));
    assert(canyon.carve(exactGenCtx, *owSettings, rs, bm, biomeReader, reg,
                        freshChunk, *ncFresh, rngFresh, ncFresh->aquifer(),
                        ChunkTicketPos{0, 0}, maskFresh));

    // Upgrading chunk removes the 7-block top margin so Y in [-7, -1] is carved,
    // while never carving Y >= 0.
    bool upgradingCarvedTop7 = false;
    bool upgradingCarvedAboveZero = false;
    bool freshCarvedTop7 = false;
    for (int x = 0; x < 16; ++x) {
      for (int z = 0; z < 16; ++z) {
        for (int y = -7; y <= -1; ++y) {
          if (upgradingChunk.getBlockState(x, y, z).isAir())
            upgradingCarvedTop7 = true;
          if (freshChunk.getBlockState(x, y, z).isAir())
            freshCarvedTop7 = true;
        }
        for (int y = 0; y < 16; ++y) {
          if (upgradingChunk.getBlockState(x, y, z).isAir())
            upgradingCarvedAboveZero = true;
        }
      }
    }
    assert(upgradingCarvedTop7);
    assert(!upgradingCarvedAboveZero);
    assert(!freshCarvedTop7);

    // Both runs consumed the exact same outer RNG state (no +7 depth drift).
    assert(rngUp.nextLong() == rngFresh.nextLong());
  }

  // S4R-P1-4: Concurrent StructureStart::calculateBoundingBox / serialization
  // reads vs Features settled boundingBox updates must be race-free & atomic.
  {
    ChunkStructureData csd;
    StructureStart start;
    start.structureId = "minecraft:desert_pyramid";
    start.chunkPos = ChunkTicketPos{0, 0};
    StructurePiece piece;
    piece.kind = StructurePiece::Kind::ProceduralPiece;
    piece.proceduralType = ProceduralPieceType::DesertPyramid;
    const BoundingBox initialBox{0, 64, 0, 20, 78, 20};
    const BoundingBox settledBox{0, 71, 0, 20, 85, 20};
    piece.boundingBox = initialBox;
    start.pieces.push_back(std::move(piece));
    csd.starts.emplace(start.structureId, std::move(start));

    const StructureStart &canonicalStart = csd.starts.at("minecraft:desert_pyramid");
    const StructurePiece &canonicalPiece = canonicalStart.pieces.front();
    std::atomic<bool> stop{false};
    std::atomic<bool> sawTorn{false};

    std::thread writer([&] {
      for (int i = 0; i < 4000; ++i) {
        auto lock = canonicalPiece.lockMutableState();
        const bool settled = (i & 1) != 0;
        canonicalPiece.boundingBox = settled ? settledBox : initialBox;
        canonicalPiece.cachedHeightPosition = settled ? 71 : -1;
        canonicalPiece.hasCachedHeightPosition = settled;
      }
      stop.store(true, std::memory_order_release);
    });

    std::thread reader([&] {
      while (!stop.load(std::memory_order_acquire)) {
        const BoundingBox bb = canonicalStart.calculateBoundingBox();
        const bool isInit = (bb.minY == 64 && bb.maxY == 78);
        const bool isSettled = (bb.minY == 71 && bb.maxY == 85);
        if (!isInit && !isSettled)
          sawTorn.store(true, std::memory_order_relaxed);
        (void)canonicalPiece.isCloseToChunk(ChunkTicketPos{0, 0}, 12);
        const StructurePiece copy = canonicalPiece.lockedCopy();
        if (!(copy.boundingBox.minY == 64 && copy.boundingBox.maxY == 78) &&
            !(copy.boundingBox.minY == 71 && copy.boundingBox.maxY == 85)) {
          sawTorn.store(true, std::memory_order_relaxed);
        }
      }
      const nbt::Tag encoded = encodeChunkStructureDataTag(&csd);
      assert(encoded.isCompound() && encoded.contains("starts"));
    });

    writer.join();
    reader.join();
    assert(!sawTorn.load());
  }
}

} // namespace

int main(int argc, char **argv) {
  if (argc < 3) {
    std::cerr << "usage: batch1_worldgen_fixes_test <worldgen_assets_dir> <scratch_dir>\n";
    return 2;
  }
  const std::filesystem::path assetsDir(argv[1]);
  const std::filesystem::path scratchRoot(argv[2]);
  std::filesystem::create_directories(scratchRoot);

  const WorldgenRegistries reg = WorldgenRegistries::loadFromDirectory(assetsDir);

  testDimensionSeedEqualityAndRaidsSavedData(scratchRoot);
  testAquiferFluidPostprocessingPerVoxel(reg);
  testNoiseChunkCacheOnceAndPostDensityInterpolators(reg);
  testNoiseBasedChunkGeneratorHeightClamping(reg);
  testHighDimensionPoiAbove384();
  testBlendingDataTagRoundTrip();
  testBelowZeroRetrogenUpgrade(reg);
  testStandaloneLightStageComputesRealLighting();
  testSuperflatRingsAndDecoration(reg);
  testInlineNoiseSettingsCompound(reg);
  testShift3DDependsOnY(reg);
  testSchedulerSavedNeighborStructureStarts(reg);
  testSchedulerCarversAndSpawnDependencies();
  testSuperflatBaseHeightOverride(reg);
  testWorldGenerationContextHeightAnchors(reg);
  testBiomeCarverTagResolution(scratchRoot);
  testClampedNormalIntTruncation();
  testBlenderGenerateBorderTicks();
  testFixedBiomeSourceSearch();
  testFindTopSurfaceEmptyBlender(reg);
  testCheckerboardScaleShiftSemantics();
  testSingleValueRangeConsumesRandomDraws();
  testProtoChunkReloadPreservesCaveAndVoidAir();
  testBatchR2WorldgenFixes(reg, scratchRoot);
  testS4RP1CarverRetrogenDepthAndStructureRace(reg);

  std::cout << "batch1_worldgen_fixes_test passed\n";
  return 0;
}
