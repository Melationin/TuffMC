#include "tuff/core/json.hpp"
#include "tuff/core/nbt.hpp"
#include "tuff/world/block/block.hpp"
#include "tuff/world/entity/entity.hpp"
#include "tuff/world/entity/entity_codec.hpp"
#include "tuff/world/entity/mob.hpp"
#include "tuff/world/entity/vehicles.hpp"
#include "tuff/world/item/item.hpp"
#include "tuff/world/level/saved_data.hpp"
#include "tuff/world/level/world.hpp"
#include "tuff/world/levelgen/structure_pieces_common.hpp"
#include "tuff/world/levelgen/worldgen.hpp"
#include "tuff/world/loot/loot_table_registry.hpp"

#include <algorithm>
#include <cassert>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <iostream>
#include <memory>
#include <set>
#include <string>
#include <string_view>
#include <vector>

namespace {

using namespace tuff;
using namespace tuff::worldgen;

struct RegionFixture {
  std::vector<std::unique_ptr<ProtoChunk>> storage;
  std::vector<BaseChunk *> square;
  ProtoChunk *center = nullptr;
  std::unique_ptr<WorldGenRegion> region;

  RegionFixture(int cx, int cz, int minY, int height, std::int64_t seed) {
    const ChunkStep &featStep =
        ChunkPyramid::generationPyramid().getStepTo(ChunkStatusId::Features);
    storage.reserve(9);
    square.reserve(9);
    for (int dz = -1; dz <= 1; ++dz) {
      for (int dx = -1; dx <= 1; ++dx) {
        auto pc = std::make_unique<ProtoChunk>(ChunkTicketPos{cx + dx, cz + dz},
                                               minY, height);
        pc->setPersistedStatus(ChunkStatusId::Carvers);
        if (dx == 0 && dz == 0)
          center = pc.get();
        square.push_back(pc.get());
        storage.push_back(std::move(pc));
      }
    }
    region = std::make_unique<WorldGenRegion>(featStep, *center, square, 1, seed);
  }

  void fillFloor(int floorY, const BlockState &solid,
                 std::optional<std::pair<int, BlockState>> fillAbove = std::nullopt) {
    for (auto &pc : storage) {
      const int bx0 = pc->pos().x << 4;
      const int bz0 = pc->pos().z << 4;
      const int minY = pc->minY();
      for (int lx = 0; lx < 16; ++lx) {
        for (int lz = 0; lz < 16; ++lz) {
          for (int y = minY; y <= floorY; ++y)
            pc->setBlockState(bx0 + lx, y, bz0 + lz, solid, true);
          if (fillAbove.has_value()) {
            for (int y = floorY + 1; y <= fillAbove->first; ++y)
              pc->setBlockState(bx0 + lx, y, bz0 + lz, fillAbove->second, true);
          }
        }
      }
    }
  }
};

BoundingBox chunkBoundsFor(int cx, int cz, int minY, int height) {
  return BoundingBox{cx << 4, minY, cz << 4,
                     (cx << 4) + 15, minY + height - 1, (cz << 4) + 15};
}

void placePiecesOverArea(const StructureStart &start,
                         const StructureTemplateCache &templates,
                         const WorldgenRegistries &registries, int cMinX,
                         int cMaxX, int cMinZ, int cMaxZ, int minY, int height,
                         std::int64_t seed, int floorY,
                         const BlockState &floorBlock,
                         std::optional<std::pair<int, BlockState>> fillAbove,
                         const std::function<void(ProtoChunk &)> &onChunk) {
  for (int cx = cMinX; cx <= cMaxX; ++cx) {
    for (int cz = cMinZ; cz <= cMaxZ; ++cz) {
      const BoundingBox clip = chunkBoundsFor(cx, cz, minY, height);
      RegionFixture fix(cx, cz, minY, height, seed);
      fix.fillFloor(floorY, floorBlock, fillAbove);
      XoroshiroRandomSource rng(seed ^ (std::int64_t(cx) * 341873128712LL) ^
                                (std::int64_t(cz) * 132897987541LL));
      for (const StructurePiece &piece : start.pieces) {
        if (piece.boundingBox.intersects(clip)) {
          placeStructurePieceBlocks(piece, templates, registries, *fix.region,
                                    clip, rng);
        }
      }
      onChunk(*fix.center);
    }
  }
}

void testTemplateEntities(const WorldgenRegistries &registries,
                          const std::filesystem::path &worldgenDir) {
  const StructureTemplateCache *templates = registries.templateCache();
  assert(templates != nullptr);

  // Check raw entity parsing from vanilla 26.1 templates
  const StructureTemplate *iglooBottom =
      templates->getOrLoad("minecraft:igloo/bottom");
  assert(iglooBottom != nullptr);
  assert(iglooBottom->entities.size() >= 2);
  bool sawVillager = false;
  bool sawZombieVillager = false;
  for (const StructureEntityInfo &e : iglooBottom->entities) {
    const nbt::Tag *idTag = e.nbt.get("id");
    assert(idTag && idTag->isString());
    if (idTag->asStringView() == "minecraft:villager")
      sawVillager = true;
    if (idTag->asStringView() == "minecraft:zombie_villager")
      sawZombieVillager = true;
  }
  assert(sawVillager && sawZombieVillager);

  const StructureTemplate *allayCage =
      templates->getOrLoad("minecraft:pillager_outpost/feature_cage_with_allays");
  assert(allayCage != nullptr);
  assert(!allayCage->entities.empty());

  // Place igloo/bottom rotated + mirrored and decode entities into a World
  World world(-64, 320);
  const Pos anchor{8, 80, 8};
  const Rotation rot = Rotation::Clockwise90;
  const Mirror mir = Mirror::LeftRight;
  const BoundingBox bb = iglooBottom->boundingBox(anchor, rot, Pos{}, mir);

  StructurePiece piece;
  piece.kind = StructurePiece::Kind::PoolElement;
  piece.templateId = "minecraft:igloo/bottom";
  piece.position = anchor;
  piece.rotation = rot;
  piece.mirror = mir;
  piece.boundingBox = bb;
  piece.ignoreEntities = false;

  const int cMinX = bb.minX >> 4;
  const int cMaxX = bb.maxX >> 4;
  const int cMinZ = bb.minZ >> 4;
  const int cMaxZ = bb.maxZ >> 4;

  int decodedCount = 0;
  bool decodedVillager = false;
  bool decodedZombieVillager = false;

  for (int cx = cMinX; cx <= cMaxX; ++cx) {
    for (int cz = cMinZ; cz <= cMaxZ; ++cz) {
      RegionFixture fix(cx, cz, -64, 384, 777LL);
      fix.fillFloor(79, Blocks::STONE.defaultState());
      XoroshiroRandomSource rng(777LL + cx * 31 + cz);
      placeStructurePieceBlocks(piece, *templates, registries, *fix.region,
                                chunkBoundsFor(cx, cz, -64, 384), rng);
      for (const nbt::Tag &entTag : fix.center->entities()) {
        const nbt::Tag *posTag = entTag.get("Pos");
        assert(posTag && posTag->isList() && posTag->asList().size() == 3);
        const double ex = posTag->asList()[0].asReal();
        const double ey = posTag->asList()[1].asReal();
        const double ez = posTag->asList()[2].asReal();
        assert(ex >= bb.minX && ex <= bb.maxX + 1.0);
        assert(ey >= bb.minY && ey <= bb.maxY + 1.0);
        assert(ez >= bb.minZ && ez <= bb.maxZ + 1.0);

        const nbt::Tag *uuidTag = entTag.get("UUID");
        assert(uuidTag && uuidTag->isIntArray() && uuidTag->asInts().size() == 4);

        const entity_codec::DecodedGeneralEntity decoded =
            entity_codec::decodeEntityNbt(world, entTag);
        assert(decoded.status == entity_codec::DecodeStatus::Ok);
        assert(decoded.entity != nullptr);
        ++decodedCount;
        if (decoded.entity->typeName() == "minecraft:villager")
          decodedVillager = true;
        if (decoded.entity->typeName() == "minecraft:zombie_villager")
          decodedZombieVillager = true;
      }
    }
  }
  assert(decodedCount >= 2);
  assert(decodedVillager && decodedZombieVillager);

  // Verify ignoreEntities = true suppresses entity spawning
  {
    StructurePiece noEnt = piece;
    noEnt.ignoreEntities = true;
    int suppressedTotal = 0;
    for (int cx = cMinX; cx <= cMaxX; ++cx) {
      for (int cz = cMinZ; cz <= cMaxZ; ++cz) {
        RegionFixture fix(cx, cz, -64, 384, 777LL);
        XoroshiroRandomSource rng(777LL);
        placeStructurePieceBlocks(noEnt, *templates, registries, *fix.region,
                                  chunkBoundsFor(cx, cz, -64, 384), rng);
        suppressedTotal += static_cast<int>(fix.center->entities().size());
      }
    }
    assert(suppressedTotal == 0);
  }

  // Also scan every entity NBT in bastion/village/outpost to confirm clean decoding
  const std::vector<std::string> sampleTemplates = {
      "minecraft:bastion/units/stages/stage_0_0",
      "minecraft:pillager_outpost/feature_cage_with_allays",
      "minecraft:village/plains/houses/plains_small_house_1",
  };
  for (const auto &tid : sampleTemplates) {
    const StructureTemplate *tmpl = templates->getOrLoad(tid);
    if (!tmpl)
      continue;
    for (const StructureEntityInfo &ei : tmpl->entities) {
      nbt::Tag copy = ei.nbt;
      const nbt::Tag *idTag = copy.get("id");
      assert(idTag && idTag->isString());
    }
  }
  (void)worldgenDir;
  std::cout << "[PASS] testTemplateEntities\n";
}

void testTrialChambersBlockEntities(const WorldgenRegistries &registries) {
  const StructureTemplateCache *templates = registries.templateCache();
  assert(templates != nullptr);

  int trialSpawners = 0;
  int vaults = 0;
  int jigsawCount = 0;
  int jigsawWithBe = 0;

  const std::vector<std::string> trialTemplates = {
      "minecraft:trial_chambers/chamber/chamber_1",
      "minecraft:trial_chambers/spawner/breeze/breeze",
      "minecraft:trial_chambers/spawner/melee/zombie",
      "minecraft:trial_chambers/reward/vault",
      "minecraft:trial_chambers/reward/ominous_vault",
  };

  for (const auto &tid : trialTemplates) {
    const StructureTemplate *tmpl = templates->getOrLoad(tid);
    assert(tmpl != nullptr);

    const Pos anchor{0, 0, 0};
    const BoundingBox bb =
        tmpl->boundingBox(anchor, Rotation::None, Pos{}, Mirror::None);

    StructurePiece piece;
    piece.kind = StructurePiece::Kind::PoolElement;
    piece.templateId = tid;
    piece.position = anchor;
    piece.rotation = Rotation::None;
    piece.mirror = Mirror::None;
    piece.boundingBox = bb;

    for (int cx = (bb.minX >> 4); cx <= (bb.maxX >> 4); ++cx) {
      for (int cz = (bb.minZ >> 4); cz <= (bb.maxZ >> 4); ++cz) {
        const BoundingBox clip = chunkBoundsFor(cx, cz, -64, 384);
        RegionFixture fix(cx, cz, -64, 384, 2026LL);
        XoroshiroRandomSource rng(2026LL + cx * 17 + cz);
        placeStructurePieceBlocks(piece, *templates, registries, *fix.region,
                                  clip, rng);
        for (const nbt::Tag &be : fix.center->pendingBlockEntities()) {
          const nbt::Tag *idTag = be.get("id");
          assert(idTag && idTag->isString());
          const auto xTag = be.get("x");
          const auto yTag = be.get("y");
          const auto zTag = be.get("z");
          assert(xTag && yTag && zTag);
          const BlockState st = fix.center->getBlockState(
              static_cast<int>(xTag->asNumber()),
              static_cast<int>(yTag->asNumber()),
              static_cast<int>(zTag->asNumber()));
          if (st.is(Blocks::JIGSAW))
            ++jigsawWithBe;
          if (idTag->asStringView() == "minecraft:trial_spawner") {
            ++trialSpawners;
            assert(be.get("normal_config") != nullptr ||
                   be.get("ominous_config") != nullptr ||
                   be.get("spawn_potentials") != nullptr);
          } else if (idTag->asStringView() == "minecraft:vault") {
            ++vaults;
            assert(be.get("config") != nullptr);
          }
        }
        for (int lx = 0; lx < 16; ++lx) {
          for (int lz = 0; lz < 16; ++lz) {
            for (int y = std::max(-64, bb.minY); y <= std::min(319, bb.maxY);
                 ++y) {
              if (fix.center->getBlockState((cx << 4) + lx, y, (cz << 4) + lz)
                      .is(Blocks::JIGSAW)) {
                ++jigsawCount;
              }
            }
          }
        }
      }
    }
  }
  assert(trialSpawners >= 2);
  assert(vaults >= 2);
  assert(jigsawCount == 0);
  assert(jigsawWithBe == 0);
  std::cout << "[PASS] testTrialChambersBlockEntities (trial_spawner="
            << trialSpawners << ", vault=" << vaults << ")\n";
}

void testProcessorsAndModifiers(const WorldgenRegistries &registries) {
  const StructureTemplateCache *templates = registries.templateCache();
  assert(templates != nullptr);

  // 1. AppendLoot + CappedProcessor from trail_ruins_houses_archaeology
  const auto *trailProc =
      registries.findProcessorList("minecraft:trail_ruins_houses_archaeology");
  assert(trailProc != nullptr);
  bool hasCappedAppendLoot = false;
  for (const StructureProcessor &p : trailProc->processors) {
    if (p.kind == StructureProcessor::Kind::Capped && !p.delegate.empty()) {
      for (const StructureProcessor &d : p.delegate) {
        for (const ProcessorRule &r : d.rules) {
          if (r.blockEntityModifier.kind ==
              BlockEntityModifier::Kind::AppendLoot) {
            hasCappedAppendLoot = true;
          }
        }
      }
    }
  }
  assert(hasCappedAppendLoot);

  // Place a trail_ruins/buildings/group_hall_1 or test AppendLoot directly on a gravel template
  // Check actual trail_ruins building placement with trail_ruins_houses_archaeology
  if (templates->getOrLoad("minecraft:trail_ruins/buildings/group_hall_1")) {
    RegionFixture fix(0, 0, -64, 384, 555LL);
    fix.fillFloor(60, Blocks::DIRT.defaultState());
    XoroshiroRandomSource rng(555LL);
    const bool ok = placeStructureTemplateWithProcessors(
        "minecraft:trail_ruins/buildings/group_hall_1",
        "minecraft:trail_ruins_houses_archaeology", Pos{0, 61, 0},
        Rotation::None, Mirror::None, Pos{}, BoundingBox{0, -64, 0, 15, 319, 15},
        LiquidSettings::ApplyWaterlogging, *templates, registries, *fix.region,
        rng, false);
    assert(ok);
    int brushableWithLoot = 0;
    for (const nbt::Tag &be : fix.center->pendingBlockEntities()) {
      const nbt::Tag *idTag = be.get("id");
      if (idTag && idTag->asStringView() == "minecraft:brushable_block") {
        assert(be.get("LootTable") != nullptr &&
               be.get("LootTable")->isString());
        assert(be.get("LootTableSeed") != nullptr);
        ++brushableWithLoot;
      }
    }
    assert(brushableWithLoot > 0);
  }

  // 2. AxisAlignedLinearPosTest (high_rampart)
  const auto *highRampart =
      registries.findProcessorList("minecraft:high_rampart");
  assert(highRampart != nullptr);
  bool sawAxisAligned = false;
  for (const StructureProcessor &p : highRampart->processors) {
    for (const ProcessorRule &r : p.rules) {
      if (r.positionPredicate.kind ==
          PosRulePredicate::Kind::AxisAlignedLinearPos) {
        sawAxisAligned = true;
      }
    }
  }
  assert(sawAxisAligned);
  {
    PosRulePredicate pred;
    pred.kind = PosRulePredicate::Kind::AxisAlignedLinearPos;
    pred.axis = 1; // Y
    pred.minDist = 0;
    pred.maxDist = 10;
    pred.minChance = 1.0f;
    pred.maxChance = 0.0f;
    XoroshiroRandomSource rng(123LL);
    assert(pred.test(Pos{0, 0, 0}, Pos{5, 10, 5}, Pos{5, 10, 5}, rng));
    assert(!pred.test(Pos{0, 0, 0}, Pos{5, 25, 5}, Pos{5, 10, 5}, rng));
  }

  // 3. BlockAgeProcessor (STAIRS / SLABS / WALLS / OBSIDIAN / STONE_BRICKS)
  {
    StructureProcessor ageProc;
    ageProc.kind = StructureProcessor::Kind::BlockAge;
    ageProc.mossiness = 1.0f;
    std::vector<StructureProcessor> procs{ageProc};

    RegionFixture fix(0, 0, -64, 384, 888LL);
    fix.fillFloor(63, Blocks::STONE.defaultState());
    XoroshiroRandomSource rng(888LL);
    assert(placeStructureTemplateWithCustomProcessors(
        "minecraft:igloo/bottom", procs, Pos{0, 64, 0}, Rotation::None,
        Mirror::None, Pos{}, BoundingBox{0, 64, 0, 15, 100, 15},
        LiquidSettings::ApplyWaterlogging, *templates, registries, *fix.region,
        rng, false, false));

    int mossyOrCracked = 0;
    for (int lx = 0; lx < 16; ++lx) {
      for (int lz = 0; lz < 16; ++lz) {
        for (int y = 64; y < 80; ++y) {
          const BlockState st = fix.center->getBlockState(lx, y, lz);
          if (st.is(Blocks::MOSSY_STONE_BRICKS) ||
              st.is(Blocks::CRACKED_STONE_BRICKS) ||
              st.is(Blocks::MOSSY_STONE_BRICK_STAIRS) ||
              st.is(Blocks::MOSSY_STONE_BRICK_SLAB) ||
              st.is(Blocks::MOSSY_STONE_BRICK_WALL)) {
            ++mossyOrCracked;
          }
        }
      }
    }
    assert(mossyOrCracked > 0);
  }

  // Verify BlockAge / BlackstoneReplace / LavaSubmerged through RuinedPortal + inline processor test
  {
    // Load bastion stage with BlackstoneReplaceProcessor
    StructureProcessor bsProc;
    bsProc.kind = StructureProcessor::Kind::BlackstoneReplace;
    std::vector<StructureProcessor> procs{bsProc};

    // Use village_plains small house (contains cobblestone, stairs, cobblestone_wall, stone_bricks, etc.)
    const std::string tmplId = "minecraft:village/plains/houses/plains_small_house_1";
    const StructureTemplate *house = templates->getOrLoad(tmplId);
    assert(house != nullptr);

    RegionFixture fix(0, 0, -64, 384, 999LL);
    fix.fillFloor(63, Blocks::STONE.defaultState());
    XoroshiroRandomSource rng(999LL);
    const BoundingBox clip{0, 64, 0, 15, 100, 15};
    assert(placeStructureTemplateWithCustomProcessors(
        tmplId, procs, Pos{0, 64, 0}, Rotation::None, Mirror::None, Pos{}, clip,
        LiquidSettings::ApplyWaterlogging, *templates, registries, *fix.region,
        rng, false, false));

    int blackstoneCount = 0;
    int cobblestoneRemaining = 0;
    for (int lx = 0; lx < 16; ++lx) {
      for (int lz = 0; lz < 16; ++lz) {
        for (int y = 64; y < 85; ++y) {
          const BlockState st = fix.center->getBlockState(lx, y, lz);
          if (st.is(Blocks::BLACKSTONE) || st.is(Blocks::BLACKSTONE_STAIRS) ||
              st.is(Blocks::BLACKSTONE_SLAB) || st.is(Blocks::BLACKSTONE_WALL) ||
              st.is(Blocks::POLISHED_BLACKSTONE_BRICKS)) {
            ++blackstoneCount;
          }
          if (st.is(Blocks::COBBLESTONE) || st.is(Blocks::COBBLESTONE_STAIRS))
            ++cobblestoneRemaining;
        }
      }
    }
    assert(blackstoneCount > 0);
    assert(cobblestoneRemaining == 0);
  }

  // Test BlockRotProcessor integrity = 0.0f drops all non-air blocks vs integrity = 1.0f keeps them
  {
    const std::string tmplId = "minecraft:igloo/top";
    StructureProcessor rotZero;
    rotZero.kind = StructureProcessor::Kind::BlockRot;
    rotZero.integrity = 0.0f;
    std::vector<StructureProcessor> zeroProcs{rotZero};

    RegionFixture fix0(0, 0, -64, 384, 101LL);
    XoroshiroRandomSource rng0(101LL);
    const bool placedZero = placeStructureTemplateWithCustomProcessors(
        tmplId, zeroProcs, Pos{0, 64, 0}, Rotation::None, Mirror::None, Pos{},
        BoundingBox{0, 64, 0, 15, 100, 15}, LiquidSettings::ApplyWaterlogging,
        *templates, registries, *fix0.region, rng0, false, false);
    assert(!placedZero);

    int nonAirAtZero = 0;
    for (int lx = 0; lx < 16; ++lx)
      for (int lz = 0; lz < 16; ++lz)
        for (int y = 64; y < 80; ++y)
          if (!fix0.center->getBlockState(lx, y, lz).isAir())
            ++nonAirAtZero;
    assert(nonAirAtZero == 0);

    StructureProcessor rotOne;
    rotOne.kind = StructureProcessor::Kind::BlockRot;
    rotOne.integrity = 1.0f;
    std::vector<StructureProcessor> oneProcs{rotOne};
    RegionFixture fix1(0, 0, -64, 384, 101LL);
    XoroshiroRandomSource rng1(101LL);
    assert(placeStructureTemplateWithCustomProcessors(
        tmplId, oneProcs, Pos{0, 64, 0}, Rotation::None, Mirror::None, Pos{},
        BoundingBox{0, 64, 0, 15, 100, 15}, LiquidSettings::ApplyWaterlogging,
        *templates, registries, *fix1.region, rng1, false, false));

    int nonAirAtOne = 0;
    for (int lx = 0; lx < 16; ++lx)
      for (int lz = 0; lz < 16; ++lz)
        for (int y = 64; y < 80; ++y)
          if (!fix1.center->getBlockState(lx, y, lz).isAir())
            ++nonAirAtOne;
    assert(nonAirAtOne > 20);
  }

  // Test LavaSubmergedBlockProcessor: non-full-shape blocks submerged in LAVA stay LAVA,
  // while full-shape blocks (like snow_block) still replace LAVA.
  {
    const std::string tmplId = "minecraft:igloo/top"; // contains spruce_stairs, redstone_torch, bed, snow_block
    StructureProcessor lavaProc;
    lavaProc.kind = StructureProcessor::Kind::LavaSubmerged;
    std::vector<StructureProcessor> procs{lavaProc};

    RegionFixture fix(0, 0, -64, 384, 303LL);
    fix.fillFloor(85, Blocks::LAVA.defaultState());
    XoroshiroRandomSource rng(303LL);
    assert(placeStructureTemplateWithCustomProcessors(
        tmplId, procs, Pos{0, 64, 0}, Rotation::None, Mirror::None, Pos{},
        BoundingBox{0, 64, 0, 15, 100, 15}, LiquidSettings::IgnoreWaterlogging,
        *templates, registries, *fix.region, rng, false, false));
    int snowBlockCount = 0;
    int nonFullReplaced = 0;
    for (int lx = 0; lx < 16; ++lx)
      for (int lz = 0; lz < 16; ++lz)
        for (int y = 64; y < 80; ++y) {
          const BlockState st = fix.center->getBlockState(lx, y, lz);
          if (st.is(Blocks::SNOW_BLOCK))
            ++snowBlockCount;
          if (st.is(Blocks::REDSTONE_TORCH) ||
              st.is(Blocks::REDSTONE_WALL_TORCH) ||
              st.is(Blocks::SPRUCE_TRAPDOOR) || st.is(Blocks::WHITE_BED) ||
              st.is(Blocks::RED_BED)) {
            ++nonFullReplaced;
          }
        }
    assert(snowBlockCount > 0);
    assert(nonFullReplaced == 0);
  }

  // Test inline SinglePoolElement processors + override_liquid_settings parsing
  {
    const std::string poolJsonStr = R"({
      "fallback": "minecraft:empty",
      "elements": [
        {
          "weight": 1,
          "element": {
            "element_type": "minecraft:single_pool_element",
            "location": "minecraft:igloo/top",
            "projection": "rigid",
            "override_liquid_settings": "ignore_waterlogging",
            "processors": [
              {
                "processor_type": "minecraft:rule",
                "rules": [
                  {
                    "input_predicate": {
                      "predicate_type": "minecraft:block_match",
                      "block": "minecraft:snow_block"
                    },
                    "location_predicate": {
                      "predicate_type": "minecraft:always_true"
                    },
                    "output_state": {
                      "Name": "minecraft:gold_block"
                    }
                  }
                ]
              }
            ]
          }
        }
      ]
    })";
    std::string err;
    const JsonDoc doc = JsonDoc::parse(poolJsonStr, &err);
    assert(doc && err.empty());
    const StructureTemplatePool pool =
        parseTemplatePoolJson(doc.root(), "tuff:test_inline_pool");
    assert(pool.elements.size() == 1);
    const auto &el = pool.elements[0].element;
    assert(el.kind == StructurePoolElement::Kind::Single);
    assert(el.overrideLiquidSettings == LiquidSettings::IgnoreWaterlogging);
    assert(el.inlineProcessors.size() == 1);
    assert(el.inlineProcessors[0].kind == StructureProcessor::Kind::Rule);

