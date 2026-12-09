#include "tuff/world/level/dimension.hpp"
#include "tuff/world/level/world.hpp"
#include "tuff/world/level/world_observers.hpp"
#include "tuff/world/entity/entity.hpp"
#include "tuff/world/item/item_use.hpp"
#include "tuff/world/block/random_tick.hpp"

#include <cassert>
#include <iostream>
#include <memory>
#include <string>

using namespace tuff;

namespace {

void require(bool cond, const char *msg) {
  if (!cond) {
    std::cerr << "FAIL: " << msg << '\n';
    assert(false && "test assertion failed");
    std::abort();
  }
}

void testFireBlock() {
  // 1. Flammable planks ignite and burn out when a player is within spread radius.
  {
    World w;
    w.setSeed(101);
    w.loadChunk(0, 0);
    for (int x = 0; x < 16; ++x)
      for (int z = 0; z < 16; ++z)
        w.rawSetBlock({x, 63, z}, Blocks::STONE.defaultState());
    for (int x = 4; x <= 8; ++x)
      for (int z = 4; z <= 8; ++z)
        w.rawSetBlock({x, 64, z}, Blocks::OAK_PLANKS.defaultState());
    w.fireSpreadPlayerPositions.push_back({6.0, 64.0, 6.0});
    w.setBlock({6, 65, 6}, Blocks::FIRE.defaultState(), 3);
    require(w.hasScheduledTick({6, 65, 6}, Blocks::FIRE.name()),
            "fire schedules initial tick on place");

    bool sawSpread = false;
    for (int t = 0; t < 800; ++t) {
      w.tick();
      for (int x = 4; x <= 8; ++x) {
        for (int z = 4; z <= 8; ++z) {
          if (x == 6 && z == 6)
            continue;
          if (w.getBlock({x, 65, z}).is(Blocks::FIRE))
            sawSpread = true;
        }
      }
    }
    require(sawSpread, "fire spreads across adjacent oak planks");
    bool burnedAnyPlank = false;
    for (int x = 4; x <= 8; ++x) {
      for (int z = 4; z <= 8; ++z) {
        if (!w.getBlock({x, 64, z}).is(Blocks::OAK_PLANKS))
          burnedAnyPlank = true;
      }
    }
    require(burnedAnyPlank, "fire burns out flammable oak planks");
  }

  // 2. Fire on NETHERRACK persists indefinitely (infiniburn).
  {
    World w;
    w.setSeed(202);
    w.loadChunk(0, 0);
    w.rawSetBlock({8, 63, 8}, Blocks::NETHERRACK.defaultState());
    w.fireSpreadPlayerPositions.push_back({8.0, 64.0, 8.0});
    w.setBlock({8, 64, 8}, Blocks::FIRE.defaultState(), 3);
    for (int t = 0; t < 500; ++t)
      w.tick();
    require(w.getBlock({8, 64, 8}).is(Blocks::FIRE),
            "fire on netherrack persists (infiniburn)");
  }

  // 3. Fire next to TNT primes PrimedTnt on burnout.
  {
    World w;
    w.setSeed(303);
    w.loadChunk(0, 0);
    w.rawSetBlock({8, 63, 8}, Blocks::STONE.defaultState());
    w.rawSetBlock({9, 63, 8}, Blocks::STONE.defaultState());
    w.rawSetBlock({9, 64, 8}, Blocks::TNT.defaultState());
    w.fireSpreadPlayerPositions.push_back({8.0, 64.0, 8.0});
    w.setBlock({8, 64, 8}, Blocks::FIRE.defaultState(), 3);
    bool primedTnt = false;
    for (int t = 0; t < 600 && !primedTnt; ++t) {
      w.tick();
      for (const auto &e : w.entities) {
        if (e && !e->isRemoved() && e->typeName() == "minecraft:tnt") {
          primedTnt = true;
          break;
        }
      }
    }
    require(primedTnt, "fire burning TNT primes PrimedTnt");
  }

  // 4. Fire exposed to rain extinguishes.
  {
    World w;
    w.setSeed(404);
    w.loadChunk(0, 0);
    w.rawSetBlock({8, 63, 8}, Blocks::STONE.defaultState());
    w.setWeatherParameters(0, 2000, true, false);
    w.prepareWeather();
    w.fireSpreadPlayerPositions.push_back({8.0, 64.0, 8.0});
    w.setBlock({8, 64, 8}, Blocks::FIRE.defaultState(), 3);
    for (int t = 0; t < 300; ++t)
      w.tick();
    require(w.getBlock({8, 64, 8}).isAir(),
            "fire exposed to rain extinguishes");
  }
}

void testNetherPortalRandomTick() {
  auto countPiglins = [](const World &w) {
    int count = 0;
    for (const auto &e : w.entities) {
      if (e && !e->isRemoved() && e->typeName() == "minecraft:zombified_piglin")
        ++count;
    }
    return count;
  };

  auto makePortalWorld = [](Difficulty diff, const DimensionTypeSpec &dim) {
    World w(dim.minY, dim.maxY());
    w.setSeed(505);
    w.setDimension(dim, dim.id);
    w.setDifficulty(diff);
    w.loadChunk(0, 0);
    for (int x = 4; x <= 7; ++x)
      w.rawSetBlock({x, 63, 5}, Blocks::OBSIDIAN.defaultState());
    for (int y = 64; y <= 67; ++y) {
      w.rawSetBlock({4, y, 5}, Blocks::OBSIDIAN.defaultState());
      w.rawSetBlock({7, y, 5}, Blocks::OBSIDIAN.defaultState());
    }
    for (int x = 4; x <= 7; ++x)
      w.rawSetBlock({x, 68, 5}, Blocks::OBSIDIAN.defaultState());
    for (int y = 64; y <= 67; ++y) {
      w.rawSetBlock({5, y, 5}, Blocks::NETHER_PORTAL.defaultState());
      w.rawSetBlock({6, y, 5}, Blocks::NETHER_PORTAL.defaultState());
    }
    auto player = std::make_shared<ServerPlayer>(
        w, Vec3{6.0, 64.0, 8.0}, "portal_tester");
    w.addEntity(player);
    return w;
  };

  // Overworld + Normal difficulty spawns zombified_piglin with portal cooldown.
  {
    World w = makePortalWorld(Difficulty::Normal, overworldDimensionType());
    w.rules.randomTickSpeed = 4096;
    for (int t = 0; t < 200 && countPiglins(w) == 0; ++t)
      w.tick();
    require(countPiglins(w) > 0,
            "NetherPortal randomTick spawns zombified_piglin in Overworld Normal");
    for (const auto &e : w.entities) {
      if (e && e->typeName() == "minecraft:zombified_piglin") {
        require(e->portalCooldown > 0,
                "spawned zombified_piglin has portal cooldown set");
      }
    }
  }

  // Peaceful difficulty spawns 0.
  {
    World w = makePortalWorld(Difficulty::Peaceful, overworldDimensionType());
    w.rules.randomTickSpeed = 4096;
    for (int t = 0; t < 50; ++t)
      w.tick();
    require(countPiglins(w) == 0,
            "NetherPortal randomTick spawns 0 in Peaceful");
  }

  // Nether dimension spawns 0 (NETHER_PORTAL_SPAWNS_PIGLINS == false).
  {
    World w = makePortalWorld(Difficulty::Hard, netherDimensionType());
    w.rules.randomTickSpeed = 4096;
    for (int t = 0; t < 50; ++t)
      w.tick();
    require(countPiglins(w) == 0,
            "NetherPortal randomTick spawns 0 in Nether");
  }
}

void testTreeGrowerAndBonemeal() {
  // 1. Single oak sapling bonemeal grows real OAK_LOG + OAK_LEAVES.
  {
    World w;
    w.setSeed(601);
    for (int cx = -1; cx <= 1; ++cx)
      for (int cz = -1; cz <= 1; ++cz)
        w.loadChunk(cx, cz);
    for (int x = -8; x <= 8; ++x)
      for (int z = -8; z <= 8; ++z)
        w.rawSetBlock({x, 63, z}, Blocks::DIRT.defaultState());
    w.setBlock({0, 64, 0}, Blocks::OAK_SAPLING.defaultState(), 3);
    ItemStack meal = itemStack("bone_meal", 64);
    ItemUseOnParams params;
    params.clickedPos = {0, 64, 0};
    params.clickedFace = Direction::Up;
    for (int i = 0; i < 20 && w.getBlock({0, 64, 0}).is(Blocks::OAK_SAPLING);
         ++i) {
      auto res = useItemOnBlock(w, meal, params);
      require(res.consumesAction(), "bonemeal on oak sapling consumes item");
    }
    require(w.getBlock({0, 64, 0}).is(Blocks::OAK_LOG),
            "oak sapling grows OAK_LOG at base");
    bool foundLeaves = false;
    for (int y = 66; y <= 75; ++y)
      for (int x = -3; x <= 3; ++x)
        for (int z = -3; z <= 3; ++z)
          if (w.getBlock({x, y, z}).is(Blocks::OAK_LEAVES))
            foundLeaves = true;
    require(foundLeaves, "oak sapling grows OAK_LEAVES");
  }

  // 2. 2x2 spruce and dark oak saplings grow mega trees; single dark oak fails.
  {
    World w;
    w.setSeed(602);
    for (int cx = -1; cx <= 1; ++cx)
      for (int cz = -1; cz <= 1; ++cz)
        w.loadChunk(cx, cz);
    for (int x = -12; x <= 12; ++x)
      for (int z = -12; z <= 12; ++z)
        w.rawSetBlock({x, 63, z}, Blocks::DIRT.defaultState());

    w.setBlock({0, 64, 0}, Blocks::SPRUCE_SAPLING.defaultState().with("stage", "1"), 3);
    w.setBlock({1, 64, 0}, Blocks::SPRUCE_SAPLING.defaultState().with("stage", "1"), 3);
    w.setBlock({0, 64, 1}, Blocks::SPRUCE_SAPLING.defaultState().with("stage", "1"), 3);
    w.setBlock({1, 64, 1}, Blocks::SPRUCE_SAPLING.defaultState().with("stage", "1"), 3);
    ItemStack meal = itemStack("bone_meal", 64);
    ItemUseOnParams params;
    params.clickedPos = {0, 64, 0};
    for (int i = 0; i < 20 && w.getBlock({0, 64, 0}).is(Blocks::SPRUCE_SAPLING);
         ++i) {
      useItemOnBlock(w, meal, params);
    }
    require(w.getBlock({0, 64, 0}).is(Blocks::SPRUCE_LOG) &&
                w.getBlock({1, 64, 1}).is(Blocks::SPRUCE_LOG),
            "2x2 spruce saplings grow 2x2 SPRUCE_LOG trunk");

    // Dark oak: single sapling cannot grow, 2x2 grows DARK_OAK_LOG + DARK_OAK_LEAVES.
    w.setBlock({8, 64, 8}, Blocks::DARK_OAK_SAPLING.defaultState().with("stage", "1"), 3);
    params.clickedPos = {8, 64, 8};
    for (int i = 0; i < 10; ++i)
      useItemOnBlock(w, meal, params);
    require(w.getBlock({8, 64, 8}).is(Blocks::DARK_OAK_SAPLING),
            "single dark oak sapling does not grow");

    w.setBlock({9, 64, 8}, Blocks::DARK_OAK_SAPLING.defaultState().with("stage", "1"), 3);
    w.setBlock({8, 64, 9}, Blocks::DARK_OAK_SAPLING.defaultState().with("stage", "1"), 3);
    w.setBlock({9, 64, 9}, Blocks::DARK_OAK_SAPLING.defaultState().with("stage", "1"), 3);
    for (int i = 0;
         i < 20 && w.getBlock({8, 64, 8}).is(Blocks::DARK_OAK_SAPLING); ++i) {
      useItemOnBlock(w, meal, params);
    }
    require(w.getBlock({8, 64, 8}).is(Blocks::DARK_OAK_LOG) &&
                w.getBlock({9, 64, 9}).is(Blocks::DARK_OAK_LOG),
            "2x2 dark oak saplings grow DARK_OAK_LOG trunk");
  }

  // 3. CaveVines & Kelp bonemeal.
  {
    World w;
    w.setSeed(603);
    w.loadChunk(0, 0);
    w.rawSetBlock({4, 70, 4}, Blocks::STONE.defaultState());
    w.rawSetBlock({4, 69, 4}, Blocks::CAVE_VINES_PLANT.defaultState());
    w.rawSetBlock({4, 68, 4}, Blocks::CAVE_VINES.defaultState());
    ItemStack meal = itemStack("bone_meal", 64);
    ItemUseOnParams p;
    p.clickedPos = {4, 68, 4};
    auto r1 = useItemOnBlock(w, meal, p);
    require(r1.consumesAction() &&
                w.getBlock({4, 68, 4}).getView("berries") == "true",
            "CaveVines bonemeal sets berries=true");
    p.clickedPos = {4, 69, 4};
    auto r2 = useItemOnBlock(w, meal, p);
    require(r2.consumesAction() &&
                w.getBlock({4, 69, 4}).getView("berries") == "true",
            "CaveVinesPlant bonemeal sets berries=true");

    // Kelp in water extends upward and converts lower kelp to KELP_PLANT.
    w.rawSetBlock({8, 63, 8}, Blocks::SAND.defaultState());
    w.rawSetBlock({8, 64, 8}, Blocks::KELP.defaultState().with("age", "5"));
    w.rawSetBlock({8, 65, 8}, Blocks::WATER.defaultState());
    w.rawSetBlock({8, 66, 8}, Blocks::WATER.defaultState());
    p.clickedPos = {8, 64, 8};
    auto rk1 = useItemOnBlock(w, meal, p);
    require(rk1.consumesAction() &&
                w.getBlock({8, 64, 8}).is(Blocks::KELP_PLANT) &&
                w.getBlock({8, 65, 8}).is(Blocks::KELP) &&
                w.getBlock({8, 65, 8}).getView("age") == "6",
            "Kelp bonemeal extends upward in water and converts body");
    // Bonemealing KELP_PLANT delegates to head.
    p.clickedPos = {8, 64, 8};
    auto rk2 = useItemOnBlock(w, meal, p);
    require(rk2.consumesAction() &&
                w.getBlock({8, 65, 8}).is(Blocks::KELP_PLANT) &&
                w.getBlock({8, 66, 8}).is(Blocks::KELP) &&
                w.getBlock({8, 66, 8}).getView("age") == "7",
            "KelpPlant bonemeal delegates to Kelp head");
  }
}

void testChorusFlowerRandomTick() {
  // 1. Grows upward above END_STONE into connected CHORUS_PLANT + CHORUS_FLOWER.
  {
    World w;
    w.setSeed(701);
    w.loadChunk(0, 0);
    w.rawSetBlock({8, 63, 8}, Blocks::END_STONE.defaultState());
    w.rawSetBlock({8, 64, 8}, Blocks::CHORUS_FLOWER.defaultState());
    w.rules.randomTickSpeed = 512;
    for (int t = 0; t < 120 && w.getBlock({8, 64, 8}).is(Blocks::CHORUS_FLOWER);
         ++t) {
      w.tick();
    }
    const BlockState stem = w.getBlock({8, 64, 8});
    const BlockState grown = w.getBlock({8, 65, 8});
    require(stem.is(Blocks::CHORUS_PLANT) && stem.getView("down") == "true" &&
                stem.getView("up") == "true" && grown.is(Blocks::CHORUS_FLOWER),
            "ChorusFlower grows upward leaving connected CHORUS_PLANT");
  }

  // 2. Horizontal branching with connected CHORUS_PLANT when upward is blocked.
  {
    World w;
    w.setSeed(703);
    w.loadChunk(0, 0);
    w.rawSetBlock({8, 63, 8}, Blocks::END_STONE.defaultState());
    w.rawSetBlock({8, 64, 8}, Blocks::CHORUS_FLOWER.defaultState().with("age", "0"));
    w.rawSetBlock({8, 66, 8}, Blocks::END_STONE.defaultState()); // blocks pos.above(2)
    w.rules.randomTickSpeed = 4096;
    for (int t = 0; t < 20 && w.getBlock({8, 64, 8}).is(Blocks::CHORUS_FLOWER);
         ++t) {
      w.tick();
    }
    const BlockState center = w.getBlock({8, 64, 8});
    if (center.is(Blocks::CHORUS_PLANT)) {
      int branched = 0;
      for (Direction d : {Direction::North, Direction::East, Direction::South,
                          Direction::West}) {
        const BlockState nb = w.getBlock(Pos{8, 64, 8}.relative(d));
        if (nb.is(Blocks::CHORUS_FLOWER) || nb.is(Blocks::CHORUS_PLANT)) {
          require(center.getView(directionName(d)) == "true",
                  "CHORUS_PLANT connects toward horizontal branch");
          ++branched;
        }
      }
      require(branched >= 1,
              "ChorusFlower horizontal branch places connected chorus blocks");
    } else {
      // numBranchAttempts == 0 (1/4 chance) transitions directly to dead age=5.
      require(center.is(Blocks::CHORUS_FLOWER) && center.getView("age") == "5",
              "ChorusFlower with 0 branch attempts transitions to age=5");
    }
  }

  // 3. Blocked flower (age 4) transitions to age=5.
  {
    World w;
    w.setSeed(702);
    w.loadChunk(0, 0);
    w.rawSetBlock({8, 63, 8}, Blocks::END_STONE.defaultState());
    w.rawSetBlock({8, 64, 8}, Blocks::CHORUS_FLOWER.defaultState().with("age", "4"));
    w.rawSetBlock({8, 66, 8}, Blocks::END_STONE.defaultState()); // blocks pos.above(2)
    w.rules.randomTickSpeed = 4096;
    for (int t = 0; t < 10 && w.getBlock({8, 64, 8}).getView("age") != "5";
         ++t) {
      w.tick();
    }
    require(w.getBlock({8, 64, 8}).is(Blocks::CHORUS_FLOWER) &&
                w.getBlock({8, 64, 8}).getView("age") == "5",
            "Blocked age-4 ChorusFlower transitions to dead age=5");
  }
}

void testLeavesAndSnowDrops() {
  // 1. OAK_LEAVES decays and drops sapling/sticks/apples matching 26.1 loot table.
  {
    World w;
    w.setSeed(801);
    w.loadChunk(0, 0);
    w.rules.randomTickSpeed = 4096;
    int saplings = 0, sticks = 0, apples = 0;
    for (int trial = 0; trial < 40; ++trial) {
      for (int x = 2; x <= 13; ++x)
        for (int z = 2; z <= 13; ++z)
          w.rawSetBlock({x, 70, z}, Blocks::OAK_LEAVES.defaultState()
                                        .with("distance", "7")
                                        .with("persistent", "false"));
      w.tick();
      for (const auto &e : w.entities) {
        if (!e || e->isRemoved() || e->typeName() != "minecraft:item")
          continue;
        const auto *it = static_cast<const ItemEntity *>(e.get());
        if (it->item.id() == "minecraft:oak_sapling")
          saplings += it->item.count;
        else if (it->item.id() == "minecraft:stick")
          sticks += it->item.count;
        else if (it->item.id() == "minecraft:apple")
          apples += it->item.count;
        e->discard();
      }
    }
    require(saplings > 0 && sticks > 0 && apples > 0,
            "OAK_LEAVES decay spawns saplings, sticks, and apples");
  }

  // 2. MANGROVE_LEAVES decays without dropping mangrove_propagule (per 26.1 JSON).
  {
    World w;
    w.setSeed(802);
    w.loadChunk(0, 0);
    w.rules.randomTickSpeed = 4096;
    int propagules = 0, sticks = 0;
    for (int trial = 0; trial < 10; ++trial) {
      for (int x = 2; x <= 13; ++x)
        for (int z = 2; z <= 13; ++z)
          w.rawSetBlock({x, 70, z}, Blocks::MANGROVE_LEAVES.defaultState()
                                        .with("distance", "7")
                                        .with("persistent", "false"));
      w.tick();
      for (const auto &e : w.entities) {
        if (!e || e->isRemoved() || e->typeName() != "minecraft:item")
          continue;
        const auto *it = static_cast<const ItemEntity *>(e.get());
        if (it->item.id() == "minecraft:mangrove_propagule")
          propagules += it->item.count;
        else if (it->item.id() == "minecraft:stick")
          sticks += it->item.count;
        e->discard();
      }
    }
    require(propagules == 0 && sticks > 0,
            "MANGROVE_LEAVES drops sticks only (no propagule per 26.1 loot table)");
  }

  // 3. SnowLayerBlock melting drops 0 items (per 26.1 snow.json + null THIS_ENTITY).
  {
    World w;
    w.setSeed(803);
    w.loadChunk(0, 0);
    w.rawSetBlock({6, 63, 6}, Blocks::STONE.defaultState());
    w.rawSetBlock({6, 64, 6}, Blocks::SNOW.defaultState().with("layers", "3"));
    w.rawSetBlock({6, 64, 7}, Blocks::GLOWSTONE.defaultState()); // emission 15 -> 14 > 11
    w.enableLighting();
    w.lightService()->waitIdleForTesting();
    w.lightService()->drainPublished();
    w.rules.randomTickSpeed = 4096;
    for (int t = 0; t < 10 && w.getBlock({6, 64, 6}).is(Blocks::SNOW); ++t)
      w.tick();
    require(w.getBlock({6, 64, 6}).isAir(),
            "SnowLayer melts when block light > 11");
    int itemDrops = 0;
    for (const auto &e : w.entities) {
      if (e && !e->isRemoved() && e->typeName() == "minecraft:item")
        ++itemDrops;
    }
    require(itemDrops == 0,
            "SnowLayer melting yields 0 drops matching 26.1 snow.json");
  }
}

void testFireSpreadDistanceParity() {
  // S3B-P2-1: anyPlayerCloseEnoughForFireSpread measures distance to integer
  // block coordinates (pos.x, pos.y, pos.z) matching Java new Vec3(BlockPos),
  // without a +0.5 center offset.
  World w;
  w.loadChunk(0, 0);
  w.rules.fireSpreadRadiusAroundPlayer = 10;

  auto player =
      std::make_shared<ServerPlayer>(w, Vec3{0.0, 64.0, 0.0}, "FireDistTester");
  w.addEntity(player);

  require(!w.anyPlayerCloseEnoughForFireSpread(Pos{10, 64, 0}),
          "S3B-P2-1: exact radius on +X is outside strict < radius");
  require(!w.anyPlayerCloseEnoughForFireSpread(Pos{-10, 64, 0}),
          "S3B-P2-1: exact radius on -X uses integer coords (no +0.5 shift)");

  player->setPos(-0.8, 64.0, 0.0);
  require(w.anyPlayerCloseEnoughForFireSpread(Pos{9, 64, 0}),
          "S3B-P2-1: player within radius of integer block corner can spread fire");

  player->discard();
  w.fireSpreadPlayerPositions.push_back({0.0, 64.0, 0.0});
  require(!w.anyPlayerCloseEnoughForFireSpread(Pos{-10, 64, 0}),
          "S3B-P2-1: fireSpreadPlayerPositions uses integer coords");
  w.fireSpreadPlayerPositions.front() = {-0.8, 64.0, 0.0};
  require(w.anyPlayerCloseEnoughForFireSpread(Pos{9, 64, 0}),
          "S3B-P2-1: fireSpreadPlayerPositions accepts within integer radius");
}

void testFirePrimedTntSoundAndGameEvent() {
  // S3B-P1-24: Fire burning out TNT spawns primed TNT, plays
  // `minecraft:entity.tnt.primed`, and emits source-less `GameEventId::PrimeFuse`.
  World w;
  w.setSeed(2026);
  w.loadChunk(0, 0);
  for (int x = 2; x <= 10; ++x)
    for (int z = 2; z <= 10; ++z)
      w.rawSetBlock({x, 63, z}, Blocks::NETHERRACK.defaultState());
  const Pos tntPos{6, 64, 6};
  w.rawSetBlock(tntPos, Blocks::TNT.defaultState());
  w.fireSpreadPlayerPositions.push_back({6.0, 64.0, 6.0});
  w.setBlock({5, 64, 6}, Blocks::FIRE.defaultState(), 3);
  w.setBlock({7, 64, 6}, Blocks::FIRE.defaultState(), 3);
  w.setBlock({6, 64, 5}, Blocks::FIRE.defaultState(), 3);
  w.setBlock({6, 64, 7}, Blocks::FIRE.defaultState(), 3);

  bool sawSound = false;
  bool sawPrimeFuse = false;
  w.observers().soundObserver = [&](const SoundBroadcast &s) {
    if (s.soundId == "minecraft:entity.tnt.primed")
      sawSound = true;
  };
  w.observers().gameEventObserver = [&](GameEventId id, Vec3 pos,
                                        const GameEventContext &ctx) {
    if (id == GameEventId::PrimeFuse && ctx.sourceEntity == nullptr &&
        static_cast<int>(pos.x) == tntPos.x &&
        static_cast<int>(pos.y) == tntPos.y &&
        static_cast<int>(pos.z) == tntPos.z) {
      sawPrimeFuse = true;
    }
  };

  bool sawPrimedTnt = false;
  for (int t = 0; t < 600 && !sawPrimedTnt; ++t) {
    w.tick();
    for (const auto &e : w.entities) {
      if (e && !e->isRemoved() && e->typeName() == "minecraft:tnt") {
        sawPrimedTnt = true;
        break;
      }
    }
  }
  require(sawPrimedTnt, "S3B-P1-24: fire burns out TNT into primed TNT");
  require(sawSound, "S3B-P1-24: fire-primed TNT plays entity.tnt.primed sound");
  require(sawPrimeFuse, "S3B-P1-24: fire-primed TNT emits source-less PrimeFuse");
}

void testVineAndMultifaceAttachToLeaves() {
  // Vanilla 26.1 MultifaceBlock.canAttachTo / VineBlock.isAcceptableNeighbour:
  // Leaves have empty block support shape but full-cube collision shape, so
  // vines and multiface blocks (e.g. glow_lichen) MUST survive on leaves and
  // detach once the leaf is removed.
  World w;
  w.loadChunk(0, 0);
  const Pos leafPos{5, 65, 5};
  const Pos vinePos{6, 65, 5};
  const Pos lichenPos{4, 65, 5};
  w.rawSetBlock(leafPos, Blocks::OAK_LEAVES.defaultState());
  const BlockState vineWest =
      Blocks::VINE.defaultState().with("west", "true");
  const BlockState lichenEast =
      Blocks::GLOW_LICHEN.defaultState().with("east", "true");
  w.rawSetBlock(vinePos, vineWest);
  w.rawSetBlock(lichenPos, lichenEast);

  require(Blocks::VINE.canSurvive(w, vinePos, vineWest),
          "Vine attached to oak_leaves must survive canSurvive");
  require(Blocks::GLOW_LICHEN.canSurvive(w, lichenPos, lichenEast),
          "Glow lichen attached to oak_leaves must survive canSurvive");

  // Trigger shape update on the vine by placing a neighbor block next to it.
  w.setBlock({6, 65, 6}, Blocks::STONE.defaultState(), 3);
  require(w.getBlock(vinePos).is(Blocks::VINE) &&
              w.getBlock(vinePos).get("west") == "true",
          "Vine attached to oak_leaves must survive shape update");

  // Removing the supporting oak_leaves detaches both vine and glow_lichen.
  w.setBlock(leafPos, Blocks::AIR.defaultState(), 3);
  require(w.getBlock(vinePos).isAir(),
          "Vine detaches when supporting oak_leaves is removed");
  require(w.getBlock(lichenPos).isAir(),
          "Glow lichen detaches when supporting oak_leaves is removed");
}

} // namespace

int main() {
  testFireBlock();
  testNetherPortalRandomTick();
  testTreeGrowerAndBonemeal();
  testChorusFlowerRandomTick();
  testLeavesAndSnowDrops();
  testFireSpreadDistanceParity();
  testFirePrimedTntSoundAndGameEvent();
  testVineAndMultifaceAttachToLeaves();
  std::cout << "fire_and_growth_tests passed\n";
  return 0;
}
