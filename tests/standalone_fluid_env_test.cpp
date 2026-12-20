#include "tuff/core/allocator.hpp"
#include "tuff/core/pos.hpp"
#include "tuff/simulation/blocks/aquatic_core.hpp"
#include "tuff/simulation/blocks/dripstone_core.hpp"
#include "tuff/simulation/blocks/fire_core.hpp"
#include "tuff/simulation/fixed_grid_world.hpp"
#include "tuff/simulation/fluid/fluid_flow_core.hpp"
#include "tuff/simulation/fluid_env_pack.hpp"
#include "tuff/world/block/block.hpp"
#include "tuff/world/fluid/fluid.hpp"

#include <cassert>
#include <cstdint>
#include <iostream>

using namespace tuff;

namespace {

using Grid = FixedGridWorld<64, 64>;

void initGrid(Grid &grid, std::int64_t seed = 42) {
  fluid_env_sim::registerFluidEnvPack(grid.behaviours());
  grid.finalizeBehaviours();
  grid.random.setSeed(seed);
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

void testWaterFlowSlopeAndInfiniteSource() {
  Grid grid(0, 32, -8, -8);
  initGrid(grid);

  // 1. BFS shortest path toward drop-off: hole at x=2 (only 2 blocks east of source x=0).
  // Walls on north/south/west force water to decide east vs flat-only paths, and
  // with open north/east/south it should pick ONLY east toward the drop-off at x=2.
  grid.rawSetBlock({2, 9, 0}, airState());
  grid.rawSetBlock({2, 8, 0}, airState());
  assert(grid.setBlock({0, 10, 0}, Blocks::WATER.defaultState()));
  assert(grid.hasScheduledFluidTick({0, 10, 0}, FluidRef(Fluids::water())));

  tickN(grid, 5);
  // Water flowed east toward the drop-off, NOT north/south/west.
  assert(grid.getBlock({1, 10, 0}).is(Blocks::WATER));
  assert(grid.getBlock({-1, 10, 0}).isAir());
  assert(grid.getBlock({0, 10, 1}).isAir());
  assert(grid.getBlock({0, 10, -1}).isAir());

  tickN(grid, 15);
  assert(grid.getBlock({2, 10, 0}).is(Blocks::WATER));
  assert(grid.getBlock({2, 9, 0}).is(Blocks::WATER));
  assert(fluidStateOf(grid.getBlock({2, 9, 0})).isFalling());

  // 2. Infinite water source creation: two sources separated by 1 air block over solid floor.
  assert(grid.setBlock({10, 10, 10}, Blocks::WATER.defaultState()));
  assert(grid.setBlock({12, 10, 10}, Blocks::WATER.defaultState()));
  tickN(grid, 6);
  const FluidState centerFluid = fluidStateOf(grid.getBlock({11, 10, 10}));
  assert(centerFluid.isSourceOfType(Fluids::water()));
}

void testLavaMixingAndBasaltGenerator() {
  Grid grid(0, 32, -8, -8);
  initGrid(grid);

  // 1. Lava source + water -> OBSIDIAN.
  assert(grid.setBlock({0, 10, 0}, Blocks::WATER.defaultState()));
  assert(grid.setBlock({1, 10, 0}, Blocks::LAVA.defaultState()));
  assert(grid.getBlock({1, 10, 0}).is(Blocks::OBSIDIAN));

  // 2. Flowing lava + water -> COBBLESTONE.
  assert(grid.setBlock({5, 10, 0}, Blocks::WATER.defaultState()));
  assert(grid.setBlock(
      {6, 10, 0},
      Blocks::LAVA.defaultState().with(PropertyKind::Level, std::uint8_t{2})));
  assert(grid.getBlock({6, 10, 0}).is(Blocks::COBBLESTONE));

  // 3. Lava falling onto water -> STONE.
  assert(grid.setBlock({10, 10, 0}, Blocks::WATER.defaultState()));
  assert(grid.setBlock({10, 11, 0}, Blocks::LAVA.defaultState()));
  tickN(grid, 30);
  assert(grid.getBlock({10, 10, 0}).is(Blocks::STONE));

  // 4. Lava over SOUL_SOIL next to BLUE_ICE -> BASALT (axis=y).
  assert(grid.setBlock({15, 9, 10}, Blocks::SOUL_SOIL.defaultState()));
  assert(grid.setBlock({16, 10, 10}, Blocks::BLUE_ICE.defaultState()));
  assert(grid.setBlock({15, 10, 10}, Blocks::LAVA.defaultState()));
  assert(grid.getBlock({15, 10, 10}).is(Blocks::BASALT));
  assert(grid.getBlock({15, 10, 10}).getView("axis") == "y");
}

void testSpongeAbsorption() {
  Grid grid(0, 32, -8, -8);
  initGrid(grid);

  // Fill a 3x3x3 water pool at y=10..12, x=0..2, z=0..2.
  for (int x = 0; x <= 2; ++x) {
    for (int y = 10; y <= 12; ++y) {
      for (int z = 0; z <= 2; ++z) {
        grid.rawSetBlock({x, y, z}, Blocks::WATER.defaultState());
      }
    }
  }
  assert(grid.setBlock({1, 11, 1}, Blocks::SPONGE.defaultState()));
  assert(grid.getBlock({1, 11, 1}).is(Blocks::WET_SPONGE));
  for (int x = 0; x <= 2; ++x) {
    for (int y = 10; y <= 12; ++y) {
      for (int z = 0; z <= 2; ++z) {
        if (x == 1 && y == 11 && z == 1)
          continue;
        assert(grid.getBlock({x, y, z}).isAir());
      }
    }
  }

  // Wet sponge in waterEvaporates mode dries immediately to SPONGE.
  grid.setWaterEvaporates(true);
  assert(grid.setBlock({10, 10, 0}, Blocks::WET_SPONGE.defaultState()));
  assert(grid.getBlock({10, 10, 0}).is(Blocks::SPONGE));
}

void testBubbleColumns() {
  Grid grid(0, 32, -8, -8);
  initGrid(grid);

  // Soul sand -> upward bubble column (drag=false).
  assert(grid.setBlock({0, 9, 0}, Blocks::SOUL_SAND.defaultState()));
  assert(grid.setBlock({0, 10, 0}, Blocks::WATER.defaultState()));
  assert(grid.setBlock({0, 11, 0}, Blocks::WATER.defaultState()));
  assert(grid.setBlock({0, 12, 0}, Blocks::WATER.defaultState()));
  assert(grid.hasScheduledTick({0, 10, 0}, Blocks::WATER));
  tickN(grid, 20);
  for (int y = 10; y <= 12; ++y) {
    const BlockState col = grid.getBlock({0, y, 0});
    assert(col.is(Blocks::BUBBLE_COLUMN));
    assert(col.getView("drag") == "false");
  }

  // Magma block -> downward bubble column (drag=true).
  assert(grid.setBlock({4, 9, 0}, Blocks::MAGMA_BLOCK.defaultState()));
  assert(grid.setBlock({4, 10, 0}, Blocks::WATER.defaultState()));
  assert(grid.setBlock({4, 11, 0}, Blocks::WATER.defaultState()));
  tickN(grid, 20);
  for (int y = 10; y <= 11; ++y) {
    const BlockState col = grid.getBlock({4, y, 0});
    assert(col.is(Blocks::BUBBLE_COLUMN));
    assert(col.getView("drag") == "true");
  }
}

void testCoralDryingAndSurvival() {
  Grid grid(0, 32, -8, -8);
  initGrid(grid, 777);

  // Dry coral block dries to DEAD_TUBE_CORAL_BLOCK within 100 ticks once neighbor updates.
  assert(grid.setBlock({0, 10, 0}, Blocks::TUBE_CORAL_BLOCK.defaultState()));
  assert(grid.setBlock({1, 10, 0}, Blocks::STONE.defaultState()));
  assert(grid.hasScheduledTick({0, 10, 0}, Blocks::TUBE_CORAL_BLOCK));
  tickN(grid, 105);
  assert(grid.getBlock({0, 10, 0}).is(Blocks::DEAD_TUBE_CORAL_BLOCK));

  // Coral block next to water stays alive.
  assert(grid.setBlock({5, 10, 0}, Blocks::WATER.defaultState()));
  assert(grid.setBlock({6, 10, 0}, Blocks::BRAIN_CORAL_BLOCK.defaultState()));
  tickN(grid, 105);
  assert(grid.getBlock({6, 10, 0}).is(Blocks::BRAIN_CORAL_BLOCK));

  // Dry coral plant (waterlogged=false) at z=20 (well away from water at z=0) dies to DEAD_FIRE_CORAL;
  // waterlogged stays alive.
  assert(grid.setBlock(
      {10, 10, 20},
      Blocks::FIRE_CORAL.defaultState().with(PropertyKind::Waterlogged,
                                             std::uint8_t{0})));
  assert(grid.setBlock({15, 10, 20}, Blocks::FIRE_CORAL.defaultState()));
  tickN(grid, 105);
  assert(grid.getBlock({10, 10, 20}).is(Blocks::DEAD_FIRE_CORAL));
  assert(grid.getBlock({15, 10, 20}).is(Blocks::FIRE_CORAL));
}

void testFireTntAndSoulFire() {
  Grid grid(0, 32, -8, -8);
  initGrid(grid, 12345);

  // Soul fire survives on SOUL_SOIL, breaks on STONE.
  assert(grid.setBlock({0, 9, 0}, Blocks::SOUL_SOIL.defaultState()));
  assert(grid.setBlock({0, 10, 0}, Blocks::SOUL_FIRE.defaultState()));
  assert(grid.getBlock({0, 10, 0}).is(Blocks::SOUL_FIRE));
  assert(grid.setBlock({0, 9, 0}, Blocks::STONE.defaultState()));
  assert(grid.getBlock({0, 10, 0}).isAir());

  // Fire placed next to TNT primes TNT over time.
  assert(grid.setBlock({10, 10, 10}, Blocks::TNT.defaultState()));
  assert(grid.setBlock({11, 10, 10}, Blocks::NETHERRACK.defaultState()));
  assert(grid.setBlock({11, 11, 10}, Blocks::FIRE.defaultState()));
  bool primed = false;
  for (int t = 0; t < 400; ++t) {
    grid.tick();
    if (grid.gridEntityCount() > 0 &&
        !grid.getBlock({10, 10, 10}).is(Blocks::TNT)) {
      primed = true;
      break;
    }
  }
  assert(primed);
}

void testDripstoneAndAmethyst() {
  Grid grid(0, 32, -8, -8);
  initGrid(grid);

  // Hanging stalactite updates tip -> frustum -> base when extended downward.
  assert(grid.setBlock({0, 15, 0}, Blocks::DRIPSTONE_BLOCK.defaultState()));
  assert(grid.setBlock(
      {0, 14, 0},
      Blocks::POINTED_DRIPSTONE.defaultState()
          .with("vertical_direction", "down")
          .with("thickness", "tip")));
  assert(grid.setBlock(
      {0, 13, 0},
      Blocks::POINTED_DRIPSTONE.defaultState()
          .with("vertical_direction", "down")
          .with("thickness", "tip")));
  assert(grid.getBlock({0, 14, 0}).getView("thickness") == "frustum");
  assert(grid.setBlock(
      {0, 12, 0},
      Blocks::POINTED_DRIPSTONE.defaultState()
          .with("vertical_direction", "down")
          .with("thickness", "tip")));
  assert(grid.getBlock({0, 14, 0}).getView("thickness") == "base");
  assert(grid.getBlock({0, 13, 0}).getView("thickness") == "frustum");
  assert(grid.getBlock({0, 12, 0}).getView("thickness") == "tip");

  // Removing support detaches downward dripstone as falling blocks after 2 ticks.
  assert(grid.removeBlock({0, 15, 0}));
  tickN(grid, 2);
  assert(grid.getBlock({0, 14, 0}).isAir());
  assert(grid.getBlock({0, 13, 0}).isAir());
  assert(grid.getBlock({0, 12, 0}).isAir());
  assert(grid.gridEntityCount() >= 3);

  // Amethyst cluster detaches immediately via shape update when support removed.
  assert(grid.setBlock({6, 10, 0}, Blocks::AMETHYST_BLOCK.defaultState()));
  assert(grid.setBlock(
      {6, 11, 0},
      Blocks::AMETHYST_CLUSTER.defaultState().with("facing", "up")));
  assert(grid.getBlock({6, 11, 0}).is(Blocks::AMETHYST_CLUSTER));
  assert(grid.removeBlock({6, 10, 0}));
  assert(grid.getBlock({6, 11, 0}).isAir());
}

void testFrostedIceBrightnessAndFireConfigSetters() {
  // 1. defaultRawBrightness == 0 suppresses frosted ice melting even with default skyDarken_ == 0.
  {
    Grid darkGrid(0, 32, -8, -8);
    initGrid(darkGrid, 99);
    assert(darkGrid.skyDarken() == 0);
    darkGrid.setDefaultRawBrightness(0);
    assert(darkGrid.setBlock({0, 10, 0}, Blocks::FROSTED_ICE.defaultState()));
    tickN(darkGrid, 600);
    assert(darkGrid.getBlock({0, 10, 0}).is(Blocks::FROSTED_ICE));
    assert(propertyValue(darkGrid.getBlock({0, 10, 0}), PropertyKind::Age) == 0);
  }

  // 2. Default brightness (15) melts frosted ice to water over ticks.
  {
    Grid brightGrid(0, 32, -8, -8);
    initGrid(brightGrid, 99);
    assert(brightGrid.setBlock({0, 10, 0}, Blocks::FROSTED_ICE.defaultState()));
    tickN(brightGrid, 600);
    assert(brightGrid.getBlock({0, 10, 0}).is(Blocks::WATER));
  }

  // 3. Fire difficultyId / isHumidBiome setters on FixedGridWorld.
  {
    Grid fireGrid(0, 32, -8, -8);
    initGrid(fireGrid, 123);
    assert(fireGrid.difficultyId() == 1);
    assert(!fireGrid.isHumidBiome({0, 10, 0}));
    fireGrid.setDifficultyId(3);
    fireGrid.setHumidBiome(true);
    assert(fireGrid.difficultyId() == 3);
    assert(fireGrid.isHumidBiome({0, 10, 0}));
  }
}

} // namespace

int main() {
  testWaterFlowSlopeAndInfiniteSource();
  testLavaMixingAndBasaltGenerator();
  testSpongeAbsorption();
  testBubbleColumns();
  testCoralDryingAndSurvival();
  testFireTntAndSoulFire();
  testDripstoneAndAmethyst();
  testFrostedIceBrightnessAndFireConfigSetters();
  std::cout << "standalone_fluid_env_test passed\n";
  return 0;
}