    // Also test direct placement with those inlineProcessors
    RegionFixture fix(0, 0, -64, 384, 404LL);
    XoroshiroRandomSource rng(404LL);
    assert(placeStructureTemplateWithCustomProcessors(
        el.location, el.inlineProcessors, Pos{0, 64, 0}, Rotation::None,
        Mirror::None, Pos{}, BoundingBox{0, 64, 0, 15, 100, 15},
        *el.overrideLiquidSettings, *templates, registries, *fix.region, rng,
        false, false, 18, el.processorListId));
    int goldBlocks = 0;
    for (int lx = 0; lx < 16; ++lx)
      for (int lz = 0; lz < 16; ++lz)
        for (int y = 64; y < 80; ++y)
          if (fix.center->getBlockState(lx, y, lz).is(Blocks::GOLD_BLOCK))
            ++goldBlocks;
    assert(goldBlocks > 10);
  }

  std::cout << "[PASS] testProcessorsAndModifiers\n";
}

void testListPoolElement(const WorldgenRegistries &registries) {
  const StructureTemplateCache *templates = registries.templateCache();
  assert(templates != nullptr);

  const auto *towers =
      registries.findTemplatePool("minecraft:pillager_outpost/towers");
  assert(towers != nullptr);
  const StructurePoolElement *listEl = nullptr;
  for (const auto &we : towers->elements) {
    if (we.element.kind == StructurePoolElement::Kind::List &&
        we.element.children.size() > 1) {
      listEl = &we.element;
      break;
    }
  }
  assert(listEl != nullptr);
  assert(listEl->children.size() == 2);

  // Build a PoolElement piece matching makePiece output for ListPoolElement
  StructurePiece piece;
  piece.kind = StructurePiece::Kind::PoolElement;
  piece.position = Pos{0, 64, 0};
  piece.rotation = Rotation::None;
  piece.mirror = Mirror::None;
  piece.groundLevelDelta = 0;
  piece.rigidProjection = listEl->projectionRigid;
  piece.liquidSettings = LiquidSettings::ApplyWaterlogging;
  piece.templateId = listEl->children[0].location;
  piece.processorListId = listEl->children[0].processorListId;
  piece.overwriteAirOnly =
      (listEl->children[0].kind == StructurePoolElement::Kind::LegacySingle);

  BoundingBox unionBB{};
  bool haveBB = false;
  for (const auto &ch : listEl->children) {
    StructurePiece::PoolChildElement ce;
    ce.isFeature = (ch.kind == StructurePoolElement::Kind::Feature);
    ce.overwriteAirOnly =
        (ch.kind == StructurePoolElement::Kind::LegacySingle);
    ce.templateId = ch.location;
    ce.processorListId = ch.processorListId;
    ce.inlineProcessors = ch.inlineProcessors;
    ce.overrideLiquidSettings = ch.overrideLiquidSettings;
    piece.poolChildren.push_back(std::move(ce));

    const StructureTemplate *t = templates->getOrLoad(ch.location);
    assert(t != nullptr);
    const BoundingBox cbb =
        t->boundingBox(piece.position, piece.rotation, Pos{}, Mirror::None);
    if (!haveBB) {
      unionBB = cbb;
      haveBB = true;
    } else {
      unionBB.encapsulate(cbb);
    }
  }
  assert(haveBB);
  piece.boundingBox = unionBB;

  // Place watchtower + watchtower_overgrown together and verify mossy/vine/leaf blocks
  // from child 2 (watchtower_overgrown) appear in addition to base watchtower blocks.
  int leavesOrVines = 0;
  int darkOakLogs = 0;
  for (int cx = (unionBB.minX >> 4); cx <= (unionBB.maxX >> 4); ++cx) {
    for (int cz = (unionBB.minZ >> 4); cz <= (unionBB.maxZ >> 4); ++cz) {
      RegionFixture fix(cx, cz, -64, 384, 1313LL);
      XoroshiroRandomSource rng(1313LL + cx * 7 + cz);
      placeStructurePieceBlocks(piece, *templates, registries, *fix.region,
                                chunkBoundsFor(cx, cz, -64, 384), rng);
      for (int lx = 0; lx < 16; ++lx) {
        for (int lz = 0; lz < 16; ++lz) {
          for (int y = 64; y <= unionBB.maxY; ++y) {
            const BlockState st =
                fix.center->getBlockState((cx << 4) + lx, y, (cz << 4) + lz);
            if (st.is(Blocks::DARK_OAK_LOG))
              ++darkOakLogs;
            if (st.is(Blocks::VINE) || st.is(Blocks::DARK_OAK_LEAVES) ||
                st.is(Blocks::AZALEA_LEAVES) || st.is(Blocks::MOSS_CARPET) ||
                st.is(Blocks::MOSS_BLOCK)) {
              ++leavesOrVines;
            }
          }
        }
      }
    }
  }
  assert(darkOakLogs > 0);
  assert(leavesOrVines > 0);
  std::cout << "[PASS] testListPoolElement (logs=" << darkOakLogs
            << ", overgrown_blocks=" << leavesOrVines << ")\n";
}

