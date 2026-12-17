#include "tuff/core/allocator.hpp"
#include "tuff/core/pos.hpp"
#include "tuff/simulation/blocks/building_core.hpp"
#include "tuff/simulation/blocks/decor_core.hpp"
#include "tuff/simulation/blocks/sign_and_copper_core.hpp"
#include "tuff/simulation/building_decor_pack.hpp"
#include "tuff/simulation/fixed_grid_world.hpp"
#include "tuff/simulation/redstone_core_pack.hpp"
#include "tuff/simulation/redstone_full_pack.hpp"
#include "tuff/world/block/block.hpp"
#include "tuff/world/block/copper_family.hpp"

#include <cassert>
#include <cstdint>
#include <iostream>

using namespace tuff;

namespace {

using Grid = FixedGridWorld<64, 64>;

void initGrid(Grid &grid, bool withRedstone = true) {
  if (withRedstone)
    redstone_sim::registerRedstoneFullPack(grid.behaviours());
  building_sim::registerBuildingDecorPack(grid.behaviours());
  if (!withRedstone) {
    grid.behaviours().registerNoOverride(Blocks::STONE);
    grid.behaviours().registerNoOverride(Blocks::SMOOTH_STONE);
    grid.behaviours().registerNoOverride(Blocks::GLASS);
    BlockSimulationBehaviours<Grid> rbBeh{};
    rbBeh.isSignalSource = &redstone_core::redstoneBlockIsSignalSource<Grid>;
    rbBeh.getSignal = &redstone_core::redstoneBlockGetSignal<Grid>;
    grid.behaviours().registerBlock(Blocks::REDSTONE_BLOCK, rbBeh);
  }
  grid.behaviours().registerNoOverride(Blocks::BARRIER);
  grid.behaviours().registerNoOverride(Blocks::OAK_LEAVES);
  grid.behaviours().registerNoOverride(Blocks::WATER);
  grid.finalizeBehaviours();
  for (int x = -8; x < 48; ++x) {
    for (int z = -8; z < 48; ++z) {
      grid.rawSetBlock({x, 9, z}, Blocks::SMOOTH_STONE.defaultState());
    }
  }
}

void tickN(Grid &grid, int n) {
  for (int i = 0; i < n; ++i)
    grid.tick();
}

void testFenceConnectionsAndGate() {
  Grid grid(0, 32, -8, -8);
  initGrid(grid);

  // Wooden fence connects to wooden fence and solid blocks, NOT nether brick fence.
  assert(grid.setBlock({0, 10, 0}, Blocks::OAK_FENCE.defaultState()));
  assert(grid.setBlock({1, 10, 0}, Blocks::OAK_FENCE.defaultState()));
  assert(grid.setBlock({2, 10, 0}, Blocks::NETHER_BRICK_FENCE.defaultState()));
  assert(grid.setBlock({3, 10, 0}, Blocks::NETHER_BRICK_FENCE.defaultState()));
  assert(grid.setBlock({0, 10, -1}, Blocks::STONE.defaultState()));

  const BlockState oak0 = grid.getBlock({0, 10, 0});
  assert(oak0.getView("east") == "true");
  assert(oak0.getView("north") == "true");
  assert(oak0.getView("west") == "false");

  const BlockState oak1 = grid.getBlock({1, 10, 0});
  assert(oak1.getView("west") == "true");
  assert(oak1.getView("east") == "false");

  const BlockState nb2 = grid.getBlock({2, 10, 0});
  assert(nb2.getView("west") == "false");
  assert(nb2.getView("east") == "true");

  // Fence gate connects perpendicular to its facing, and sets in_wall=true next to walls.
  assert(grid.setBlock({10, 10, 0},
                       Blocks::OAK_FENCE_GATE.defaultState().with("facing", "north")));
  assert(grid.setBlock({9, 10, 0}, Blocks::OAK_FENCE.defaultState()));
  assert(grid.setBlock({11, 10, 0}, Blocks::COBBLESTONE_WALL.defaultState()));
  assert(grid.getBlock({9, 10, 0}).getView("east") == "true");
  assert(grid.getBlock({10, 10, 0}).getView("in_wall") == "true");

  // Parallel fence does NOT connect to north-facing fence gate.
  assert(grid.setBlock({10, 10, 1}, Blocks::OAK_FENCE.defaultState()));
  assert(grid.getBlock({10, 10, 1}).getView("north") == "false");

  // Removing wall clears in_wall on fence gate.
  assert(grid.setBlock({11, 10, 0}, airState()));
  assert(grid.getBlock({10, 10, 0}).getView("in_wall") == "false");

  // Redstone signal toggles fence gate powered + open.
  assert(grid.setBlock({10, 11, 0}, Blocks::REDSTONE_BLOCK.defaultState()));
  assert(poweredOf(grid.getBlock({10, 10, 0})));
  assert(openOf(grid.getBlock({10, 10, 0})));
  assert(grid.setBlock({10, 11, 0}, airState()));
  assert(!poweredOf(grid.getBlock({10, 10, 0})));
  assert(!openOf(grid.getBlock({10, 10, 0})));
}

void testWallAndIronBarsConnections() {
  Grid grid(0, 32, -8, -8);
  initGrid(grid);

  // Straight north-south wall drops post (up=false), tall above keeps tall, torch overrides post.
  assert(grid.setBlock({0, 10, 0}, Blocks::COBBLESTONE_WALL.defaultState()));
  assert(grid.getBlock({0, 10, 0}).getView("up") == "true");
  assert(grid.setBlock({0, 10, -1}, Blocks::COBBLESTONE_WALL.defaultState()));
  assert(grid.setBlock({0, 10, 1}, Blocks::COBBLESTONE_WALL.defaultState()));
  assert(grid.getBlock({0, 10, 0}).getView("north") == "low");
  assert(grid.getBlock({0, 10, 0}).getView("south") == "low");
  assert(grid.getBlock({0, 10, 0}).getView("up") == "false");

  assert(grid.setBlock({0, 11, 0}, Blocks::STONE.defaultState()));
  assert(grid.getBlock({0, 10, 0}).getView("north") == "tall");
  assert(grid.getBlock({0, 10, 0}).getView("south") == "tall");
  assert(grid.getBlock({0, 10, 0}).getView("up") == "false");

  // Torch above triggers WallPostOverride -> up=true.
  assert(grid.setBlock({0, 11, 0}, Blocks::TORCH.defaultState()));
  assert(grid.getBlock({0, 10, 0}).getView("north") == "low");
  assert(grid.getBlock({0, 10, 0}).getView("up") == "true");

  // Iron bars & glass pane connect to each other, walls, and copper bars, NOT barrier/leaves.
  assert(grid.setBlock({6, 10, 0}, Blocks::IRON_BARS.defaultState()));
  assert(grid.setBlock({7, 10, 0}, Blocks::GLASS_PANE.defaultState()));
  assert(grid.setBlock({8, 10, 0}, Blocks::COPPER_BARS.defaultState()));
  assert(grid.setBlock({9, 10, 0}, Blocks::COBBLESTONE_WALL.defaultState()));
  assert(grid.setBlock({6, 10, -1}, Blocks::BARRIER.defaultState()));
  assert(grid.setBlock({6, 10, 1}, Blocks::OAK_LEAVES.defaultState()));

  const BlockState bars6 = grid.getBlock({6, 10, 0});
  assert(bars6.getView("east") == "true");
  assert(bars6.getView("north") == "false");
  assert(bars6.getView("south") == "false");
  assert(grid.getBlock({7, 10, 0}).getView("west") == "true");
  assert(grid.getBlock({7, 10, 0}).getView("east") == "true");
  assert(grid.getBlock({8, 10, 0}).getView("west") == "true");
  assert(grid.getBlock({8, 10, 0}).getView("east") == "true");
}

void testStairShapeUpdates() {
  Grid grid(0, 32, -8, -8);
  initGrid(grid);

  const BlockState stairNorth =
      Blocks::OAK_STAIRS.defaultState().with("facing", "north").with("half", "bottom");
  const BlockState stairEast =
      Blocks::OAK_STAIRS.defaultState().with("facing", "east").with("half", "bottom");
  const BlockState stairEastTop =
      Blocks::OAK_STAIRS.defaultState().with("facing", "east").with("half", "top");

  assert(grid.setBlock({0, 10, 0}, stairNorth));
  assert(grid.getBlock({0, 10, 0}).getView("shape") == "straight");

  // Behind (north = z-1) stair facing east -> outer_right.
  assert(grid.setBlock({0, 10, -1}, stairEast));
  assert(grid.getBlock({0, 10, 0}).getView("shape") == "outer_right");

  // Different half -> does not connect -> straight.
  assert(grid.setBlock({0, 10, -1}, stairEastTop));
  assert(grid.getBlock({0, 10, 0}).getView("shape") == "straight");
  assert(grid.setBlock({0, 10, -1}, airState()));

  // In front (south = z+1) stair facing east -> inner_right.
  assert(grid.setBlock({0, 10, 1}, stairEast));
  assert(grid.getBlock({0, 10, 0}).getView("shape") == "inner_right");

  assert(grid.setBlock({0, 10, 1}, airState()));
  assert(grid.getBlock({0, 10, 0}).getView("shape") == "straight");
}

void testBedDoorAndTrapdoor() {
  Grid grid(0, 32, -8, -8);
  initGrid(grid, /*withRedstone=*/false); // Verify standalone pack handles doors/trapdoors/beds.

  // Bed two-half break cascade.
  assert(grid.setBlock(
      {0, 10, 0},
      Blocks::RED_BED.defaultState().with("facing", "north").with("part", "foot")));
  assert(grid.setBlock(
      {0, 10, -1},
      Blocks::RED_BED.defaultState().with("facing", "north").with("part", "head")));
  assert(grid.setBlock({0, 10, 0}, airState()));
  assert(grid.getBlock({0, 10, -1}).isAir());

  // Door support & redstone toggle.
  assert(grid.setBlock({4, 10, 0}, Blocks::STONE.defaultState()));
  assert(grid.setBlock(
      {4, 11, 0},
      Blocks::OAK_DOOR.defaultState().with("half", "lower").with("facing", "north")));
  assert(grid.setBlock(
      {4, 12, 0},
      Blocks::OAK_DOOR.defaultState().with("half", "upper").with("facing", "north")));
  assert(grid.setBlock({5, 11, 0}, Blocks::REDSTONE_BLOCK.defaultState()));
  assert(openOf(grid.getBlock({4, 11, 0})));
  assert(openOf(grid.getBlock({4, 12, 0})));
  assert(grid.setBlock({4, 10, 0}, airState()));
  assert(grid.getBlock({4, 11, 0}).isAir());
  assert(grid.getBlock({4, 12, 0}).isAir());

  // Trapdoor redstone toggle.
  assert(grid.setBlock({8, 10, 0}, Blocks::OAK_TRAPDOOR.defaultState()));
  assert(grid.setBlock({9, 10, 0}, Blocks::REDSTONE_BLOCK.defaultState()));
  assert(openOf(grid.getBlock({8, 10, 0})));
  assert(grid.setBlock({9, 10, 0}, airState()));
  assert(!openOf(grid.getBlock({8, 10, 0})));
}

void testSupportDependentDecorSignsAndSkull() {
  Grid grid(0, 32, -8, -8);
  initGrid(grid);

  // Carpet breaks when block below becomes air.
  assert(grid.setBlock({0, 10, 0}, Blocks::STONE.defaultState()));
  assert(grid.setBlock({0, 11, 0}, Blocks::WHITE_CARPET.defaultState()));
  assert(grid.setBlock({0, 10, 0}, airState()));
  assert(grid.getBlock({0, 11, 0}).isAir());

  // Torch & wall torch break on support loss.
  assert(grid.setBlock({2, 10, 0}, Blocks::STONE.defaultState()));
  assert(grid.setBlock({2, 11, 0}, Blocks::TORCH.defaultState()));
  assert(grid.setBlock(
      {3, 10, 0}, Blocks::WALL_TORCH.defaultState().with("facing", "east")));
  assert(grid.setBlock({2, 10, 0}, airState()));
  assert(grid.getBlock({2, 11, 0}).isAir());
  assert(grid.getBlock({3, 10, 0}).isAir());

  // Torch cannot survive on UnstableBottomCenter (fence gate).
  assert(grid.setBlock({2, 10, 2}, Blocks::OAK_FENCE_GATE.defaultState()));
  assert(!building_sim::torchCanSurviveT(grid, {2, 11, 2}, Blocks::TORCH.defaultState()));

  // Lantern (standing + hanging) and copper lantern.
  assert(grid.setBlock({5, 10, 0}, Blocks::STONE.defaultState()));
  assert(grid.setBlock({5, 11, 0}, Blocks::LANTERN.defaultState()));
  assert(grid.setBlock({5, 13, 0}, Blocks::STONE.defaultState()));
  assert(grid.setBlock(
      {5, 12, 0}, Blocks::COPPER_LANTERN.defaultState().with("hanging", "true")));
  assert(grid.setBlock({5, 10, 0}, airState()));
  assert(grid.setBlock({5, 13, 0}, airState()));
  assert(grid.getBlock({5, 11, 0}).isAir());
  assert(grid.getBlock({5, 12, 0}).isAir());

  // Ladder.
  assert(grid.setBlock({7, 10, 0}, Blocks::STONE.defaultState()));
  assert(grid.setBlock({8, 10, 0},
                       Blocks::LADDER.defaultState().with("facing", "east")));
  assert(grid.setBlock({7, 10, 0}, airState()));
  assert(grid.getBlock({8, 10, 0}).isAir());

  // Standing sign, wall sign, ceiling hanging sign, wall hanging sign.
  assert(grid.setBlock({10, 10, 0}, Blocks::STONE.defaultState()));
  assert(grid.setBlock({10, 11, 0}, Blocks::OAK_SIGN.defaultState()));
  assert(grid.setBlock(
      {11, 10, 0}, Blocks::OAK_WALL_SIGN.defaultState().with("facing", "east")));
  assert(grid.setBlock({10, 10, 0}, airState()));
  assert(grid.getBlock({10, 11, 0}).isAir());
  assert(grid.getBlock({11, 10, 0}).isAir());

  assert(grid.setBlock({13, 12, 0}, Blocks::STONE.defaultState()));
  assert(grid.setBlock({13, 11, 0}, Blocks::OAK_HANGING_SIGN.defaultState()));
  assert(grid.setBlock({13, 12, 0}, airState()));
  assert(grid.getBlock({13, 11, 0}).isAir());

  // Wall hanging sign does NOT break when side support removed (26.1 parity).
  assert(grid.setBlock({15, 11, 0}, Blocks::STONE.defaultState()));
  assert(grid.setBlock(
      {15, 11, 1},
      Blocks::OAK_WALL_HANGING_SIGN.defaultState().with("facing", "east")));
  assert(grid.setBlock({15, 11, 0}, airState()));
  assert(grid.getBlock({15, 11, 1}).is(Blocks::OAK_WALL_HANGING_SIGN));

  // Standing & wall banner, cake, candle_cake, candle.
  assert(grid.setBlock({18, 10, 0}, Blocks::STONE.defaultState()));
  assert(grid.setBlock({18, 11, 0}, Blocks::WHITE_BANNER.defaultState()));
  assert(grid.setBlock(
      {19, 10, 0},
      Blocks::WHITE_WALL_BANNER.defaultState().with("facing", "east")));
  assert(grid.setBlock({18, 10, 0}, airState()));
  assert(grid.getBlock({18, 11, 0}).isAir());
  assert(grid.getBlock({19, 10, 0}).isAir());

  assert(grid.setBlock({21, 10, 0}, Blocks::STONE.defaultState()));
  assert(grid.setBlock({21, 11, 0}, Blocks::CAKE.defaultState()));
  assert(grid.setBlock({22, 10, 0}, Blocks::STONE.defaultState()));
  assert(grid.setBlock({22, 11, 0}, Blocks::CANDLE_CAKE.defaultState()));
  assert(grid.setBlock({23, 10, 0}, Blocks::STONE.defaultState()));
  assert(grid.setBlock({23, 11, 0}, Blocks::CANDLE.defaultState()));
  assert(grid.setBlock({21, 10, 0}, airState()));
  assert(grid.setBlock({22, 10, 0}, airState()));
  assert(grid.setBlock({23, 10, 0}, airState()));
  assert(grid.getBlock({21, 11, 0}).isAir());
  assert(grid.getBlock({22, 11, 0}).isAir());
  // Candle itself does not break in updateShape (vanilla 26.1), while canSurvive is false.
  assert(grid.getBlock({23, 11, 0}).is(Blocks::CANDLE));
  assert(!building_sim::candleCanSurviveT(grid, {23, 11, 0},
                                           grid.getBlock({23, 11, 0})));

  // Skull powered state via redstone.
  assert(grid.setBlock({26, 10, 0}, Blocks::SKELETON_SKULL.defaultState()));
  assert(grid.setBlock({27, 10, 0}, Blocks::REDSTONE_BLOCK.defaultState()));
  assert(poweredOf(grid.getBlock({26, 10, 0})));
  assert(grid.setBlock({27, 10, 0}, airState()));
  assert(!poweredOf(grid.getBlock({26, 10, 0})));
}

void testConcretePowderScaffoldingAndCopper() {
  Grid grid(0, 32, -8, -8);
  initGrid(grid);

  // Concrete powder touching water solidifies to concrete.
  assert(grid.setBlock({0, 10, 0}, Blocks::WHITE_CONCRETE_POWDER.defaultState()));
  assert(grid.setBlock({1, 10, 0}, Blocks::WATER.defaultState()));
  assert(grid.getBlock({0, 10, 0}).is(Blocks::WHITE_CONCRETE));

  // Blue concrete powder without support falls after 2 ticks.
  assert(grid.setBlock({4, 15, 0}, Blocks::BLUE_CONCRETE_POWDER.defaultState()));
  tickN(grid, 2);
  assert(grid.getBlock({4, 15, 0}).isAir());
  assert(grid.gridEntityCount() >= 1);

  // Scaffolding: pillar + horizontal extension at y=11 (air below {11,11,0}) -> distance 1,
  // then break top of pillar -> tick destroys extension.
  assert(grid.setBlock({10, 10, 0}, Blocks::SCAFFOLDING.defaultState()));
  assert(grid.setBlock({10, 11, 0}, Blocks::SCAFFOLDING.defaultState()));
  assert(grid.setBlock({11, 11, 0}, Blocks::SCAFFOLDING.defaultState()));
  tickN(grid, 2);
  assert(propertyValue(grid.getBlock({10, 10, 0}), PropertyKind::Distance) == 0);
  assert(propertyValue(grid.getBlock({10, 11, 0}), PropertyKind::Distance) == 0);
  assert(propertyValue(grid.getBlock({11, 11, 0}), PropertyKind::Distance) == 1);
  assert(grid.setBlock({10, 11, 0}, airState()));
  tickN(grid, 2);
  assert(grid.getBlock({11, 11, 0}).isAir());

  // Lightning rod: placed powered=true resets after 8 ticks and updates support neighbor.
  assert(grid.setBlock({20, 10, 0}, Blocks::STONE.defaultState()));
  assert(grid.setBlock(
      {20, 11, 0},
      Blocks::LIGHTNING_ROD.defaultState().with("facing", "up").with("powered", "true")));
  assert(grid.hasScheduledTick({20, 11, 0}, Blocks::LIGHTNING_ROD));
  tickN(grid, 7);
  assert(poweredOf(grid.getBlock({20, 11, 0})));
  tickN(grid, 1);
  assert(!poweredOf(grid.getBlock({20, 11, 0})));

  // Copper family lookup table linked cleanly in tuff_simulation.
  assert(copperFamilyEntries().size() == 60);
  assert(copperWeatherStage(Blocks::COPPER_BLOCK) ==
         CopperWeatherStage::Unaffected);
  assert(copperNextOxidized(Blocks::COPPER_BLOCK) == &Blocks::EXPOSED_COPPER);
  assert(copperPrevScraped(Blocks::EXPOSED_COPPER) == &Blocks::COPPER_BLOCK);
  assert(copperWaxed(Blocks::LIGHTNING_ROD) == &Blocks::WAXED_LIGHTNING_ROD);
  assert(copperUnwaxed(Blocks::WAXED_LIGHTNING_ROD) == &Blocks::LIGHTNING_ROD);
  assert(copperVariantForStage(Blocks::COPPER_GOLEM_STATUE,
                               CopperWeatherStage::Oxidized, true) ==
         &Blocks::WAXED_OXIDIZED_COPPER_GOLEM_STATUE);
  assert(isWeatheringCopper(Blocks::COPPER_DOOR));
  assert(!isWeatheringCopper(Blocks::WAXED_COPPER_DOOR));
  assert(isWaxedCopper(Blocks::WAXED_COPPER_DOOR));
}

} // namespace

int main() {
  testFenceConnectionsAndGate();
  testWallAndIronBarsConnections();
  testStairShapeUpdates();
  testBedDoorAndTrapdoor();
  testSupportDependentDecorSignsAndSkull();
  testConcretePowderScaffoldingAndCopper();
  std::cout << "standalone_building_decor_test passed\n";
  return 0;
}
