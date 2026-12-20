#include "tuff/core/allocator.hpp"
#include "tuff/core/pos.hpp"
#include "tuff/simulation/blocks/mechanism_misc_core.hpp"
#include "tuff/simulation/blocks/sculk_core.hpp"
#include "tuff/simulation/fixed_grid_world.hpp"
#include "tuff/simulation/mechanism_sculk_pack.hpp"
#include "tuff/simulation/redstone_core_pack.hpp"
#include "tuff/simulation/standard_blocks_pack.hpp"
#include "tuff/world/block/block.hpp"
#include "tuff/world/block/block_transform.hpp"

#include <cassert>
#include <cstdint>
#include <iostream>

using namespace tuff;

namespace {

using Grid = FixedGridWorld<32, 32>;

void initMechanismGrid(Grid &grid, std::int64_t seed = 42) {
  redstone_core::registerRedstoneCorePack(grid.behaviours());
  mechanism_sculk_sim::registerMechanismSculkPack(grid.behaviours());
  grid.finalizeBehaviours();
  grid.random.setSeed(seed);
}

void tickN(Grid &grid, int n) {
  for (int i = 0; i < n; ++i)
    grid.tick();
}

void testBlockTransformsStandalone() {
  // 1. Stairs: rotate facing only; mirror swaps outer/inner per vanilla asymmetry.
  const BlockState stair = Blocks::OAK_STAIRS.defaultState()
                               .with("facing", "north")
                               .with("shape", "outer_left");
  const BlockState stairCw = blockTransformRotate(stair, Rotation::Clockwise90);
  assert(stairCw.getView("facing") == "east");
  assert(stairCw.getView("shape") == "outer_left");
  const BlockState stairMirrorLR =
      blockTransformMirror(stair, Mirror::LeftRight);
  assert(stairMirrorLR.getView("facing") == "south");
  assert(stairMirrorLR.getView("shape") == "outer_right");
  const BlockState stairInnerEast = Blocks::OAK_STAIRS.defaultState()
                                        .with("facing", "east")
                                        .with("shape", "inner_left");
  const BlockState stairMirrorFB =
      blockTransformMirror(stairInnerEast, Mirror::FrontBack);
  assert(stairMirrorFB.getView("facing") == "west");
  assert(stairMirrorFB.getView("shape") == "inner_left");

  // 2. Doors: FrontBack mirror on Z-axis keeps facing, still cycles hinge.
  const BlockState door = Blocks::OAK_DOOR.defaultState()
                              .with("facing", "north")
                              .with("hinge", "left");
  const BlockState doorMirrored = blockTransformMirror(door, Mirror::FrontBack);
  assert(doorMirrored.getView("facing") == "north");
  assert(doorMirrored.getView("hinge") == "right");

  // 3. Rails: rotate & mirror RailShape.
  const BlockState rail =
      Blocks::RAIL.defaultState().with("shape", "ascending_north");
  assert(blockTransformRotate(rail, Rotation::Clockwise90).getView("shape") ==
         "ascending_east");
  assert(blockTransformMirror(rail, Mirror::LeftRight).getView("shape") ==
         "ascending_south");
  const BlockState poweredRail =
      Blocks::POWERED_RAIL.defaultState().with("shape", "north_south");
  assert(blockTransformRotate(poweredRail, Rotation::Clockwise90)
             .getView("shape") == "east_west");

  // 4. Repeaters, Pistons, Observers.
  const BlockState repeater = Blocks::REPEATER.defaultState()
                                  .with("facing", "north")
                                  .with("delay", "3")
                                  .with("locked", "true");
  const BlockState repRot =
      blockTransformRotate(repeater, Rotation::Counterclockwise90);
  assert(repRot.getView("facing") == "west");
  assert(repRot.getView("delay") == "3");
  assert(repRot.getView("locked") == "true");

  const BlockState pistonUp =
      Blocks::STICKY_PISTON.defaultState().with("facing", "up");
  assert(blockTransformRotate(pistonUp, Rotation::Clockwise90)
             .getView("facing") == "up");
  const BlockState pistonEast =
      Blocks::PISTON.defaultState().with("facing", "east");
  assert(blockTransformMirror(pistonEast, Mirror::FrontBack)
             .getView("facing") == "west");

  const BlockState observer =
      Blocks::OBSERVER.defaultState().with("facing", "south");
  assert(blockTransformApply(observer, Mirror::LeftRight,
                             Rotation::Clockwise90)
             .getView("facing") == "east");

  // 5. Logs, Chests, Signs.
  const BlockState logX = Blocks::OAK_LOG.defaultState().with("axis", "x");
  assert(blockTransformRotate(logX, Rotation::Clockwise90).getView("axis") ==
         "z");
  assert(blockTransformRotate(logX, Rotation::Clockwise180).getView("axis") ==
         "x");

  const BlockState chest =
      Blocks::CHEST.defaultState().with("facing", "west").with("type", "left");
  assert(blockTransformRotate(chest, Rotation::Clockwise90).getView("facing") ==
         "north");

  const BlockState standingSign =
      Blocks::OAK_SIGN.defaultState().with("rotation", "0");
  assert(blockTransformRotate(standingSign, Rotation::Clockwise90)
             .getView("rotation") == "4");
  assert(blockTransformMirror(
             Blocks::OAK_SIGN.defaultState().with("rotation", "2"),
             Mirror::FrontBack)
             .getView("rotation") == "14");
  const BlockState wallSign =
      Blocks::OAK_WALL_SIGN.defaultState().with("facing", "east");
  assert(blockTransformRotate(wallSign, Rotation::Clockwise180)
             .getView("facing") == "west");
}

void testComposterPortalSnowDripleafScaffolding() {
  Grid grid(0, 32, -4, -4);
  initMechanismGrid(grid);

  // 1. Composter level 7 -> 8 after 20 ticks.
  assert(grid.setBlock({0, 10, 0},
                       Blocks::COMPOSTER.defaultState().with("level", "7")));
  assert(grid.hasScheduledTick({0, 10, 0}, Blocks::COMPOSTER));
  tickN(grid, 19);
  assert(grid.getBlock({0, 10, 0}).getView("level") == "7");
  tickN(grid, 1);
  assert(grid.getBlock({0, 10, 0}).getView("level") == "8");

  // 2. Nether portal breaks when obsidian frame loses a block.
  for (int x = 4; x <= 7; ++x) {
    grid.rawSetBlock({x, 10, 0}, Blocks::OBSIDIAN.defaultState());
    grid.rawSetBlock({x, 14, 0}, Blocks::OBSIDIAN.defaultState());
  }
  for (int y = 11; y <= 13; ++y) {
    grid.rawSetBlock({4, y, 0}, Blocks::OBSIDIAN.defaultState());
    grid.rawSetBlock({7, y, 0}, Blocks::OBSIDIAN.defaultState());
    grid.rawSetBlock({5, y, 0},
                     Blocks::NETHER_PORTAL.defaultState().with("axis", "x"));
    grid.rawSetBlock({6, y, 0},
                     Blocks::NETHER_PORTAL.defaultState().with("axis", "x"));
  }
  assert(grid.removeBlock({5, 14, 0}));
  assert(grid.getBlock({5, 13, 0}).isAir());

  // 3. Snow layer survival & breaking.
  grid.rawSetBlock({10, 9, 0}, Blocks::STONE.defaultState());
  grid.rawSetBlock({10, 10, 0}, Blocks::SNOW.defaultState().with("layers", "1"));
  assert(mechanism_sim::snowCanSurviveT(grid, {10, 10, 0},
                                        grid.getBlock({10, 10, 0})));
  assert(grid.removeBlock({10, 9, 0}));
  assert(grid.getBlock({10, 10, 0}).isAir());

  grid.rawSetBlock({11, 9, 0}, Blocks::ICE.defaultState());
  assert(!mechanism_sim::snowCanSurviveT(grid, {11, 10, 0},
                                         Blocks::SNOW.defaultState()));
  grid.rawSetBlock({12, 9, 0}, Blocks::MUD.defaultState());
  assert(mechanism_sim::snowCanSurviveT(grid, {12, 10, 0},
                                        Blocks::SNOW.defaultState()));

  // 4. BigDripleaf, Stem, SmallDripleaf.
  grid.rawSetBlock({15, 9, 0}, Blocks::CLAY.defaultState());
  grid.rawSetBlock({15, 10, 0}, Blocks::BIG_DRIPLEAF_STEM.defaultState());
  grid.rawSetBlock(
      {15, 11, 0},
      Blocks::BIG_DRIPLEAF.defaultState().with("tilt", "partial"));
  assert(mechanism_sim::bigDripleafStemCanSurviveT(grid, {15, 10, 0}));
  assert(grid.setBlock({16, 11, 0}, Blocks::REDSTONE_BLOCK.defaultState()));
  assert(grid.getBlock({15, 11, 0}).getView("tilt") == "none");
  assert(grid.removeBlock({15, 9, 0}));
  assert(grid.hasScheduledTick({15, 10, 0}, Blocks::BIG_DRIPLEAF_STEM));

  grid.rawSetBlock({18, 9, 0}, Blocks::MOSS_BLOCK.defaultState());
  grid.rawSetBlock({18, 10, 0},
                   Blocks::SMALL_DRIPLEAF.defaultState().with("half", "lower"));
  grid.rawSetBlock({18, 11, 0},
                   Blocks::SMALL_DRIPLEAF.defaultState().with("half", "upper"));
  assert(grid.removeBlock({18, 9, 0}));
  assert(grid.getBlock({18, 10, 0}).isAir());
  assert(grid.getBlock({18, 11, 0}).isAir());

  // 5. Scaffolding onPlace + updateShape schedule.
  grid.rawSetBlock({20, 9, 0}, Blocks::STONE.defaultState());
  assert(grid.setBlock({20, 10, 0},
                       Blocks::SCAFFOLDING.defaultState().with("distance", "7")));
  assert(grid.hasScheduledTick({20, 10, 0}, Blocks::SCAFFOLDING));
}

void testCauldronRodChestHopperDispenserCrafter() {
  Grid grid(0, 32, -4, -4);
  initMechanismGrid(grid);

  // 1. Cauldron filled from pointed dripstone stalactite + water source.
  grid.rawSetBlock({0, 10, 0}, Blocks::CAULDRON.defaultState());
  grid.rawSetBlock({0, 14, 0},
                   Blocks::POINTED_DRIPSTONE.defaultState()
                       .with("vertical_direction", "down")
                       .with("thickness", "tip"));
  grid.rawSetBlock({0, 15, 0}, Blocks::DRIPSTONE_BLOCK.defaultState());
  grid.rawSetBlock({0, 16, 0}, Blocks::WATER.defaultState());
  grid.scheduleTick({0, 10, 0}, Blocks::CAULDRON, 1);
  tickN(grid, 1);
  assert(grid.getBlock({0, 10, 0}).is(Blocks::WATER_CAULDRON));
  assert(grid.getBlock({0, 10, 0}).getView("level") == "1");
  grid.scheduleTick({0, 10, 0}, Blocks::WATER_CAULDRON, 1);
  tickN(grid, 1);
  assert(grid.getBlock({0, 10, 0}).getView("level") == "2");

  // 2. Lightning rod powered tick resets to false.
  grid.rawSetBlock(
      {3, 10, 0},
      Blocks::LIGHTNING_ROD.defaultState().with("powered", "true"));
  grid.scheduleTick({3, 10, 0}, Blocks::LIGHTNING_ROD, 1);
  tickN(grid, 1);
  assert(grid.getBlock({3, 10, 0}).getView("powered") == "false");

  // 3. Chest double-chest pairing & unpairing via updateShape.
  grid.rawSetBlock({6, 10, 0},
                   Blocks::CHEST.defaultState()
                       .with("facing", "north")
                       .with("type", "single"));
  assert(grid.setBlock({7, 10, 0},
                       Blocks::CHEST.defaultState()
                           .with("facing", "north")
                           .with("type", "right")));
  assert(grid.getBlock({6, 10, 0}).getView("type") == "left");
  assert(grid.removeBlock({7, 10, 0}));
  assert(grid.getBlock({6, 10, 0}).getView("type") == "single");

  // 4. Hopper enabled toggle on neighbor signal.
  assert(grid.setBlock({10, 10, 0}, Blocks::HOPPER.defaultState()));
  assert(grid.getBlock({10, 10, 0}).getView("enabled") == "true");
  assert(grid.setBlock({11, 10, 0}, Blocks::REDSTONE_BLOCK.defaultState()));
  assert(grid.getBlock({10, 10, 0}).getView("enabled") == "false");
  assert(grid.removeBlock({11, 10, 0}));
  assert(grid.getBlock({10, 10, 0}).getView("enabled") == "true");

  // 5. Dispenser / Dropper / Crafter triggered toggle + 4-tick schedule.
  assert(grid.setBlock({14, 10, 0}, Blocks::DISPENSER.defaultState()));
  assert(grid.setBlock({15, 10, 0}, Blocks::REDSTONE_BLOCK.defaultState()));
  assert(grid.getBlock({14, 10, 0}).getView("triggered") == "true");
  assert(grid.hasScheduledTick({14, 10, 0}, Blocks::DISPENSER));
  assert(grid.removeBlock({15, 10, 0}));
  assert(grid.getBlock({14, 10, 0}).getView("triggered") == "false");

  assert(grid.setBlock({14, 12, 0}, Blocks::DROPPER.defaultState()));
  assert(grid.setBlock({14, 14, 0}, Blocks::REDSTONE_BLOCK.defaultState()));
  assert(grid.setBlock({15, 12, 0}, Blocks::STONE.defaultState()));
  assert(grid.getBlock({14, 12, 0}).getView("triggered") == "true");
  assert(grid.hasScheduledTick({14, 12, 0}, Blocks::DROPPER));

  assert(grid.setBlock({18, 10, 0},
                       Blocks::CRAFTER.defaultState().with("crafting", "true")));
  assert(grid.setBlock({19, 10, 0}, Blocks::REDSTONE_BLOCK.defaultState()));
  assert(grid.getBlock({18, 10, 0}).getView("triggered") == "true");
  assert(grid.hasScheduledTick({18, 10, 0}, Blocks::CRAFTER));
  assert(grid.removeBlock({19, 10, 0}));
  assert(grid.getBlock({18, 10, 0}).getView("triggered") == "false");
  assert(grid.getBlock({18, 10, 0}).getView("crafting") == "false");
}

void testSculkFamily() {
  Grid grid(0, 32, -4, -4);
  initMechanismGrid(grid);

  // 1. Sculk sensor active -> cooldown -> inactive + redstone signal.
  assert(grid.setBlock({2, 10, 2}, Blocks::SCULK_SENSOR.defaultState()));
  assert(grid.setBlock({2, 10, 2},
                       Blocks::SCULK_SENSOR.defaultState()
                           .with("sculk_sensor_phase", "active")
                           .with("power", "9")));
  assert(grid.isSignalSource(grid.getBlock({2, 10, 2})));
  assert(grid.getSignal({2, 10, 2}, Direction::North) == 9);
  assert(grid.getDirectSignal({2, 10, 2}, Direction::Up) == 9);
  assert(grid.getDirectSignal({2, 10, 2}, Direction::North) == 0);
  grid.scheduleTick({2, 10, 2}, Blocks::SCULK_SENSOR, 1);
  tickN(grid, 1);
  assert(grid.getBlock({2, 10, 2}).getView("sculk_sensor_phase") == "cooldown");
  assert(grid.getBlock({2, 10, 2}).getView("power") == "0");
  assert(grid.getSignal({2, 10, 2}, Direction::North) == 0);
  assert(grid.hasScheduledTick({2, 10, 2}, Blocks::SCULK_SENSOR));
  tickN(grid, 10);
  assert(grid.getBlock({2, 10, 2}).getView("sculk_sensor_phase") == "inactive");

  // 2. Calibrated sculk sensor suppresses signal on facing direction.
  const BlockState calibrated = Blocks::CALIBRATED_SCULK_SENSOR.defaultState()
                                    .with("facing", "north")
                                    .with("sculk_sensor_phase", "active")
                                    .with("power", "7");
  grid.rawSetBlock({6, 10, 2}, calibrated);
  assert(grid.getSignal({6, 10, 2}, Direction::North) == 0);
  assert(grid.getSignal({6, 10, 2}, Direction::South) == 7);

  // 3. Sculk shrieker shrieking=true -> false.
  grid.rawSetBlock({10, 10, 2},
                   Blocks::SCULK_SHRIEKER.defaultState().with("shrieking", "true"));
  grid.scheduleTick({10, 10, 2}, Blocks::SCULK_SHRIEKER, 1);
  tickN(grid, 1);
  assert(grid.getBlock({10, 10, 2}).getView("shrieking") == "false");

  // 4. Sculk vein multiface updateShape.
  grid.rawSetBlock({14, 10, 2}, Blocks::STONE.defaultState());
  grid.rawSetBlock({15, 11, 2}, Blocks::STONE.defaultState());
  grid.rawSetBlock({15, 10, 2},
                   Blocks::SCULK_VEIN.defaultState()
                       .with("west", "true")
                       .with("up", "true"));
  assert(grid.removeBlock({14, 10, 2}));
  assert(grid.getBlock({15, 10, 2}).is(Blocks::SCULK_VEIN));
  assert(grid.getBlock({15, 10, 2}).getView("west") == "false");
  assert(grid.getBlock({15, 10, 2}).getView("up") == "true");
  assert(grid.removeBlock({15, 11, 2}));
  assert(grid.getBlock({15, 10, 2}).isAir());
}

void testStandardBlocksPackComposition() {
  Grid grid(0, 32, -4, -4);
  registerStandardBlocksPack(grid.behaviours());
  grid.finalizeBehaviours();
  grid.random.setSeed(2026);

  // Verify zero callback clobbering across B1-B5 + World-Eater in one world:
  // 1. Scaffolding (B2 tick + B5 onPlace/updateShape)
  grid.rawSetBlock({0, 9, 0}, Blocks::STONE.defaultState());
  assert(grid.setBlock({0, 10, 0}, Blocks::SCAFFOLDING.defaultState()));
  assert(grid.setBlock({0, 11, 0}, Blocks::SCAFFOLDING.defaultState()));
  assert(grid.setBlock({1, 11, 0}, Blocks::SCAFFOLDING.defaultState()));
  tickN(grid, 2);
  assert(grid.getBlock({1, 11, 0}).getView("distance") == "1");
  assert(grid.removeBlock({0, 11, 0}));
  tickN(grid, 2);
  assert(grid.getBlock({1, 11, 0}).isAir());

  // 2. Composter (B1 analog output + B5 onPlace/tick) + Comparator (B1)
  grid.rawSetBlock({5, 9, 0}, Blocks::STONE.defaultState());
  grid.rawSetBlock({6, 9, 0}, Blocks::STONE.defaultState());
  assert(grid.setBlock(
      {6, 10, 0},
      Blocks::COMPARATOR.defaultState().with("facing", "west")));
  assert(grid.setBlock({5, 10, 0},
                       Blocks::COMPOSTER.defaultState().with("level", "7")));
  tickN(grid, 2);
  assert(grid.getBlock({6, 10, 0}).getView("powered") == "true");
  tickN(grid, 20);
  assert(grid.getBlock({5, 10, 0}).getView("level") == "8");

  // 3. Lightning rod (B1 signal + B2 shape + B5 tick)
  grid.rawSetBlock({10, 9, 0}, Blocks::STONE.defaultState());
  assert(grid.setBlock(
      {10, 10, 0},
      Blocks::LIGHTNING_ROD.defaultState().with("powered", "true")));
  assert(grid.getSignal({10, 10, 0}, Direction::Down) == 15);
  assert(grid.hasScheduledTick({10, 10, 0}, Blocks::LIGHTNING_ROD));
  tickN(grid, 8);
  assert(grid.getBlock({10, 10, 0}).getView("powered") == "false");

  // 4. Piston (World-Eater) + Farmland/Wheat (B4) + SculkSensor (B5)
  assert(grid.setBlock(
      {14, 10, 0},
      Blocks::PISTON.defaultState().with("facing", "east")));
  assert(grid.setBlock({15, 10, 0}, Blocks::STONE.defaultState()));
  assert(grid.setBlock({14, 10, 1}, Blocks::REDSTONE_BLOCK.defaultState()));
  tickN(grid, 4);
  assert(grid.getBlock({16, 10, 0}).is(Blocks::STONE));

  grid.rawSetBlock({20, 9, 0}, Blocks::FARMLAND.defaultState());
  grid.rawSetBlock({20, 10, 0}, Blocks::WHEAT.defaultState());
  assert(grid.setBlock({20, 9, 0}, Blocks::DIRT.defaultState()));
  assert(grid.getBlock({20, 10, 0}).isAir());

  assert(grid.setBlock({22, 10, 0}, Blocks::SCULK_SENSOR.defaultState()));
  assert(grid.setBlock({22, 10, 0},
                       Blocks::SCULK_SENSOR.defaultState()
                           .with("sculk_sensor_phase", "active")
                           .with("power", "5")));
  grid.scheduleTick({22, 10, 0}, Blocks::SCULK_SENSOR, 1);
  tickN(grid, 11);
  assert(grid.getBlock({22, 10, 0}).getView("sculk_sensor_phase") == "inactive");

  // 5. Sculk sensor vibration frequency 7 -> comparator outputs 7 while active, drops to 0 after cooldown.
  grid.rawSetBlock({24, 9, 0}, Blocks::STONE.defaultState());
  grid.rawSetBlock({25, 9, 0}, Blocks::STONE.defaultState());
  assert(grid.setBlock({24, 10, 0}, Blocks::SCULK_SENSOR.defaultState()));
  assert(grid.setBlock(
      {25, 10, 0},
      Blocks::COMPARATOR.defaultState().with("facing", "west")));
  redstone_sim::diodeSetPlacedByT(grid, {25, 10, 0},
                                  grid.getBlock({25, 10, 0}));
  grid.triggerSculkVibration({24, 10, 0}, 7);
  assert(grid.sculkVibrationFrequency({24, 10, 0}) == 7);
  assert(grid.getBlock({24, 10, 0}).getView("sculk_sensor_phase") == "active");
  assert(grid.getAnalogOutputSignal({24, 10, 0}, grid.getBlock({24, 10, 0}),
                                    Direction::West) == 7);
  tickN(grid, 2);
  assert(grid.comparatorOutput({25, 10, 0}) == 7);
  tickN(grid, 28); // active -> cooldown at tick 30
  assert(grid.getBlock({24, 10, 0}).getView("sculk_sensor_phase") == "cooldown");
  tickN(grid, 2);
  assert(grid.comparatorOutput({25, 10, 0}) == 0);
  tickN(grid, 8);
  assert(grid.getBlock({24, 10, 0}).getView("sculk_sensor_phase") == "inactive");
  assert(grid.comparatorOutput({25, 10, 0}) == 0);

  // Replacing the sculk sensor clears its stored vibration frequency.
  assert(grid.setBlock({24, 10, 0}, Blocks::AIR.defaultState()));
  assert(grid.sculkVibrationFrequency({24, 10, 0}) == 0);
}

} // namespace

int main() {
  testBlockTransformsStandalone();
  testComposterPortalSnowDripleafScaffolding();
  testCauldronRodChestHopperDispenserCrafter();
  testSculkFamily();
  testStandardBlocksPackComposition();
  std::cout << "standalone_mechanism_sculk_test passed\n";
  return 0;
}