void testThreeIncompleteStructures(const WorldgenRegistries &registries) {
  const auto *owSettings = registries.findNoiseSettings("minecraft:overworld");
  const auto *netherSettings = registries.findNoiseSettings("minecraft:nether");
  assert(owSettings && netherSettings);
  const StructureTemplateCache *templates = registries.templateCache();
  assert(templates != nullptr);

  auto owBiomes = std::make_shared<MultiNoiseBiomeSource>(
      MultiNoiseBiomeSource::createOverworld());
  NoiseBasedChunkGenerator owGen(registries, *owSettings, owBiomes);
  auto netherBiomes = std::make_shared<MultiNoiseBiomeSource>(
      MultiNoiseBiomeSource::createNether());
  NoiseBasedChunkGenerator netherGen(registries, *netherSettings, netherBiomes);

  constexpr std::int64_t kSeed = 123456789LL;
  auto &owState = owGen.structureStateForSeed(kSeed);
  auto &owRs = owGen.randomStateForSeed(kSeed);
  auto &neState = netherGen.structureStateForSeed(kSeed);
  auto &neRs = netherGen.randomStateForSeed(kSeed);

  // 1. BuriedTreasure: descends to solid floor, buries chest, attaches buried_treasure loot
  {
    const auto *btSet = registries.findStructureSet("minecraft:buried_treasures");
    const auto *btDef = registries.findStructure("minecraft:buried_treasure");
    assert(btSet != nullptr && btDef != nullptr);
    std::optional<StructureStart> btStart;
    for (int cx = -160; cx <= 160 && !btStart; ++cx) {
      for (int cz = -160; cz <= 160 && !btStart; ++cz) {
        if (!owState.isStructureChunk(*btSet, cx, cz))
          continue;
        btStart = generateStructureStart(*btDef, owGen, owRs, owState, kSeed,
                                         ChunkTicketPos{cx, cz}, owGen.minY(),
                                         owGen.height());
      }
    }
    assert(btStart && btStart->isValid());
    assert(btStart->pieces[0].proceduralType ==
           ProceduralPieceType::BuriedTreasure);

    // Place into a chunk with stone <= 52, sand 53..62, water 63
    const int cx = btStart->chunkPos.x;
    const int cz = btStart->chunkPos.z;
    RegionFixture fix(cx, cz, owGen.minY(), owGen.height(), kSeed);
    fix.fillFloor(52, Blocks::STONE.defaultState(),
                  std::make_pair(62, Blocks::SAND.defaultState()));
    for (auto &pc : fix.storage) {
      const int bx0 = pc->pos().x << 4;
      const int bz0 = pc->pos().z << 4;
      for (int lx = 0; lx < 16; ++lx)
        for (int lz = 0; lz < 16; ++lz)
          pc->setBlockState(bx0 + lx, 63, bz0 + lz, Blocks::WATER.defaultState(),
                            true);
    }
    XoroshiroRandomSource rng(kSeed ^ cx ^ cz);
    placeStructurePieceBlocks(
        btStart->pieces[0], *templates, registries, *fix.region,
        chunkBoundsFor(cx, cz, owGen.minY(), owGen.height()), rng);

    int chestY = -999;
    int chestLootEntries = 0;
    for (const nbt::Tag &be : fix.center->pendingBlockEntities()) {
      const nbt::Tag *lt = be.get("LootTable");
      if (lt && lt->isString() &&
          lt->asStringView() == "minecraft:chests/buried_treasure") {
        chestY = static_cast<int>(be.get("y")->asNumber());
        assert(fix.center
                   ->getBlockState(static_cast<int>(be.get("x")->asNumber()),
                                   chestY,
                                   static_cast<int>(be.get("z")->asNumber()))
                   .is(Blocks::CHEST));
        // Should have descended below water/sand top onto solid stone layer (around Y=52..53)
        assert(chestY <= 55 && chestY >= 45);
        ++chestLootEntries;
      }
    }
    assert(chestLootEntries == 1);
  }

  // 2. Igloo: surface height offset, chest DATA marker, trapdoor replaced when !hasBasement
  {
    const auto *igSet = registries.findStructureSet("minecraft:igloos");
    const auto *igDef = registries.findStructure("minecraft:igloo");
    assert(igSet != nullptr && igDef != nullptr);
    bool testedNoBasement = false;
    bool testedWithBasement = false;
    for (int cx = -240; cx <= 240 && (!testedNoBasement || !testedWithBasement);
         ++cx) {
      for (int cz = -240; cz <= 240 && (!testedNoBasement || !testedWithBasement);
           ++cz) {
        if (!owState.isStructureChunk(*igSet, cx, cz))
          continue;
        auto st = generateStructureStart(*igDef, owGen, owRs, owState, kSeed,
                                         ChunkTicketPos{cx, cz}, owGen.minY(),
                                         owGen.height());
        if (!st || !st->isValid())
          continue;
        bool hasTop = false;
        bool hasBottom = false;
        for (const StructurePiece &p : st->pieces) {
          assert(p.proceduralType == ProceduralPieceType::Igloo);
          if (p.templateId == "minecraft:igloo/top")
            hasTop = true;
          if (p.templateId == "minecraft:igloo/bottom")
            hasBottom = true;
        }
        assert(hasTop);
        if (hasBottom && testedWithBasement)
          continue;
        if (!hasBottom && testedNoBasement)
          continue;

        const BoundingBox totalBB = st->calculateBoundingBox();
        int chestsWithLoot = 0;
        int trapdoors = 0;
        int blocksOnFlatSurface = 0;
        placePiecesOverArea(
            *st, *templates, registries, totalBB.minX >> 4, totalBB.maxX >> 4,
            totalBB.minZ >> 4, totalBB.maxZ >> 4, owGen.minY(), owGen.height(),
            kSeed, 70, Blocks::SNOW_BLOCK.defaultState(), std::nullopt,
            [&](ProtoChunk &pc) {
              for (const nbt::Tag &be : pc.pendingBlockEntities()) {
                const nbt::Tag *lt = be.get("LootTable");
                if (lt && lt->isString() &&
                    lt->asStringView() == "minecraft:chests/igloo_chest") {
                  ++chestsWithLoot;
                }
              }
              const int bx0 = pc.pos().x << 4;
              const int bz0 = pc.pos().z << 4;
              for (int lx = 0; lx < 16; ++lx) {
                for (int lz = 0; lz < 16; ++lz) {
                  for (int y = 70; y <= 82; ++y) {
                    const BlockState bs = pc.getBlockState(bx0 + lx, y, bz0 + lz);
                    if (y >= 71 && !bs.isAir())
                      ++blocksOnFlatSurface;
                    if (bs.is(Blocks::OAK_TRAPDOOR) ||
                        bs.is(Blocks::SPRUCE_TRAPDOOR)) {
                      ++trapdoors;
                    }
                  }
                }
              }
            });
        assert(blocksOnFlatSurface > 10);
        if (hasBottom) {
          assert(chestsWithLoot >= 1);
          assert(trapdoors >= 1);
          testedWithBasement = true;
        } else {
          assert(trapdoors == 0);
          testedNoBasement = true;
        }
      }
    }
    assert(testedNoBasement && testedWithBasement);
  }

  // 3. NetherFossil: scan air above SOUL_SAND, STRUCTURE_AND_AIR, and dried_ghast placement
  {
    const auto *nfSet = registries.findStructureSet("minecraft:nether_fossils");
    const auto *nfDef = registries.findStructure("minecraft:nether_fossil");
    assert(nfSet != nullptr && nfDef != nullptr);
    int fossilsChecked = 0;
    int totalDriedGhasts = 0;
    for (int cx = -120; cx <= 120 && fossilsChecked < 12; ++cx) {
      for (int cz = -120; cz <= 120 && fossilsChecked < 12; ++cz) {
        if (!neState.isStructureChunk(*nfSet, cx, cz))
          continue;
        auto st = generateStructureStart(*nfDef, netherGen, neRs, neState,
                                         kSeed, ChunkTicketPos{cx, cz},
                                         netherGen.minY(), netherGen.height());
        if (!st || !st->isValid())
          continue;
        ++fossilsChecked;
        assert(st->pieces.size() == 1);
        const StructurePiece &p = st->pieces[0];
        assert(p.proceduralType == ProceduralPieceType::NetherFossil);
        assert(p.overwriteAirOnly == true);

        int boneBlocks = 0;
        placePiecesOverArea(
            *st, *templates, registries, p.boundingBox.minX >> 4,
            p.boundingBox.maxX >> 4, p.boundingBox.minZ >> 4,
            p.boundingBox.maxZ >> 4, netherGen.minY(), netherGen.height(),
            kSeed, p.boundingBox.minY - 1, Blocks::SOUL_SAND.defaultState(),
            std::nullopt, [&](ProtoChunk &pc) {
              const int bx0 = pc.pos().x << 4;
              const int bz0 = pc.pos().z << 4;
              for (int lx = 0; lx < 16; ++lx) {
                for (int lz = 0; lz < 16; ++lz) {
                  for (int y = p.boundingBox.minY; y <= p.boundingBox.maxY;
                       ++y) {
                    const BlockState bs =
                        pc.getBlockState(bx0 + lx, y, bz0 + lz);
                    if (bs.is(Blocks::BONE_BLOCK))
                      ++boneBlocks;
                    if (bs.is(Blocks::DRIED_GHAST))
                      ++totalDriedGhasts;
                  }
                }
              }
            });
        assert(boneBlocks > 0);
      }
    }
    assert(fossilsChecked >= 5);
    assert(totalDriedGhasts > 0);
  }

  std::cout << "[PASS] testThreeIncompleteStructures\n";
}

void testScatteredFeatureHeightConsistency(const WorldgenRegistries &registries) {
  const auto *owSettings = registries.findNoiseSettings("minecraft:overworld");
  assert(owSettings != nullptr);
  const StructureTemplateCache *templates = registries.templateCache();
  assert(templates != nullptr);
  constexpr std::int64_t kSeed = 987654321LL;

  // Place JungleTemple across chunks (0,0) and (1,0) where (0,0) ground is Y=68
  // and (1,0) ground is Y=90! Chunk 0 computes heightPosition=69 and caches it;
  // chunk 1 must reuse 69 instead of shearing up to Y=90.
  const auto *jtDef = registries.findStructure("minecraft:jungle_pyramid");
  const auto *shDef = registries.findStructure("minecraft:swamp_hut");
  assert(jtDef && shDef);

  for (const auto &[biomeId, def] :
       std::vector<std::pair<std::string, decltype(jtDef)>>{
           {"minecraft:jungle", jtDef}, {"minecraft:swamp", shDef}}) {
    auto biomes = std::make_shared<FixedBiomeSource>(biomeId);
    NoiseBasedChunkGenerator owGen(registries, *owSettings, biomes);
    auto &owState = owGen.structureStateForSeed(kSeed);
    auto &owRs = owGen.randomStateForSeed(kSeed);
    // Find a valid single piece start and align it to straddle x=15|16 chunk border
    std::optional<StructureStart> st;
    for (int cx = 0; cx < 40 && !st; ++cx) {
      for (int cz = 0; cz < 40 && !st; ++cz) {
        st = generateStructureStart(*def, owGen, owRs, owState, kSeed,
                                    ChunkTicketPos{cx, cz}, owGen.minY(),
                                    owGen.height());
      }
    }
    assert(st && st->isValid());
    StructurePiece piece = st->pieces[0];
    // Shift piece so it spans x=12..23 (crossing chunk boundary between cx=0 and cx=1)
    const int dx = 12 - piece.boundingBox.minX;
    const int dz = 4 - piece.boundingBox.minZ;
    piece.boundingBox = piece.boundingBox.moved(dx, 0, dz);
    piece.position.x += dx;
    piece.position.z += dz;
    piece.cachedHeightPosition = -1;
    piece.extraData.clear();

    // Chunk 0 (ground Y=68 -> firstAvailable=69)
    RegionFixture fix0(0, 0, -64, 384, kSeed);
    fix0.fillFloor(68, Blocks::GRASS_BLOCK.defaultState());
    XoroshiroRandomSource rng0(111LL);
    placeStructurePieceBlocks(piece, *templates, registries, *fix0.region,
                              chunkBoundsFor(0, 0, -64, 384), rng0);
    assert(piece.cachedHeightPosition == 69);

    // Chunk 1 (ground Y=90 -> if uncached, second half would shear +21 blocks!)
    RegionFixture fix1(1, 0, -64, 384, kSeed);
    fix1.fillFloor(90, Blocks::GRASS_BLOCK.defaultState());
    XoroshiroRandomSource rng1(222LL);
    placeStructurePieceBlocks(piece, *templates, registries, *fix1.region,
                              chunkBoundsFor(1, 0, -64, 384), rng1);
    assert(piece.cachedHeightPosition == 69);

    // Check highest non-ground structure block placed in chunk 1 is well below Y=90
    int maxStructYChunk0 = -999;
    int maxStructYChunk1 = -999;
    for (int z = piece.boundingBox.minZ; z <= piece.boundingBox.maxZ; ++z) {
      for (int x = 12; x <= 15; ++x) {
        for (int y = 69; y <= 85; ++y) {
          if (!fix0.center->getBlockState(x, y, z).isAir())
            maxStructYChunk0 = std::max(maxStructYChunk0, y);
        }
      }
      for (int x = 16; x <= piece.boundingBox.maxX; ++x) {
        for (int y = 69; y <= 85; ++y) {
          const BlockState bs = fix1.center->getBlockState(x, y, z);
          if (!bs.is(Blocks::GRASS_BLOCK) && !bs.isAir())
            maxStructYChunk1 = std::max(maxStructYChunk1, y);
        }
      }
    }
    assert(maxStructYChunk0 >= 73 && maxStructYChunk0 <= 82);
    assert(maxStructYChunk1 >= 73 && maxStructYChunk1 <= 82);
  }
  // Also test S4B-P0-2: DesertPyramid caches settled height across chunk borders
  // and rolls sink offset from postProcess rng (-rng.nextInt(3)).
  {
    const auto *dpDef = registries.findStructure("minecraft:desert_pyramid");
    assert(dpDef != nullptr);
    auto desertBiomes = std::make_shared<FixedBiomeSource>("minecraft:desert");
    NoiseBasedChunkGenerator dpGen(registries, *owSettings, desertBiomes);
    auto &dpState = dpGen.structureStateForSeed(kSeed);
    auto &dpRs = dpGen.randomStateForSeed(kSeed);

    std::optional<StructureStart> dpStart;
    for (int cx = 0; cx < 40 && !dpStart; ++cx) {
      for (int cz = 0; cz < 40 && !dpStart; ++cz) {
        dpStart = generateStructureStart(*dpDef, dpGen, dpRs, dpState, kSeed,
                                         ChunkTicketPos{cx, cz}, dpGen.minY(),
                                         dpGen.height());
      }
    }
    assert(dpStart && dpStart->isValid());
    StructurePiece dpPiece = dpStart->pieces[0];
    // Position pyramid so it crosses chunk boundary x=15|16 (width=21 -> x=6..26).
    const int dx = 6 - dpPiece.boundingBox.minX;
    const int dz = 2 - dpPiece.boundingBox.minZ;
    dpPiece.boundingBox = dpPiece.boundingBox.moved(dx, 0, dz);
    dpPiece.position.x += dx;
    dpPiece.position.z += dz;
    dpPiece.cachedHeightPosition = -1;
    dpPiece.extraData.clear();

    // Chunk 0 has ground Y=68 (firstAvailable=69); chunk 1 has ground Y=92.
    RegionFixture fix0(0, 0, -64, 384, kSeed);
    fix0.fillFloor(68, Blocks::SAND.defaultState());
    XoroshiroRandomSource rng0(333LL);
    XoroshiroRandomSource expectedRng0(333LL);
    const int expectedSink0 = -expectedRng0.nextInt(3);
    const int expectedSettledMinY = 69 + expectedSink0;
    placeStructurePieceBlocks(dpPiece, *templates, registries, *fix0.region,
                              chunkBoundsFor(0, 0, -64, 384), rng0);
    assert(dpPiece.hasCachedHeightPosition);
    assert(dpPiece.cachedHeightPosition == 69);
    assert(dpPiece.boundingBox.minY == expectedSettledMinY);

    RegionFixture fix1(1, 0, -64, 384, kSeed);
    fix1.fillFloor(92, Blocks::SAND.defaultState());
    XoroshiroRandomSource rng1(444LL);
    placeStructurePieceBlocks(dpPiece, *templates, registries, *fix1.region,
                              chunkBoundsFor(1, 0, -64, 384), rng1);
    assert(dpPiece.hasCachedHeightPosition);
    assert(dpPiece.cachedHeightPosition == 69);
    assert(dpPiece.boundingBox.minY == expectedSettledMinY);

    // Verify chunk 1 placed the pyramid apex rim (local y=9, ring 9..11) at the
    // exact same settled Y as chunk 0 (not sheared up to chunk 1's Y=92 ground!).
    assert(fix0.center->getBlockState(15, expectedSettledMinY + 9, 13)
               .is(Blocks::SANDSTONE));
    assert(fix1.center->getBlockState(16, expectedSettledMinY + 9, 13)
               .is(Blocks::SANDSTONE));
    assert(fix1.center->getBlockState(16, expectedSettledMinY + 10, 13)
               .is(Blocks::SAND));

    // S4B-P0-2 negative settled Y & canonical BB persistence:
    // Ground top at Y=0 (firstAvailable=1) with sink roll -2 -> settled minY = -1!
    // Must cache fitted state independently of Y sign, move canonical piece.boundingBox,
    // persist moved BB + TuffHasCachedH across NBT round-trip, and reuse in chunk 1.
    {
      std::int64_t sinkTwoSeed = 1;
      for (std::int64_t s = 1; s < 10000; ++s) {
        XoroshiroRandomSource probe(s);
        if (probe.nextInt(3) == 2) {
          sinkTwoSeed = s;
          break;
        }
      }
      {
        XoroshiroRandomSource verify(sinkTwoSeed);
        assert(verify.nextInt(3) == 2);
      }

      StructurePiece lowDp = dpStart->pieces[0];
      const int ldx = 6 - lowDp.boundingBox.minX;
      const int ldz = 2 - lowDp.boundingBox.minZ;
      lowDp.boundingBox = lowDp.boundingBox.moved(ldx, 0, ldz);
      lowDp.position.x += ldx;
      lowDp.position.z += ldz;
      lowDp.cachedHeightPosition = -1;
      lowDp.hasCachedHeightPosition = false;
      lowDp.extraData.clear();

      RegionFixture lowFix0(0, 0, -64, 384, kSeed);
      lowFix0.fillFloor(0, Blocks::SAND.defaultState());
      XoroshiroRandomSource lowRng0(sinkTwoSeed);
      placeStructurePieceBlocks(lowDp, *templates, registries, *lowFix0.region,
                                chunkBoundsFor(0, 0, -64, 384), lowRng0);
      assert(lowDp.hasCachedHeightPosition);
      assert(lowDp.cachedHeightPosition == 1);
      assert(lowDp.boundingBox.minY == -1);
      assert(lowDp.boundingBox.maxY == 13);

      // Save & reload via chunk structure NBT: BB must already be moved to minY=-1.
      ChunkStructureData csd;
      StructureStart st;
      st.structureId = "minecraft:desert_pyramid";
      st.chunkPos = {0, 0};
      st.pieces.push_back(lowDp);
      csd.starts[st.structureId] = st;
      const nbt::Tag encoded = encodeChunkStructureDataTag(&csd);
      const nbt::Tag *savedChild =
          &encoded.get("starts")
               ->get("minecraft:desert_pyramid")
               ->get("Children")
               ->asList()
               .at(0);
      assert(savedChild->get("BB")->asInts()[1] == -1);
      assert(savedChild->get("TuffHasCachedH")->asNumber() == 1);
      assert(savedChild->get("TuffCachedH")->asNumber() == 1);

      const ChunkStructureData decoded = decodeChunkStructureDataTag(encoded);
      const StructurePiece &reloaded =
          decoded.starts.at("minecraft:desert_pyramid").pieces.at(0);
      assert(reloaded.hasCachedHeightPosition);
      assert(reloaded.cachedHeightPosition == 1);
      assert(reloaded.boundingBox.minY == -1);

      // Chunk 1 has much higher ground (Y=40): must reuse canonical minY=-1 without re-fitting!
      RegionFixture lowFix1(1, 0, -64, 384, kSeed);
      lowFix1.fillFloor(40, Blocks::SAND.defaultState());
      XoroshiroRandomSource lowRng1(98765LL);
      placeStructurePieceBlocks(reloaded, *templates, registries,
                                *lowFix1.region,
                                chunkBoundsFor(1, 0, -64, 384), lowRng1);
      assert(reloaded.boundingBox.minY == -1);
      assert(lowFix0.center->getBlockState(15, -1 + 9, 13)
                 .is(Blocks::SANDSTONE));
      assert(lowFix1.center->getBlockState(16, -1 + 9, 13)
                 .is(Blocks::SANDSTONE));
    }

    // Also test negative pre-sink ground height (ground Y=-12 -> firstAvailable=-11, sink=-2 -> minY=-13).
    {
      std::int64_t sinkTwoSeed = 1;
      for (std::int64_t s = 1; s < 10000; ++s) {
        XoroshiroRandomSource probe(s);
        if (probe.nextInt(3) == 2) {
          sinkTwoSeed = s;
          break;
        }
      }
      StructurePiece negDp = dpStart->pieces[0];
      const int ndx = 6 - negDp.boundingBox.minX;
      const int ndz = 2 - negDp.boundingBox.minZ;
      negDp.boundingBox = negDp.boundingBox.moved(ndx, 0, ndz);
      negDp.position.x += ndx;
      negDp.position.z += ndz;
      negDp.cachedHeightPosition = -1;
      negDp.hasCachedHeightPosition = false;
      negDp.extraData.clear();

      RegionFixture negFix0(0, 0, -64, 384, kSeed);
      negFix0.fillFloor(-12, Blocks::SAND.defaultState());
      XoroshiroRandomSource negRng0(sinkTwoSeed);
      placeStructurePieceBlocks(negDp, *templates, registries, *negFix0.region,
                                chunkBoundsFor(0, 0, -64, 384), negRng0);
      assert(negDp.hasCachedHeightPosition);
      assert(negDp.cachedHeightPosition == -11);
      assert(negDp.boundingBox.minY == -13);

      ChunkStructureData csd;
      StructureStart st;
      st.structureId = "minecraft:desert_pyramid";
      st.chunkPos = {0, 0};
      st.pieces.push_back(negDp);
      csd.starts[st.structureId] = st;
      const ChunkStructureData decoded =
          decodeChunkStructureDataTag(encodeChunkStructureDataTag(&csd));
      const StructurePiece &reloaded =
          decoded.starts.at("minecraft:desert_pyramid").pieces.at(0);
      assert(reloaded.hasCachedHeightPosition);
      assert(reloaded.cachedHeightPosition == -11);
      assert(reloaded.boundingBox.minY == -13);
    }
  }
  std::cout << "[PASS] testScatteredFeatureHeightConsistency\n";
}

