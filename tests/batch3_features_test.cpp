#include "tuff/core/nbt.hpp"
#include "tuff/world/block/block.hpp"
#include "tuff/world/block/block_tags.hpp"
#include "tuff/world/block/entity/block_entity.hpp"
#include "tuff/world/block/entity/storage_entities.hpp"
#include "tuff/world/entity/decorative_entities.hpp"
#include "tuff/world/level/world.hpp"
#include "tuff/world/levelgen/worldgen.hpp"

#include <cassert>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <iostream>
#include <map>
#include <memory>
#include <string>
#include <tuple>
#include <vector>

namespace {

using namespace tuff;
using namespace tuff::worldgen;

struct RegionFixture {
  std::vector<std::shared_ptr<ProtoChunk>> chunks;
  std::vector<BaseChunk *> grid;
  std::unique_ptr<WorldGenRegion> region;

  RegionFixture(const NoiseBasedChunkGenerator &gen, std::int64_t seed,
                std::string defaultBiome = "minecraft:plains") {
    chunks.reserve(9);
    for (int dz = -1; dz <= 1; ++dz) {
      for (int dx = -1; dx <= 1; ++dx) {
        auto pc = std::make_unique<ProtoChunk>(
            ChunkTicketPos{dx, dz}, gen.minY(), gen.height(), defaultBiome);
        pc->primeHeightmaps(ChunkStatus::features().heightmapsAfter());
        pc->setPersistedStatus(ChunkStatusId::Carvers);
        chunks.push_back(std::shared_ptr<ProtoChunk>(std::move(pc)));
      }
    }
    grid.resize(9, nullptr);
    for (std::size_t i = 0; i < 9; ++i)
      grid[i] = chunks[i].get();
    const auto &step =
        ChunkPyramid::generationPyramid().getStepTo(ChunkStatusId::Features);
    region = std::make_unique<WorldGenRegion>(step, *chunks[4], grid, 1, seed);
  }

  ProtoChunk &center() { return *chunks[4]; }

  void fill(int minY, int maxY, const BlockState &state) {
    for (auto &pc : chunks) {
      for (int lx = 0; lx < 16; ++lx) {
        for (int lz = 0; lz < 16; ++lz) {
          for (int y = minY; y <= maxY; ++y)
            pc->setBlockState(lx, y, lz, state);
        }
      }
    }
  }

  void setWorld(int x, int y, int z, const BlockState &state) {
    const int cx = (x >> 4) + 1;
    const int cz = (z >> 4) + 1;
    if (cx >= 0 && cx < 3 && cz >= 0 && cz < 3) {
      chunks[static_cast<std::size_t>(cz * 3 + cx)]->setBlockState(
          x & 15, y, z & 15, state);
    }
  }
};

std::map<std::string, int> countBlocks(const BaseChunk &chunk) {
  std::map<std::string, int> counts;
  const int x0 = chunk.pos().x << 4;
  const int z0 = chunk.pos().z << 4;
  for (int y = chunk.minY(); y < chunk.maxY(); ++y) {
    for (int lx = 0; lx < 16; ++lx) {
      for (int lz = 0; lz < 16; ++lz) {
        ++counts[chunk.getBlockState(x0 + lx, y, z0 + lz).name()];
      }
    }
  }
  return counts;
}

void assertInlineNoUnsupported(const ConfiguredFeature &cf) {
  for (const auto &entry : cf.weightedFeatures) {
    if (entry.feature && entry.feature->inlineFeature) {
      assert(entry.feature->inlineFeature->kind !=
             ConfiguredFeature::Kind::Unsupported);
      assertInlineNoUnsupported(*entry.feature->inlineFeature);
    }
  }
  for (const auto &pf : cf.randomFeatures) {
    if (pf && pf->inlineFeature) {
      assert(pf->inlineFeature->kind != ConfiguredFeature::Kind::Unsupported);
      assertInlineNoUnsupported(*pf->inlineFeature);
    }
  }
}

} // namespace

