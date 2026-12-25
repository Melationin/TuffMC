#include "tuff/core/allocator.hpp"
#include "tuff/core/pos.hpp"
#include "tuff/simulation/fixed_grid_world.hpp"
#include "tuff/simulation/redstone_core_pack.hpp"
#include "tuff/simulation/world_eater_pack.hpp"
#include "tuff/world/block/block.hpp"

#include <cassert>
#include <cmath>
#include <cstdint>
#include <iostream>
#include <limits>
#include <optional>
#include <stdexcept>
#include <string>
#include <type_traits>
#include <vector>


using namespace tuff;

namespace {

// 1. FixedGridWorld type traits and RedstoneCoreWorld concept verification.
static_assert(!std::is_copy_constructible_v<FixedGridWorld<16, 16>>);
static_assert(!std::is_copy_assignable_v<FixedGridWorld<16, 16>>);
static_assert(!std::is_move_constructible_v<FixedGridWorld<16, 16>>);
static_assert(!std::is_move_assignable_v<FixedGridWorld<16, 16>>);
static_assert(redstone_core::RedstoneCoreWorld<FixedGridWorld<16, 16>>);
static_assert(redstone_core::RedstoneCoreWorld<FixedGridWorld<256, 256>>);

struct ValidCoreWorldMock {
  bool setBlock(Pos, const BlockState &, int) { return true; }
  bool hasScheduledTick(Pos, const Block &) const { return false; }
  void scheduleTick(Pos, const Block &, int) {}
  void neighborChanged(Pos, const Block &) {}
  void updateNeighborsAt(Pos, const Block &, std::optional<Direction>) {}
  bool hasNeighborSignal(Pos) const { return false; }
};
static_assert(redstone_core::RedstoneCoreWorld<ValidCoreWorldMock>);

struct DeletedMutableOverloadCoreWorldMock {
  bool setBlock(const Pos &, const BlockState &, const int &) { return true; }
  bool setBlock(Pos &, BlockState &, int &) = delete;
  bool hasScheduledTick(const Pos &, const Block &) const { return false; }
  bool hasScheduledTick(Pos &, Block &) const = delete;
  void scheduleTick(const Pos &, const Block &, const int &) {}
  void scheduleTick(Pos &, Block &, int &) = delete;
  void neighborChanged(const Pos &, const Block &) {}
  void neighborChanged(Pos &, Block &) = delete;
  void updateNeighborsAt(const Pos &, const Block &,
                         const std::optional<Direction> &) {}
  void updateNeighborsAt(Pos &, Block &,
                         std::optional<Direction> &) = delete;
  bool hasNeighborSignal(const Pos &) const { return false; }
  bool hasNeighborSignal(Pos &) const = delete;
  bool hasNeighborSignal(const Pos &) = delete;
};
static_assert(
    redstone_core::RedstoneCoreWorld<DeletedMutableOverloadCoreWorldMock>);

struct BadMutablePosCoreWorld : ValidCoreWorldMock {
  bool setBlock(Pos &, const BlockState &, int) { return true; }
};
static_assert(!redstone_core::RedstoneCoreWorld<BadMutablePosCoreWorld>);

struct BadMutableStateCoreWorld : ValidCoreWorldMock {
  bool setBlock(Pos, BlockState &, int) { return true; }
};
static_assert(!redstone_core::RedstoneCoreWorld<BadMutableStateCoreWorld>);

struct BadMutableBlockCoreWorld : ValidCoreWorldMock {
  bool hasScheduledTick(Pos, Block &) const { return false; }
};
static_assert(!redstone_core::RedstoneCoreWorld<BadMutableBlockCoreWorld>);

struct BadMutableDelayCoreWorld : ValidCoreWorldMock {
  void scheduleTick(Pos, const Block &, int &) {}
};
static_assert(!redstone_core::RedstoneCoreWorld<BadMutableDelayCoreWorld>);

struct BadMutableSkipCoreWorld : ValidCoreWorldMock {
  void updateNeighborsAt(Pos, const Block &, std::optional<Direction> &) {}
};
static_assert(!redstone_core::RedstoneCoreWorld<BadMutableSkipCoreWorld>);

struct BadNonConstSignalCoreWorld : ValidCoreWorldMock {
  bool hasNeighborSignal(Pos) { return false; }
};
static_assert(!redstone_core::RedstoneCoreWorld<BadNonConstSignalCoreWorld>);

struct BadReturnHasScheduledTickCoreWorld : ValidCoreWorldMock {
  void hasScheduledTick(Pos, const Block &) const {}
};
static_assert(
    !redstone_core::RedstoneCoreWorld<BadReturnHasScheduledTickCoreWorld>);

struct BadReturnSetBlockCoreWorld : ValidCoreWorldMock {
  void setBlock(Pos, const BlockState &, int) {}
};
static_assert(!redstone_core::RedstoneCoreWorld<BadReturnSetBlockCoreWorld>);

void testConceptInstantiation() {
  ValidCoreWorldMock mock;
  BlockBehaviourTable<ValidCoreWorldMock> table;
  redstone_core::registerRedstoneCorePack(table);
  table.finalize();
  assert(table.supportOf(Blocks::AIR) == BehaviourSupport::NoOverride);
  assert(table.supportOf(Blocks::STONE) == BehaviourSupport::NoOverride);
  assert(table.supportOf(Blocks::REDSTONE_BLOCK) ==
         BehaviourSupport::Implemented);
  assert(table.supportOf(Blocks::REDSTONE_LAMP) ==
         BehaviourSupport::Implemented);
  assert(table.supportOf(Blocks::OBSERVER) == BehaviourSupport::Implemented);
  assert(table.getSignal(mock, {0, 0, 0}, Blocks::REDSTONE_BLOCK.defaultState(),
                         Direction::North) == 15);

  // Instantiate and invoke every callback against the strict const/deleted-overload mock
  // so concept-vs-template-body mismatches fail to compile.
  DeletedMutableOverloadCoreWorldMock strictMock;
  BlockBehaviourTable<DeletedMutableOverloadCoreWorldMock> strictTable;
  redstone_core::registerRedstoneCorePack(strictTable);
  strictTable.finalize();

  const BlockState litLamp =
      Blocks::REDSTONE_LAMP.defaultState().with(PropertyKind::Lit, std::uint8_t{1});
  const BlockState obsPowered =
      Blocks::OBSERVER.defaultState()
          .with("facing", "west")
          .with(PropertyKind::Powered, std::uint8_t{1});
  strictTable.neighborChanged(strictMock, {0, 0, 0}, litLamp, Blocks::STONE, false);
  strictTable.tick(strictMock, {0, 0, 0}, litLamp);
  strictTable.onPlace(strictMock, {0, 0, 0}, obsPowered, airState(), false);
  strictTable.affectNeighborsAfterRemoval(strictMock, {0, 0, 0}, obsPowered,
                                          false);
  (void)strictTable.updateShape(strictMock, {0, 0, 0}, obsPowered,
                                Direction::West, {1, 0, 0}, airState());
  strictTable.tick(strictMock, {0, 0, 0}, obsPowered);
}

void testLargeGridBoundsAndNegativeOrigin() {
  assert(fixedGridWorldApiVersion() == 1);

  bool threwInvalidY = false;
  try {
    FixedGridWorld<16, 16> bad(32, 32);
  } catch (const std::invalid_argument &) {
    threwInvalidY = true;
  }
  assert(threwInvalidY);

  // 16x16 chunk span (256x256x64 = 4,194,304 cells) instantiates cleanly.
  FixedGridWorld<256, 256> largeGrid(0, 64, 0, 0);
  redstone_core::registerRedstoneCorePack(largeGrid.behaviours());
  largeGrid.finalizeBehaviours();
  assert(largeGrid.sizeX() == 256);
  assert(largeGrid.sizeZ() == 256);
  assert(largeGrid.height() == 64);
  assert(largeGrid.inBounds({0, 0, 0}));
  assert(largeGrid.inBounds({255, 63, 255}));
  assert(!largeGrid.inBounds({256, 0, 0}));
  assert(!largeGrid.inBounds({0, 64, 0}));
  assert(largeGrid.setBlock({255, 10, 255}, Blocks::STONE.defaultState()));
  assert(largeGrid.getBlock({255, 10, 255}).is(Blocks::STONE));

  // Negative origin [-8, 8) x [0, 32) x [-8, 8).
  FixedGridWorld<16, 16> negGrid(0, 32, -8, -8);
  redstone_core::registerRedstoneCorePack(negGrid.behaviours());
  negGrid.finalizeBehaviours();
  assert(negGrid.inBounds({-8, 0, -8}));
  assert(negGrid.inBounds({7, 31, 7}));
  assert(!negGrid.inBounds({-9, 0, 0}));
  assert(!negGrid.inBounds({8, 0, 0}));
  assert(!negGrid.inBounds({0, -1, 0}));
  assert(!negGrid.inBounds({0, 32, 0}));

  assert(negGrid.getBlock({-9, 0, 0}).isAir());
  assert(!negGrid.rawSetBlock({-9, 0, 0}, Blocks::STONE.defaultState()));
  assert(!negGrid.setBlock({-9, 0, 0}, Blocks::STONE.defaultState()));
  assert(negGrid.rawSetBlock({-8, 5, -8}, Blocks::STONE.defaultState()));
  assert(negGrid.getBlock({-8, 5, -8}).is(Blocks::STONE));
}

void testRedstoneLampSemantics() {
  FixedGridWorld<32, 32> world(0, 32, -8, -8);
  redstone_core::registerRedstoneCorePack(world.behaviours());
  world.finalizeBehaviours();

  const Pos lampPos{0, 10, 0};
  const Pos powerPos{1, 10, 0};

  assert(world.setBlock(lampPos, Blocks::REDSTONE_LAMP.defaultState()));
  assert(!litOf(world.getBlock(lampPos)));

  // Powering turns the lamp on immediately.
  assert(world.setBlock(powerPos, Blocks::REDSTONE_BLOCK.defaultState()));
  assert(litOf(world.getBlock(lampPos)));
  assert(!world.hasScheduledTick(lampPos, Blocks::REDSTONE_LAMP));

  // Unpowering schedules a 4-tick turn-off.
  assert(world.setBlock(powerPos, airState()));
  assert(litOf(world.getBlock(lampPos)));
  assert(world.hasScheduledTick(lampPos, Blocks::REDSTONE_LAMP));

  for (int i = 0; i < 3; ++i) {
    world.tick();
    assert(litOf(world.getBlock(lampPos)));
  }
  world.tick();
  assert(!litOf(world.getBlock(lampPos)));

  // Re-powering during the 4-tick delay keeps the lamp lit.
  assert(world.setBlock(powerPos, Blocks::REDSTONE_BLOCK.defaultState()));
  assert(litOf(world.getBlock(lampPos)));
  assert(world.setBlock(powerPos, airState())); // t=4 -> schedules for t=8
  assert(world.hasScheduledTick(lampPos, Blocks::REDSTONE_LAMP));
  world.tick(); // t=5
  world.tick(); // t=6
  assert(world.setBlock(powerPos, Blocks::REDSTONE_BLOCK.defaultState()));
  world.tick(); // t=7
  world.tick(); // t=8: scheduled tick runs, sees neighbor signal -> stays lit.
  assert(litOf(world.getBlock(lampPos)));

  // Re-unpowering does NOT reset an already-pending scheduled tick.
  assert(world.setBlock(powerPos, airState())); // t=8 -> schedules for t=12
  assert(world.hasScheduledTick(lampPos, Blocks::REDSTONE_LAMP));
  world.tick(); // t=9
  world.tick(); // t=10
  assert(world.setBlock(powerPos, Blocks::REDSTONE_BLOCK.defaultState()));
  assert(world.setBlock(powerPos, airState())); // already scheduled for t=12
  world.tick();                                 // t=11
  assert(litOf(world.getBlock(lampPos)));
  world.tick(); // t=12: turns off without waiting until t=14.
  assert(!litOf(world.getBlock(lampPos)));
}

void testObserverChainConductorVsTransparent() {
  FixedGridWorld<64, 64> world(0, 32, -8, -8);
  redstone_core::registerRedstoneCorePack(world.behaviours());
  world.finalizeBehaviours();

  const BlockState obsWest =
      Blocks::OBSERVER.defaultState().with("facing", "west");

  // Conductor branch (z = 0): trigger(0) -> obs1(1) -> obs2(2) -> stone(3) -> lamp(3, 10, 1)
  assert(world.setBlock({1, 10, 0}, obsWest));
  assert(world.setBlock({2, 10, 0}, obsWest));
  assert(world.setBlock({3, 10, 0}, Blocks::STONE.defaultState()));
  assert(world.setBlock({3, 10, 1}, Blocks::REDSTONE_LAMP.defaultState()));

  // Transparent branch (z = 6): trigger(0) -> obs1(1) -> obs2(2) -> glass(3) -> lamp(3, 10, 7)
  assert(world.setBlock({1, 10, 6}, obsWest));
  assert(world.setBlock({2, 10, 6}, obsWest));
  assert(world.setBlock({3, 10, 6}, Blocks::GLASS.defaultState()));
  assert(world.setBlock({3, 10, 7}, Blocks::REDSTONE_LAMP.defaultState()));

  // Place triggers in front of obs1 on both branches.
  assert(world.setBlock({0, 10, 0}, Blocks::STONE.defaultState()));
  assert(world.setBlock({0, 10, 6}, Blocks::STONE.defaultState()));

  bool conductorLampLit = false;
  bool glassLampLit = false;
  for (int t = 1; t <= 12; ++t) {
    world.tick();
    conductorLampLit = conductorLampLit || litOf(world.getBlock({3, 10, 1}));
    glassLampLit = glassLampLit || litOf(world.getBlock({3, 10, 7}));
    if (t == 6) {
      // obs1 turns on at t=2, schedules obs2; obs2 turns on at t=4, off at t=6.
      // Wait: at t=4 obs2 powers STONE, lighting conductor lamp immediately at t=4.
      assert(conductorLampLit);
      assert(!glassLampLit);
    }
  }
  assert(conductorLampLit);
  assert(!glassLampLit);
  assert(!litOf(world.getBlock({3, 10, 1})));
}

void testObserverPoweredPlacementAndRemovalBoundary() {
  FixedGridWorld<32, 32> world(0, 32, -8, -8);
  redstone_core::registerRedstoneCorePack(world.behaviours());
  world.finalizeBehaviours();

  const Pos triggerPos{0, 10, 0};
  const Pos obsPos{1, 10, 0};
  const Pos backPos{2, 10, 0};
  const BlockState obsWest =
      Blocks::OBSERVER.defaultState().with("facing", "west");
  const BlockState obsWestPowered =
      obsWest.with(PropertyKind::Powered, std::uint8_t{1});

  // 1. Placing powered=true observer resets it to powered=false and notifies back
  //    via observerNotify (neighborChanged(backPos) + updateNeighborsAt(backPos, skip=West)).
  world.traceUpdates = true;
  assert(world.setBlock(obsPos, obsWestPowered));
  assert(!poweredOf(world.getBlock(obsPos)));

  bool sawBackNeighbor = false;
  bool sawWestSkip = false;
  for (const auto &entry : world.log) {
    if (entry.kind == "neighbor" && entry.detail == "minecraft:observer") {
      if (entry.pos == backPos) {
        sawBackNeighbor = true;
      }
      if (entry.pos == backPos.relative(Direction::West)) {
        sawWestSkip = true;
      }
    }
  }
  assert(sawBackNeighbor);
  assert(!sawWestSkip);

  // 2. Compare breaking an unpowered observer vs a powered observer with a
  //    pending off-tick: only the powered+scheduled case triggers
  //    observerAffectRemoval -> observerNotify(backPos), adding an extra
  //    neighbor update at backPos AND propagating to backPos's neighbors
  //    (e.g. backNorth) strictly before backPos's shape update.
  const Pos backNorth = backPos.relative(Direction::North);
  auto countNeighborHits = [](const std::vector<GridTraceEntry> &entries,
                              Pos target) {
    int hits = 0;
    for (const auto &entry : entries) {
      if (entry.kind == "neighbor" && entry.pos == target &&
          entry.detail == "minecraft:observer") {
        ++hits;
      }
    }
    return hits;
  };

  // Baseline: break unpowered observer (observerAffectRemoval must NOT fire).
  assert(world.getBlock(obsPos) == obsWest);
  assert(world.setBlock(backPos, Blocks::STONE.defaultState()));
  world.log.clear();
  assert(world.removeBlock(obsPos));
  assert(countNeighborHits(world.log, backPos) == 1);
  assert(countNeighborHits(world.log, backNorth) == 0);

  // Powered + pending tick case: observerAffectRemoval MUST fire before shape.
  assert(world.setBlock(obsPos, obsWest));
  assert(world.setBlock(backPos, obsWest));
  assert(world.setBlock(triggerPos, Blocks::STONE.defaultState()));
  world.tick();
  world.tick(); // obsPos is now powered=true with pending off-tick at t+2.
  assert(poweredOf(world.getBlock(obsPos)));
  assert(world.hasScheduledTick(obsPos, Blocks::OBSERVER));

  world.log.clear();
  assert(world.removeBlock(obsPos));
  assert(world.hasScheduledTick(backPos, Blocks::OBSERVER));
  assert(countNeighborHits(world.log, backPos) == 2);
  assert(countNeighborHits(world.log, backNorth) == 1);

  int removalBackNorthIdx = -1;
  int firstBackShapeIdx = -1;
  for (int i = 0; i < static_cast<int>(world.log.size()); ++i) {
    const auto &entry = world.log[static_cast<std::size_t>(i)];
    if (removalBackNorthIdx < 0 && entry.kind == "neighbor" &&
        entry.pos == backNorth && entry.detail == "minecraft:observer") {
      removalBackNorthIdx = i;
    }
    if (firstBackShapeIdx < 0 && entry.kind == "shape" &&
        entry.pos == backPos) {
      firstBackShapeIdx = i;
    }
  }
  assert(removalBackNorthIdx >= 0);
  assert(firstBackShapeIdx > removalBackNorthIdx);
}

void testUnavailableBlockThrows() {
  FixedGridWorld<16, 16> world(0, 16, 0, 0);
  redstone_core::registerRedstoneCorePack(world.behaviours());
  world.finalizeBehaviours();

  assert(world.unavailablePolicy() == UnavailableBehaviourPolicy::Throw);
  bool threwOnSetBlock = false;
  try {
    world.setBlock({1, 1, 1}, Blocks::PISTON.defaultState());
  } catch (const std::logic_error &) {
    threwOnSetBlock = true;
  }
  assert(threwOnSetBlock);
  assert(world.getBlock({1, 1, 1}).isAir());

  // Even if injected via rawSetBlock, querying signal on it must throw under Throw policy.
  assert(world.rawSetBlock({2, 2, 2}, Blocks::PISTON.defaultState()));
  bool threwOnSignal = false;
  try {
    (void)world.hasNeighborSignal({2, 2, 3});
  } catch (const std::logic_error &) {
    threwOnSignal = true;
  }
  assert(threwOnSignal);

  // Replacing an injected unsupported block via setBlock must pre-check old.block()
  // before mutating cells_, leaving PISTON intact when throwing.
  bool threwOnReplaceUnsupported = false;
  try {
    world.setBlock({2, 2, 2}, Blocks::STONE.defaultState());
  } catch (const std::logic_error &) {
    threwOnReplaceUnsupported = true;
  }
  assert(threwOnReplaceUnsupported);
  assert(world.getBlock({2, 2, 2}).is(Blocks::PISTON));
}

void testReviewRegressionBoundsEventsAndGuards() {
  // 1. Packable 26/12-bit coordinate bounds are enforced at construction.
  auto expectInvalidGrid = [](int minY, int maxY, int ox, int oz) {
    bool threw = false;
    try {
      FixedGridWorld<16, 16> bad(minY, maxY, ox, oz);
      (void)bad;
    } catch (const std::invalid_argument &) {
      threw = true;
    }
    assert(threw);
  };
  expectInvalidGrid(-2049, 0, 0, 0);
  expectInvalidGrid(0, 2049, 0, 0);
  expectInvalidGrid(0, 16, std::numeric_limits<int>::max(), 0);
  expectInvalidGrid(0, 16, 0, std::numeric_limits<int>::min());
  expectInvalidGrid(0, 16, (1 << 25) - 10, 0); // originX + 15 exceeds 26-bit max

  // 2. Extreme out-of-bounds signal queries must not overflow int.
  FixedGridWorld<16, 16> world(0, 16, 0, 0);
  redstone_core::registerRedstoneCorePack(world.behaviours());
  world.finalizeBehaviours();
  assert(!world.hasNeighborSignal({std::numeric_limits<int>::max(), 0, 0}));
  assert(!world.hasNeighborSignal({std::numeric_limits<int>::min(), 0, 0}));
  assert(!world.hasNeighborSignal({0, std::numeric_limits<int>::min(), 0}));
  assert(!world.hasNeighborSignal({0, std::numeric_limits<int>::max(), 0}));
  assert(!world.hasNeighborSignal({0, 0, std::numeric_limits<int>::max()}));
  assert(!world.hasNeighborSignal({0, 0, std::numeric_limits<int>::min()}));

  // 3. Out-of-bounds or empty-block blockEvent is rejected immediately.
  world.blockEvent({-1, 0, 0}, Blocks::REDSTONE_LAMP, 1, 2);
  world.blockEvent({16, 0, 0}, Blocks::REDSTONE_LAMP, 1, 2);
  world.blockEvent({0, 0, 0}, BlockRef{}, 1, 2);
  assert(world.blockEventCount() == 0);
  world.tick();
  assert(world.blockEventCount() == 0);

  // 4. Re-entrant tick() from inside a scheduled tick throws without incrementing time_.
  FixedGridWorld<16, 16> reentrantWorld(0, 16, 0, 0);
  redstone_core::registerRedstoneCorePack(reentrantWorld.behaviours());
  static bool nestedThrew = false;
  static std::int64_t timeDuringNested = -1;
  nestedThrew = false;
  timeDuringNested = -1;
  BlockSimulationBehaviours<FixedGridWorld<16, 16>> reentrantStone{};
  reentrantStone.tick = +[](FixedGridWorld<16, 16> &w, Pos,
                            const BlockState &) {
    const std::int64_t before = w.gameTime();
    try {
      w.tick();
    } catch (const std::logic_error &) {
      nestedThrew = true;
    }
    timeDuringNested = w.gameTime();
    assert(timeDuringNested == before);
  };
  reentrantWorld.behaviours().registerBlock(
      Blocks::STONE, reentrantStone, BehaviourRegistrationMode::AllowOverride);
  reentrantWorld.finalizeBehaviours();
  assert(reentrantWorld.setBlock({1, 1, 1}, Blocks::STONE.defaultState()));
  reentrantWorld.scheduleTick({1, 1, 1}, Blocks::STONE, 1);
  reentrantWorld.tick();
  assert(nestedThrew);
  assert(timeDuringNested == 1);
  assert(reentrantWorld.gameTime() == 1);

  // 5. gameTime overflow protection & scheduleTick saturation at INT64_MAX.
  world.setGameTime(std::numeric_limits<std::int64_t>::max());
  world.scheduleTick({1, 1, 1}, Blocks::REDSTONE_LAMP, 10);
  const auto ticks = world.scheduledTicks();
  assert(ticks.size() == 1);
  assert(ticks[0].trigger == std::numeric_limits<std::int64_t>::max());
  bool threwOverflow = false;
  try {
    world.tick();
  } catch (const std::overflow_error &) {
    threwOverflow = true;
  }
  assert(threwOverflow);
  assert(world.gameTime() == std::numeric_limits<std::int64_t>::max());

  // 6. dayTime overflow protection (time_ < INT64_MAX, dayTime_ == INT64_MAX):
  //    tick() must throw std::overflow_error without mutating time_ or dayTime_.
  FixedGridWorld<16, 16> dayOverflowWorld(0, 16, 0, 0);
  redstone_core::registerRedstoneCorePack(dayOverflowWorld.behaviours());
  dayOverflowWorld.finalizeBehaviours();
  dayOverflowWorld.setGameTime(42);
  dayOverflowWorld.setDayTime(std::numeric_limits<std::int64_t>::max());
  bool threwDayOverflow = false;
  try {
    dayOverflowWorld.tick();
  } catch (const std::overflow_error &) {
    threwDayOverflow = true;
  }
  assert(threwDayOverflow);
  assert(dayOverflowWorld.gameTime() == 42);
  assert(dayOverflowWorld.dayTime() == std::numeric_limits<std::int64_t>::max());

  // 7. setComparatorOutput ignores out-of-bounds positions.
  dayOverflowWorld.setComparatorOutput({-10, 5, 5}, 9);
  assert(dayOverflowWorld.comparatorOutput({-10, 5, 5}) == 0);
}

void testWorldEaterPackStandalonePistonRailMinecartTnt() {
  FixedGridWorld<32, 32> world(0, 32, 0, 0);
  world_eater_pack::registerWorldEaterPack(world.behaviours());
  world.finalizeBehaviours();

  // 1. Sticky piston pushes a slime block + stone block, then retracts slime block.
  const BlockState stickyEast =
      Blocks::STICKY_PISTON.defaultState().with("facing", "east");
  assert(world.setBlock({5, 5, 5}, stickyEast));
  assert(world.setBlock({6, 5, 5}, Blocks::SLIME_BLOCK.defaultState()));
  assert(world.setBlock({7, 5, 5}, Blocks::SMOOTH_STONE.defaultState()));
  assert(world.setBlock({4, 5, 5}, Blocks::REDSTONE_BLOCK.defaultState()));
  for (int i = 0; i < 4; ++i)
    world.tick();
  assert(world.getBlock({5, 5, 5}).is(Blocks::STICKY_PISTON));
  assert(extendedOf(world.getBlock({5, 5, 5})));
  assert(world.getBlock({6, 5, 5}).is(Blocks::PISTON_HEAD));
  assert(world.getBlock({7, 5, 5}).is(Blocks::SLIME_BLOCK));
  assert(world.getBlock({8, 5, 5}).is(Blocks::SMOOTH_STONE));

  // Retract
  assert(world.setBlock({4, 5, 5}, airState()));
  for (int i = 0; i < 4; ++i)
    world.tick();
  assert(!extendedOf(world.getBlock({5, 5, 5})));
  assert(world.getBlock({6, 5, 5}).is(Blocks::SLIME_BLOCK));
  assert(world.getBlock({7, 5, 5}).is(Blocks::SMOOTH_STONE));

  // 2. Minecart on detector rail activates rail and primes adjacent TNT.
  assert(world.setBlock({15, 4, 15}, Blocks::SMOOTH_STONE.defaultState()));
  assert(world.setBlock({15, 5, 15}, Blocks::DETECTOR_RAIL.defaultState()));
  assert(world.setBlock({16, 5, 15}, Blocks::TNT.defaultState()));
  world.addGridEntity(GridEntity::makeMinecart({15.5, 5.0625, 15.5}));
  world.tick();
  assert(poweredOf(world.getBlock({15, 5, 15})));
  assert(world.getBlock({16, 5, 15}).isAir());
  assert(world.gridEntityCount() == 2); // minecart + primed TNT
}

static_assert(BlockCollisionReader<FixedGridWorld<16, 16>>);

void gridCartCases() {
  FixedGridWorld<16, 16> grid(0, 16);
  for (int z = 5; z <= 6; ++z) {
    assert(grid.rawSetBlock({5, 4, z}, Blocks::STONE.defaultState()));
    assert(grid.rawSetBlock({5, 5, z}, Blocks::POWERED_RAIL.defaultState()));
  }
  auto *cart = grid.addGridEntity(GridEntity::makeMinecart({5.5, 5.0625, 5.5}));
  auto *nearby = grid.addGridEntity(GridEntity::makeMinecart({5.5, 5.0625, 6.5}));
  nearby->yaw = 0.0f;
  cart->deltaMovement.z = 0.02;
  cart->tick(grid);
  // An unpowered rail stops the cart. A perpendicular neighbour rejects it.
  assert(cart->onRails && cart->position.z == 5.5);
  assert(cart->deltaMovement.z == 0.0 && nearby->deltaMovement.z == 0.0);

  nearby->yaw = 90.0f;
  nearby->noPhysics = true;
  cart->tick(grid);
  assert(cart->deltaMovement.z == 0.0 && nearby->deltaMovement.z == 0.0);

  // Tick just one cart to observe the first impulse before the second tick.
  nearby->noPhysics = false;
  nearby->deltaMovement = {0.0, 0.125, 0.2};
  cart->tick(grid);
  const double impulse = 0.5 * static_cast<double>(0.1f);
  assert(std::abs(cart->deltaMovement.z - (0.1 - impulse)) < 1e-9);
  assert(std::abs(nearby->deltaMovement.z - (0.14 + impulse)) < 1e-9);
  assert(nearby->deltaMovement.y == 0.125);
}

void gridFallingCases() {
  const Pos target{8, 5, 8};
  const BlockState powder("minecraft:white_concrete_powder");
  const BlockState solid("minecraft:white_concrete");
  auto registerBlocks = [&](auto &grid) {
    for (const Block *block : {&Blocks::AIR, &Blocks::STONE, &Blocks::WATER,
                               &powder.block(), &solid.block()})
      grid.behaviours().registerNoOverride(*block);
  };
  for (bool fast : {false, true}) {
    for (bool source : {false, true}) {
      FixedGridWorld<16, 16> grid(0, 16);
      registerBlocks(grid);
      grid.rawSetBlock(target, Blocks::WATER.defaultState().with("level", source ? "0" : "3"));
      auto *entity = grid.addGridEntity(GridEntity::makeFallingBlock(
          {8.5, fast ? 7.5 : 6.01, 8.5}, powder));
      entity->deltaMovement.y = fast ? -3.0 : -0.1;
      grid.tick();
      if (fast && !source) {
        assert(grid.getBlock(target).is(Blocks::WATER));
        assert(grid.gridEntityCount() == 1);
      } else {
        assert(grid.getBlock(target) == solid);
        assert(grid.gridEntityCount() == 0);
      }
    }
  }
  for (bool adjacent : {false, true}) {
    FixedGridWorld<16, 16> grid(0, 16);
    registerBlocks(grid);
    grid.rawSetBlock({8, 4, 8}, Blocks::STONE.defaultState());
    if (adjacent)
      grid.rawSetBlock({9, 5, 8}, Blocks::WATER.defaultState());
    grid.addGridEntity(GridEntity::makeFallingBlock({8.5, 5.01, 8.5}, powder));
    grid.tick();
    assert(grid.getBlock(target) == (adjacent ? solid : powder));
  }
}

void testGridFallingBlockDrops() {
  auto check = [](bool timeout, bool entityDrops, bool dropItem) {
    FixedGridWorld<16, 16> grid(0, 16);
    grid.rules.entityDrops = entityDrops;
    if (!timeout) {
      // A bottom slab stops the block inside a non-replaceable cell.
      grid.rawSetBlock({8, 4, 8},
                       Blocks::OAK_SLAB.defaultState().with("type", "bottom"));
    }
    const Vec3 start{8.5, timeout ? 8.0 : 4.51, 8.5};
    auto *sand = grid.addGridEntity(
        GridEntity::makeFallingBlock(start, Blocks::SAND.defaultState()));
    sand->dropItem = dropItem;
    if (timeout)
      sand->fallTime = kFallingBlockMaxTime - 1;
    grid.tick();
    if (timeout) {
      assert(grid.gridEntityCount() == 1 && !sand->removed);
      grid.tick();
    } else {
      assert(grid.getBlock({8, 4, 8}).is(Blocks::OAK_SLAB));
    }
    const auto survivors = grid.entitiesIn({0, 0, 0, 16, 16, 16});
    assert(survivors.size() == (entityDrops && dropItem ? 1u : 0u));
    if (entityDrops && dropItem) {
      const auto *drop = survivors.front();
      assert(drop->isItemEntity() && drop->itemStack.is(Items::SAND));
      assert(drop->itemStack.count == 1 && drop->pickupDelay == 10);
      assert(drop->itemAge == 0 && drop->deltaMovement.y == 0.2);
    }
  };
  for (bool timeout : {false, true}) {
    check(timeout, true, true);
    check(timeout, false, true);
    check(timeout, true, false);
  }
}

void testGridExplosionDropsAndResistance() {
  FixedGridWorld<16, 16> grid(0, 16);
  const Vec3 center{8.5, 8.5, 8.5}, pos{9.5, 8.5, 8.5};
  grid.rules.entityDrops = false;
  auto *cart = grid.addGridEntity(GridEntity::makeMinecart(pos));
  ItemComponentData removed;
  removed.markComponentRemoved("minecraft:damage_resistant");
  auto *star = grid.spawnItemEntity(
      pos, withItemComponents(ItemStack(Items::NETHER_STAR), std::move(removed)));
  ItemComponentData resistant;
  auto shield = nbt::Tag::makeCompound();
  shield.put("types", nbt::Tag::makeString("#minecraft:is_explosion"));
  resistant.setExtra("minecraft:damage_resistant", std::move(shield));
  auto *paper = grid.spawnItemEntity(
      pos, withItemComponents(ItemStack(Items::PAPER), std::move(resistant)));
  ItemComponentData box;
  box.set<ComponentId::Container>(ItemStackList{{}, ItemStack(Items::DIAMOND, 3)});
  auto *container = grid.spawnItemEntity(
      pos, withItemComponents(ItemStack(Items::SHULKER_BOX), std::move(box)));
  ItemComponentData bundle;
  bundle.set<ComponentId::BundleContents>(ItemStackList{ItemStack(Items::GOLD_INGOT, 2)});
  auto *bag = grid.spawnItemEntity(
      pos, withItemComponents(ItemStack(Items::BUNDLE), std::move(bundle)));
  auto *source = grid.addGridEntity(GridEntity::makePrimedTnt(center, {}, 80));
  grid.explodeGrid(source, center, 4.0f);
  assert(!source->removed && source->deltaMovement.lengthSqr() == 0.0);
  assert(cart->removed && star->removed && container->removed && bag->removed);
  assert(!paper->removed && paper->itemHealth == 5);
  assert(paper->deltaMovement.lengthSqr() > 0.0);
  int diamonds = 0, gold = 0;
  const auto survivors = grid.entitiesIn({0, 0, 0, 16, 16, 16});
  assert(survivors.size() == 4);
  for (const auto *e : survivors) {
    assert(!e->itemStack.is(Items::MINECART));
    if (e->itemStack.is(Items::DIAMOND))
      diamonds += e->itemStack.count;
    if (e->itemStack.is(Items::GOLD_INGOT))
      gold += e->itemStack.count;
  }
  assert(diamonds == 3 && gold == 2);
  grid.tick();
  assert(grid.gridEntityCount() == 4);
}

void testMovingPistonCollisionQueries() {
  FixedGridWorld<16, 16> grid(0, 16);
  const Pos pos{5, 5, 5};
  grid.rawSetBlock(pos, Blocks::MOVING_PISTON.defaultState());
  grid.emplacePistonEntity(pos, Blocks::STONE.defaultState(), Direction::East,
                            true, false);
  auto piston = grid.pistonEntityAt(pos);
  piston->progress = 0.5f;
  const Aabb inside{4.65, 5.1, 5.1, 4.85, 5.9, 5.9};
  const Aabb outside{5.65, 5.1, 5.1, 5.85, 5.9, 5.9};
  auto cart = GridEntity::makeMinecart({3.5, 5.1, 5.5});
  assert(!grid.noCollision(inside));
  assert(cart.hasBlockCollision(grid, inside));
  assert(grid.noCollision(outside));
  const Vec3 travel{1, 0, 0};
  assert(std::abs(cart.collideMovement(grid, travel).x - 0.51) < 1e-9);
  grid.pistonNoClip = Direction::East;
  assert(grid.noCollision(inside));
  assert(!cart.hasBlockCollision(grid, inside));
  assert(cart.collideMovement(grid, travel).x == 1.0);
  grid.pistonNoClip.reset();
  piston->progress = 1.0f;
  assert(grid.noCollision(inside));
  assert(!grid.noCollision(outside));
}

void testGridFluidHeight() {
  FixedGridWorld<16, 16> grid(0, 16);
  auto cart = GridEntity::makeMinecart({2.5, 4.5, 2.5});
  grid.rawSetBlock({2, 4, 2}, Blocks::WATER.defaultState());
  const double surface = fluidStateOf(grid.getBlock({2, 4, 2})).getOwnHeight();
  assert(std::abs(cart.fluidHeightFor(grid, false) - (surface - 0.5)) < 1e-9);
  grid.rawSetBlock({2, 5, 2}, Blocks::WATER.defaultState());
  cart.setPos(2.5, 4.2, 2.5);
  assert(std::abs(cart.fluidHeightFor(grid, false) - 0.8) < 1e-9);
  assert(cart.fluidHeightFor(grid, true) == 0.0);
}

void testBlockEntityTickPass() {
  FixedGridWorld<16, 16> grid(0, 16);
  auto &t = grid.blockEntityTickers();
  constexpr Pos a{1, 1, 1}, b{2, 1, 1}, c{3, 1, 1};
  grid.registerHopperTicker(a);
  grid.registerCrafterTicker(b);
  int calls = 0;
  auto dispatch = [&](const GridUnifiedBlockEntityTicker &entry) {
    assert(t.tickingUnifiedBlockEntities && t.tickingHopperBlockEntities);
    if (entry.kind == GridBlockEntityTickerKind::Hopper) {
      assert(entry.hopper->pos == a);
      grid.unregisterCrafterTicker(b);
      grid.registerFurnaceTicker(c);
      grid.unregisterFurnaceTicker(c);
      ++calls;
    } else {
      assert(entry.kind == GridBlockEntityTickerKind::Crafter);
      assert(entry.crafter->removed);
    }
  };
  sim::tickBlockEntityPass(t, dispatch, [&] {
    assert(t.tickingCrafterBlockEntities);
    grid.registerCrafterTicker(b);
  }, t.tickingHopperBlockEntities, t.tickingCrafterBlockEntities,
     t.tickingFurnaceBlockEntities);
  grid.sweepUnifiedTickers();
  assert(calls == 1 && !t.tickingUnifiedBlockEntities);
  assert(t.pendingFurnaceTickers.empty() && t.furnaceTickers.empty());
  assert(t.unifiedBlockEntityTickers.size() == 1);
  assert(t.pendingUnifiedBlockEntityTickers.size() == 1);
  assert(t.pendingCrafterTickers.size() == 1);
  grid.tick();
  assert(t.unifiedBlockEntityTickers.size() == 2);
  assert(t.unifiedBlockEntityTickers[0].hopper == t.hopperTickerSlots.at(a));
  assert(t.unifiedBlockEntityTickers[1].crafter == t.crafterTickerSlots.at(b));
  assert(t.pendingUnifiedBlockEntityTickers.empty());
  assert(t.furnaceTickers.empty());
  bool threw = false;
  try {
    sim::tickBlockEntityPass(t, [](const auto &) {
      throw std::runtime_error("ticker interrupted");
    }, [] {}, t.tickingHopperBlockEntities, t.tickingCrafterBlockEntities);
  } catch (const std::runtime_error &) {
    threw = true;
  }
  assert(threw && !t.tickingUnifiedBlockEntities &&
         !t.tickingHopperBlockEntities && !t.tickingCrafterBlockEntities);
}

void testSimulationPhases() {
  std::string order;
  bool handling = true;
  bool ready = true;
  sim::SimulationTickPhases phases{
      .blocks = [&](int budget) {
        assert(handling && budget == 65536);
        order += 'B';
      },
      .fluids = [&](int budget) {
        assert(handling && budget == 65536);
        order += 'F';
      },
      .chunks = [&] { order += 'C'; },
      .broadcast = [&] {
        assert(handling);
        order += 'S';
      },
      .events = [&] {
        assert(handling);
        order += 'E';
      },
      .entitiesReady = [&] {
        assert(!handling);
        order += '?';
        return ready;
      },
      .entities = [&] { order += 'M'; },
      .blockEntities = [&] { order += 'T'; },
  };
  phases.run(true, handling);
  assert(order == "BFCSE?MT");
  handling = true;
  order.clear();
  phases.run(false, handling);
  assert(order == "S?M");
  handling = true;
  ready = false;
  order.clear();
  phases.run(true, handling);
  assert(order == "BFCSE?");
}

void testClippedSectionRandomTicks() {
  using Grid = FixedGridWorld<16, 16>;
  Grid grid(-8, 8, -12, -15);
  BlockSimulationBehaviours<Grid> stone{};
  stone.tick = [](Grid &g, Pos p, const BlockState &) {
    g.rawSetBlock(p, Blocks::DIRT.defaultState());
  };
  BlockSimulationBehaviours<Grid> dirt{};
  dirt.triggerEvent = [](Grid &g, Pos p, const BlockState &, int, int) {
    assert(g.isHandlingTick());
    g.rawSetBlock(p, Blocks::STONE.defaultState());
    return true;
  };
  grid.behaviours().registerBlock(Blocks::STONE, stone);
  grid.behaviours().registerBlock(Blocks::DIRT, dirt);
  grid.finalizeBehaviours();
  // Level.getBlockRandomPos, seed 0, first offsets (7, 11, 12).
  constexpr Pos first{-9, -5, -4};
  grid.rawSetBlock(first, Blocks::STONE.defaultState());
  grid.scheduleTick(first, Blocks::STONE, 1);
  sim::SectionRandomTicks samples{1, 0};
  int calls = 0;
  auto probe = [&](Grid &g, Pos p, const BlockState &state) {
    assert(g.isHandlingTick() && g.gameTime() == 1);
    assert(p == first && state.is(Blocks::DIRT));
    g.blockEvent(p, Blocks::DIRT, 0, 0);
    ++calls;
  };
  grid.tickWithRandomTicks(samples, probe);
  assert(calls == 1 && !grid.isHandlingTick());
  assert(grid.getBlock(first).is(Blocks::STONE));
  assert(samples.state == 1301164336u); // Eight intersected sections.
  samples.speed = 0;
  grid.tickWithRandomTicks(samples, probe);
  assert(grid.gameTime() == 2 && calls == 1 && samples.state == 1301164336u);
}

} // namespace