void testJigsawReplacementRotationAndMirror(
    const WorldgenRegistries &registries) {
  // S4B-P0-1: Jigsaw replacement final_state and RuleProcessor outputs must be
  // transformed by piece mirror + rotation AFTER processing (matching Java 26.1
  // StructureTemplate.placeInWorld:285).
  const std::filesystem::path tmpRoot =
      std::filesystem::temp_directory_path() / "tuff_jigsaw_rot_test";
  std::error_code ec;
  std::filesystem::remove_all(tmpRoot, ec);
  std::filesystem::create_directories(tmpRoot / "test");

  // Build a 1x1x1 template with a JIGSAW block whose final_state is
  // `minecraft:oak_stairs[facing=north,half=bottom]`.
  nbt::Tag tmplRoot = nbt::Tag::makeCompound();
  tmplRoot.put("size", nbt::Tag::makeList(3, {nbt::Tag::makeInt(1),
                                              nbt::Tag::makeInt(1),
                                              nbt::Tag::makeInt(1)}));
  nbt::Tag jigsawPal = nbt::Tag::makeCompound();
  jigsawPal.put("Name", nbt::Tag::makeString("minecraft:jigsaw"));
  nbt::Tag jigsawProps = nbt::Tag::makeCompound();
  jigsawProps.put("orientation", nbt::Tag::makeString("north_up"));
  jigsawPal.put("Properties", std::move(jigsawProps));
  tmplRoot.put("palette", nbt::Tag::makeList(10, {std::move(jigsawPal)}));

  nbt::Tag blockNbt = nbt::Tag::makeCompound();
  blockNbt.put("final_state",
               nbt::Tag::makeString("minecraft:oak_stairs[facing=north,half=bottom]"));
  blockNbt.put("name", nbt::Tag::makeString("minecraft:empty"));
  blockNbt.put("target", nbt::Tag::makeString("minecraft:empty"));
  blockNbt.put("pool", nbt::Tag::makeString("minecraft:empty"));
  blockNbt.put("joint", nbt::Tag::makeString("rollable"));

  nbt::Tag blockEntry = nbt::Tag::makeCompound();
  blockEntry.put("pos", nbt::Tag::makeList(3, {nbt::Tag::makeInt(0),
                                               nbt::Tag::makeInt(0),
                                               nbt::Tag::makeInt(0)}));
  blockEntry.put("state", nbt::Tag::makeInt(0));
  blockEntry.put("nbt", std::move(blockNbt));
  tmplRoot.put("blocks", nbt::Tag::makeList(10, {std::move(blockEntry)}));
  tmplRoot.put("entities", nbt::Tag::makeList(0));

  saved_data::writeGzipNbtAtomic(tmpRoot / "test" / "jigsaw_stairs.nbt",
                                 nbt::RootTag{"", std::move(tmplRoot)});

  StructureTemplateCache localCache(tmpRoot);
  struct Case {
    Rotation rot;
    Mirror mir;
    std::string_view expectedFacing;
  };
  const std::array<Case, 5> cases{{
      {Rotation::None, Mirror::None, "north"},
      {Rotation::Clockwise90, Mirror::None, "east"},
      {Rotation::Clockwise180, Mirror::None, "south"},
      {Rotation::Counterclockwise90, Mirror::None, "west"},
      {Rotation::Clockwise90, Mirror::LeftRight, "west"}, // north -> mirror LR -> south -> CW90 -> west
  }};
  for (const Case &c : cases) {
    RegionFixture fix(0, 0, -64, 384, 555LL);
    XoroshiroRandomSource rng(555LL);
    const bool placed = placeStructureTemplateWithProcessors(
        "minecraft:test/jigsaw_stairs", "minecraft:empty", Pos{4, 70, 4}, c.rot,
        c.mir, Pos{0, 0, 0}, chunkBoundsFor(0, 0, -64, 384),
        LiquidSettings::IgnoreWaterlogging, localCache, registries, *fix.region,
        rng, false);
    assert(placed);
    const BlockState st = fix.center->getBlockState(4, 70, 4);
    assert(st.is(Blocks::OAK_STAIRS));
    assert(st.getView("facing") == c.expectedFacing);
  }

  // Also verify RuleProcessor matches unrotated jigsaw replacement state and
  // rotates the replacement output_state on placement.
  {
    StructureProcessor ruleProc;
    ruleProc.kind = StructureProcessor::Kind::Rule;
    ProcessorRule rule;
    rule.inputPredicate.kind = RulePredicate::Kind::BlockStateMatch;
    rule.inputPredicate.matchState =
        Blocks::OAK_STAIRS.defaultState().with("facing", "north").with("half", "bottom");
    rule.inputPredicate.prepare();
    rule.locationPredicate.kind = RulePredicate::Kind::AlwaysTrue;
    rule.locationPredicate.prepare();
    rule.outputState =
        Blocks::STONE_BRICK_STAIRS.defaultState().with("facing", "east").with("half", "bottom");
    ruleProc.rules.push_back(std::move(rule));
    std::vector<StructureProcessor> procs{std::move(ruleProc)};

    RegionFixture fix(0, 0, -64, 384, 556LL);
    XoroshiroRandomSource rng(556LL);
    const bool placed = placeStructureTemplateWithCustomProcessors(
        "minecraft:test/jigsaw_stairs", procs, Pos{4, 70, 4},
        Rotation::Clockwise90, Mirror::None, Pos{0, 0, 0},
        chunkBoundsFor(0, 0, -64, 384), LiquidSettings::IgnoreWaterlogging,
        localCache, registries, *fix.region, rng, false, false);
    assert(placed);
    const BlockState st = fix.center->getBlockState(4, 70, 4);
    assert(st.is(Blocks::STONE_BRICK_STAIRS));
    // outputState east rotated CW90 -> south
    assert(st.getView("facing") == "south");
  }

  std::filesystem::remove_all(tmpRoot, ec);
  std::cout << "[PASS] testJigsawReplacementRotationAndMirror\n";
}

void testMinecartChestLoot(const std::filesystem::path &lootDir) {
  auto lootReg = std::make_shared<LootTableRegistry>();
  assert(lootReg->load(lootDir));
  assert(lootReg->find("minecraft:chests/abandoned_mineshaft") != nullptr);

  nbt::Tag entTag = nbt::Tag::makeCompound();
  entTag.put("id", nbt::Tag::makeString("minecraft:chest_minecart"));
  entTag.put("Pos", nbt::Tag::makeList(6, {nbt::Tag::makeDouble(8.5),
                                           nbt::Tag::makeDouble(32.5),
                                           nbt::Tag::makeDouble(8.5)}));
  entTag.put("Rotation", nbt::Tag::makeList(5, {nbt::Tag::makeFloat(0.0f),
                                                nbt::Tag::makeFloat(0.0f)}));
  entTag.put("UUID", nbt::Tag::makeIntArray({1, 2, 3, 4}));
  entTag.put("LootTable",
             nbt::Tag::makeString("minecraft:chests/abandoned_mineshaft"));
  entTag.put("LootTableSeed", nbt::Tag::makeLong(987654321LL));

  // 1. World with loaded loot tables materializes non-empty chest_minecart inventory
  {
    World world(-64, 320);
    world.setLootTables(lootReg);
    const entity_codec::DecodedGeneralEntity dec =
        entity_codec::decodeEntityNbt(world, entTag);
    assert(dec.status == entity_codec::DecodeStatus::Ok);
    assert(dec.entity != nullptr);
    auto *mc = dynamic_cast<MinecartChest *>(dec.entity.get());
    assert(mc != nullptr);

    int nonEmptySlots = 0;
    for (int i = 0; i < mc->containerSize(); ++i) {
      if (!mc->getContainerItem(i).empty())
        ++nonEmptySlots;
    }
    assert(nonEmptySlots > 0);

    // Round-trip save -> reload keeps the exact materialized items without re-rolling
    std::string err;
    const nbt::Tag saved = entity_codec::encodeEntityNbt(*mc, err);
    assert(err.empty() && !saved.isEnd());
    assert(saved.get("LootTable") == nullptr);
    assert(saved.get("Items") != nullptr && saved.get("Items")->isList());

    const entity_codec::DecodedGeneralEntity dec2 =
        entity_codec::decodeEntityNbt(world, saved);
    assert(dec2.status == entity_codec::DecodeStatus::Ok);
    auto *mc2 = dynamic_cast<MinecartChest *>(dec2.entity.get());
    assert(mc2 != nullptr);
    for (int i = 0; i < mc->containerSize(); ++i) {
      assert(mc2->getContainerItem(i).count == mc->getContainerItem(i).count);
      assert(mc2->getContainerItem(i).item() == mc->getContainerItem(i).item());
    }
  }

  // 2. World without loot tables preserves LootTable + LootTableSeed across save/load
  {
    World bareWorld(-64, 320);
    bareWorld.setLootTables(std::make_shared<LootTableRegistry>());
    const entity_codec::DecodedGeneralEntity dec =
        entity_codec::decodeEntityNbt(bareWorld, entTag);
    assert(dec.status == entity_codec::DecodeStatus::Ok);
    std::string err;
    const nbt::Tag saved = entity_codec::encodeEntityNbt(*dec.entity, err);
    assert(err.empty());
    assert(saved.get("LootTable") != nullptr &&
           saved.get("LootTable")->asStringView() ==
               "minecraft:chests/abandoned_mineshaft");
    assert(saved.get("LootTableSeed") != nullptr &&
           saved.get("LootTableSeed")->asNumber() == 987654321LL);
  }
  std::cout << "[PASS] testMinecartChestLoot\n";
}

