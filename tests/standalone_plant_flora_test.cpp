#include "tuff/core/allocator.hpp"
#include "tuff/core/pos.hpp"
#include "tuff/simulation/blocks/crop_and_stem_core.hpp"
#include "tuff/simulation/blocks/crop_random_tick.hpp"
#include "tuff/simulation/blocks/growing_plant_core.hpp"
#include "tuff/simulation/blocks/leaves_and_eyeblossom_core.hpp"
#include "tuff/simulation/blocks/plant_and_flora_core.hpp"
#include "tuff/simulation/blocks/plant_random_tick.hpp"
#include "tuff/simulation/fixed_grid_world.hpp"
#include "tuff/simulation/plant_flora_pack.hpp"
#include "tuff/simulation/random_tick_access.hpp"
#include "tuff/world/block/block.hpp"

#include <cassert>
#include <cstdint>
#include <iostream>

using namespace tuff;

namespace {

using Grid = FixedGridWorld<64, 64>;

void initGrid(Grid &grid, std::int64_t seed = 42) {
  plant_sim::registerPlantFloraPack(grid.behaviours());
  grid.finalizeBehaviours();
  grid.random.setSeed(seed);
  for (int x = -8; x < 48; ++x) {
    for (int z = -8; z < 48; ++z) {
      grid.rawSetBlock({x, 9, z}, Blocks::DIRT.defaultState());
    }
  }
}

void tickN(Grid &grid, int n) {
  for (int i = 0; i < n; ++i)
    grid.tick();
}

void testCropsStemsFarmlandDirtPathCocoa() {
  Grid grid(0, 32, -8, -8);
  initGrid(grid);

  // 1. Farmland + Wheat / Carrots: when farmland turns to dirt, crops break via shape update.
  grid.rawSetBlock({0, 9, 0}, Blocks::FARMLAND.defaultState());
  grid.rawSetBlock({0, 10, 0}, Blocks::WHEAT.defaultState().with("age", "3"));
  grid.rawSetBlock({2, 9, 0}, Blocks::FARMLAND.defaultState());
  grid.rawSetBlock({2, 10, 0}, Blocks::CARROTS.defaultState().with("age", "2"));
  assert(grid.setBlock({0, 9, 0}, Blocks::DIRT.defaultState()));
  assert(grid.getBlock({0, 10, 0}).isAir());
  assert(grid.setBlock({2, 9, 0}, Blocks::DIRT.defaultState()));
  assert(grid.getBlock({2, 10, 0}).isAir());

  // 2. Low rawBrightness causes crop to break on shape update.
  grid.rawSetBlock({4, 9, 0}, Blocks::FARMLAND.defaultState());
  grid.rawSetBlock({4, 10, 0}, Blocks::WHEAT.defaultState());
  grid.setDefaultRawBrightness(4);
  assert(grid.setBlock({5, 10, 0}, Blocks::GLASS.defaultState()));
  assert(grid.getBlock({4, 10, 0}).isAir());
  grid.setDefaultRawBrightness(15);

  // 3. Attached pumpkin stem reverts to PUMPKIN_STEM(age=7) when pumpkin is broken.
  grid.rawSetBlock({8, 9, 0}, Blocks::FARMLAND.defaultState());
  grid.rawSetBlock({8, 10, 0},
                   Blocks::ATTACHED_PUMPKIN_STEM.defaultState().with("facing", "east"));
  grid.rawSetBlock({9, 10, 0}, Blocks::PUMPKIN.defaultState());
  assert(grid.removeBlock({9, 10, 0}));
  assert(grid.getBlock({8, 10, 0}).is(Blocks::PUMPKIN_STEM));
  assert(grid.getBlock({8, 10, 0}).getView("age") == "7");

  // 4. Farmland & DirtPath covered by solid block turn to dirt after 1-tick scheduled tick.
  grid.rawSetBlock({12, 9, 0}, Blocks::FARMLAND.defaultState());
  grid.rawSetBlock({14, 9, 0}, Blocks::DIRT_PATH.defaultState());
  assert(grid.setBlock({12, 10, 0}, Blocks::STONE.defaultState()));
  assert(grid.setBlock({14, 10, 0}, Blocks::STONE.defaultState()));
  assert(grid.hasScheduledTick({12, 9, 0}, Blocks::FARMLAND));
  assert(grid.hasScheduledTick({14, 9, 0}, Blocks::DIRT_PATH));
  assert(grid.getBlock({12, 9, 0}).is(Blocks::FARMLAND));
  assert(grid.getBlock({14, 9, 0}).is(Blocks::DIRT_PATH));
  tickN(grid, 1);
  assert(grid.getBlock({12, 9, 0}).is(Blocks::DIRT));
  assert(grid.getBlock({14, 9, 0}).is(Blocks::DIRT));

  // 5. Cocoa detaches immediately when jungle log is removed.
  grid.rawSetBlock({18, 10, 0}, Blocks::JUNGLE_LOG.defaultState());
  grid.rawSetBlock({19, 10, 0},
                   Blocks::COCOA.defaultState().with("facing", "west"));
  assert(grid.removeBlock({18, 10, 0}));
  assert(grid.getBlock({19, 10, 0}).isAir());
}

void testGrowingPlantsAndCascades() {
  Grid grid(0, 32, -8, -8);
  initGrid(grid, 101);

  // 1. Sugar cane: sand next to water supports 3-tall column; removing water
  // and triggering a shape update beside the base cane cascades over 3 ticks.
  grid.rawSetBlock({0, 9, 0}, Blocks::SAND.defaultState());
  grid.rawSetBlock({1, 9, 0}, Blocks::WATER.defaultState());
  grid.rawSetBlock({0, 10, 0}, Blocks::SUGAR_CANE.defaultState());
  grid.rawSetBlock({0, 11, 0}, Blocks::SUGAR_CANE.defaultState());
  grid.rawSetBlock({0, 12, 0}, Blocks::SUGAR_CANE.defaultState());
  assert(grid.setBlock({1, 9, 0}, Blocks::STONE.defaultState()));
  assert(grid.setBlock({1, 10, 0}, Blocks::GLASS.defaultState()));
  assert(grid.hasScheduledTick({0, 10, 0}, Blocks::SUGAR_CANE));
  tickN(grid, 1);
  assert(grid.getBlock({0, 10, 0}).isAir());
  assert(grid.hasScheduledTick({0, 11, 0}, Blocks::SUGAR_CANE));
  tickN(grid, 1);
  assert(grid.getBlock({0, 11, 0}).isAir());
  tickN(grid, 1);
  assert(grid.getBlock({0, 12, 0}).isAir());

  // 2. Cactus: placing stone beside cactus schedules tick and breaks column.
  grid.rawSetBlock({4, 9, 0}, Blocks::SAND.defaultState());
  grid.rawSetBlock({4, 10, 0}, Blocks::CACTUS.defaultState());
  grid.rawSetBlock({4, 11, 0}, Blocks::CACTUS.defaultState());
  assert(grid.setBlock({5, 10, 0}, Blocks::STONE.defaultState()));
  assert(grid.hasScheduledTick({4, 10, 0}, Blocks::CACTUS));
  tickN(grid, 2);
  assert(grid.getBlock({4, 10, 0}).isAir());
  assert(grid.getBlock({4, 11, 0}).isAir());

  // 3. Bamboo: removing dirt below breaks bamboo stalk via scheduled tick cascade.
  grid.rawSetBlock({8, 10, 0}, Blocks::BAMBOO.defaultState());
  grid.rawSetBlock({8, 11, 0}, Blocks::BAMBOO.defaultState());
  assert(grid.removeBlock({8, 9, 0}));
  assert(grid.hasScheduledTick({8, 10, 0}, Blocks::BAMBOO));
  tickN(grid, 2);
  assert(grid.getBlock({8, 10, 0}).isAir());
  assert(grid.getBlock({8, 11, 0}).isAir());

  // 4. Chorus plant: breaking end stone below cascades chorus plant + flower.
  grid.rawSetBlock({12, 9, 0}, Blocks::END_STONE.defaultState());
  grid.rawSetBlock({12, 10, 0},
                   Blocks::CHORUS_PLANT.defaultState().with("down", "true").with("up", "true"));
  grid.rawSetBlock({12, 11, 0}, Blocks::CHORUS_FLOWER.defaultState());
  assert(grid.removeBlock({12, 9, 0}));
  assert(grid.hasScheduledTick({12, 10, 0}, Blocks::CHORUS_PLANT));
  tickN(grid, 2);
  assert(grid.getBlock({12, 10, 0}).isAir());
  assert(grid.getBlock({12, 11, 0}).isAir());

  // 5. Cave vines, weeping vines, twisting vines cascading detachment.
  grid.rawSetBlock({16, 15, 0}, Blocks::STONE.defaultState());
  grid.rawSetBlock({16, 14, 0}, Blocks::CAVE_VINES_PLANT.defaultState());
  grid.rawSetBlock({16, 13, 0}, Blocks::CAVE_VINES.defaultState());
  assert(grid.removeBlock({16, 15, 0}));
  assert(grid.hasScheduledTick({16, 14, 0}, Blocks::CAVE_VINES_PLANT));
  tickN(grid, 2);
  assert(grid.getBlock({16, 14, 0}).isAir());
  assert(grid.getBlock({16, 13, 0}).isAir());

  grid.rawSetBlock({18, 15, 0}, Blocks::STONE.defaultState());
  grid.rawSetBlock({18, 14, 0}, Blocks::WEEPING_VINES_PLANT.defaultState());
  grid.rawSetBlock({18, 13, 0}, Blocks::WEEPING_VINES.defaultState());
  assert(grid.removeBlock({18, 15, 0}));
  tickN(grid, 2);
  assert(grid.getBlock({18, 14, 0}).isAir());
  assert(grid.getBlock({18, 13, 0}).isAir());

  grid.rawSetBlock({20, 9, 0}, Blocks::STONE.defaultState());
  grid.rawSetBlock({20, 10, 0}, Blocks::TWISTING_VINES_PLANT.defaultState());
  grid.rawSetBlock({20, 11, 0}, Blocks::TWISTING_VINES.defaultState());
  assert(grid.removeBlock({20, 9, 0}));
  tickN(grid, 2);
  assert(grid.getBlock({20, 10, 0}).isAir());
  assert(grid.getBlock({20, 11, 0}).isAir());

  // 6. Vine attached to north stone detaches when stone removed.
  grid.rawSetBlock({24, 10, 0}, Blocks::STONE.defaultState());
  grid.rawSetBlock({24, 10, 1}, Blocks::VINE.defaultState().with("north", "true"));
  assert(grid.removeBlock({24, 10, 0}));
  assert(grid.getBlock({24, 10, 1}).isAir());
}

void testPlantsFloraDoubleSnowyMushroomLichenMoss() {
  Grid grid(0, 32, -8, -8);
  initGrid(grid);

  // 1. Double plant two-half cascade: TALL_GRASS & SUNFLOWER.
  grid.rawSetBlock({0, 10, 0}, Blocks::TALL_GRASS.defaultState().with("half", "lower"));
  grid.rawSetBlock({0, 11, 0}, Blocks::TALL_GRASS.defaultState().with("half", "upper"));
  assert(grid.removeBlock({0, 11, 0}));
  assert(grid.getBlock({0, 10, 0}).isAir());

  grid.rawSetBlock({2, 10, 0}, Blocks::SUNFLOWER.defaultState().with("half", "lower"));
  grid.rawSetBlock({2, 11, 0}, Blocks::SUNFLOWER.defaultState().with("half", "upper"));
  assert(grid.removeBlock({2, 9, 0}));
  assert(grid.getBlock({2, 10, 0}).isAir());
  assert(grid.getBlock({2, 11, 0}).isAir());

  // 2. GRASS_BLOCK snowy toggle when snow placed/removed above.
  grid.rawSetBlock({6, 9, 0}, Blocks::GRASS_BLOCK.defaultState());
  assert(!snowyOf(grid.getBlock({6, 9, 0})));
  assert(grid.setBlock({6, 10, 0}, Blocks::SNOW.defaultState()));
  assert(snowyOf(grid.getBlock({6, 9, 0})));
  assert(grid.removeBlock({6, 10, 0}));
  assert(!snowyOf(grid.getBlock({6, 9, 0})));

  // 3. BROWN_MUSHROOM_BLOCK face-bit updateShape when adjacent cap placed.
  grid.rawSetBlock({10, 10, 0}, Blocks::BROWN_MUSHROOM_BLOCK.defaultState());
  assert(grid.getBlock({10, 10, 0}).getView("east") == "true");
  assert(grid.setBlock({11, 10, 0}, Blocks::BROWN_MUSHROOM_BLOCK.defaultState()));
  assert(grid.getBlock({10, 10, 0}).getView("east") == "false");
  assert(grid.getBlock({11, 10, 0}).getView("west") == "false");

  // 4. GLOW_LICHEN multiface detachment: loses only unsupported face, then breaks when last removed.
  grid.rawSetBlock({14, 10, 0}, Blocks::STONE.defaultState());
  grid.rawSetBlock({15, 11, 0}, Blocks::STONE.defaultState());
  grid.rawSetBlock({15, 10, 0},
                   Blocks::GLOW_LICHEN.defaultState()
                       .with("west", "true")
                       .with("up", "true"));
  assert(grid.removeBlock({14, 10, 0}));
  assert(grid.getBlock({15, 10, 0}).is(Blocks::GLOW_LICHEN));
  assert(grid.getBlock({15, 10, 0}).getView("west") == "false");
  assert(grid.getBlock({15, 10, 0}).getView("up") == "true");
  assert(grid.removeBlock({15, 11, 0}));
  assert(grid.getBlock({15, 10, 0}).isAir());

  // 5. PALE_HANGING_MOSS tip property update & support tick.
  grid.rawSetBlock({20, 15, 0}, Blocks::STONE.defaultState());
  grid.rawSetBlock({20, 14, 0}, Blocks::PALE_HANGING_MOSS.defaultState().with("tip", "true"));
  assert(grid.setBlock({20, 13, 0}, Blocks::PALE_HANGING_MOSS.defaultState().with("tip", "true")));
  assert(grid.getBlock({20, 14, 0}).getView("tip") == "false");
  assert(grid.removeBlock({20, 13, 0}));
  assert(grid.getBlock({20, 14, 0}).getView("tip") == "true");
}

void testLeavesDistanceUpdate() {
  Grid grid(0, 32, -8, -8);
  initGrid(grid);

  // 1. Single OAK_LEAVES(distance=1) next to OAK_LOG: 1 -> 7 in 1 tick.
  grid.rawSetBlock({4, 10, 0}, Blocks::OAK_LOG.defaultState());
  grid.rawSetBlock({5, 10, 0}, Blocks::OAK_LEAVES.defaultState().with("distance", "1"));
  assert(grid.removeBlock({4, 10, 0}));
  assert(grid.hasScheduledTick({5, 10, 0}, Blocks::OAK_LEAVES));
  tickN(grid, 1);
  assert(grid.getBlock({5, 10, 0}).getView("distance") == "7");
  assert(plant_sim::leavesDecaying(grid.getBlock({5, 10, 0})));

  // 2. Two-leaf chain OAK_LOG + (distance=1) + (distance=2):
  // ping-pongs 1->3->5->7 and 2->4->6->7 over 6 ticks.
  grid.rawSetBlock({0, 10, 0}, Blocks::OAK_LOG.defaultState());
  grid.rawSetBlock({1, 10, 0}, Blocks::OAK_LEAVES.defaultState().with("distance", "1"));
  grid.rawSetBlock({2, 10, 0}, Blocks::OAK_LEAVES.defaultState().with("distance", "2"));

  assert(grid.removeBlock({0, 10, 0}));
  assert(grid.hasScheduledTick({1, 10, 0}, Blocks::OAK_LEAVES));
  tickN(grid, 1);
  assert(grid.getBlock({1, 10, 0}).getView("distance") == "3");
  assert(grid.hasScheduledTick({2, 10, 0}, Blocks::OAK_LEAVES));
  tickN(grid, 5);
  assert(grid.getBlock({1, 10, 0}).getView("distance") == "7");
  assert(grid.getBlock({2, 10, 0}).getView("distance") == "7");
  assert(plant_sim::leavesDecaying(grid.getBlock({2, 10, 0})));
}

void testEyeblossomNightOpenAndCascade() {
  Grid grid(0, 32, -8, -8);
  initGrid(grid, 777);

  grid.rawSetBlock({0, 10, 0}, Blocks::CLOSED_EYEBLOSSOM.defaultState());
  grid.rawSetBlock({1, 10, 0}, Blocks::CLOSED_EYEBLOSSOM.defaultState());

  // Set night time [12600, 23401) and schedule tick on (0,10,0).
  grid.setDayTime(14000);
  grid.scheduleTick({0, 10, 0}, Blocks::CLOSED_EYEBLOSSOM, 1);
  tickN(grid, 1);
  assert(grid.getBlock({0, 10, 0}).is(Blocks::OPEN_EYEBLOSSOM));
  // Nearby closed eyeblossom at (1,10,0) gets scheduled within 5..10 ticks (distance=1).
  assert(grid.hasScheduledTick({1, 10, 0}, Blocks::CLOSED_EYEBLOSSOM));
  tickN(grid, 12);
  assert(grid.getBlock({1, 10, 0}).is(Blocks::OPEN_EYEBLOSSOM));

  // Switch back to daytime and verify open eyeblossom closes.
  grid.setDayTime(1000);
  grid.scheduleTick({0, 10, 0}, Blocks::OPEN_EYEBLOSSOM, 1);
  tickN(grid, 1);
  assert(grid.getBlock({0, 10, 0}).is(Blocks::CLOSED_EYEBLOSSOM));
  tickN(grid, 12);
  assert(grid.getBlock({1, 10, 0}).is(Blocks::CLOSED_EYEBLOSSOM));
}

// Exercise RandomTickAccess and its default grass queries without World,
// a chunk store, or a link to tuff_core.
struct SingleCellAccess final : RandomTickAccess {
  BlockState cell = Blocks::AIR.defaultState();
  std::optional<int> attenuation;
  BlockState getBlock(Pos) const override { return cell; }
  std::optional<bool> isFullFluid(Pos) const override { return false; }
  std::optional<bool> isWaterFluid(Pos) const override { return false; }
  std::optional<int> lightBlockIntoUp(BlockState, Pos) const override {
    return attenuation;
  }
  std::optional<int> maxLocalRawBrightness(Pos) const override {
    return std::nullopt;
  }
  std::optional<bool> isSnowySetting(Pos) const override {
    return cell.is(Blocks::SNOW);
  }
  void setBlockAndUpdate(Pos, BlockState state) override { cell = state; }
  void setBlock(Pos, BlockState state, int) override { cell = state; }
  std::optional<bool> growSaplingTree(Pos, BlockState, Random &) override {
    return std::nullopt;
  }
};

void testStandaloneRandomTickAccess() {
  using Result = RandomTickAccess::SpreadTargetResult;
  SingleCellAccess host;
  const auto grass = Blocks::GRASS_BLOCK.defaultState();
  assert(host.canSpreadGrassTarget(grass, {}) == Result::Unsupported);
  host.attenuation = 15;
  assert(host.canSpreadGrassTarget(grass, {}) == Result::CannotSpread);
  host.setBlockAndUpdate({}, Blocks::SNOW.defaultState().with("layers", "1"));
  assert(host.canSpreadGrassTarget(grass, {}) == Result::SpreadSnowy);
  host.setBlockAndUpdate({}, Blocks::AIR.defaultState());
  host.attenuation = 0;
  assert(host.canSpreadGrassTarget(grass, {}) == Result::SpreadClear);
  host.setBlockAndUpdate({}, Blocks::NETHER_WART.defaultState());
  GridRandom random(0);
  RandomTickAccess &access = host;
  const auto result = plant_sim::netherWartRandomTick(access, {}, host.cell, random);
  assert(result == RandomTickResult::Applied && host.cell.getView("age") == "1");
}

void testGrowingPlantRandomTicks() {
  const Pos p{7, 11, 12}, above{7, 12, 12}, below{7, 10, 12};
  auto tickPlant = [](Grid &grid, int seed = 4192) {
    grid.random.setSeed(seed);
    sim::SectionRandomTicks samples{1, 0};
    grid.tickWithRandomTicks(samples, plant_sim::PlantRandomTicks{});
  };
  for (const Block *plant : {&Blocks::SUGAR_CANE, &Blocks::CACTUS}) {
    Grid grid(0, 16);
    initGrid(grid);
    grid.rawSetBlock(below, Blocks::SAND.defaultState());
    if (plant == &Blocks::SUGAR_CANE)
      grid.rawSetBlock({8, 10, 12}, Blocks::WATER.defaultState());
    grid.rawSetBlock(p, plant->defaultState().with("age", "15"));
    tickPlant(grid);
    assert(grid.getBlock(above).is(*plant));
    assert(grid.getBlock(p).getView("age") == "0");
    grid.rawSetBlock(above, airState());
    grid.rawSetBlock(below, plant->defaultState());
    grid.rawSetBlock({7, 9, 12}, plant->defaultState());
    grid.rawSetBlock(p, plant->defaultState().with("age", "15"));
    tickPlant(grid);
    assert(grid.getBlock(above).isAir());
    assert(grid.getBlock(p).getView("age") == "15");
  }
  for (const Block *plant : {&Blocks::BAMBOO, &Blocks::BAMBOO_SAPLING}) {
    Grid grid(0, 16);
    initGrid(grid);
    grid.rawSetBlock(below, Blocks::DIRT.defaultState());
    grid.rawSetBlock(p, plant->defaultState());
    grid.setDefaultRawBrightness(8);
    tickPlant(grid, 0);
    assert(grid.getBlock(above).isAir());
    grid.setDefaultRawBrightness(9);
    tickPlant(grid, 0);
    assert(grid.getBlock(p).is(Blocks::BAMBOO));
    assert(grid.getBlock(above).is(Blocks::BAMBOO));
    assert(grid.getBlock(above).getView("leaves") == "small");
  }
  using namespace plant_sim;
  for (auto spec : {&kKelpSpec, &kCaveVinesSpec, &kTwistingVinesSpec,
                    &kWeepingVinesSpec}) {
    Grid grid(0, 16);
    initGrid(grid);
    const Pos target = p.relative(spec->growthDir);
    grid.rawSetBlock(p.relative(opposite(spec->growthDir)),
                     Blocks::STONE.defaultState());
    grid.rawSetBlock(p, spec->head->defaultState().with("age", "24"));
    if (spec == &kKelpSpec) {
      tickPlant(grid);
      assert(grid.getBlock(target).isAir());
      grid.rawSetBlock(target, Blocks::WATER.defaultState());
    }
    tickPlant(grid);
    assert(grid.getBlock(p).is(*spec->body));
    assert(grid.getBlock(target).is(*spec->head));
    assert(grid.getBlock(target).getView("age") == "25");
    if (spec->hasBerries)
      assert(grid.getBlock(target).getView("berries") == "true");
  }
}

void testCropRandomTicks() {
  Grid grid(0, 16);
  initGrid(grid);
  constexpr Pos pos{7, 11, 12};
  const Pos below = pos.relative(Direction::Down);
  grid.rawSetBlock(below, Blocks::FARMLAND.defaultState().with("moisture", "7"));
  grid.rawSetBlock(pos, Blocks::WHEAT.defaultState().with("age", "6"));
  auto tickCrop = [&](int seed) {
    grid.random.setSeed(seed);
    sim::SectionRandomTicks samples{1, 0}; // First probe hits pos.
    grid.tickWithRandomTicks(samples, plant_sim::CropRandomTicks{});
    assert(!grid.isHandlingTick());
  };
  grid.tick();
  assert(grid.getBlock(pos).getView("age") == "6");
  bool missingLight = false;
  try {
    tickCrop(9);
  } catch (const std::logic_error &) {
    missingLight = true;
  }
  assert(missingLight && !grid.isHandlingTick());
  grid.setDefaultRawBrightness(8);
  tickCrop(9);
  assert(grid.getBlock(pos).getView("age") == "6");
  grid.setDefaultRawBrightness(9);
  for (const Block *crop : {&Blocks::WHEAT, &Blocks::CARROTS, &Blocks::POTATOES}) {
    grid.rawSetBlock(pos, crop->defaultState().with("age", "6"));
    assert(plant_sim::cropGrowthSpeed(grid, pos, *crop) == 4.0f);
    tickCrop(9); // First nextInt(7) succeeds on a single hydrated farmland.
    assert(grid.getBlock(pos) == crop->defaultState().with("age", "7"));
  }
  grid.rawSetBlock(pos, Blocks::BEETROOTS.defaultState().with("age", "2"));
  tickCrop(34);
  assert(grid.getBlock(pos).getView("age") == "3");
  grid.rawSetBlock(pos, Blocks::TORCHFLOWER_CROP.defaultState().with("age", "1"));
  tickCrop(34);
  assert(grid.getBlock(pos).is(Blocks::TORCHFLOWER));
  grid.rawSetBlock(below, Blocks::SOUL_SAND.defaultState());
  grid.rawSetBlock(pos, Blocks::NETHER_WART.defaultState().with("age", "2"));
  tickCrop(0);
  assert(grid.getBlock(pos).getView("age") == "3");
  grid.rawSetBlock(pos.relative(Direction::North), Blocks::JUNGLE_LOG.defaultState());
  grid.rawSetBlock(pos, Blocks::COCOA.defaultState().with("facing", "north"));
  tickCrop(0);
  assert(grid.getBlock(pos).getView("age") == "1");
}

} // namespace

int main() {
  testStandaloneRandomTickAccess();
  testGrowingPlantRandomTicks();
  testCropRandomTicks();
  testCropsStemsFarmlandDirtPathCocoa();
  testGrowingPlantsAndCascades();
  testPlantsFloraDoubleSnowyMushroomLichenMoss();
  testLeavesDistanceUpdate();
  testEyeblossomNightOpenAndCascade();
  std::cout << "standalone_plant_flora_test passed\n";
  return 0;
}