int main() {
  gridCartCases();
  gridFallingCases();
  {
    FixedGridWorld<16, 16> grid(0, 16);
    // A TNT resting against x=64 must not overlap the adjacent moving slime.
    auto tnt = GridEntity::makePrimedTnt({64.5, 139.0, 776.5}, {});
    assert(tnt.width == 0.98F && tnt.height == 0.98F);
    tnt.setPos(64.0 + tnt.width * 0.5, 139.0, 776.5);
    assert(tnt.boundingBox().minX == 64.0);

    auto e = GridEntity::makePrimedTnt({4.5, 6.0, 4.5}, {});
    e.move(grid, {0.00001, 0, 0});
    assert(std::abs(e.position.x - 4.50001) < 1e-12);
    e.move(grid, {0.4, 0, 0}, true);
    e.move(grid, {0.4, 0, 0}, true);
    assert(std::abs(e.position.x - 5.01001) < 1e-12);
    grid.tick();
    e.move(grid, {0.4, 0, 0}, true);
    assert(std::abs(e.position.x - 5.41001) < 1e-12);
    grid.rawSetBlock({4, 5, 4}, Blocks::STONE.defaultState());
    e.move(grid, {0, -0.1, 0});
    assert(e.isSupportedBy({4, 5, 4}));
    e.noPhysics = true;
    e.move(grid, {0, -0.25, 0});
    assert(!e.verticalCollision && e.position.y == 5.75);
  }
  testGridFallingBlockDrops();
  testGridExplosionDropsAndResistance();
  testMovingPistonCollisionQueries();
  testGridFluidHeight();
  testBlockEntityTickPass();
  testSimulationPhases();
  testClippedSectionRandomTicks();
  testConceptInstantiation();
  testLargeGridBoundsAndNegativeOrigin();
  testRedstoneLampSemantics();
  testObserverChainConductorVsTransparent();
  testObserverPoweredPlacementAndRemovalBoundary();
  testUnavailableBlockThrows();
  testReviewRegressionBoundsEventsAndGuards();
  testWorldEaterPackStandalonePistonRailMinecartTnt();
  std::cout << "standalone_fixed_grid_world_test passed\n";
  return 0;
}