void testStructureSerializationRoundTrip() {
  ChunkStructureData src;
  StructureStart st;
  st.structureId = "minecraft:trail_ruins";
  st.chunkPos = {12, -8};
  st.terrainAdjustment = TerrainAdjustment::BeardBox;
  st.references = 3;

  // PoolElement with junctions, inlineProcessors, poolChildren, referencePos
  StructurePiece p1;
  p1.kind = StructurePiece::Kind::PoolElement;
  p1.boundingBox = {192, 50, -128, 207, 70, -113};
  p1.position = Pos{192, 50, -128};
  p1.pivot = Pos{3, 0, 4};
  p1.referencePos = Pos{195, 52, -120};
  p1.rotation = Rotation::Clockwise180;
  p1.mirror = Mirror::FrontBack;
  p1.groundLevelDelta = -2;
  p1.rigidProjection = false;
  p1.overwriteAirOnly = true;
  p1.ignoreEntities = true;
  p1.liquidSettings = LiquidSettings::IgnoreWaterlogging;
  p1.templateId = "minecraft:trail_ruins/tower/tower_1";
  p1.processorListId = "minecraft:trail_ruins_houses_archaeology";
  p1.junctions.push_back(JigsawJunction{196, 51, -122, 2, false});

  StructureProcessor cap;
  cap.kind = StructureProcessor::Kind::Capped;
  cap.hasCapLimitProvider = true;
  cap.capLimitProvider = IntProvider::constant(4);
  StructureProcessor sub;
  sub.kind = StructureProcessor::Kind::Rule;
  ProcessorRule rule;
  rule.inputPredicate.kind = RulePredicate::Kind::BlockMatch;
  rule.inputPredicate.blockOrTag = "minecraft:gravel";
  rule.inputPredicate.prepare();
  rule.locationPredicate.kind = RulePredicate::Kind::AlwaysTrue;
  rule.positionPredicate.kind = PosRulePredicate::Kind::AxisAlignedLinearPos;
  rule.positionPredicate.axis = 1;
  rule.positionPredicate.minDist = 1;
  rule.positionPredicate.maxDist = 8;
  rule.positionPredicate.minChance = 0.8f;
  rule.positionPredicate.maxChance = 0.2f;
  rule.outputState = Blocks::SUSPICIOUS_GRAVEL.defaultState();
  rule.blockEntityModifier.kind = BlockEntityModifier::Kind::AppendLoot;
  rule.blockEntityModifier.lootTable = "minecraft:archaeology/trail_ruins_common";
  sub.rules.push_back(std::move(rule));
  cap.delegate.push_back(std::move(sub));
  p1.inlineProcessors.push_back(std::move(cap));

  StructurePiece::PoolChildElement ce;
  ce.isFeature = false;
  ce.overwriteAirOnly = true;
  ce.templateId = "minecraft:pillager_outpost/watchtower_overgrown";
  ce.processorListId = "minecraft:outpost_rot";
  ce.overrideLiquidSettings = LiquidSettings::IgnoreWaterlogging;
  p1.poolChildren.push_back(std::move(ce));
  st.pieces.push_back(std::move(p1));

  // SimpleBoxFill piece
  StructurePiece p2;
  p2.kind = StructurePiece::Kind::SimpleBoxFill;
  p2.boundingBox = {192, 48, -128, 200, 49, -120};
  p2.fillBlock = Blocks::STONE_BRICKS.defaultState();
  st.pieces.push_back(std::move(p2));

  // ProceduralPiece (BuriedTreasure + cachedHeightPosition)
  StructurePiece p3;
  p3.kind = StructurePiece::Kind::ProceduralPiece;
  p3.proceduralType = ProceduralPieceType::Igloo;
  p3.boundingBox = {192, 64, -128, 199, 69, -120};
  p3.position = Pos{192, 64, -128};
  p3.templateId = "minecraft:igloo/top";
  p3.cachedHeightPosition = 71;
  st.pieces.push_back(std::move(p3));

  src.starts[st.structureId] = std::move(st);

  const nbt::Tag tag = encodeChunkStructureDataTag(&src, nullptr);
  const ChunkStructureData dst = decodeChunkStructureDataTag(tag);

  auto it = dst.starts.find("minecraft:trail_ruins");
  assert(it != dst.starts.end());
  const StructureStart &ds = it->second;
  assert(ds.terrainAdjustment == TerrainAdjustment::BeardBox);
  assert(ds.pieces.size() == 3);

  const StructurePiece &dp1 = ds.pieces[0];
  assert(dp1.kind == StructurePiece::Kind::PoolElement);
  assert(dp1.position.x == 192 && dp1.position.y == 50 && dp1.position.z == -128);
  assert(dp1.pivot.x == 3 && dp1.pivot.y == 0 && dp1.pivot.z == 4);
  assert(dp1.referencePos.has_value() && dp1.referencePos->x == 195 &&
         dp1.referencePos->y == 52 && dp1.referencePos->z == -120);
  assert(dp1.rotation == Rotation::Clockwise180);
  assert(dp1.mirror == Mirror::FrontBack);
  assert(dp1.groundLevelDelta == -2);
  assert(!dp1.rigidProjection);
  assert(dp1.overwriteAirOnly);
  assert(dp1.ignoreEntities);
  assert(dp1.liquidSettings == LiquidSettings::IgnoreWaterlogging);
  assert(dp1.templateId == "minecraft:trail_ruins/tower/tower_1");
  assert(dp1.processorListId == "minecraft:trail_ruins_houses_archaeology");
  assert(dp1.junctions.size() == 1 && dp1.junctions[0].deltaY == 2 &&
         !dp1.junctions[0].destProjectionRigid);
  assert(dp1.inlineProcessors.size() == 1);
  assert(dp1.inlineProcessors[0].kind == StructureProcessor::Kind::Capped);
  assert(dp1.inlineProcessors[0].hasCapLimitProvider);
  assert(dp1.inlineProcessors[0].capLimitProvider.minInclusive == 4);
  assert(dp1.inlineProcessors[0].delegate.size() == 1);
  assert(dp1.inlineProcessors[0].delegate[0].rules.size() == 1);
  assert(dp1.inlineProcessors[0].delegate[0].rules[0].positionPredicate.kind ==
         PosRulePredicate::Kind::AxisAlignedLinearPos);
  assert(dp1.inlineProcessors[0].delegate[0].rules[0].outputState.is(
      Blocks::SUSPICIOUS_GRAVEL));
  assert(dp1.inlineProcessors[0].delegate[0].rules[0].blockEntityModifier.kind ==
         BlockEntityModifier::Kind::AppendLoot);
  assert(dp1.inlineProcessors[0]
             .delegate[0]
             .rules[0]
             .blockEntityModifier.lootTable ==
         "minecraft:archaeology/trail_ruins_common");
  assert(dp1.poolChildren.size() == 1);
  assert(dp1.poolChildren[0].templateId ==
         "minecraft:pillager_outpost/watchtower_overgrown");
  assert(dp1.poolChildren[0].overrideLiquidSettings ==
         LiquidSettings::IgnoreWaterlogging);

  const StructurePiece &dp2 = ds.pieces[1];
  assert(dp2.kind == StructurePiece::Kind::SimpleBoxFill);
  assert(dp2.fillBlock.is(Blocks::STONE_BRICKS));

  const StructurePiece &dp3 = ds.pieces[2];
  assert(dp3.kind == StructurePiece::Kind::ProceduralPiece);
  assert(dp3.proceduralType == ProceduralPieceType::Igloo);
  assert(dp3.cachedHeightPosition == 71);

  std::cout << "[PASS] testStructureSerializationRoundTrip\n";
}

// [S4B-P1-5] Village street RuleProcessor runs BEFORE GravityProcessor (TERRAIN_MATCHING)
void testVillageStreetProcessorBeforeGravity(
    const WorldgenRegistries &registries) {
  const StructureTemplateCache *templates = registries.templateCache();
  assert(templates != nullptr);
  const auto *tmpl =
      templates->getOrLoad("minecraft:village/plains/streets/straight_01");
  assert(tmpl != nullptr);

  auto countAtY = [](const ProtoChunk &pc, int y, const Block &blk) {
    int n = 0;
    for (int lx = 0; lx < 16; ++lx) {
      for (int lz = 0; lz < 16; ++lz) {
        if (pc.getBlockState(lx, y, lz).is(blk))
          ++n;
      }
    }
    return n;
  };

  // Case A: Terrain surface at y=60 is WATER, but piece anchor is at y=70 (AIR).
  // RuleProcessor runs first at y=70 (sees AIR, not WATER), so DIRT_PATH stays
  // DIRT_PATH/GRASS_BLOCK (zero OAK_PLANKS) even after GravityProcessor drops it to y=60.
  {
    RegionFixture fix(0, 0, -64, 384, 1001LL);
    fix.fillFloor(59, Blocks::DIRT.defaultState(),
                  std::make_pair(60, Blocks::WATER.defaultState()));
    StructurePiece piece;
    piece.kind = StructurePiece::Kind::PoolElement;
    piece.templateId = "minecraft:village/plains/streets/straight_01";
    piece.processorListId = "minecraft:street_plains";
    piece.rigidProjection = false;
    piece.position = Pos{2, 70, 2};
    piece.boundingBox = tmpl->boundingBox(piece.position, Rotation::None, Pos{},
                                          Mirror::None);
    XoroshiroRandomSource rng(1001LL);
    placeStructurePieceBlocks(piece, *templates, registries, *fix.region,
                              chunkBoundsFor(0, 0, -64, 384), rng);
    assert(countAtY(*fix.center, 60, Blocks::OAK_PLANKS) == 0);
    assert(countAtY(*fix.center, 60, Blocks::DIRT_PATH) > 0);
  }

  // Case B: Existing block at piece anchor y=60 is WATER, while WORLD_SURFACE_WG is STONE at y=65.
  // RuleProcessor runs first at y=60 (sees WATER -> converts DIRT_PATH to OAK_PLANKS),
  // then GravityProcessor projects the resulting OAK_PLANKS up to y=65.
  {
    RegionFixture fix(0, 0, -64, 384, 1002LL);
    fix.fillFloor(59, Blocks::DIRT.defaultState());
    for (int lx = 0; lx < 16; ++lx) {
      for (int lz = 0; lz < 16; ++lz) {
        fix.center->setBlockState(lx, 60, lz, Blocks::WATER.defaultState());
        fix.center->setBlockState(lx, 65, lz, Blocks::STONE.defaultState());
      }
    }
    StructurePiece piece;
    piece.kind = StructurePiece::Kind::PoolElement;
    piece.templateId = "minecraft:village/plains/streets/straight_01";
    piece.processorListId = "minecraft:street_plains";
    piece.rigidProjection = false;
    piece.position = Pos{2, 60, 2};
    piece.boundingBox = tmpl->boundingBox(piece.position, Rotation::None, Pos{},
                                          Mirror::None);
    XoroshiroRandomSource rng(1002LL);
    placeStructurePieceBlocks(piece, *templates, registries, *fix.region,
                              chunkBoundsFor(0, 0, -64, 384), rng);
    assert(countAtY(*fix.center, 65, Blocks::OAK_PLANKS) > 0);
  }

  std::cout << "[PASS] testVillageStreetProcessorBeforeGravity\n";
}

// [S4B-P1-6] CappedProcessor obeys its piece-wide limit across chunk borders
void testCappedProcessorPieceWideAcrossChunks(
    const WorldgenRegistries &registries) {
  const StructureTemplateCache *templates = registries.templateCache();
  assert(templates != nullptr);
  const auto *tmpl = templates->getOrLoad("minecraft:underwater_ruin/big_brick_1");
  assert(tmpl != nullptr);

  StructureProcessor ruleProc;
  ruleProc.kind = StructureProcessor::Kind::Rule;
  ProcessorRule rule;
  rule.inputPredicate.kind = RulePredicate::Kind::AlwaysTrue;
  rule.locationPredicate.kind = RulePredicate::Kind::AlwaysTrue;
  rule.outputState = Blocks::SUSPICIOUS_SAND.defaultState();
  ruleProc.rules.push_back(std::move(rule));

  StructureProcessor cappedProc;
  cappedProc.kind = StructureProcessor::Kind::Capped;
  cappedProc.capLimit = 3;
  cappedProc.delegate.push_back(std::move(ruleProc));
  const std::vector<StructureProcessor> procs{cappedProc};

  // Position piece so it straddles chunk (0, 0) and chunk (1, 0) (x = 15 | 16).
  const Pos piecePos{12, 64, 2};
  const BoundingBox bb =
      tmpl->boundingBox(piecePos, Rotation::None, Pos{}, Mirror::None);
  const int minCx = bb.minX >> 4;
  const int maxCx = bb.maxX >> 4;
  const int minCz = bb.minZ >> 4;
  const int maxCz = bb.maxZ >> 4;
  assert(maxCx > minCx); // verify the template actually spans multiple chunks

  auto countSuspicious = [](const ProtoChunk &pc) {
    int n = 0;
    const int bx0 = pc.pos().x << 4;
    const int bz0 = pc.pos().z << 4;
    for (int y = 64; y < 96; ++y) {
      for (int lx = 0; lx < 16; ++lx) {
        for (int lz = 0; lz < 16; ++lz) {
          if (pc.getBlockState(bx0 + lx, y, bz0 + lz)
                  .is(Blocks::SUSPICIOUS_SAND)) {
            ++n;
          }
        }
      }
    }
    return n;
  };

  constexpr std::int64_t kSeed = 7777LL;
  int totalSuspicious = 0;
  for (int cx = minCx; cx <= maxCx; ++cx) {
    for (int cz = minCz; cz <= maxCz; ++cz) {
      RegionFixture fix(cx, cz, -64, 384, kSeed);
      fix.fillFloor(63, Blocks::STONE.defaultState());
      XoroshiroRandomSource rng(kSeed);
      assert(placeStructureTemplateWithCustomProcessors(
          "minecraft:underwater_ruin/big_brick_1", procs, piecePos,
          Rotation::None, Mirror::None, Pos{}, chunkBoundsFor(cx, cz, -64, 384),
          LiquidSettings::ApplyWaterlogging, *templates, registries,
          *fix.region, rng, /*overwriteAirOnly=*/true));
      totalSuspicious += countSuspicious(*fix.center);
    }
  }
  // Piece-wide cap is 3 (if reset per chunk, each chunk would get up to 3).
  assert(totalSuspicious == 3);
  std::cout << "[PASS] testCappedProcessorPieceWideAcrossChunks (total="
            << totalSuspicious << ")\n";
}

// [S4B-P1-7] Mineshaft corridor persists hasPlacedSpider across chunk borders
void testMineshaftCorridorSingleSpiderSpawnerAcrossChunks(
    const WorldgenRegistries &registries) {
  const StructureTemplateCache *templates = registries.templateCache();
  assert(templates != nullptr);

  // East-oriented 5-section corridor (length 24) spanning x=10..34 across chunks (0,0) and (1,0).
  StructurePiece corridor;
  corridor.kind = StructurePiece::Kind::ProceduralPiece;
  corridor.proceduralType = ProceduralPieceType::MineshaftCorridor;
  corridor.orientation = Direction::East;
  corridor.boundingBox = BoundingBox{10, 30, 6, 34, 32, 8};
  corridor.flags = (1u << 1); // kFlagSpiderCorridor
  corridor.extraData = {5};

  auto countSpawners = [](const ProtoChunk &pc) {
    int n = 0;
    const int bx0 = pc.pos().x << 4;
    const int bz0 = pc.pos().z << 4;
    for (int y = 28; y <= 35; ++y) {
      for (int lx = 0; lx < 16; ++lx) {
        for (int lz = 0; lz < 16; ++lz) {
          if (pc.getBlockState(bx0 + lx, y, bz0 + lz).is(Blocks::SPAWNER))
            ++n;
        }
      }
    }
    return n;
  };

  RegionFixture fix0(0, 0, -64, 384, 2026LL);
  fix0.fillFloor(50, Blocks::STONE.defaultState());
  XoroshiroRandomSource rng0(2026LL);
  placeStructurePieceBlocks(corridor, *templates, registries, *fix0.region,
                            chunkBoundsFor(0, 0, -64, 384), rng0);
  const int spawners0 = countSpawners(*fix0.center);
  assert(spawners0 == 1);
  assert((corridor.flags & (1u << 2)) != 0u); // kFlagHasPlacedSpider persisted

  // Round-trip piece through chunk structure NBT to verify persistence.
  ChunkStructureData csd;
  StructureStart st;
  st.structureId = "minecraft:mineshaft";
  st.chunkPos = {0, 0};
  st.pieces.push_back(corridor);
  csd.starts[st.structureId] = st;
  const nbt::Tag encoded = encodeChunkStructureDataTag(&csd);
  const ChunkStructureData decoded = decodeChunkStructureDataTag(encoded);
  const StructurePiece &reloaded =
      decoded.starts.at("minecraft:mineshaft").pieces.at(0);
  assert((reloaded.flags & (1u << 2)) != 0u);

  RegionFixture fix1(1, 0, -64, 384, 2026LL);
  fix1.fillFloor(50, Blocks::STONE.defaultState());
  XoroshiroRandomSource rng1(2027LL);
  placeStructurePieceBlocks(reloaded, *templates, registries, *fix1.region,
                            chunkBoundsFor(1, 0, -64, 384), rng1);
  assert(countSpawners(*fix1.center) == 0);

  std::cout << "[PASS] testMineshaftCorridorSingleSpiderSpawnerAcrossChunks\n";
}