int main(int argc, char **argv) {
  if (argc < 2) {
    std::cerr << "usage: batch3_features_test <assets/worldgen26_1>\n";
    return 2;
  }
  const std::filesystem::path worldgenDir(argv[1]);
  const WorldgenRegistries reg =
      WorldgenRegistries::loadFromDirectory(worldgenDir);
  const auto *owSettings = reg.findNoiseSettings("minecraft:overworld");
  const auto *neSettings = reg.findNoiseSettings("minecraft:nether");
  const auto *endSettings = reg.findNoiseSettings("minecraft:end");
  assert(owSettings && neSettings && endSettings);

  auto owBiomes = std::make_shared<MultiNoiseBiomeSource>(
      MultiNoiseBiomeSource::createOverworld());
  auto neBiomes = std::make_shared<MultiNoiseBiomeSource>(
      MultiNoiseBiomeSource::createNether());
  auto endBiomes = std::make_shared<TheEndBiomeSource>();

  NoiseBasedChunkGenerator owGen(reg, *owSettings, owBiomes);
  NoiseBasedChunkGenerator neGen(reg, *neSettings, neBiomes,
                                 tuff::netherDimensionType().minY,
                                 tuff::netherDimensionType().height);
  NoiseBasedChunkGenerator endGen(reg, *endSettings, endBiomes,
                                  tuff::endDimensionType().minY,
                                  tuff::endDimensionType().height);

  constexpr std::int64_t kSeed = 987654321LL;

  // 1. warm_ocean_vegetation (coral_tree, coral_claw, coral_mushroom) & pointed_dripstone parse without Unsupported
  {
    const ConfiguredFeature *warmOcean =
        reg.findConfiguredFeature("minecraft:warm_ocean_vegetation");
    assert(warmOcean != nullptr);
    assert(warmOcean->randomFeatures.size() == 3);
    assertInlineNoUnsupported(*warmOcean);
    assert(warmOcean->randomFeatures[0]->inlineFeature->kind ==
           ConfiguredFeature::Kind::CoralTree);
    assert(warmOcean->randomFeatures[1]->inlineFeature->kind ==
           ConfiguredFeature::Kind::CoralClaw);
    assert(warmOcean->randomFeatures[2]->inlineFeature->kind ==
           ConfiguredFeature::Kind::CoralMushroom);

    const ConfiguredFeature *pointedDrip =
        reg.findConfiguredFeature("minecraft:pointed_dripstone");
    assert(pointedDrip != nullptr);
    assert(pointedDrip->randomFeatures.size() == 2);
    assertInlineNoUnsupported(*pointedDrip);
    assert(pointedDrip->randomFeatures[0]->inlineFeature->kind ==
           ConfiguredFeature::Kind::PointedDripstone);
    assert(pointedDrip->randomFeatures[1]->inlineFeature->kind ==
           ConfiguredFeature::Kind::PointedDripstone);

    auto countCoralBlocks = [&](const BaseChunk &c) {
      int n = 0;
      for (const auto &[name, cnt] : countBlocks(c)) {
        const Block *b = findBlockByName(name);
        if (b && blockHasTag(*b, "minecraft:coral_blocks").value_or(false))
          n += cnt;
      }
      return n;
    };

    for (std::size_t idx = 0; idx < 3; ++idx) {
      RegionFixture fx(owGen, kSeed + static_cast<std::int64_t>(idx));
      fx.fill(40, 44, Blocks::SAND.defaultState());
      fx.fill(45, 62, Blocks::WATER.defaultState());
      XoroshiroRandomSource rng(kSeed + 100 + static_cast<std::int64_t>(idx));
      const ConfiguredFeature *coralCf =
          warmOcean->randomFeatures[idx]->inlineFeature.get();
      assert(coralCf->place(*fx.region, owGen, kSeed, rng, Pos{8, 46, 8}));
      assert(countCoralBlocks(fx.center()) > 0);
    }

    // Pointed dripstone (both ceiling stalactite and floor stalagmite via placed feature)
    {
      RegionFixture fx(owGen, kSeed + 10);
      fx.fill(40, 44, Blocks::STONE.defaultState());
      fx.fill(55, 60, Blocks::STONE.defaultState());
      XoroshiroRandomSource rng(kSeed + 200);
      assert(pointedDrip->place(*fx.region, owGen, kSeed, rng, Pos{8, 50, 8}));
      const auto counts = countBlocks(fx.center());
      assert(counts.count("minecraft:dripstone_block") &&
             counts.at("minecraft:dripstone_block") >= 1);
      assert(counts.count("minecraft:pointed_dripstone") &&
             counts.at("minecraft:pointed_dripstone") >= 1);
    }
  }

  // 2. EndSpikeFeature spawns EndCrystal entity via WorldGenRegion::addFreshEntity
  {
    ConfiguredFeature spikeCf;
    spikeCf.kind = ConfiguredFeature::Kind::EndSpike;
    spikeCf.crystalInvulnerable = true;
    spikeCf.crystalBeamTarget = Pos{0, 128, 0};
    spikeCf.endSpikes.push_back(
        ConfiguredFeature::EndSpikeDef{8, 8, 2, 76, true});

    RegionFixture fx(endGen, kSeed);
    XoroshiroRandomSource rng(kSeed + 300);
    assert(spikeCf.place(*fx.region, endGen, kSeed, rng, Pos{8, 0, 8}));
    assert(fx.center().getBlockState(8, 76, 8).is(Blocks::BEDROCK));
    assert(fx.center().getBlockState(8, 77, 8).is(Blocks::FIRE));
    assert(fx.center().entities().size() == 1);

    const nbt::Tag &cTag = fx.center().entities().front();
    assert(cTag.get("id")->asStringView() == "minecraft:end_crystal");
    const auto &posList = cTag.get("Pos")->asList();
    assert(std::abs(posList[0].asReal() - 8.5) < 1e-9);
    assert(std::abs(posList[1].asReal() - 77.0) < 1e-9);
    assert(std::abs(posList[2].asReal() - 8.5) < 1e-9);
    assert(cTag.get("Invulnerable")->asNumber() == 1);
    assert(cTag.get("beam_target")->asInts() ==
           std::vector<std::int32_t>({0, 128, 0}));

    World world(endGen.minY(), endGen.minY() + endGen.height());
    assert(world.installGeneratedProtoChunk(fx.chunks[4]));
    bool foundCrystal = false;
    for (const auto &ent : world.entities) {
      if (auto *ec = dynamic_cast<EndCrystal *>(ent.get())) {
        foundCrystal = true;
        assert(ec->isInvulnerable());
        assert(ec->getBeamTarget() == (Pos{0, 128, 0}));
        assert(std::abs(ec->position.x - 8.5) < 1e-9);
        assert(std::abs(ec->position.y - 77.0) < 1e-9);
        assert(std::abs(ec->position.z - 8.5) < 1e-9);
      }
    }
    assert(foundCrystal);
  }

  // 3. EndGatewayFeature writes exit_portal & ExactTeleport pending BE NBT
  {
    ConfiguredFeature gwCf;
    gwCf.kind = ConfiguredFeature::Kind::EndGateway;
    gwCf.endGateway.exact = true;
    gwCf.endGateway.exit = Pos{100, 64, -200};

    RegionFixture fx(endGen, kSeed);
    XoroshiroRandomSource rng(kSeed + 400);
    assert(gwCf.place(*fx.region, endGen, kSeed, rng, Pos{8, 70, 8}));
    assert(fx.center().getBlockState(8, 70, 8).is(Blocks::END_GATEWAY));

    bool foundPending = false;
    for (const nbt::Tag &beTag : fx.center().pendingBlockEntities()) {
      if (beTag.get("id") &&
          beTag.get("id")->asStringView() == "minecraft:end_gateway") {
        foundPending = true;
        assert(beTag.get("exit_portal")->asInts() ==
               std::vector<std::int32_t>({100, 64, -200}));
        assert(beTag.get("ExactTeleport")->asNumber() == 1);
      }
    }
    assert(foundPending);

    World world(endGen.minY(), endGen.minY() + endGen.height());
    assert(world.installGeneratedProtoChunk(fx.chunks[4]));
    auto be = world.getBlockEntity<EndGatewayBlockEntity>(Pos{8, 70, 8});
    assert(be != nullptr);
    assert(be->exitPortal == (Pos{100, 64, -200}));
    assert(be->exactTeleport);
  }

  // 4. ScatteredOreFeature honors discardChanceOnAirExposure = 1.0f
  {
    const ConfiguredFeature *debris =
        reg.findConfiguredFeature("minecraft:ore_ancient_debris_large");
    assert(debris != nullptr);
    assert(debris->kind == ConfiguredFeature::Kind::ScatteredOre);
    assert(debris->discardChanceOnAirExposure == 1.0f);

    // 4a. When embedded in netherrack surrounded by air (checkerboard), every netherrack block is air-exposed
    {
      RegionFixture fx(neGen, kSeed);
      for (int y = 8; y <= 24; ++y) {
        for (int lx = 0; lx < 16; ++lx) {
          for (int lz = 0; lz < 16; ++lz) {
            if (((lx + y + lz) & 1) == 0)
              fx.center().setBlockState(lx, y, lz,
                                        Blocks::NETHERRACK.defaultState());
          }
        }
      }
      XoroshiroRandomSource rng(kSeed + 500);
      assert(debris->place(*fx.region, neGen, kSeed, rng, Pos{8, 16, 8}));
      const auto counts = countBlocks(fx.center());
      assert(counts.count("minecraft:ancient_debris") == 0);
    }

    // 4b. When buried in solid netherrack, ancient_debris places cleanly
    {
      RegionFixture fx(neGen, kSeed);
      fx.fill(4, 28, Blocks::NETHERRACK.defaultState());
      XoroshiroRandomSource rng(kSeed + 501);
      assert(debris->place(*fx.region, neGen, kSeed, rng, Pos{8, 16, 8}));
      const auto counts = countBlocks(fx.center());
      assert(counts.count("minecraft:ancient_debris") &&
             counts.at("minecraft:ancient_debris") > 0);
    }
  }

  // 5. BlockPredicate::HasSturdyFace ("down"), Solid (isSolid), Unobstructed, and ceiling VegetationPatch
  {
    RegionFixture fx(owGen, kSeed);
    // Top slab has sturdy UP face, non-sturdy DOWN face; bottom slab has sturdy DOWN face, non-sturdy UP face
    fx.setWorld(8, 65, 8, Blocks::STONE_SLAB.defaultState().with("type", "top"));
    fx.setWorld(8, 66, 8, Blocks::STONE_SLAB.defaultState().with("type", "bottom"));
    fx.setWorld(8, 67, 8, Blocks::ICE.defaultState());
    fx.setWorld(8, 68, 8, Blocks::SHORT_GRASS.defaultState());

    BlockPredicate downPred;
    downPred.kind = BlockPredicate::Kind::HasSturdyFace;
    downPred.direction = Direction::Down;
    assert(!downPred.test(*fx.region, Pos{8, 65, 8}));
    assert(downPred.test(*fx.region, Pos{8, 66, 8}));

    BlockPredicate upPred;
    upPred.kind = BlockPredicate::Kind::HasSturdyFace;
    upPred.direction = Direction::Up;
    assert(upPred.test(*fx.region, Pos{8, 65, 8}));
    assert(!upPred.test(*fx.region, Pos{8, 66, 8}));

    BlockPredicate solidPred;
    solidPred.kind = BlockPredicate::Kind::Solid;
    assert(solidPred.test(*fx.region, Pos{8, 67, 8}));  // ice: solid=true, conductor=false
    assert(!solidPred.test(*fx.region, Pos{8, 68, 8})); // short_grass: solid=false

    BlockPredicate unobPred;
    unobPred.kind = BlockPredicate::Kind::Unobstructed;
    assert(unobPred.test(*fx.region, Pos{8, 67, 8}));
  }

  // 6. SimpleBlockFeature: ceiling spore_blossom, closed_eyeblossom scheduleTick, pale_moss_vegetation, waterlogged small_dripleaf
  {
    // 6a. spore_blossom
    const ConfiguredFeature *sporeCf =
        reg.findConfiguredFeature("minecraft:spore_blossom");
    assert(sporeCf != nullptr);
    {
      RegionFixture fx(owGen, kSeed);
      fx.setWorld(8, 63, 8, Blocks::STONE.defaultState()); // floor only, air above -> must FAIL
      XoroshiroRandomSource rng(kSeed + 600);
      assert(!sporeCf->place(*fx.region, owGen, kSeed, rng, Pos{8, 64, 8}));
      assert(fx.center().getBlockState(8, 64, 8).isAir());

      fx.setWorld(8, 63, 8, Blocks::AIR.defaultState());
      fx.setWorld(8, 65, 8, Blocks::STONE.defaultState()); // ceiling only -> must SUCCEED
      assert(sporeCf->place(*fx.region, owGen, kSeed, rng, Pos{8, 64, 8}));
      assert(fx.center().getBlockState(8, 64, 8).is(Blocks::SPORE_BLOSSOM));
    }

    // 6b. closed_eyeblossom scheduleTick
    const ConfiguredFeature *eyeCf =
        reg.findConfiguredFeature("minecraft:flower_pale_garden");
    assert(eyeCf != nullptr);
    assert(eyeCf->scheduleTick);
    {
      RegionFixture fx(owGen, kSeed);
      fx.setWorld(8, 63, 8, Blocks::GRASS_BLOCK.defaultState());
      XoroshiroRandomSource rng(kSeed + 601);
      assert(eyeCf->place(*fx.region, owGen, kSeed, rng, Pos{8, 64, 8}));
      assert(fx.center().getBlockState(8, 64, 8).is(Blocks::CLOSED_EYEBLOSSOM));
      assert(fx.center().blockTicks().size() == 1);
      const auto &tk = fx.center().blockTicks().front();
      assert(tk.id == "minecraft:closed_eyeblossom");
      assert(tk.x == 8 && tk.y == 64 && tk.z == 8 && tk.delay == 1);
    }

    // 6c. pale_moss_vegetation (MossyCarpetBlock::placeAt)
    const ConfiguredFeature *mossVeg =
        reg.findConfiguredFeature("minecraft:pale_moss_vegetation");
    assert(mossVeg != nullptr);
    {
      bool placedCarpet = false;
      for (int attempt = 0; attempt < 32 && !placedCarpet; ++attempt) {
        RegionFixture fx(owGen, kSeed);
        fx.setWorld(8, 63, 8, Blocks::PALE_MOSS_BLOCK.defaultState());
        fx.setWorld(9, 64, 8, Blocks::PALE_OAK_LOG.defaultState());
        XoroshiroRandomSource rng(kSeed + 700 + attempt);
        assert(mossVeg->place(*fx.region, owGen, kSeed, rng, Pos{8, 64, 8}));
        const BlockState st = fx.center().getBlockState(8, 64, 8);
        if (st.is(Blocks::PALE_MOSS_CARPET)) {
          placedCarpet = true;
          assert(st.getView("bottom") == "true");
          assert(st.getView("east") == "low" || st.getView("east") == "tall");
        }
      }
      assert(placedCarpet);
    }

    // 6d. waterlogged small_dripleaf
    const ConfiguredFeature *dripleafCf =
        reg.findConfiguredFeature("minecraft:dripleaf");
    assert(dripleafCf != nullptr);
    assert(!dripleafCf->randomFeatures.empty());
    const ConfiguredFeature *smallDripleafCf =
        dripleafCf->randomFeatures[0]->inlineFeature.get();
    assert(smallDripleafCf != nullptr);
    {
      RegionFixture fx(owGen, kSeed);
      fx.setWorld(8, 62, 8, Blocks::CLAY.defaultState());
      fx.setWorld(8, 63, 8, Blocks::WATER.defaultState());
      XoroshiroRandomSource rng(kSeed + 800);
      assert(smallDripleafCf->place(*fx.region, owGen, kSeed, rng, Pos{8, 63, 8}));
      const BlockState lower = fx.center().getBlockState(8, 63, 8);
      const BlockState upper = fx.center().getBlockState(8, 64, 8);
      assert(lower.is(Blocks::SMALL_DRIPLEAF));
      assert(lower.getView("half") == "lower");
      assert(lower.getView("waterlogged") == "true");
      assert(upper.is(Blocks::SMALL_DRIPLEAF));
      assert(upper.getView("half") == "upper");
      assert(upper.getView("waterlogged") == "false");
    }
  }

  // 7. ConfiguredFeature::place guards origin with ensureCanWrite
  {
    RegionFixture fx(owGen, kSeed);
    const ConfiguredFeature *sporeCf =
        reg.findConfiguredFeature("minecraft:spore_blossom");
    assert(sporeCf != nullptr);
    XoroshiroRandomSource rng(kSeed + 900);
    // Out-of-bounds write chunk (writeRadius = 1 -> chunk x=2 is outside [-1, 1])
    assert(!sporeCf->place(*fx.region, owGen, kSeed, rng, Pos{32, 64, 8}));
  }

  // 8. SnowAndFreezeFeature respects LightLayer.BLOCK < 10 and 3D biome
  {
    const ConfiguredFeature *freezeCf =
        reg.findConfiguredFeature("minecraft:freeze_top_layer");
    assert(freezeCf != nullptr);
    RegionFixture fx(owGen, kSeed, "minecraft:snowy_plains");
    fx.fill(60, 62, Blocks::STONE.defaultState());
    fx.fill(63, 63, Blocks::WATER.defaultState());

    auto setBlockLightNibble = [](ProtoChunk &chunk, int x, int y, int z,
                                  std::uint8_t val) {
      const int secIdx = (y >> 4) - chunk.minSectionY();
      auto &sec = chunk.section(secIdx);
      if (!sec.blockLight.has_value())
        sec.blockLight.emplace().fill(0);
      const std::size_t idx = lightIndex(x & 15, y & 15, z & 15);
      std::uint8_t &byte = (*sec.blockLight)[idx >> 1];
      if ((idx & 1u) == 0u)
        byte = static_cast<std::uint8_t>((byte & 0xF0u) | (val & 0x0Fu));
      else
        byte = static_cast<std::uint8_t>((byte & 0x0Fu) | ((val & 0x0Fu) << 4u));
    };
    // Set block light >= 10 at (8, 63, 8) and (8, 64, 8)
    setBlockLightNibble(fx.center(), 8, 63, 8, 12);
    setBlockLightNibble(fx.center(), 8, 64, 8, 12);
    fx.center().setLightCorrect(true);

    XoroshiroRandomSource rng(kSeed + 1000);
    assert(freezeCf->place(*fx.region, owGen, kSeed, rng, Pos{0, 0, 0}));
    // Lit water at (8, 63, 8) must remain water; unlit water at (4, 63, 4) freezes to ice
    assert(fx.center().getBlockState(8, 63, 8).is(Blocks::WATER));
    assert(fx.center().getBlockState(4, 63, 4).is(Blocks::ICE));
  }

  // 9. HugeFungusFeature planted=true destroys replaceable non-air blocks above solid support
  {
    const ConfiguredFeature *fungusCf =
        reg.findConfiguredFeature("minecraft:crimson_fungus_planted");
    assert(fungusCf != nullptr);
    assert(fungusCf->hugeFungus.planted);
    RegionFixture fx(neGen, kSeed);
    fx.fill(35, 39, Blocks::NETHERRACK.defaultState());
    fx.setWorld(8, 39, 8, Blocks::CRIMSON_NYLIUM.defaultState());
    fx.setWorld(8, 40, 8, Blocks::CRIMSON_FUNGUS.defaultState());
    XoroshiroRandomSource rng(kSeed + 1100);
    assert(fungusCf->place(*fx.region, neGen, kSeed, rng, Pos{8, 40, 8}));
    assert(fx.center().getBlockState(8, 40, 8).is(Blocks::CRIMSON_STEM));
  }

  // 10. [S4B-P1-1] SpringFeature schedules a 0-delay fluid tick for water & lava springs
  {
    const ConfiguredFeature *waterSpring =
        reg.findConfiguredFeature("minecraft:spring_water");
    const ConfiguredFeature *lavaSpring =
        reg.findConfiguredFeature("minecraft:spring_lava_overworld");
    assert(waterSpring != nullptr && lavaSpring != nullptr);

    RegionFixture fx(owGen, kSeed);
    auto prepSpring = [&](Pos p) {
      fx.setWorld(p.x, p.y, p.z, Blocks::AIR.defaultState());
      fx.setWorld(p.x, p.y + 1, p.z, Blocks::STONE.defaultState());
      fx.setWorld(p.x, p.y - 1, p.z, Blocks::STONE.defaultState());
      fx.setWorld(p.x - 1, p.y, p.z, Blocks::STONE.defaultState());
      fx.setWorld(p.x + 1, p.y, p.z, Blocks::STONE.defaultState());
      fx.setWorld(p.x, p.y, p.z - 1, Blocks::STONE.defaultState());
      fx.setWorld(p.x, p.y, p.z + 1, Blocks::AIR.defaultState());
    };
    const Pos waterPos{8, 64, 8};
    const Pos lavaPos{4, 64, 4};
    prepSpring(waterPos);
    prepSpring(lavaPos);

    XoroshiroRandomSource rng(kSeed + 1200);
    assert(waterSpring->place(*fx.region, owGen, kSeed, rng, waterPos));
    assert(lavaSpring->place(*fx.region, owGen, kSeed, rng, lavaPos));
    assert(fx.center().getBlockState(waterPos.x, waterPos.y, waterPos.z)
               .is(Blocks::WATER));
    assert(fx.center().getBlockState(lavaPos.x, lavaPos.y, lavaPos.z)
               .is(Blocks::LAVA));

    bool foundWaterTick = false;
    bool foundLavaTick = false;
    for (const auto &tick : fx.center().fluidTicks()) {
      if (tick.id == "minecraft:water" && tick.x == waterPos.x &&
          tick.y == waterPos.y && tick.z == waterPos.z && tick.delay == 0) {
        foundWaterTick = true;
      }
      if (tick.id == "minecraft:lava" && tick.x == lavaPos.x &&
          tick.y == lavaPos.y && tick.z == lavaPos.z && tick.delay == 0) {
        foundLavaTick = true;
      }
    }
    assert(foundWaterTick);
    assert(foundLavaTick);
  }

  // 11. [S4B-P1-2] BlockPile matches Java 26.1 BlockPos.betweenClosed (z -> y -> x) order
  {
    const ConfiguredFeature *melonPile =
        reg.findConfiguredFeature("minecraft:pile_melon");
    assert(melonPile != nullptr);
    RegionFixture fx(owGen, kSeed);
    fx.fill(60, 63, Blocks::STONE.defaultState());
    const Pos origin{8, 64, 8};
    const std::int64_t pileSeed = kSeed + 1300;
    XoroshiroRandomSource rng(pileSeed);
    assert(melonPile->place(*fx.region, owGen, kSeed, rng, origin));

    // Exact Java 26.1 BlockPileFeature + BlockPos.betweenClosed oracle
    XoroshiroRandomSource oracleRng(pileSeed);
    const int xr = 2 + oracleRng.nextInt(2);
    const int zr = 2 + oracleRng.nextInt(2);
    std::map<std::tuple<int, int, int>, bool> expectedPlaced;
    for (int z = -zr; z <= zr; ++z) {
      for (int y = 0; y <= 1; ++y) {
        for (int x = -xr; x <= xr; ++x) {
          const float r1 = oracleRng.nextFloat();
          const float r2 = oracleRng.nextFloat();
          bool placeHere =
              static_cast<float>(x * x + z * z) <= r1 * 10.0f - r2 * 6.0f;
          if (!placeHere)
            placeHere = (static_cast<double>(oracleRng.nextFloat()) < 0.031);
          if (placeHere) {
            const bool belowSolid =
                (y == 0) || expectedPlaced[{origin.x + x, origin.y, origin.z + z}];
            if (belowSolid) {
              expectedPlaced[{origin.x + x, origin.y + y, origin.z + z}] = true;
            }
          }
        }
      }
    }
    int totalMelons = 0;
    for (int z = -4; z <= 4; ++z) {
      for (int y = 0; y <= 1; ++y) {
        for (int x = -4; x <= 4; ++x) {
          const Pos p{origin.x + x, origin.y + y, origin.z + z};
          const bool got =
              fx.center().getBlockState(p.x, p.y, p.z).is(Blocks::MELON);
          const bool exp = expectedPlaced[{p.x, p.y, p.z}];
          assert(got == exp);
          if (got)
            ++totalMelons;
        }
      }
    }
    assert(totalMelons > 0);
  }

  // 12. [S4B-P1-3] Tree decorators iterate same-Y positions in Java HashSet<BlockPos> order
  {
    ConfiguredFeature treeCf;
    treeCf.kind = ConfiguredFeature::Kind::Tree;
    auto &tc = treeCf.tree;
    tc.trunkPlacer = TrunkPlacerKind::Straight;
    tc.baseHeight = 4;
    tc.heightRandA = 0;
    tc.heightRandB = 0;
    tc.foliagePlacer = FoliagePlacerKind::Blob;
    tc.foliageRadius = IntProvider::constant(3);
    tc.foliageOffset = IntProvider::constant(0);
    tc.foliageHeight = 0;
    tc.trunkProvider.kind = BlockStateProvider::Kind::Simple;
    tc.trunkProvider.simpleState = Blocks::OAK_LOG.defaultState();
    tc.foliageProvider.kind = BlockStateProvider::Kind::Simple;
    tc.foliageProvider.simpleState = Blocks::OAK_LEAVES.defaultState();
    tc.dirtProvider.kind = BlockStateProvider::Kind::Simple;
    tc.dirtProvider.simpleState = Blocks::DIRT.defaultState();
    ConfiguredFeature::TreeDecoratorConfig vineDec;
    vineDec.kind = ConfiguredFeature::TreeDecoratorConfig::Kind::LeaveVine;
    vineDec.probability = 0.5f;
    tc.decorators.push_back(vineDec);

    RegionFixture fx(owGen, kSeed);
    fx.fill(60, 63, Blocks::DIRT.defaultState());
    const Pos origin{8, 64, 8};
    const std::int64_t treeSeed = kSeed + 1400;
    XoroshiroRandomSource rng(treeSeed);
    assert(treeCf.place(*fx.region, owGen, kSeed, rng, origin));

    // Exact Java 26.1 HashSet<BlockPos> + LeaveVineDecorator oracle
    XoroshiroRandomSource oRng(treeSeed);
    (void)oRng.nextInt(1); // heightRandA
    (void)oRng.nextInt(1); // heightRandB
    struct JEntry {
      Pos p;
      std::uint32_t h;
    };
    std::vector<std::vector<JEntry>> buckets(16);
    std::size_t sz = 0;
    std::size_t thresh = 12;
    auto jInsert = [&](Pos p) {
      std::uint32_t h = (static_cast<std::uint32_t>(p.y) +
                         static_cast<std::uint32_t>(p.z) * 31u) *
                            31u +
                        static_cast<std::uint32_t>(p.x);
      h ^= (h >> 16);
      buckets[h & (buckets.size() - 1u)].push_back({p, h});
      if (++sz > thresh) {
        const std::size_t oldCap = buckets.size();
        const std::size_t newCap = oldCap << 1;
        thresh = newCap - (newCap >> 2);
        std::vector<std::vector<JEntry>> next(newCap);
        for (std::size_t j = 0; j < oldCap; ++j) {
          for (const auto &e : buckets[j]) {
            next[(e.h & static_cast<std::uint32_t>(oldCap)) == 0u ? j
                                                                  : j + oldCap]
                .push_back(e);
          }
        }
        buckets = std::move(next);
      }
    };
    const int leafY = origin.y + 4;
    std::map<std::tuple<int, int, int>, bool> isLeafOrVine;
    for (int dx = -2; dx <= 2; ++dx) {
      for (int dz = -2; dz <= 2; ++dz) {
        if (std::abs(dx) == 2 && std::abs(dz) == 2) {
          (void)oRng.nextInt(2);
          continue;
        }
        const Pos lp{origin.x + dx, leafY, origin.z + dz};
        jInsert(lp);
        isLeafOrVine[{lp.x, lp.y, lp.z}] = true;
      }
    }
    std::map<std::tuple<int, int, int>, bool> expectedVines;
    for (const auto &bin : buckets) {
      for (const auto &e : bin) {
        const Pos p = e.p;
        for (Direction d : {Direction::West, Direction::East, Direction::North,
                            Direction::South}) {
          if (oRng.nextFloat() < 0.5f) {
            const Pos nb = p.relative(d);
            if (!isLeafOrVine[{nb.x, nb.y, nb.z}]) {
              expectedVines[{nb.x, nb.y, nb.z}] = true;
              isLeafOrVine[{nb.x, nb.y, nb.z}] = true;
            }
          }
        }
      }
    }
    int matchedVines = 0;
    for (int dx = -3; dx <= 3; ++dx) {
      for (int dz = -3; dz <= 3; ++dz) {
        const Pos p{origin.x + dx, leafY, origin.z + dz};
        const bool gotVine =
            fx.center().getBlockState(p.x, p.y, p.z).is(Blocks::VINE);
        const bool expVine = expectedVines[{p.x, p.y, p.z}];
        assert(gotVine == expVine);
        if (gotVine)
          ++matchedVines;
      }
    }
    assert(matchedVines > 0);
  }

  // 13. [S4B-P1-4] Fallen logs use faceSturdy(Up, Full) (reject farmland/leaves, accept glass/top-slab)
  {
    const ConfiguredFeature *fallenOak =
        reg.findConfiguredFeature("minecraft:fallen_oak_tree");
    assert(fallenOak != nullptr);

    auto countFallenLogs = [&](const BlockState &floorBlock) -> int {
      RegionFixture fx(owGen, kSeed);
      fx.fill(57, 63, floorBlock);
      fx.setWorld(8, 63, 8, Blocks::GRASS_BLOCK.defaultState());
      XoroshiroRandomSource rng(kSeed + 1500);
      assert(fallenOak->place(*fx.region, owGen, kSeed, rng, Pos{8, 64, 8}));
      int horizontalLogs = 0;
      for (int x = 0; x < 16; ++x) {
        for (int z = 0; z < 16; ++z) {
          for (int y = 60; y <= 66; ++y) {
            if (x == 8 && y == 64 && z == 8)
              continue; // stump
            if (fx.center().getBlockState(x, y, z).is(Blocks::OAK_LOG))
              ++horizontalLogs;
          }
        }
      }
      return horizontalLogs;
    };

    // Farmland (15px tall) and oak_leaves (empty support shape) must NOT support fallen logs
    assert(countFallenLogs(Blocks::FARMLAND.defaultState()) == 0);
    assert(countFallenLogs(Blocks::OAK_LEAVES.defaultState()) == 0);
    // Glass (full cube, non-conductor) and top stone slab (full top face) MUST support fallen logs
    assert(countFallenLogs(Blocks::GLASS.defaultState()) > 0);
    assert(countFallenLogs(
               Blocks::STONE_SLAB.defaultState().with("type", "top")) > 0);
  }

  // 14. [S4B-P2-1] HeightmapPlacement drops empty columns at or below minY (no downstream RNG draws)
  {
    auto goldCf = std::make_shared<ConfiguredFeature>();
    goldCf->kind = ConfiguredFeature::Kind::SimpleBlock;
    goldCf->stateProvider.kind = BlockStateProvider::Kind::Simple;
    goldCf->stateProvider.simpleState = Blocks::GOLD_BLOCK.defaultState();

    PlacedFeature pf;
    pf.inlineFeature = goldCf;
    PlacementModifier hmMod;
    hmMod.kind = PlacementModifier::Kind::Heightmap;
    hmMod.heightmap = HeightmapType::MotionBlocking;
    PlacementModifier rarityMod;
    rarityMod.kind = PlacementModifier::Kind::RarityFilter;
    rarityMod.rarityChance = 1; // Always passes when reached, consuming 1 nextFloat()
    pf.placement.push_back(hmMod);
    pf.placement.push_back(rarityMod);

    // 14a. Completely empty column -> heightmap == minY (0) -> dropped without running RarityFilter or placing.
    {
      RegionFixture fx(endGen, kSeed);
      XoroshiroRandomSource rng(kSeed + 1600);
      XoroshiroRandomSource untouched(kSeed + 1600);
      assert(!pf.place(*fx.region, endGen, kSeed, rng, Pos{8, 0, 8}));
      assert(fx.center().getBlockState(8, 0, 8).isAir());
      assert(rng.nextLong() == untouched.nextLong());
    }

    // 14b. Column with stone at minY (0) -> heightmap == 1 > minY -> runs RarityFilter (1 draw) and places at y=1.
    {
      RegionFixture fx(endGen, kSeed);
      fx.setWorld(8, 0, 8, Blocks::STONE.defaultState());
      XoroshiroRandomSource rng(kSeed + 1600);
      XoroshiroRandomSource oracle(kSeed + 1600);
      assert(pf.place(*fx.region, endGen, kSeed, rng, Pos{8, 0, 8}));
      assert(fx.center().getBlockState(8, 1, 8).is(Blocks::GOLD_BLOCK));
      (void)oracle.nextFloat();
      assert(rng.nextLong() == oracle.nextLong());
    }
  }

  // 15. [S4B-P2-2] ScatteredOre rounds negative half-block offsets toward +inf (Java Math.round)
  {
    struct ScriptedScatteredRandom final : public RandomSource {
      std::vector<float> floats;
      std::size_t floatIdx = 0;
      std::int32_t triesRet = 0;

      PositionalRandomFactory forkPositional() override {
        return PositionalRandomFactory::legacy(0);
      }
      void setSeed(std::int64_t) override {}
      std::int32_t nextInt() override { return 0; }
      std::int32_t nextInt(std::int32_t) override { return triesRet; }
      std::int64_t nextLong() override { return 0; }
      bool nextBoolean() override { return false; }
      float nextFloat() override {
        return floatIdx < floats.size() ? floats[floatIdx++] : 0.0f;
      }
      double nextDouble() override { return 0.0; }
      double nextGaussian() override { return 0.0; }
    };

    const ConfiguredFeature *debrisOrig =
        reg.findConfiguredFeature("minecraft:ore_ancient_debris_large");
    assert(debrisOrig != nullptr);
    ConfiguredFeature debris = *debrisOrig;
    debris.oreSize = 4;

    RegionFixture fx(neGen, kSeed);
    fx.fill(4, 28, Blocks::NETHERRACK.defaultState());

    ScriptedScatteredRandom rng;
    rng.triesRet = 4; // i = 0 (md=0), 1 (md=1), 2 (md=2), 3 (md=3)
    rng.floats = {
        // i = 0, md = 0 -> (0, 0, 0)
        0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f,
        // i = 1, md = 1 -> (-0.5, -0.5, +0.5) => Java Math.round => (0, 0, +1)
        0.0f, 0.5f, 0.25f, 0.75f, 0.5f, 0.0f,
        // i = 2, md = 2 -> (-1.5, -0.5, +1.5) => Java Math.round => (-1, 0, +2)
        0.0f, 0.75f, 0.0f, 0.25f, 0.75f, 0.0f,
        // i = 3, md = 3 -> (-1.5, -1.5, -1.5) => Java Math.round => (-1, -1, -1)
        0.0f, 0.5f, 0.0f, 0.5f, 0.0f, 0.5f,
    };

    const Pos origin{8, 16, 8};
    assert(debris.place(*fx.region, neGen, kSeed, rng, origin));

    // Exact Java Math.round placements:
    assert(fx.center().getBlockState(8, 16, 8).is(Blocks::ANCIENT_DEBRIS));
    assert(fx.center().getBlockState(8, 16, 9).is(Blocks::ANCIENT_DEBRIS));
    assert(fx.center().getBlockState(7, 16, 10).is(Blocks::ANCIENT_DEBRIS));
    assert(fx.center().getBlockState(7, 15, 7).is(Blocks::ANCIENT_DEBRIS));

    // Old std::lround (round half away from zero) positions must NOT be placed:
    assert(fx.center().getBlockState(7, 15, 9).is(Blocks::NETHERRACK));
    assert(fx.center().getBlockState(6, 15, 10).is(Blocks::NETHERRACK));
    assert(fx.center().getBlockState(6, 14, 6).is(Blocks::NETHERRACK));
  }

  std::cout << "batch3_features_test passed!\n";
  return 0;
}
