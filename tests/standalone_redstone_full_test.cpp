#include "tuff/core/allocator.hpp"
#include "tuff/core/pos.hpp"
#include "tuff/simulation/fixed_grid_world.hpp"
#include "tuff/simulation/redstone/consumers_core.hpp"
#include "tuff/simulation/redstone/controls_core.hpp"
#include "tuff/simulation/redstone/diode_core.hpp"
#include "tuff/simulation/redstone/torch_core.hpp"
#include "tuff/simulation/redstone/wire_core.hpp"
#include "tuff/simulation/redstone_full_pack.hpp"
#include "tuff/simulation/world_eater_pack.hpp"
#include "tuff/world/block/block.hpp"

#include <cassert>
#include <cstdint>
#include <iostream>

using namespace tuff;

namespace {

using Grid = FixedGridWorld<64, 64>;

void initGrid(Grid &grid) {
  redstone_sim::registerRedstoneFullPack(grid.behaviours());
  grid.finalizeBehaviours();
  for (int x = -8; x < 32; ++x) {
    for (int z = -8; z < 32; ++z) {
      grid.rawSetBlock({x, 9, z}, Blocks::SMOOTH_STONE.defaultState());
    }
  }
}

void tickN(Grid &grid, int n) {
  for (int i = 0; i < n; ++i)
    grid.tick();
}

int wirePower(const Grid &grid, Pos p) {
  const BlockState s = grid.getBlock(p);
  assert(s.is(Blocks::REDSTONE_WIRE));
  return redstone_sim::wirePowerOf(s);
}

void placeWire(Grid &grid, Pos p) {
  assert(grid.setBlock(p, redstone_sim::redstoneWirePlacementStateT(grid, p), 3));
}

void placeRepeater(Grid &grid, Pos p, Direction outputDir, int delay = 1) {
  const BlockState s =
      redstone_sim::repeaterPlacementStateT(grid, p, outputDir)
          .with(PropertyKind::Delay, static_cast<std::uint8_t>(delay));
  assert(grid.setBlock(p, s, 3));
  redstone_sim::diodeSetPlacedByT(grid, p, s);
}

void placeComparator(Grid &grid, Pos p, Direction outputDir,
                     bool subtract = false) {
  BlockState s = redstone_sim::comparatorPlacementStateT(outputDir);
  if (subtract)
    s = s.with(PropertyKind::Mode, std::uint8_t{1});
  assert(grid.setBlock(p, s, 3));
  redstone_sim::diodeSetPlacedByT(grid, p, s);
}

void testWireDecayStepAndDotCrossToggle() {
  Grid grid(0, 32, -8, -8);
  initGrid(grid);

  // 1. Power decay 15 -> 0 over 16 blocks.
  for (int x = 0; x <= 15; ++x)
    placeWire(grid, {x, 10, 0});
  assert(grid.setBlock({-1, 10, 0}, Blocks::REDSTONE_BLOCK.defaultState()));
  for (int x = 0; x <= 14; ++x)
    assert(wirePower(grid, {x, 10, 0}) == 15 - x);
  assert(wirePower(grid, {15, 10, 0}) == 0);

  // Removing power drops entire line back to 0 without self-loop.
  assert(grid.setBlock({-1, 10, 0}, airState()));
  for (int x = 0; x <= 15; ++x)
    assert(wirePower(grid, {x, 10, 0}) == 0);

  // 2. Step up onto stone block and step down on the other side; glass blocks step-up cut vs non-cut.
  placeWire(grid, {0, 10, 4});
  assert(grid.setBlock({1, 10, 4}, Blocks::STONE.defaultState()));
  placeWire(grid, {1, 11, 4});
  placeWire(grid, {2, 10, 4});
  assert(grid.setBlock({-1, 10, 4}, Blocks::REDSTONE_BLOCK.defaultState()));
  assert(wirePower(grid, {0, 10, 4}) == 15);
  assert(wirePower(grid, {1, 11, 4}) == 14);
  assert(wirePower(grid, {2, 10, 4}) == 13);

  // Placing conductor above {0,10,4} cuts diagonal connection to {1,11,4}.
  assert(grid.setBlock({0, 11, 4}, Blocks::STONE.defaultState()));
  assert(wirePower(grid, {1, 11, 4}) == 0);
  assert(wirePower(grid, {2, 10, 4}) == 0);

  // 3. Isolated wire dot <-> cross toggle.
  placeWire(grid, {10, 10, 10});
  const BlockState initial = grid.getBlock({10, 10, 10});
  assert(redstone_sim::wire_detail::isWireCross(initial));
  assert(redstone_sim::redstoneWireUseT(grid, {10, 10, 10}, initial));
  const BlockState afterDot = grid.getBlock({10, 10, 10});
  assert(redstone_sim::wire_detail::isWireDot(afterDot));
  assert(redstone_sim::redstoneWireUseT(grid, {10, 10, 10}, afterDot));
  assert(redstone_sim::wire_detail::isWireCross(grid.getBlock({10, 10, 10})));
}

void testTorchInversionAndBurnout() {
  Grid grid(0, 32, -8, -8);
  initGrid(grid);

  // 1. Standing torch inversion (2-tick delay) driven by wire strongly powering support block.
  assert(grid.setBlock({0, 10, 0}, Blocks::STONE.defaultState()));
  assert(grid.setBlock({0, 11, 0}, Blocks::REDSTONE_TORCH.defaultState()));
  placeWire(grid, {-1, 10, 0});
  assert(litOf(grid.getBlock({0, 11, 0})));

  assert(grid.setBlock({-2, 10, 0}, Blocks::REDSTONE_BLOCK.defaultState()));
  assert(litOf(grid.getBlock({0, 11, 0})));
  tickN(grid, 1);
  assert(litOf(grid.getBlock({0, 11, 0})));
  tickN(grid, 1);
  assert(!litOf(grid.getBlock({0, 11, 0})));

  assert(grid.setBlock({-2, 10, 0}, airState()));
  tickN(grid, 2);
  assert(litOf(grid.getBlock({0, 11, 0})));

  // 2. Classic 1-clock self-feedback burnout: 8 toggles in <=60 ticks, stays unlit.
  assert(grid.setBlock({4, 10, 4}, Blocks::STONE.defaultState()));
  assert(grid.setBlock({4, 11, 3}, Blocks::STONE.defaultState()));
  const BlockState wallTorchNorth =
      Blocks::REDSTONE_WALL_TORCH.defaultState().with("facing", "north");
  assert(grid.setBlock({4, 10, 3}, wallTorchNorth));
  placeWire(grid, {4, 11, 4});
  int offCount = 0;
  for (int t = 0; t < 50; ++t) {
    grid.tick();
    if (!litOf(grid.getBlock({4, 10, 3})))
      ++offCount;
  }
  assert(offCount > 10);
  assert(!litOf(grid.getBlock({4, 10, 3})));

  // 3. Exact 160-tick burnout recovery when external lever releases after burnout tick.
  assert(grid.setBlock({8, 10, 8}, Blocks::REDSTONE_TORCH.defaultState()));
  assert(grid.setBlock({7, 9, 8},
                       Blocks::LEVER.defaultState()
                           .with("face", "wall")
                           .with("facing", "west")
                           .with("powered", "false")));
  for (int i = 0; i < 8; ++i) {
    assert(redstone_sim::leverUseT(grid, {7, 9, 8}, grid.getBlock({7, 9, 8})));
    tickN(grid, 2);
    if (i < 7) {
      assert(redstone_sim::leverUseT(grid, {7, 9, 8}, grid.getBlock({7, 9, 8})));
      tickN(grid, 2);
    }
  }
  assert(!litOf(grid.getBlock({8, 10, 8})));
  assert(redstone_sim::leverUseT(grid, {7, 9, 8}, grid.getBlock({7, 9, 8})));
  tickN(grid, 159);
  assert(!litOf(grid.getBlock({8, 10, 8})));
  grid.tick();
  assert(litOf(grid.getBlock({8, 10, 8})));
}

void testRepeaterDelayAndSideLocking() {
  Grid grid(0, 32, -8, -8);
  initGrid(grid);

  // Delays 1..4 (2, 4, 6, 8 ticks).
  for (int d = 1; d <= 4; ++d) {
    const int z = d * 2;
    placeRepeater(grid, {1, 10, z}, Direction::East, d);
    assert(grid.setBlock({0, 10, z}, Blocks::REDSTONE_BLOCK.defaultState()));
    tickN(grid, d * 2 - 1);
    assert(!poweredOf(grid.getBlock({1, 10, z})));
    grid.tick();
    assert(poweredOf(grid.getBlock({1, 10, z})));
  }

  // Side-locking by perpendicular repeater.
  placeRepeater(grid, {10, 10, 0}, Direction::East, 1);
  placeRepeater(grid, {10, 10, -1}, Direction::South, 1);
  assert(grid.setBlock({10, 10, -2}, Blocks::REDSTONE_BLOCK.defaultState()));
  tickN(grid, 2);
  assert(poweredOf(grid.getBlock({10, 10, -1})));
  assert(propertyValue(grid.getBlock({10, 10, 0}), PropertyKind::Locked) == 1);

  // Input changes while locked must not change repeater output.
  assert(grid.setBlock({9, 10, 0}, Blocks::REDSTONE_BLOCK.defaultState()));
  tickN(grid, 4);
  assert(!poweredOf(grid.getBlock({10, 10, 0})));

  // Unlock -> repeater updates.
  assert(grid.setBlock({10, 10, -2}, airState()));
  tickN(grid, 4);
  assert(propertyValue(grid.getBlock({10, 10, 0}), PropertyKind::Locked) == 0);
  assert(poweredOf(grid.getBlock({10, 10, 0})));
}

void testComparatorCompareSubtractAndAnalogSources() {
  Grid grid(0, 32, -8, -8);
  initGrid(grid);

  // Composter level 5 -> analog signal 5, read through STONE conductor at (1,10,0).
  assert(grid.setBlock(
      {0, 10, 0},
      Blocks::COMPOSTER.defaultState().with(PropertyKind::Level, std::uint8_t{5})));
  assert(grid.setBlock({1, 10, 0}, Blocks::STONE.defaultState()));
  placeComparator(grid, {2, 10, 0}, Direction::East, false);
  tickN(grid, 2);
  assert(poweredOf(grid.getBlock({2, 10, 0})));
  assert(grid.comparatorOutput({2, 10, 0}) == 5);

  // Updating composter to level 2 notifies comparator through stone via updateNeighbourForOutputSignal.
  assert(grid.setBlock(
      {0, 10, 0},
      Blocks::COMPOSTER.defaultState().with(PropertyKind::Level, std::uint8_t{2})));
  tickN(grid, 2);
  assert(grid.comparatorOutput({2, 10, 0}) == 2);

  // Side wire signal 3 in compare mode turns comparator off.
  placeWire(grid, {2, 10, -1});
  assert(grid.setBlock({2, 10, -2}, Blocks::REDSTONE_BLOCK.defaultState()));
  // Wait: wire at (2,10,-1) directly adjacent to redstone block has power 15!
  // Let's make side signal 3 via wire length 13 or comparator+cake(bites=5 -> (7-5)*2=4) or composter level 1!
  assert(grid.setBlock({2, 10, -2}, airState()));
  assert(grid.setBlock({2, 10, -1}, airState()));
  assert(grid.setBlock(
      {2, 10, -2},
      Blocks::CAKE.defaultState().with(PropertyKind::Bites, std::uint8_t{6}))); // (7-6)*2 = 2
  placeComparator(grid, {2, 10, -1}, Direction::South, false);
  tickN(grid, 4);
  assert(grid.comparatorOutput({2, 10, -1}) == 2);
  assert(poweredOf(grid.getBlock({2, 10, 0}))); // 2 == 2 in compare mode -> on (2)
  assert(grid.comparatorOutput({2, 10, 0}) == 2);

  // Toggle main comparator to subtract mode -> 2 - 2 = 0 (off).
  assert(redstone_sim::comparatorUseT(grid, {2, 10, 0}, grid.getBlock({2, 10, 0})));
  assert(!poweredOf(grid.getBlock({2, 10, 0})));
  assert(grid.comparatorOutput({2, 10, 0}) == 0);

  // Raise composter to level 6 -> 6 - 2 = 4.
  assert(grid.setBlock(
      {0, 10, 0},
      Blocks::COMPOSTER.defaultState().with(PropertyKind::Level, std::uint8_t{6})));
  tickN(grid, 2);
  assert(poweredOf(grid.getBlock({2, 10, 0})));
  assert(grid.comparatorOutput({2, 10, 0}) == 4);

  // Copper bulb analog output (lit -> 15, unlit -> 0).
  assert(grid.setBlock({10, 10, 0}, Blocks::COPPER_BULB.defaultState()));
  placeComparator(grid, {11, 10, 0}, Direction::East, false);
  assert(grid.setBlock({10, 11, 0}, Blocks::REDSTONE_BLOCK.defaultState()));
  assert(litOf(grid.getBlock({10, 10, 0})));
  tickN(grid, 2);
  assert(grid.comparatorOutput({11, 10, 0}) == 15);
}

void testControlsAndConsumers() {
  Grid grid(0, 32, -8, -8);
  initGrid(grid);

  // 1. Lever + Iron Door + Trapdoor + Copper Bulb.
  const BlockState leverFloor =
      Blocks::LEVER.defaultState().with("face", "floor").with("facing", "east");
  assert(grid.setBlock({0, 10, 0}, leverFloor));
  placeWire(grid, {1, 10, 0});
  assert(grid.setBlock(
      {2, 10, 0},
      Blocks::IRON_DOOR.defaultState().with("half", "lower").with("facing", "north")));
  assert(grid.setBlock(
      {2, 11, 0},
      Blocks::IRON_DOOR.defaultState().with("half", "upper").with("facing", "north")));
  assert(grid.setBlock({0, 10, 1}, Blocks::OAK_TRAPDOOR.defaultState()));
  assert(grid.setBlock({0, 10, -1}, Blocks::COPPER_BULB.defaultState()));

  assert(redstone_sim::leverUseT(grid, {0, 10, 0}, grid.getBlock({0, 10, 0})));
  assert(poweredOf(grid.getBlock({0, 10, 0})));
  assert(wirePower(grid, {1, 10, 0}) == 15);
  assert(openOf(grid.getBlock({2, 10, 0})));
  assert(openOf(grid.getBlock({2, 11, 0})));
  assert(openOf(grid.getBlock({0, 10, 1})));
  assert(litOf(grid.getBlock({0, 10, -1})));
  assert(poweredOf(grid.getBlock({0, 10, -1})));

  // Toggle lever off: door/trapdoor close, bulb unpowers while staying lit.
  assert(redstone_sim::leverUseT(grid, {0, 10, 0}, grid.getBlock({0, 10, 0})));
  assert(!openOf(grid.getBlock({2, 10, 0})));
  assert(!openOf(grid.getBlock({0, 10, 1})));
  assert(litOf(grid.getBlock({0, 10, -1})));
  assert(!poweredOf(grid.getBlock({0, 10, -1})));

  // 2. Buttons: stone (20 ticks) vs oak (30 ticks).
  const BlockState stoneBtn =
      Blocks::STONE_BUTTON.defaultState().with("face", "floor");
  const BlockState oakBtn =
      Blocks::OAK_BUTTON.defaultState().with("face", "floor");
  assert(grid.setBlock({6, 10, 0}, stoneBtn));
  assert(grid.setBlock({8, 10, 0}, oakBtn));
  assert(redstone_sim::buttonUseT(grid, {6, 10, 0}, grid.getBlock({6, 10, 0})));
  assert(redstone_sim::buttonUseT(grid, {8, 10, 0}, grid.getBlock({8, 10, 0})));
  tickN(grid, 19);
  assert(poweredOf(grid.getBlock({6, 10, 0})));
  assert(poweredOf(grid.getBlock({8, 10, 0})));
  grid.tick(); // 20 ticks
  assert(!poweredOf(grid.getBlock({6, 10, 0})));
  assert(poweredOf(grid.getBlock({8, 10, 0})));
  tickN(grid, 10); // 30 ticks
  assert(!poweredOf(grid.getBlock({8, 10, 0})));

  // 3. Weighted pressure plate with GridEntity minecarts.
  assert(grid.setBlock({12, 10, 0}, Blocks::LIGHT_WEIGHTED_PRESSURE_PLATE.defaultState()));
  GridEntity *cart1 =
      grid.addGridEntity(GridEntity::makeMinecart({12.5, 10.0, 0.5}));
  redstone_sim::pressurePlateEntityInsideT(grid, {12, 10, 0},
                                           grid.getBlock({12, 10, 0}), *cart1);
  assert(redstone_sim::pressurePlateSignalOf(grid.getBlock({12, 10, 0})) == 1);
  GridEntity *cart2 =
      grid.addGridEntity(GridEntity::makeMinecart({12.5, 10.0, 0.5}));
  tickN(grid, 10);
  assert(redstone_sim::pressurePlateSignalOf(grid.getBlock({12, 10, 0})) == 2);
  cart1->discard();
  cart2->discard();
  tickN(grid, 10);
  assert(redstone_sim::pressurePlateSignalOf(grid.getBlock({12, 10, 0})) == 0);

  // 4. Target block pulse.
  assert(grid.setBlock({16, 10, 0}, Blocks::TARGET.defaultState()));
  placeWire(grid, {17, 10, 0});
  redstone_sim::targetHitT(grid, {16, 10, 0}, grid.getBlock({16, 10, 0}), 11, 8);
  assert(wirePower(grid, {17, 10, 0}) == 11);
  tickN(grid, 8);
  assert(wirePower(grid, {17, 10, 0}) == 0);

  // 5. Tripwire + Tripwire Hooks.
  assert(grid.setBlock({20, 10, 0}, Blocks::STONE.defaultState()));
  assert(grid.setBlock({24, 10, 0}, Blocks::STONE.defaultState()));
  const BlockState hookEast =
      Blocks::TRIPWIRE_HOOK.defaultState().with("facing", "east");
  const BlockState hookWest =
      Blocks::TRIPWIRE_HOOK.defaultState().with("facing", "west");
  assert(grid.setBlock({21, 10, 0}, hookEast));
  redstone_sim::tripWireHookSetPlacedByT(grid, {21, 10, 0},
                                         grid.getBlock({21, 10, 0}));
  for (int x = 22; x <= 22; ++x)
    assert(grid.setBlock(
        {x, 10, 0}, redstone_sim::tripWirePlacementStateT(grid, {x, 10, 0})));
  assert(grid.setBlock({23, 10, 0}, hookWest));
  redstone_sim::tripWireHookSetPlacedByT(grid, {23, 10, 0},
                                         grid.getBlock({23, 10, 0}));
  assert(propertyValue(grid.getBlock({21, 10, 0}), PropertyKind::Attached) == 1);
  assert(propertyValue(grid.getBlock({23, 10, 0}), PropertyKind::Attached) == 1);
  assert(!poweredOf(grid.getBlock({21, 10, 0})));

  GridEntity *tripCart =
      grid.addGridEntity(GridEntity::makeMinecart({22.5, 10.0, 0.5}));
  redstone_sim::tripWireEntityInsideT(grid, {22, 10, 0},
                                      grid.getBlock({22, 10, 0}), *tripCart);
  assert(poweredOf(grid.getBlock({21, 10, 0})));
  assert(poweredOf(grid.getBlock({23, 10, 0})));
  tripCart->discard();
  tickN(grid, 20);
  assert(!poweredOf(grid.getBlock({21, 10, 0})));
  assert(!poweredOf(grid.getBlock({23, 10, 0})));
}

void testEntityInsideMovementDrivenByTickOnly() {
  Grid grid(0, 32, -8, -8);
  initGrid(grid);

  // 1. Minecart moving naturally into a light weighted pressure plate via grid.tick() only.
  assert(grid.setBlock({12, 10, 0}, Blocks::LIGHT_WEIGHTED_PRESSURE_PLATE.defaultState()));
  placeWire(grid, {13, 10, 0});
  GridEntity *cart =
      grid.addGridEntity(GridEntity::makeMinecart({11.3, 10.0, 0.5}));
  cart->onGround = true;
  cart->setDeltaMovement(0.35, 0.0, 0.0);

  bool platePowered = false;
  for (int t = 0; t < 15; ++t) {
    grid.tick();
    if (redstone_sim::pressurePlateSignalOf(grid.getBlock({12, 10, 0})) == 1) {
      platePowered = true;
      break;
    }
  }
  assert(platePowered);
  assert(wirePower(grid, {13, 10, 0}) == 1);

  cart->discard();
  tickN(grid, 12);
  assert(redstone_sim::pressurePlateSignalOf(grid.getBlock({12, 10, 0})) == 0);
  assert(wirePower(grid, {13, 10, 0}) == 0);

  // 2. Item entity moving naturally into a tripwire via grid.tick() only.
  assert(grid.setBlock({20, 10, 6}, Blocks::STONE.defaultState()));
  assert(grid.setBlock({24, 10, 6}, Blocks::STONE.defaultState()));
  assert(grid.setBlock({21, 10, 6},
                       Blocks::TRIPWIRE_HOOK.defaultState().with("facing", "east")));
  redstone_sim::tripWireHookSetPlacedByT(grid, {21, 10, 6},
                                         grid.getBlock({21, 10, 6}));
  assert(grid.setBlock({22, 10, 6},
                       redstone_sim::tripWirePlacementStateT(grid, {22, 10, 6})));
  assert(grid.setBlock({23, 10, 6},
                       Blocks::TRIPWIRE_HOOK.defaultState().with("facing", "west")));
  redstone_sim::tripWireHookSetPlacedByT(grid, {23, 10, 6},
                                         grid.getBlock({23, 10, 6}));
  placeWire(grid, {20, 10, 7});

  GridEntity *item = grid.spawnItemEntity(
      {22.5, 10.6, 5.65}, ItemStack(Items::STONE, 1), {0.0, 0.0, 0.25}, 0);
  assert(item != nullptr);
  bool tripwireTriggered = false;
  for (int t = 0; t < 15; ++t) {
    grid.tick();
    if (poweredOf(grid.getBlock({21, 10, 6}))) {
      tripwireTriggered = true;
      break;
    }
  }
  assert(tripwireTriggered);
  assert(poweredOf(grid.getBlock({23, 10, 6})));
  assert(wirePower(grid, {20, 10, 7}) == 15);

  item->discard();
  tickN(grid, 20);
  assert(!poweredOf(grid.getBlock({21, 10, 6})));
  assert(wirePower(grid, {20, 10, 7}) == 0);
}

void testCircuitPack() {
  Grid grid(0, 32);
  auto &table = grid.behaviours();
  BlockSimulationBehaviours<Grid> extra;
  extra.triggerEvent = [](Grid &, Pos, const BlockState &, int, int) {
    return true;
  };
  table.registerBlock(Blocks::REPEATER, extra);
  redstone_sim::registerCircuitPack(table, BehaviourRegistrationMode::AllowOverride);
  grid.finalizeBehaviours();
  assert(table.implementedCount() == 5);
  assert(table.supportOf(Blocks::LEVER) == BehaviourSupport::Unavailable);
  const Pos pos{0, 10, 0};
  auto state = Blocks::REPEATER.defaultState()
                   .with("facing", "east")
                   .with("powered", "true");
  assert(table.triggerEvent(grid, pos, state, 0, 0));
  assert(table.getSignal(grid, pos, state, Direction::East) == 15);
  assert(table.getDirectSignal(grid, pos, state, Direction::West) == 0);
  auto torch = Blocks::REDSTONE_WALL_TORCH.defaultState().with("facing", "east");
  assert(table.getSignal(grid, pos, torch, Direction::East) == 0);
  assert(table.getDirectSignal(grid, pos, torch, Direction::Down) == 15);
}

void testStrictPackCompositionModes() {
  // 1. registerRedstoneFullPack respects Strict mode.
  {
    BlockBehaviourTable<Grid> strictTable;
    redstone_sim::registerRedstoneFullPack(strictTable,
                                           BehaviourRegistrationMode::Strict);
    bool threwDuplicate = false;
    try {
      redstone_sim::registerRedstoneFullPack(strictTable,
                                             BehaviourRegistrationMode::Strict);
    } catch (const std::logic_error &) {
      threwDuplicate = true;
    }
    assert(threwDuplicate);
  }

  // 2. registerWorldEaterPack + registerRedstoneFullExtrasPack composes cleanly in Strict mode.
  {
    BlockBehaviourTable<Grid> composedTable;
    world_eater_pack::registerWorldEaterPack(composedTable);
    redstone_sim::registerRedstoneFullExtrasPack(
        composedTable, BehaviourRegistrationMode::Strict);
    composedTable.finalize();
    assert(composedTable.supportOf(Blocks::PISTON) ==
           BehaviourSupport::Implemented);
    assert(composedTable.supportOf(Blocks::REDSTONE_WIRE) ==
           BehaviourSupport::Implemented);
    assert(composedTable.supportOf(Blocks::COMPARATOR) ==
           BehaviourSupport::Implemented);
  }
}

} // namespace

int main() {
  testWireDecayStepAndDotCrossToggle();
  testTorchInversionAndBurnout();
  testRepeaterDelayAndSideLocking();
  testComparatorCompareSubtractAndAnalogSources();
  testControlsAndConsumers();
  testEntityInsideMovementDrivenByTickOnly();
  testCircuitPack();
  testStrictPackCompositionModes();
  std::cout << "standalone_redstone_full_test passed\n";
  return 0;
}