// [S4B-P1-8] Beached shipwreck rolls burial depth from placement rng & caches Y across chunks
void testBeachedShipwreckBurialDepthAndCrossChunkCache(
    const WorldgenRegistries &registries) {
  const StructureTemplateCache *templates = registries.templateCache();
  assert(templates != nullptr);
  const auto *tmpl =
      templates->getOrLoad("minecraft:shipwreck/rightsideup_full");
  assert(tmpl != nullptr);
  assert(tmpl->size.x <= 32 && tmpl->size.y <= 32);

  StructurePiece wreck;
  wreck.kind = StructurePiece::Kind::ProceduralPiece;
  wreck.proceduralType = ProceduralPieceType::Shipwreck;
  wreck.templateId = "minecraft:shipwreck/rightsideup_full";
  wreck.rotation = Rotation::None;
  wreck.mirror = Mirror::None;
  wreck.position = Pos{12, 90, 2};
  wreck.pivot = Pos{4, 0, 15};
  wreck.boundingBox = tmpl->boundingBox(wreck.position, wreck.rotation,
                                        wreck.pivot, wreck.mirror);
  wreck.variant = 1; // isBeached
  wreck.flags = 0u;  // not yet heightAdjusted

  constexpr std::int64_t kRngSeed = 424242LL;
  XoroshiroRandomSource oracleRng(kRngSeed);
  const int expectedBurialRoll = oracleRng.nextInt(3);
  const int expectedY = 64 - tmpl->size.y / 2 - expectedBurialRoll;

  RegionFixture fix0(0, 0, -64, 384, 5555LL);
  fix0.fillFloor(63, Blocks::SAND.defaultState());
  XoroshiroRandomSource rng0(kRngSeed);
  placeStructurePieceBlocks(wreck, *templates, registries, *fix0.region,
                            chunkBoundsFor(0, 0, -64, 384), rng0);
  assert((wreck.flags & 1u) != 0u);
  assert((wreck.flags & 2u) != 0u);
  assert(wreck.hasCachedHeightPosition);
  assert(wreck.cachedHeightPosition == expectedY);
  const BoundingBox expectedBB = tmpl->boundingBox(
      Pos{wreck.position.x, expectedY, wreck.position.z}, wreck.rotation,
      wreck.pivot, wreck.mirror);
  assert(wreck.boundingBox.minY == expectedBB.minY);
  assert(wreck.boundingBox.maxY == expectedBB.maxY);

  // Subsequent chunk has different terrain height (y=75); cached Y and shifted BB must be reused without re-rolling.
  RegionFixture fix1(1, 0, -64, 384, 5555LL);
  fix1.fillFloor(75, Blocks::SAND.defaultState());
  XoroshiroRandomSource rng1(999999LL);
  placeStructurePieceBlocks(wreck, *templates, registries, *fix1.region,
                            chunkBoundsFor(1, 0, -64, 384), rng1);
  assert(wreck.cachedHeightPosition == expectedY);
  assert(wreck.hasCachedHeightPosition);
  assert(wreck.boundingBox.minY == expectedBB.minY);
  assert(wreck.boundingBox.maxY == expectedBB.maxY);

  // NBT round-trip must preserve fitted BB, hasCachedHeightPosition, and cachedHeightPosition.
  {
    ChunkStructureData data;
    StructureStart start;
    start.structureId = "minecraft:shipwreck_beached";
    start.chunkPos = ChunkTicketPos{0, 0};
    start.pieces.push_back(wreck);
    data.starts.emplace(start.structureId, start);
    const nbt::Tag encoded = encodeChunkStructureDataTag(&data);
    const ChunkStructureData decoded = decodeChunkStructureDataTag(encoded);
    auto it = decoded.starts.find("minecraft:shipwreck_beached");
    assert(it != decoded.starts.end() && it->second.pieces.size() == 1);
    const StructurePiece &dp = it->second.pieces.front();
    assert(dp.hasCachedHeightPosition);
    assert(dp.cachedHeightPosition == expectedY);
    assert(dp.boundingBox.minY == expectedBB.minY);
    assert(dp.boundingBox.maxY == expectedBB.maxY);
  }

  // Backward compatibility: legacy save with flags=(1|2) and cachedHeightPosition but
  // hasCachedHeightPosition=false and unshifted BB must still reuse cachedHeightPosition and shift BB.
  {
    StructurePiece legacyWreck = wreck;
    legacyWreck.hasCachedHeightPosition = false;
    legacyWreck.boundingBox = tmpl->boundingBox(
        legacyWreck.position, legacyWreck.rotation, legacyWreck.pivot,
        legacyWreck.mirror);
    RegionFixture fixLegacy(0, 0, -64, 384, 5555LL);
    fixLegacy.fillFloor(80, Blocks::SAND.defaultState());
    XoroshiroRandomSource rngLegacy(111111LL);
    placeStructurePieceBlocks(legacyWreck, *templates, registries,
                              *fixLegacy.region,
                              chunkBoundsFor(0, 0, -64, 384), rngLegacy);
    assert(legacyWreck.hasCachedHeightPosition);
    assert(legacyWreck.cachedHeightPosition == expectedY);
    assert(legacyWreck.boundingBox.minY == expectedBB.minY);
    assert(legacyWreck.boundingBox.maxY == expectedBB.maxY);
  }

  std::cout << "[PASS] testBeachedShipwreckBurialDepthAndCrossChunkCache (y="
            << expectedY << ")\n";
}

// [S4B-P1-9] Ocean ruin samples live OceanFloorWG from region before slope check
void testOceanRuinLiveOceanFloorHeight(const WorldgenRegistries &registries) {
  const StructureTemplateCache *templates = registries.templateCache();
  assert(templates != nullptr);
  const auto *tmpl = templates->getOrLoad("minecraft:underwater_ruin/warm_1");
  assert(tmpl != nullptr);

  StructurePiece ruin;
  ruin.kind = StructurePiece::Kind::ProceduralPiece;
  ruin.proceduralType = ProceduralPieceType::OceanRuin;
  ruin.templateId = "minecraft:underwater_ruin/warm_1";
  ruin.rotation = Rotation::None;
  ruin.mirror = Mirror::None;
  ruin.position = Pos{4, 90, 4};
  ruin.pivot = Pos{0, 0, 0};
  ruin.boundingBox =
      tmpl->boundingBox(ruin.position, ruin.rotation, ruin.pivot, ruin.mirror);
  ruin.integrity = 1.0f;
  ruin.variant = 0; // warm, small
  // Deliberately stale height from StructureStarts; must be ignored in favor of live OceanFloorWG.
  ruin.extraData = {30};

  RegionFixture fix(0, 0, -64, 384, 31337LL);
  fix.fillFloor(55, Blocks::STONE.defaultState(),
                std::make_pair(62, Blocks::WATER.defaultState()));
  XoroshiroRandomSource rng(31337LL);
  placeStructurePieceBlocks(ruin, *templates, registries, *fix.region,
                            chunkBoundsFor(0, 0, -64, 384), rng);

  auto countRuinBlocksInBand = [](const ProtoChunk &pc, int yMin, int yMax) {
    int n = 0;
    for (int y = yMin; y <= yMax; ++y) {
      for (int lx = 0; lx < 16; ++lx) {
        for (int lz = 0; lz < 16; ++lz) {
          const BlockState st = pc.getBlockState(lx, y, lz);
          if (!st.isAir() && !st.is(Blocks::STONE) && !st.is(Blocks::WATER))
            ++n;
        }
      }
    }
    return n;
  };
  assert(countRuinBlocksInBand(*fix.center, 54, 65) > 0);
  assert(countRuinBlocksInBand(*fix.center, 25, 40) == 0);

  std::cout << "[PASS] testOceanRuinLiveOceanFloorHeight\n";
}

// [S4B-P1-10] Woodland mansion allays/mobs use region RNG and never consume piece placement rng
void testWoodlandMansionAllaysDoNotShiftPieceRng(
    const WorldgenRegistries &registries) {
  const StructureTemplateCache *templates = registries.templateCache();
  assert(templates != nullptr);
  const auto *tmpl = templates->getOrLoad("minecraft:woodland_mansion/2x2_a1");
  assert(tmpl != nullptr);

  StructurePiece piece;
  piece.kind = StructurePiece::Kind::ProceduralPiece;
  piece.proceduralType = ProceduralPieceType::WoodlandMansion;
  piece.templateId = "minecraft:woodland_mansion/2x2_a1";
  piece.rotation = Rotation::None;
  piece.mirror = Mirror::None;
  piece.position = Pos{0, 64, 0};
  piece.pivot = Pos{0, 0, 0};
  piece.boundingBox = tmpl->boundingBox(piece.position, piece.rotation,
                                        piece.pivot, piece.mirror);
  piece.overwriteAirOnly = false;
  piece.extraData = {64};

  const int minCx = piece.boundingBox.minX >> 4;
  const int maxCx = piece.boundingBox.maxX >> 4;
  const int minCz = piece.boundingBox.minZ >> 4;
  const int maxCz = piece.boundingBox.maxZ >> 4;

  constexpr std::int64_t kPieceSeed = 54321LL;
  XoroshiroRandomSource pieceRng(kPieceSeed);
  int chestMarkerCount = 0;
  int allayCount = 0;

  for (int cx = minCx; cx <= maxCx; ++cx) {
    for (int cz = minCz; cz <= maxCz; ++cz) {
      const BoundingBox clip = chunkBoundsFor(cx, cz, -64, 384);
      forEachTemplateDataMarker(
          piece.templateId, piece.position, piece.rotation, piece.mirror,
          piece.pivot, clip, *templates,
          [&](std::string_view metadata, Pos) {
            if (metadata.rfind("Chest", 0) == 0)
              ++chestMarkerCount;
          });
      RegionFixture fix(cx, cz, -64, 384, 88888LL);
      fix.fillFloor(63, Blocks::STONE.defaultState());
      placeStructurePieceBlocks(piece, *templates, registries, *fix.region,
                                clip, pieceRng);
      for (const nbt::Tag &e : fix.center->entities()) {
        if (const nbt::Tag *id = e.get("id");
            id && id->isString() && id->asStringView() == "minecraft:allay") {
          ++allayCount;
        }
      }
    }
  }
  assert(allayCount >= 4 && allayCount <= 12);

  // Advance an independent RNG only for any chest loot seeds; allay markers must consume 0 rolls.
  XoroshiroRandomSource expectedRng(kPieceSeed);
  for (int i = 0; i < chestMarkerCount; ++i)
    (void)expectedRng.nextLong();
  assert(pieceRng.nextLong() == expectedRng.nextLong());

  std::cout << "[PASS] testWoodlandMansionAllaysDoNotShiftPieceRng (allays="
            << allayCount << ", chests=" << chestMarkerCount << ")\n";
}

// [R-JIGSAW-1 & R-JIGSAW-2] JigsawReplacementProcessor void/invalid/missing-NBT
// semantics and LegacySinglePoolElement trailing STRUCTURE_AND_AIR filter.
void testJigsawVoidInvalidMissingNbtAndLegacyAir(
    const WorldgenRegistries &registries) {
  const std::filesystem::path tmpRoot =
      std::filesystem::temp_directory_path() / "tuff_jigsaw_r1_test";
  std::error_code ec;
  std::filesystem::remove_all(tmpRoot, ec);
  std::filesystem::create_directories(tmpRoot / "test");

  auto writeSingleJigsawTemplate =
      [&](const std::string &name, std::optional<std::string> finalState,
          bool includeNbt, bool includeCobbleNeighbor = false) {
        nbt::Tag tmplRoot = nbt::Tag::makeCompound();
        tmplRoot.put("size", nbt::Tag::makeList(
                                 3, {nbt::Tag::makeInt(includeCobbleNeighbor ? 2 : 1),
                                     nbt::Tag::makeInt(1),
                                     nbt::Tag::makeInt(1)}));
        nbt::Tag jigsawPal = nbt::Tag::makeCompound();
        jigsawPal.put("Name", nbt::Tag::makeString("minecraft:jigsaw"));
        nbt::Tag jigsawProps = nbt::Tag::makeCompound();
        jigsawProps.put("orientation", nbt::Tag::makeString("north_up"));
        jigsawPal.put("Properties", std::move(jigsawProps));

        std::vector<nbt::Tag> palEntries;
        palEntries.push_back(std::move(jigsawPal));
        if (includeCobbleNeighbor) {
          nbt::Tag cobblePal = nbt::Tag::makeCompound();
          cobblePal.put("Name", nbt::Tag::makeString("minecraft:cobblestone"));
          palEntries.push_back(std::move(cobblePal));
        }
        tmplRoot.put("palette", nbt::Tag::makeList(10, std::move(palEntries)));

        std::vector<nbt::Tag> blockEntries;
        nbt::Tag jEntry = nbt::Tag::makeCompound();
        jEntry.put("pos", nbt::Tag::makeList(
                              3, {nbt::Tag::makeInt(0), nbt::Tag::makeInt(0),
                                  nbt::Tag::makeInt(0)}));
        jEntry.put("state", nbt::Tag::makeInt(0));
        if (includeNbt) {
          nbt::Tag bnbt = nbt::Tag::makeCompound();
          if (finalState.has_value())
            bnbt.put("final_state", nbt::Tag::makeString(*finalState));
          bnbt.put("name", nbt::Tag::makeString("minecraft:empty"));
          bnbt.put("target", nbt::Tag::makeString("minecraft:empty"));
          bnbt.put("pool", nbt::Tag::makeString("minecraft:empty"));
          bnbt.put("joint", nbt::Tag::makeString("rollable"));
          jEntry.put("nbt", std::move(bnbt));
        }
        blockEntries.push_back(std::move(jEntry));
        if (includeCobbleNeighbor) {
          nbt::Tag cEntry = nbt::Tag::makeCompound();
          cEntry.put("pos", nbt::Tag::makeList(
                                3, {nbt::Tag::makeInt(1), nbt::Tag::makeInt(0),
                                    nbt::Tag::makeInt(0)}));
          cEntry.put("state", nbt::Tag::makeInt(1));
          blockEntries.push_back(std::move(cEntry));
        }
        tmplRoot.put("blocks", nbt::Tag::makeList(10, std::move(blockEntries)));
        tmplRoot.put("entities", nbt::Tag::makeList(0));
        saved_data::writeGzipNbtAtomic(tmpRoot / "test" / (name + ".nbt"),
                                       nbt::RootTag{"", std::move(tmplRoot)});
      };

  writeSingleJigsawTemplate("jigsaw_void", "minecraft:structure_void", true);
  writeSingleJigsawTemplate("jigsaw_bad_block", "minecraft:not_a_real_block", true);
  writeSingleJigsawTemplate("jigsaw_bad_prop",
                            "minecraft:oak_stairs[facing=invalid_dir]", true);
  writeSingleJigsawTemplate("jigsaw_no_nbt", std::nullopt, false);
  writeSingleJigsawTemplate("jigsaw_legacy_air", "minecraft:air", true, true);

  StructureTemplateCache localCache(tmpRoot);
  const BoundingBox clip = chunkBoundsFor(0, 0, -64, 384);

  // R-JIGSAW-1a: final_state = minecraft:structure_void drops block -> preserves terrain.
  {
    RegionFixture fix(0, 0, -64, 384, 701LL);
    fix.center->setBlockState(4, 70, 4, Blocks::DIAMOND_BLOCK.defaultState());
    XoroshiroRandomSource rng(701LL);
    (void)placeStructureTemplateWithProcessors(
        "minecraft:test/jigsaw_void", "minecraft:empty", Pos{4, 70, 4},
        Rotation::None, Mirror::None, Pos{0, 0, 0}, clip,
        LiquidSettings::IgnoreWaterlogging, localCache, registries, *fix.region,
        rng, false);
    assert(fix.center->getBlockState(4, 70, 4).is(Blocks::DIAMOND_BLOCK));
  }

  // R-JIGSAW-1b: invalid final_state (unknown block or bad property) drops block -> preserves terrain.
  for (std::string_view tid :
       {"minecraft:test/jigsaw_bad_block", "minecraft:test/jigsaw_bad_prop"}) {
    RegionFixture fix(0, 0, -64, 384, 702LL);
    fix.center->setBlockState(4, 70, 4, Blocks::EMERALD_BLOCK.defaultState());
    XoroshiroRandomSource rng(702LL);
    (void)placeStructureTemplateWithProcessors(
        tid, "minecraft:empty", Pos{4, 70, 4}, Rotation::None, Mirror::None,
        Pos{0, 0, 0}, clip, LiquidSettings::IgnoreWaterlogging, localCache,
        registries, *fix.region, rng, false);
    assert(fix.center->getBlockState(4, 70, 4).is(Blocks::EMERALD_BLOCK));
  }

  // R-JIGSAW-1c: jigsaw block with missing NBT is preserved as Blocks::JIGSAW.
  {
    RegionFixture fix(0, 0, -64, 384, 703LL);
    fix.center->setBlockState(4, 70, 4, Blocks::GOLD_BLOCK.defaultState());
    XoroshiroRandomSource rng(703LL);
    assert(placeStructureTemplateWithProcessors(
        "minecraft:test/jigsaw_no_nbt", "minecraft:empty", Pos{4, 70, 4},
        Rotation::None, Mirror::None, Pos{0, 0, 0}, clip,
        LiquidSettings::IgnoreWaterlogging, localCache, registries, *fix.region,
        rng, false));
    assert(fix.center->getBlockState(4, 70, 4).is(Blocks::JIGSAW));
  }

  // R-JIGSAW-2: LegacySinglePoolElement (`overwriteAirOnly = true`) appends
  // `BlockIgnoreProcessor.STRUCTURE_AND_AIR` at the END of the processor chain,
  // so a jigsaw connector with `final_state = "minecraft:air"` does NOT erase terrain!
  {
    RegionFixture fixLegacy(0, 0, -64, 384, 704LL);
    fixLegacy.center->setBlockState(4, 70, 4, Blocks::GRASS_BLOCK.defaultState());
    fixLegacy.center->setBlockState(5, 70, 4, Blocks::GRASS_BLOCK.defaultState());
    XoroshiroRandomSource rngLegacy(704LL);
    assert(placeStructureTemplateWithCustomProcessors(
        "minecraft:test/jigsaw_legacy_air", {}, Pos{4, 70, 4}, Rotation::None,
        Mirror::None, Pos{0, 0, 0}, clip, LiquidSettings::IgnoreWaterlogging,
        localCache, registries, *fixLegacy.region, rngLegacy,
        /*overwriteAirOnly=*/true));
    assert(fixLegacy.center->getBlockState(4, 70, 4).is(Blocks::GRASS_BLOCK));
    assert(fixLegacy.center->getBlockState(5, 70, 4).is(Blocks::COBBLESTONE));

    // Contrast: SinglePoolElement (`overwriteAirOnly = false`) writes AIR from jigsaw final_state.
    RegionFixture fixSingle(0, 0, -64, 384, 704LL);
    fixSingle.center->setBlockState(4, 70, 4, Blocks::GRASS_BLOCK.defaultState());
    fixSingle.center->setBlockState(5, 70, 4, Blocks::GRASS_BLOCK.defaultState());
    XoroshiroRandomSource rngSingle(704LL);
    assert(placeStructureTemplateWithCustomProcessors(
        "minecraft:test/jigsaw_legacy_air", {}, Pos{4, 70, 4}, Rotation::None,
        Mirror::None, Pos{0, 0, 0}, clip, LiquidSettings::IgnoreWaterlogging,
        localCache, registries, *fixSingle.region, rngSingle,
        /*overwriteAirOnly=*/false));
    assert(fixSingle.center->getBlockState(4, 70, 4).is(Blocks::AIR));
    assert(fixSingle.center->getBlockState(5, 70, 4).is(Blocks::COBBLESTONE));
  }

  std::filesystem::remove_all(tmpRoot, ec);
  std::cout << "[PASS] testJigsawVoidInvalidMissingNbtAndLegacyAir\n";
}

