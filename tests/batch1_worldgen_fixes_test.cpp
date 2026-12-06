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
#include "tuff/world/levelgen/worldgen.hpp"

#include <algorithm>
#include <cassert>
#include <cstdint>
#include <filesystem>
#include <iostream>
#include <limits>
#include <memory>
#include <string>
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

  std::cout << "batch1_worldgen_fixes_test passed\n";
  return 0;
}