// [S4B-P1-9 + Track 4-B P2] Ocean ruin slope scan passes through flowing water
// (`FluidTags.WATER`) AND archaeology uses `AppendLoot` modifier positional RNG.
void testOceanRuinFlowingWaterSlopeAndAppendLootSeed(
    const WorldgenRegistries &registries) {
  const StructureTemplateCache *templates = registries.templateCache();
  assert(templates != nullptr);
  const auto *tmpl = templates->getOrLoad("minecraft:underwater_ruin/warm_1");
  assert(tmpl != nullptr);

  StructurePiece ruin;
  ruin.kind = StructurePiece::Kind::ProceduralPiece;
  ruin.proceduralType = ProceduralPieceType::OceanRuin;
  ruin.templateId = "minecraft:underwater_ruin/warm_1";
  ruin.rotation = Rotation::None;
  ruin.mirror = Mirror::None;
  ruin.position = Pos{2, 90, 2};
  ruin.pivot = Pos{0, 0, 0};
  ruin.boundingBox =
      tmpl->boundingBox(ruin.position, ruin.rotation, ruin.pivot, ruin.mirror);
  ruin.integrity = 1.0f;
  ruin.variant = 0; // warm, small

  // Build seabed at y=55 at the anchor (2, *, 2), but carve a depression down to y=45
  // across the rest of the footprint filled with FLOWING water (level=3).
  RegionFixture fix(0, 0, -64, 384, 41414LL);
  fix.fillFloor(45, Blocks::STONE.defaultState(),
                std::make_pair(62, Blocks::WATER.defaultState()));
  const BlockState flowingWater = Blocks::WATER.defaultState().with("level", "3");
  for (int x = 2; x < 2 + tmpl->size.x; ++x) {
    for (int z = 2; z < 2 + tmpl->size.z; ++z) {
      if (x == 2 && z == 2) {
        for (int y = 46; y <= 55; ++y)
          fix.center->setBlockState(x, y, z, Blocks::STONE.defaultState(), true);
      } else {
        for (int y = 46; y <= 55; ++y)
          fix.center->setBlockState(x, y, z, flowingWater, true);
      }
    }
  }

  XoroshiroRandomSource rng(41414LL);
  placeStructurePieceBlocks(ruin, *templates, registries, *fix.region,
                            chunkBoundsFor(0, 0, -64, 384), rng);

  // Because slope scan traverses flowing water, minY drops to 45 -> ruin places at y=46!
  int blocksInDepression = 0;
  for (int y = 46; y <= 49; ++y) {
    for (int lx = 2; lx < 2 + tmpl->size.x; ++lx) {
      for (int lz = 2; lz < 2 + tmpl->size.z; ++lz) {
        const BlockState st = fix.center->getBlockState(lx, y, lz);
        if (!st.isAir() && !st.is(Blocks::STONE) && !st.is(Blocks::WATER))
          ++blocksInDepression;
      }
    }
  }
  assert(blocksInDepression > 0);

  // Check archaeology suspicious sand pending block entities use RuleProcessor's
  // positional LegacyRandomSource -> AppendLoot nextLong(), NOT packed blockPosAsLong!
  int archyChecked = 0;
  for (const nbt::Tag &be : fix.center->pendingBlockEntities()) {
    const nbt::Tag *idTag = be.get("id");
    if (idTag && idTag->isString() &&
        idTag->asStringView() == "minecraft:brushable_block") {
      const nbt::Tag *ltTag = be.get("LootTable");
      const nbt::Tag *seedTag = be.get("LootTableSeed");
      assert(ltTag && ltTag->isString() &&
             ltTag->asStringView() == "minecraft:archaeology/ocean_ruin_warm");
      assert(seedTag != nullptr);
      const int bx = static_cast<int>(be.get("x")->asNumber());
      const int by = static_cast<int>(be.get("y")->asNumber());
      const int bz = static_cast<int>(be.get("z")->asNumber());
      LegacyRandomSource expectedPosRng(positionalSeedHash(bx, by, bz));
      const std::int64_t expectedSeed = expectedPosRng.nextLong();
      assert(seedTag->asNumber() == expectedSeed);
      ++archyChecked;
    }
  }
  assert(archyChecked > 0);
  std::cout << "[PASS] testOceanRuinFlowingWaterSlopeAndAppendLootSeed (archy="
            << archyChecked << ")\n";
}

// [S4B-P1-10 + Mansion Vindicator Axe] Vindicators equip iron_axe and multiple
// mansion pieces in the same chunk share a single continuously advancing region RNG.
void testWoodlandMansionVindicatorAxeAndSharedRegionRng(
    const WorldgenRegistries &registries) {
  const StructureTemplateCache *templates = registries.templateCache();
  assert(templates != nullptr);
  const auto *tmpl = templates->getOrLoad("minecraft:woodland_mansion/1x2_a1");
  assert(tmpl != nullptr);

  // Locate the chunk containing the "Warrior" marker when anchored at (0, 64, 0).
  const BoundingBox fullBB =
      tmpl->boundingBox(Pos{0, 64, 0}, Rotation::None, Pos{0, 0, 0}, Mirror::None);
  Pos warriorPos{};
  bool foundWarriorMarker = false;
  forEachTemplateDataMarker(
      "minecraft:woodland_mansion/1x2_a1", Pos{0, 64, 0}, Rotation::None,
      Mirror::None, Pos{0, 0, 0}, fullBB, *templates,
      [&](std::string_view metadata, Pos worldPos) {
        if (metadata == "Warrior" && !foundWarriorMarker) {
          warriorPos = worldPos;
          foundWarriorMarker = true;
        }
      });
  assert(foundWarriorMarker);

  const int cx = warriorPos.x >> 4;
  const int cz = warriorPos.z >> 4;
  const BoundingBox clip = chunkBoundsFor(cx, cz, -64, 384);

  auto makeMansionPiece = [&](int anchorY) {
    StructurePiece p;
    p.kind = StructurePiece::Kind::ProceduralPiece;
    p.proceduralType = ProceduralPieceType::WoodlandMansion;
    p.templateId = "minecraft:woodland_mansion/1x2_a1";
    p.rotation = Rotation::None;
    p.mirror = Mirror::None;
    p.position = Pos{0, anchorY, 0};
    p.pivot = Pos{0, 0, 0};
    p.boundingBox =
        tmpl->boundingBox(p.position, p.rotation, p.pivot, p.mirror);
    p.overwriteAirOnly = false;
    p.extraData = {anchorY};
    return p;
  };

  // Place TWO mansion pieces stacked vertically in the SAME WorldGenRegion chunk.
  constexpr std::int64_t kWorldSeed = 777123LL;
  RegionFixture fix(cx, cz, -64, 384, kWorldSeed);
  fix.fillFloor(63, Blocks::STONE.defaultState());
  XoroshiroRandomSource pieceRng(999111LL);

  const StructurePiece piece1 = makeMansionPiece(64);
  const StructurePiece piece2 = makeMansionPiece(96);
  placeStructurePieceBlocks(piece1, *templates, registries, *fix.region, clip,
                            pieceRng);
  placeStructurePieceBlocks(piece2, *templates, registries, *fix.region, clip,
                            pieceRng);

  // Compute exact continuous WorldGenRegion RNG oracle across both Vindicators.
  AnyRandomSource oracleRng =
      XoroshiroRandomSource(kWorldSeed)
          .forkPositional()
          .fromHashOf("minecraft:worldgen_region_random")
          .forkPositional()
          .at(cx << 4, 0, cz << 4);
  std::vector<double> expectedBonuses;
  for (int i = 0; i < 2; ++i) {
    const double tri =
        (oracleRng.nextDouble() - oracleRng.nextDouble()) * 0.11485000000000001;
    (void)oracleRng.nextFloat(); // leftHanded
    (void)oracleRng.nextFloat(); // enchantSpawnedWeapon check
    expectedBonuses.push_back(tri);
  }

  World world(-64, 320);
  std::vector<double> actualBonuses;
  for (const nbt::Tag &entTag : fix.center->entities()) {
    const nbt::Tag *idTag = entTag.get("id");
    if (!idTag || !idTag->isString() ||
        idTag->asStringView() != "minecraft:vindicator") {
      continue;
    }
    const entity_codec::DecodedGeneralEntity decoded =
        entity_codec::decodeEntityNbt(world, entTag);
    assert(decoded.status == entity_codec::DecodeStatus::Ok);
    auto *v = dynamic_cast<Vindicator *>(decoded.entity.get());
    assert(v != nullptr);
    // Must equip minecraft:iron_axe in main hand!
    const ItemStack &mainHand = v->getItemBySlot(EquipmentSlot::MainHand);
    assert(!mainHand.empty());
    assert(mainHand.is(Items::IRON_AXE));

    const AttributeInstance *fr =
        v->attributes().getInstance(AttributeId::FollowRange);
    assert(fr != nullptr);
    const std::optional<AttributeModifier> mod =
        fr->getModifier(Mob::kRandomSpawnBonusId);
    assert(mod.has_value());
    actualBonuses.push_back(mod->amount);
  }

  assert(actualBonuses.size() == 2);
  assert(std::abs(actualBonuses[0] - expectedBonuses[0]) < 1e-12);
  assert(std::abs(actualBonuses[1] - expectedBonuses[1]) < 1e-12);
  assert(std::abs(actualBonuses[0] - actualBonuses[1]) > 1e-12);

  std::cout << "[PASS] testWoodlandMansionVindicatorAxeAndSharedRegionRng\n";
}

// [Track 4-B P1] Template second-pass waterlogging waterlogs blocks beside
// external source water (with 0-delay fluid tick) while ignoring template-placed source water.
void testTemplateSecondPassWaterlogging(const WorldgenRegistries &registries) {
  const std::filesystem::path tmpRoot =
      std::filesystem::temp_directory_path() / "tuff_waterlog_r2_test";
  std::error_code ec;
  std::filesystem::remove_all(tmpRoot, ec);
  std::filesystem::create_directories(tmpRoot / "test");

  nbt::Tag tmplRoot = nbt::Tag::makeCompound();
  tmplRoot.put("size", nbt::Tag::makeList(
                           3, {nbt::Tag::makeInt(5), nbt::Tag::makeInt(1),
                               nbt::Tag::makeInt(1)}));

  nbt::Tag stairsPal = nbt::Tag::makeCompound();
  stairsPal.put("Name", nbt::Tag::makeString("minecraft:oak_stairs"));
  nbt::Tag stairsProps = nbt::Tag::makeCompound();
  stairsProps.put("facing", nbt::Tag::makeString("north"));
  stairsProps.put("half", nbt::Tag::makeString("bottom"));
  stairsProps.put("shape", nbt::Tag::makeString("straight"));
  stairsProps.put("waterlogged", nbt::Tag::makeString("false"));
  stairsPal.put("Properties", std::move(stairsProps));

  nbt::Tag waterPal = nbt::Tag::makeCompound();
  waterPal.put("Name", nbt::Tag::makeString("minecraft:water"));
  nbt::Tag waterProps = nbt::Tag::makeCompound();
  waterProps.put("level", nbt::Tag::makeString("0"));
  waterPal.put("Properties", std::move(waterProps));

  nbt::Tag stonePal = nbt::Tag::makeCompound();
  stonePal.put("Name", nbt::Tag::makeString("minecraft:stone"));

  std::vector<nbt::Tag> palEntries;
  palEntries.push_back(std::move(stairsPal)); // 0
  palEntries.push_back(std::move(waterPal));  // 1
  palEntries.push_back(std::move(stonePal));  // 2
  tmplRoot.put("palette", nbt::Tag::makeList(10, std::move(palEntries)));

  auto makeBlock = [](int x, int y, int z, int stateIdx) {
    nbt::Tag b = nbt::Tag::makeCompound();
    b.put("pos", nbt::Tag::makeList(
                     3, {nbt::Tag::makeInt(x), nbt::Tag::makeInt(y),
                         nbt::Tag::makeInt(z)}));
    b.put("state", nbt::Tag::makeInt(stateIdx));
    return b;
  };
  // x=0: stairs (touches external source water at x=-1)
  // x=1: stairs (chained to x=0 -> propagates in Pass 2)
  // x=2: stone (barrier)
  // x=3: template-placed source water (lockedFluid!)
  // x=4: stairs (touches ONLY locked template water -> MUST remain dry)
  std::vector<nbt::Tag> blocks;
  blocks.push_back(makeBlock(0, 0, 0, 0));
  blocks.push_back(makeBlock(1, 0, 0, 0));
  blocks.push_back(makeBlock(2, 0, 0, 2));
  blocks.push_back(makeBlock(3, 0, 0, 1));
  blocks.push_back(makeBlock(4, 0, 0, 0));
  tmplRoot.put("blocks", nbt::Tag::makeList(10, std::move(blocks)));
  tmplRoot.put("entities", nbt::Tag::makeList(0));
  saved_data::writeGzipNbtAtomic(tmpRoot / "test" / "waterlog_pass2.nbt",
                                 nbt::RootTag{"", std::move(tmplRoot)});

  StructureTemplateCache localCache(tmpRoot);
  RegionFixture fix(0, 0, -64, 384, 6060LL);
  // Pre-existing external source water at (4, 70, 5); template anchored at (5, 70, 5).
  fix.center->setBlockState(4, 70, 5, Blocks::WATER.defaultState());
  XoroshiroRandomSource rng(6060LL);
  assert(placeStructureTemplateWithProcessors(
      "minecraft:test/waterlog_pass2", "minecraft:empty", Pos{5, 70, 5},
      Rotation::None, Mirror::None, Pos{0, 0, 0},
      chunkBoundsFor(0, 0, -64, 384), LiquidSettings::ApplyWaterlogging,
      localCache, registries, *fix.region, rng, false));

  const BlockState s0 = fix.center->getBlockState(5, 70, 5);
  const BlockState s1 = fix.center->getBlockState(6, 70, 5);
  const BlockState s4 = fix.center->getBlockState(9, 70, 5);
  assert(s0.is(Blocks::OAK_STAIRS) && s0.getView("waterlogged") == "true");
  assert(s1.is(Blocks::OAK_STAIRS) && s1.getView("waterlogged") == "true");
  assert(s4.is(Blocks::OAK_STAIRS) && s4.getView("waterlogged") == "false");

  bool tickAt5 = false;
  bool tickAt6 = false;
  for (const auto &ft : fix.center->fluidTicks()) {
    if (ft.id == "minecraft:water" && ft.y == 70 && ft.z == 5 && ft.delay == 0) {
      if (ft.x == 5)
        tickAt5 = true;
      if (ft.x == 6)
        tickAt6 = true;
    }
  }
  assert(tickAt5 && tickAt6);

  std::filesystem::remove_all(tmpRoot, ec);
  std::cout << "[PASS] testTemplateSecondPassWaterlogging\n";
}

// [Track 4-B P2] StructureTemplate sorts blocks by full non-dynamic collision shape
// (glass & ice into fullBlocks; stairs & dynamic shulker_box into otherBlocks; NBT last).
void testTemplateBlockSortOrderFullNonDynamicCollision() {
  const std::filesystem::path tmpRoot =
      std::filesystem::temp_directory_path() / "tuff_sort_r2_test";
  std::error_code ec;
  std::filesystem::remove_all(tmpRoot, ec);
  std::filesystem::create_directories(tmpRoot);
  const std::filesystem::path file = tmpRoot / "sort_test.nbt";

  nbt::Tag tmplRoot = nbt::Tag::makeCompound();
  tmplRoot.put("size", nbt::Tag::makeList(
                           3, {nbt::Tag::makeInt(5), nbt::Tag::makeInt(1),
                               nbt::Tag::makeInt(1)}));
  auto palOf = [](std::string name) {
    nbt::Tag p = nbt::Tag::makeCompound();
    p.put("Name", nbt::Tag::makeString(std::move(name)));
    return p;
  };
  std::vector<nbt::Tag> pal;
  pal.push_back(palOf("minecraft:oak_stairs"));  // 0: partial -> other
  pal.push_back(palOf("minecraft:glass"));       // 1: non-conductor full cube -> full
  pal.push_back(palOf("minecraft:ice"));         // 2: non-conductor full cube -> full
  pal.push_back(palOf("minecraft:shulker_box")); // 3: dynamicShape -> other
  pal.push_back(palOf("minecraft:chest"));       // 4: with NBT -> entity
  tmplRoot.put("palette", nbt::Tag::makeList(10, std::move(pal)));

  auto makeBlock = [](int x, int stateIdx, bool withNbt = false) {
    nbt::Tag b = nbt::Tag::makeCompound();
    b.put("pos", nbt::Tag::makeList(
                     3, {nbt::Tag::makeInt(x), nbt::Tag::makeInt(0),
                         nbt::Tag::makeInt(0)}));
    b.put("state", nbt::Tag::makeInt(stateIdx));
    if (withNbt) {
      nbt::Tag bn = nbt::Tag::makeCompound();
      bn.put("id", nbt::Tag::makeString("minecraft:chest"));
      b.put("nbt", std::move(bn));
    }
    return b;
  };
  std::vector<nbt::Tag> blocks;
  blocks.push_back(makeBlock(0, 0));
  blocks.push_back(makeBlock(1, 1));
  blocks.push_back(makeBlock(2, 2));
  blocks.push_back(makeBlock(3, 3));
  blocks.push_back(makeBlock(4, 4, true));
  tmplRoot.put("blocks", nbt::Tag::makeList(10, std::move(blocks)));
  tmplRoot.put("entities", nbt::Tag::makeList(0));
  saved_data::writeGzipNbtAtomic(file, nbt::RootTag{"", std::move(tmplRoot)});

  const StructureTemplate loaded = StructureTemplate::loadFromGzipNbtFile(file);
  assert(loaded.palettes.size() == 1);
  const auto &ordered = loaded.palettes[0].blocks;
  assert(ordered.size() == 5);
  // Group 1 (full non-dynamic collision): glass (x=1), ice (x=2)
  assert(ordered[0].state.is(Blocks::GLASS));
  assert(ordered[1].state.is(Blocks::ICE));
  // Group 2 (other / dynamic): oak_stairs (x=0), shulker_box (x=3)
  assert(ordered[2].state.is(Blocks::OAK_STAIRS));
  assert(ordered[3].state.is(Blocks::SHULKER_BOX));
  // Group 3 (block entities): chest (x=4)
  assert(ordered[4].state.is(Blocks::CHEST));

  std::filesystem::remove_all(tmpRoot, ec);
  std::cout << "[PASS] testTemplateBlockSortOrderFullNonDynamicCollision\n";
}

// [Track 4-B P2] Desert pyramid cellar stair variant & collapsed roof use region RNG,
// keeping sink depth and chest loot on placement rng.
void testDesertPyramidCellarUsesRegionRng(const WorldgenRegistries &registries) {
  const StructureTemplateCache *templates = registries.templateCache();
  assert(templates != nullptr);

  StructurePiece pyr;
  pyr.kind = StructurePiece::Kind::ProceduralPiece;
  pyr.proceduralType = ProceduralPieceType::DesertPyramid;
  pyr.orientation = Direction::South;
  pyr.position = Pos{0, 64, 0};
  pyr.boundingBox = makePieceBoundingBox(0, 64, 0, Direction::South, 21, 15, 21);

  constexpr std::int64_t kWorldSeed = 246810LL;
  constexpr std::int64_t kPlaceSeed = 135791LL;

  // Place chunk (0, 0) covering treasure chamber chests (10+-2, -11, 10+-2)
  // AND part of collapsed roof (x=14..15, y=0, z=11..15).
  RegionFixture fix0(0, 0, -64, 384, kWorldSeed);
  fix0.fillFloor(63, Blocks::SAND.defaultState());
  XoroshiroRandomSource placeRng(kPlaceSeed);
  placeStructurePieceBlocks(pyr, *templates, registries, *fix0.region,
                            chunkBoundsFor(0, 0, -64, 384), placeRng);

  // Placement rng in chunk (0,0) should advance ONLY by:
  // 1 nextInt(3) (sinkOffset) + 4 nextLong() (all 4 chests at x=8..12, z=8..12 lie in chunk (0,0)).
  XoroshiroRandomSource oraclePlace(kPlaceSeed);
  (void)oraclePlace.nextInt(3);
  for (int i = 0; i < 4; ++i)
    (void)oraclePlace.nextLong();
  assert(placeRng.nextLong() == oraclePlace.nextLong());

  // Verify collapsed roof blocks in chunk (0, 0) match regionRng (excluding the 1 suspicious_sand roof block).
  {
    AnyRandomSource oracleRegion0 =
        XoroshiroRandomSource(kWorldSeed)
            .forkPositional()
            .fromHashOf("minecraft:worldgen_region_random")
            .forkPositional()
            .at(0, 0, 0);
    (void)oracleRegion0.nextBoolean(); // cellar stair variant
    int checkedRoof = 0;
    for (int rx = 14; rx <= 18; ++rx) {
      for (int rz = 11; rz <= 15; ++rz) {
        const bool expectSandstone = (oracleRegion0.nextFloat() < 0.33f);
        const Pos wp = getWorldPos(pyr, rx, 0, rz);
        if (wp.x >= 0 && wp.x <= 15 && wp.z >= 0 && wp.z <= 15) {
          const BlockState st = fix0.center->getBlockState(wp.x, wp.y, wp.z);
          if (!st.is(Blocks::SUSPICIOUS_SAND)) {
            assert(st.is(expectSandstone ? Blocks::SANDSTONE : Blocks::SAND));
            ++checkedRoof;
          }
        }
      }
    }
    assert(checkedRoof >= 8);
  }

  // Now place chunk (1, 1) covering cellar stairs (x=16, z=17 -> world (16, *, 17) under Direction::South).
  RegionFixture fix1(1, 1, -64, 384, kWorldSeed);
  fix1.fillFloor(63, Blocks::SAND.defaultState());
  XoroshiroRandomSource placeRng1(kPlaceSeed + 7);
  XoroshiroRandomSource oraclePlace1(kPlaceSeed + 7);
  (void)oraclePlace1.nextInt(3); // sink roll is still evaluated even though height is cached
  placeStructurePieceBlocks(pyr, *templates, registries, *fix1.region,
                            chunkBoundsFor(1, 1, -64, 384), placeRng1);
  // Zero chests in chunk (1,1), and cellar/roof draws MUST NOT consume placement rng!
  assert(placeRng1.nextLong() == oraclePlace1.nextLong());

  // Verify stair variant at local (16, -1, 17) matches regionRng.
  AnyRandomSource oracleRegion =
      XoroshiroRandomSource(kWorldSeed)
          .forkPositional()
          .fromHashOf("minecraft:worldgen_region_random")
          .forkPositional()
          .at(1 << 4, 0, 1 << 4);
  const bool expectedVariant = oracleRegion.nextBoolean();
  const Pos p1 = getWorldPos(pyr, 16, -1, 17);
  assert((p1.x >> 4) == 1 && (p1.z >> 4) == 1);
  const BlockState got = fix1.center->getBlockState(p1.x, p1.y, p1.z);
  assert(got.is(!expectedVariant ? Blocks::SAND : Blocks::SANDSTONE));

  std::cout << "[PASS] testDesertPyramidCellarUsesRegionRng\n";
}

// [Track 4-B P2] BlockAgeProcessor generates both stair candidates eagerly before
// rolling mossiness and index (`BlockAgeProcessor.java:61-74, 103-115`).
void testBlockAgeProcessorEagerStairGenerationOrder(
    const WorldgenRegistries &registries) {
  const std::filesystem::path tmpRoot =
      std::filesystem::temp_directory_path() / "tuff_block_age_r2_test";
  std::error_code ec;
  std::filesystem::remove_all(tmpRoot, ec);
  std::filesystem::create_directories(tmpRoot / "test");

  nbt::Tag tmplRoot = nbt::Tag::makeCompound();
  tmplRoot.put("size", nbt::Tag::makeList(
                           3, {nbt::Tag::makeInt(1), nbt::Tag::makeInt(1),
                               nbt::Tag::makeInt(1)}));
  nbt::Tag sbPal = nbt::Tag::makeCompound();
  sbPal.put("Name", nbt::Tag::makeString("minecraft:stone_bricks"));
  std::vector<nbt::Tag> pal;
  pal.push_back(std::move(sbPal));
  tmplRoot.put("palette", nbt::Tag::makeList(10, std::move(pal)));

  nbt::Tag b = nbt::Tag::makeCompound();
  b.put("pos", nbt::Tag::makeList(
                   3, {nbt::Tag::makeInt(0), nbt::Tag::makeInt(0),
                       nbt::Tag::makeInt(0)}));
  b.put("state", nbt::Tag::makeInt(0));
  std::vector<nbt::Tag> blocks;
  blocks.push_back(std::move(b));
  tmplRoot.put("blocks", nbt::Tag::makeList(10, std::move(blocks)));
  tmplRoot.put("entities", nbt::Tag::makeList(0));
  saved_data::writeGzipNbtAtomic(tmpRoot / "test" / "single_stone_brick.nbt",
                                 nbt::RootTag{"", std::move(tmplRoot)});

  StructureTemplateCache localCache(tmpRoot);
  StructureProcessor ageProc;
  ageProc.kind = StructureProcessor::Kind::BlockAge;
  ageProc.mossiness = 0.5f;
  const std::vector<StructureProcessor> procs{ageProc};

  RegionFixture fix(0, 0, -64, 384, 12345LL);
  const BoundingBox clip = chunkBoundsFor(0, 0, -64, 384);
  XoroshiroRandomSource dummyRng(12345LL);

  static constexpr std::array<std::string_view, 4> kFaces{"north", "east",
                                                          "south", "west"};
  static constexpr std::array<std::string_view, 2> kHalves{"top", "bottom"};
  auto oracleStairs = [&](RandomSource &r, const Block &blk) {
    const std::string_view f = kFaces[static_cast<std::size_t>(r.nextInt(4))];
    const std::string_view h = kHalves[static_cast<std::size_t>(r.nextInt(2))];
    return blk.defaultState().with("facing", f).with("half", h);
  };

  int stairMatches = 0;
  for (int x = 0; x < 8; ++x) {
    for (int z = 0; z < 8; ++z) {
      const Pos p{x, 70, z};
      assert(placeStructureTemplateWithCustomProcessors(
          "minecraft:test/single_stone_brick", procs, p, Rotation::None,
          Mirror::None, Pos{0, 0, 0}, clip, LiquidSettings::IgnoreWaterlogging,
          localCache, registries, *fix.region, dummyRng, false, false));

      LegacyRandomSource oRng(positionalSeedHash(p.x, p.y, p.z));
      BlockState expected = Blocks::STONE_BRICKS.defaultState();
      if (oRng.nextFloat() < 0.5f) {
        const BlockState nonMossyStairs =
            oracleStairs(oRng, Blocks::STONE_BRICK_STAIRS);
        const BlockState mossyStairs =
            oracleStairs(oRng, Blocks::MOSSY_STONE_BRICK_STAIRS);
        const bool isMossy = oRng.nextFloat() < 0.5f;
        const int idx = oRng.nextInt(2);
        if (isMossy) {
          expected = (idx == 0) ? Blocks::MOSSY_STONE_BRICKS.defaultState()
                                : mossyStairs;
        } else {
          expected = (idx == 0) ? Blocks::CRACKED_STONE_BRICKS.defaultState()
                                : nonMossyStairs;
        }
      }
      const BlockState got = fix.center->getBlockState(p.x, p.y, p.z);
      assert(got == expected);
      if (got.is(Blocks::STONE_BRICK_STAIRS) ||
          got.is(Blocks::MOSSY_STONE_BRICK_STAIRS)) {
        ++stairMatches;
      }
    }
  }
  assert(stairMatches > 0);

  std::filesystem::remove_all(tmpRoot, ec);
  std::cout << "[PASS] testBlockAgeProcessorEagerStairGenerationOrder (stairs="
            << stairMatches << ")\n";
}

} // namespace

int main(int argc, char **argv) {
  std::filesystem::path worldgenDir =
      (argc >= 2) ? std::filesystem::path(argv[1])
                  : std::filesystem::path("assets/worldgen26_1");
  std::filesystem::path lootDir =
      (argc >= 3) ? std::filesystem::path(argv[2])
                  : std::filesystem::path("assets/loot26_1");

  auto findFromParents = [](const std::filesystem::path &rel,
                            const char *sentinel) -> std::filesystem::path {
    std::error_code ec;
    std::filesystem::path cur = std::filesystem::current_path(ec);
    for (int i = 0; i < 6 && !cur.empty(); ++i) {
      const auto cand = cur / rel;
      if (std::filesystem::exists(cand / sentinel, ec))
        return cand;
      const auto parent = cur.parent_path();
      if (parent == cur)
        break;
      cur = parent;
    }
    return {};
  };
  if (!std::filesystem::exists(worldgenDir / "structure_nbt")) {
    if (auto found = findFromParents("assets/worldgen26_1", "structure_nbt");
        !found.empty())
      worldgenDir = std::move(found);
  }
  if (!std::filesystem::exists(lootDir / "chests")) {
    if (auto found = findFromParents("assets/loot26_1", "chests");
        !found.empty())
      lootDir = std::move(found);
  }

  if (!std::filesystem::exists(worldgenDir / "structure_nbt") ||
      !std::filesystem::exists(lootDir / "chests")) {
    std::cerr << "batch3_structures_test: missing extracted assets (worldgenDir="
              << worldgenDir << ", lootDir=" << lootDir << ")\n";
    return 2;
  }

  const WorldgenRegistries registries =
      WorldgenRegistries::loadFromDirectory(worldgenDir);

  testTemplateEntities(registries, worldgenDir);
  testTrialChambersBlockEntities(registries);
  testProcessorsAndModifiers(registries);
  testListPoolElement(registries);
  testThreeIncompleteStructures(registries);
  testScatteredFeatureHeightConsistency(registries);
  testJigsawReplacementRotationAndMirror(registries);
  testMinecartChestLoot(lootDir);
  testStructureSerializationRoundTrip();
  testVillageStreetProcessorBeforeGravity(registries);
  testCappedProcessorPieceWideAcrossChunks(registries);
  testMineshaftCorridorSingleSpiderSpawnerAcrossChunks(registries);
  testBeachedShipwreckBurialDepthAndCrossChunkCache(registries);
  testOceanRuinLiveOceanFloorHeight(registries);
  testWoodlandMansionAllaysDoNotShiftPieceRng(registries);
  testJigsawVoidInvalidMissingNbtAndLegacyAir(registries);
  testOceanRuinFlowingWaterSlopeAndAppendLootSeed(registries);
  testWoodlandMansionVindicatorAxeAndSharedRegionRng(registries);
  testTemplateSecondPassWaterlogging(registries);
  testTemplateBlockSortOrderFullNonDynamicCollision();
  testDesertPyramidCellarUsesRegionRng(registries);
  testBlockAgeProcessorEagerStairGenerationOrder(registries);

  std::cout << "ALL batch3_structures_test PASSED\n";
  return 0;
}
