#include "tuff/core/allocator.hpp"
#include "tuff/core/pos.hpp"
#include "tuff/simulation/neighbor_updater.hpp"
#include "tuff/world/block/block.hpp"

#include <array>
#include <cassert>
#include <cstdint>
#include <functional>
#include <iostream>
#include <optional>
#include <stdexcept>
#include <string>
#include <type_traits>
#include <vector>

using namespace tuff;

namespace {

static_assert(kNeighborUpdateOrder ==
              std::array<Direction, 6>{Direction::West, Direction::East,
                                       Direction::Down, Direction::Up,
                                       Direction::North, Direction::South});
static_assert(kShapeUpdateOrder ==
              std::array<Direction, 6>{Direction::West, Direction::East,
                                       Direction::North, Direction::South,
                                       Direction::Down, Direction::Up});

struct TraceEvent {
  std::string kind;
  Pos pos{};
  const Block *source = nullptr;
  BlockState::Id capturedStateId = 0;
  bool movedByPiston = false;
  Direction direction = Direction::Down;
  Pos neighborPos{};
  BlockState::Id neighborStateId = 0;
  int flags = 0;
  int limit = 0;

  bool operator==(const TraceEvent &) const = default;
};

struct RecordingHooks {
  CollectingNeighborUpdater &updater;
  std::vector<TraceEvent> events{};
  std::vector<Pos> limitExceededPositions{};

  std::function<void(Pos, const BlockRef &)> onSimple{};
  std::function<void(Pos, const BlockState &, const BlockRef &, bool)> onFull{};
  std::function<void(Pos, Direction, Pos, const BlockState &, int, int)>
      onShape{};
  std::function<void(Pos)> onLimit{};

  explicit RecordingHooks(CollectingNeighborUpdater &u) : updater(u) {}

  void executeSimpleNeighbor(Pos pos, const BlockRef &source) {
    assert(updater.isRunning());
    events.push_back(TraceEvent{
        .kind = "simple",
        .pos = pos,
        .source = source.block(),
    });
    if (onSimple) {
      onSimple(pos, source);
    }
  }

  void executeFullNeighbor(Pos pos, const BlockState &capturedState,
                           const BlockRef &source, bool movedByPiston) {
    assert(updater.isRunning());
    events.push_back(TraceEvent{
        .kind = "full",
        .pos = pos,
        .source = source.block(),
        .capturedStateId = capturedState.id(),
        .movedByPiston = movedByPiston,
    });
    if (onFull) {
      onFull(pos, capturedState, source, movedByPiston);
    }
  }

  void executeShapeUpdate(Pos pos, Direction direction, Pos neighborPos,
                          const BlockState &neighborState, int flags,
                          int limit) {
    assert(updater.isRunning());
    events.push_back(TraceEvent{
        .kind = "shape",
        .pos = pos,
        .direction = direction,
        .neighborPos = neighborPos,
        .neighborStateId = neighborState.id(),
        .flags = flags,
        .limit = limit,
    });
    if (onShape) {
      onShape(pos, direction, neighborPos, neighborState, flags, limit);
    }
  }

  void onUpdateLimitExceeded(Pos pos) {
    assert(updater.isRunning());
    limitExceededPositions.push_back(pos);
    if (onLimit) {
      onLimit(pos);
    }
  }
};

static_assert(NeighborUpdateHooks<RecordingHooks>);
static_assert(!std::is_copy_constructible_v<CollectingNeighborUpdater>);
static_assert(!std::is_copy_assignable_v<CollectingNeighborUpdater>);
static_assert(!std::is_move_constructible_v<CollectingNeighborUpdater>);
static_assert(!std::is_move_assignable_v<CollectingNeighborUpdater>);

struct MutableParamHooks {
  void executeSimpleNeighbor(Pos &, const BlockRef &) {}
  void executeFullNeighbor(Pos, const BlockState &, const BlockRef &, bool) {}
  void executeShapeUpdate(Pos, Direction, Pos, const BlockState &, int, int) {}
  void onUpdateLimitExceeded(Pos) {}
};
static_assert(!NeighborUpdateHooks<MutableParamHooks>);

struct TestFailureException : std::runtime_error {
  using std::runtime_error::runtime_error;
};

void testMultiOrderAndSkip() {
  CollectingNeighborUpdater updater;
  RecordingHooks hooks{updater};
  const Pos origin{10, 64, -4};

  updater.multiNeighborUpdate(hooks, origin, Blocks::STONE);
  assert(!updater.isRunning());
  assert(updater.updateCount() == 0);
  assert(hooks.events.size() == 6);
  for (std::size_t i = 0; i < kNeighborUpdateOrder.size(); ++i) {
    assert(hooks.events[i].kind == "simple");
    assert(hooks.events[i].pos == origin.relative(kNeighborUpdateOrder[i]));
    assert(hooks.events[i].source == &Blocks::STONE);
  }

  for (Direction skipped :
       {Direction::West, Direction::Down, Direction::South}) {
    hooks.events.clear();
    updater.multiNeighborUpdate(hooks, origin, Blocks::REDSTONE_WIRE, skipped);
    std::vector<Pos> expected;
    for (Direction d : kNeighborUpdateOrder) {
      if (d != skipped) {
        expected.push_back(origin.relative(d));
      }
    }
    assert(hooks.events.size() == 5);
    for (std::size_t i = 0; i < expected.size(); ++i) {
      assert(hooks.events[i].pos == expected[i]);
      assert(hooks.events[i].source == &Blocks::REDSTONE_WIRE);
    }
  }
}

void testNestedMixedDfsAndReverseAddedOrder() {
  CollectingNeighborUpdater updater;
  RecordingHooks hooks{updater};
  const Pos origin{0, 64, 0};
  const BlockState captured = BlockState("minecraft:oak_fence");
  const BlockState shapeNeighbor = BlockState("minecraft:stone");

  hooks.onSimple = [&](Pos pos, const BlockRef &) {
    // Mid-Multi on East ({1,64,0}): enqueue Full, Simple, Shape in order;
    // added_ reverses onto stack_, so Full runs first, then Simple, then Shape,
    // before Multi resumes Down/Up/North/South.
    if (pos == origin.relative(Direction::East)) {
      updater.fullNeighborUpdate(hooks, captured, {20, 64, 0},
                                 Blocks::PISTON, true);
      updater.simpleNeighborUpdate(hooks, {21, 64, 0}, Blocks::REPEATER);
      updater.shapeUpdate(hooks, {22, 64, 0}, Direction::North, {22, 64, -1},
                          shapeNeighbor, 3, 511);
    } else if (pos == Pos{21, 64, 0}) {
      // Nested Multi inside Simple: skip Up; runs before Shape({22,64,0}) and
      // before outer Multi's Down..South.
      updater.multiNeighborUpdate(hooks, {30, 64, 0}, Blocks::OBSERVER,
                                  Direction::Up);
    }
  };

  hooks.onFull = [&](Pos pos, const BlockState &state, const BlockRef &source,
                     bool moved) {
    assert(pos == (Pos{20, 64, 0}));
    assert(state.id() == captured.id());
    assert(source.block() == &Blocks::PISTON);
    assert(moved);
    updater.simpleNeighborUpdate(hooks, {25, 64, 0}, Blocks::COMPARATOR);
  };

  updater.multiNeighborUpdate(hooks, origin, Blocks::REDSTONE_BLOCK);

  const std::vector<TraceEvent> expected{
      {.kind = "simple",
       .pos = origin.relative(Direction::West),
       .source = &Blocks::REDSTONE_BLOCK},
      {.kind = "simple",
       .pos = origin.relative(Direction::East),
       .source = &Blocks::REDSTONE_BLOCK},
      // Reversed added_ from East: Full({20}), Simple({21}), Shape({22})
      // wait: added_ = [Full, Simple, Shape] -> rbegin..rend pushes Shape, Simple, Full onto stack!
      // So top of stack is Full({20}) -> Simple({25}) -> Simple({21}) -> inner Multi -> Shape({22}) -> outer Multi remaining!
      {.kind = "full",
       .pos = {20, 64, 0},
       .source = &Blocks::PISTON,
       .capturedStateId = captured.id(),
       .movedByPiston = true},
      {.kind = "simple",
       .pos = {25, 64, 0},
       .source = &Blocks::COMPARATOR},
      {.kind = "simple",
       .pos = {21, 64, 0},
       .source = &Blocks::REPEATER},
      {.kind = "simple",
       .pos = Pos{30, 64, 0}.relative(Direction::West),
       .source = &Blocks::OBSERVER},
      {.kind = "simple",
       .pos = Pos{30, 64, 0}.relative(Direction::East),
       .source = &Blocks::OBSERVER},
      {.kind = "simple",
       .pos = Pos{30, 64, 0}.relative(Direction::Down),
       .source = &Blocks::OBSERVER},
      {.kind = "simple",
       .pos = Pos{30, 64, 0}.relative(Direction::North),
       .source = &Blocks::OBSERVER},
      {.kind = "simple",
       .pos = Pos{30, 64, 0}.relative(Direction::South),
       .source = &Blocks::OBSERVER},
      {.kind = "shape",
       .pos = {22, 64, 0},
       .direction = Direction::North,
       .neighborPos = {22, 64, -1},
       .neighborStateId = shapeNeighbor.id(),
       .flags = 3,
       .limit = 511},
      {.kind = "simple",
       .pos = origin.relative(Direction::Down),
       .source = &Blocks::REDSTONE_BLOCK},
      {.kind = "simple",
       .pos = origin.relative(Direction::Up),
       .source = &Blocks::REDSTONE_BLOCK},
      {.kind = "simple",
       .pos = origin.relative(Direction::North),
       .source = &Blocks::REDSTONE_BLOCK},
      {.kind = "simple",
       .pos = origin.relative(Direction::South),
       .source = &Blocks::REDSTONE_BLOCK},
  };

  assert(hooks.events == expected);
  assert(hooks.limitExceededPositions.empty());
  assert(!updater.isRunning());
  assert(updater.updateCount() == 0);
}

void testFullAndShapePassthrough() {
  CollectingNeighborUpdater updater;
  RecordingHooks hooks{updater};
  const BlockState captured = BlockState("minecraft:redstone_lamp");
  const BlockState neighborState = BlockState("minecraft:lever");

  updater.fullNeighborUpdate(hooks, captured, {1, 2, 3}, Blocks::TORCH, true);
  updater.shapeUpdate(hooks, {4, 5, 6}, Direction::East, {5, 5, 6},
                      neighborState, 19, 42);

  assert(hooks.events.size() == 2);
  assert(hooks.events[0] == (TraceEvent{
                                .kind = "full",
                                .pos = {1, 2, 3},
                                .source = &Blocks::TORCH,
                                .capturedStateId = captured.id(),
                                .movedByPiston = true,
                            }));
  assert(hooks.events[1] == (TraceEvent{
                                .kind = "shape",
                                .pos = {4, 5, 6},
                                .direction = Direction::East,
                                .neighborPos = {5, 5, 6},
                                .neighborStateId = neighborState.id(),
                                .flags = 19,
                                .limit = 42,
                            }));
}

void testUpdateLimitsAndReentrantOnLimitExceeded() {
  // 1) maxUpdates == 1: Multi counts as 1 entry -> all 6 directions run,
  //    nested updates are dropped, onUpdateLimitExceeded fires exactly once.
  {
    CollectingNeighborUpdater updater(1);
    RecordingHooks hooks{updater};
    hooks.onSimple = [&](Pos pos, const BlockRef &) {
      updater.simpleNeighborUpdate(hooks, pos.offset(0, 10, 0),
                                   Blocks::REDSTONE_WIRE);
    };
    hooks.onLimit = [&](Pos) {
      // Reentrant enqueue inside onUpdateLimitExceeded must not recurse or
      // re-trigger onUpdateLimitExceeded.
      updater.simpleNeighborUpdate(hooks, {99, 99, 99}, Blocks::STONE);
    };

    const Pos origin{0, 64, 0};
    updater.multiNeighborUpdate(hooks, origin, Blocks::STONE);
    assert(hooks.events.size() == 6);
    for (std::size_t i = 0; i < 6; ++i) {
      assert(hooks.events[i].pos == origin.relative(kNeighborUpdateOrder[i]));
    }
    assert(hooks.limitExceededPositions.size() == 1);
    assert(hooks.limitExceededPositions[0] ==
           origin.relative(Direction::West).offset(0, 10, 0));
    assert(!updater.isRunning());
    assert(updater.updateCount() == 0);
  }

  // 2) maxUpdates == 0: 0 executions, 1 limit callback, clean reset afterwards.
  {
    CollectingNeighborUpdater updater(0);
    RecordingHooks hooks{updater};
    hooks.onLimit = [&](Pos) {
      updater.simpleNeighborUpdate(hooks, {88, 88, 88}, Blocks::STONE);
    };
    updater.simpleNeighborUpdate(hooks, {1, 64, 1}, Blocks::STONE);
    assert(hooks.events.empty());
    assert(hooks.limitExceededPositions == (std::vector<Pos>{{1, 64, 1}}));
    assert(!updater.isRunning());
    assert(updater.updateCount() == 0);

    // Next chain also sees clean reset.
    hooks.limitExceededPositions.clear();
    updater.simpleNeighborUpdate(hooks, {2, 64, 2}, Blocks::STONE);
    assert(hooks.events.empty());
    assert(hooks.limitExceededPositions == (std::vector<Pos>{{2, 64, 2}}));
    assert(!updater.isRunning());
    assert(updater.updateCount() == 0);
  }

  // 3) maxUpdates < 0: unlimited.
  {
    CollectingNeighborUpdater updater(-1);
    RecordingHooks hooks{updater};
    int remaining = 25;
    hooks.onSimple = [&](Pos pos, const BlockRef &) {
      if (remaining-- > 0) {
        updater.simpleNeighborUpdate(hooks, pos.offset(1, 0, 0), Blocks::STONE);
      }
    };
    updater.simpleNeighborUpdate(hooks, {0, 64, 0}, Blocks::STONE);
    assert(hooks.events.size() == 26);
    assert(hooks.limitExceededPositions.empty());
    assert(!updater.isRunning());
    assert(updater.updateCount() == 0);
  }
}

void testExceptionRecovery() {
  // 1) Throw inside executeSimpleNeighbor mid-Multi with both stack_ and added_ non-empty.
  {
    CollectingNeighborUpdater updater(100);
    RecordingHooks hooks{updater};
    hooks.onSimple = [&](Pos pos, const BlockRef &) {
      if (pos == Pos{-1, 64, 0}) {
        updater.simpleNeighborUpdate(hooks, {77, 64, 77}, Blocks::STONE);
        throw TestFailureException("simple throw");
      }
    };
    bool caught = false;
    try {
      updater.multiNeighborUpdate(hooks, {0, 64, 0}, Blocks::REDSTONE_BLOCK);
    } catch (const TestFailureException &) {
      caught = true;
    }
    assert(caught);
    assert(!updater.isRunning());
    assert(updater.updateCount() == 0);

    // Subsequent chain must not replay stale Multi or added_ entries.
    hooks.onSimple = nullptr;
    hooks.events.clear();
    updater.simpleNeighborUpdate(hooks, {5, 5, 5}, Blocks::TORCH);
    assert(hooks.events.size() == 1);
    assert(hooks.events[0].pos == (Pos{5, 5, 5}));
    assert(!updater.isRunning());
    assert(updater.updateCount() == 0);
  }

  // 2) Throw inside executeFullNeighbor.
  {
    CollectingNeighborUpdater updater(100);
    RecordingHooks hooks{updater};
    hooks.onFull = [&](Pos, const BlockState &, const BlockRef &, bool) {
      updater.simpleNeighborUpdate(hooks, {11, 11, 11}, Blocks::STONE);
      throw TestFailureException("full throw");
    };
    bool caught = false;
    try {
      updater.fullNeighborUpdate(hooks, BlockState("minecraft:stone"),
                                 {1, 2, 3}, Blocks::STONE, false);
    } catch (const TestFailureException &) {
      caught = true;
    }
    assert(caught);
    assert(!updater.isRunning());
    assert(updater.updateCount() == 0);
    hooks.onFull = nullptr;
    hooks.events.clear();
    updater.simpleNeighborUpdate(hooks, {6, 6, 6}, Blocks::STONE);
    assert(hooks.events.size() == 1);
    assert(hooks.events[0].pos == (Pos{6, 6, 6}));
  }

  // 3) Throw inside executeShapeUpdate.
  {
    CollectingNeighborUpdater updater(100);
    RecordingHooks hooks{updater};
    hooks.onShape = [&](Pos, Direction, Pos, const BlockState &, int, int) {
      updater.simpleNeighborUpdate(hooks, {12, 12, 12}, Blocks::STONE);
      throw TestFailureException("shape throw");
    };
    bool caught = false;
    try {
      updater.shapeUpdate(hooks, {1, 2, 3}, Direction::Down, {1, 1, 3},
                          BlockState("minecraft:stone"), 3, 512);
    } catch (const TestFailureException &) {
      caught = true;
    }
    assert(caught);
    assert(!updater.isRunning());
    assert(updater.updateCount() == 0);
    hooks.onShape = nullptr;
    hooks.events.clear();
    updater.simpleNeighborUpdate(hooks, {7, 7, 7}, Blocks::STONE);
    assert(hooks.events.size() == 1);
    assert(hooks.events[0].pos == (Pos{7, 7, 7}));
  }

  // 4) Throw inside onUpdateLimitExceeded (both maxUpdates == 0 and nested).
  {
    CollectingNeighborUpdater updater(0);
    RecordingHooks hooks{updater};
    hooks.onLimit = [&](Pos) {
      throw TestFailureException("limit throw");
    };
    bool caught = false;
    try {
      updater.simpleNeighborUpdate(hooks, {0, 0, 0}, Blocks::STONE);
    } catch (const TestFailureException &) {
      caught = true;
    }
    assert(caught);
    assert(!updater.isRunning());
    assert(updater.updateCount() == 0);

    updater.setMaxUpdates(1);
    hooks.events.clear();
    hooks.onSimple = [&](Pos pos, const BlockRef &) {
      updater.simpleNeighborUpdate(hooks, pos.offset(0, 1, 0), Blocks::STONE);
    };
    caught = false;
    try {
      updater.multiNeighborUpdate(hooks, {0, 64, 0}, Blocks::STONE);
    } catch (const TestFailureException &) {
      caught = true;
    }
    assert(caught);
    assert(!updater.isRunning());
    assert(updater.updateCount() == 0);
  }
}

void testSetMaxUpdatesGuard() {
  CollectingNeighborUpdater updater(10);
  assert(updater.maxUpdates() == 10);
  assert(!updater.isRunning());

  RecordingHooks hooks{updater};
  bool threwInRunning = false;
  hooks.onSimple = [&](Pos, const BlockRef &) {
    assert(updater.isRunning());
    try {
      updater.setMaxUpdates(5);
    } catch (const std::logic_error &) {
      threwInRunning = true;
    }
    assert(updater.maxUpdates() == 10);
  };
  updater.simpleNeighborUpdate(hooks, {0, 64, 0}, Blocks::STONE);
  assert(threwInRunning);
  assert(!updater.isRunning());
  assert(updater.maxUpdates() == 10);

  updater.setMaxUpdates(0);
  assert(updater.maxUpdates() == 0);
  hooks.events.clear();
  hooks.limitExceededPositions.clear();
  hooks.onSimple = nullptr;
  updater.simpleNeighborUpdate(hooks, {1, 64, 1}, Blocks::STONE);
  assert(hooks.events.empty());
  assert(hooks.limitExceededPositions.size() == 1);
}

void testUpdateNeighboursShapeOrder() {
  CollectingNeighborUpdater updater;
  RecordingHooks hooks{updater};
  const Pos origin{4, 70, -9};
  const BlockState state = BlockState("minecraft:oak_stairs");

  updater.updateNeighboursShape(hooks, origin, state, 16, 128);
  assert(!updater.isRunning());
  assert(updater.updateCount() == 0);
  assert(hooks.events.size() == 6);
  for (std::size_t i = 0; i < kShapeUpdateOrder.size(); ++i) {
    const Direction d = kShapeUpdateOrder[i];
    assert(hooks.events[i] == (TraceEvent{
                                  .kind = "shape",
                                  .pos = origin.relative(d),
                                  .direction = opposite(d),
                                  .neighborPos = origin,
                                  .neighborStateId = state.id(),
                                  .flags = 16,
                                  .limit = 128,
                              }));
  }
}

void testPartialLimitTruncationAndSwallowedLimitException() {
  // 1) maxUpdates == 3: root Multi consumes slot 1; West submits A (slot 2),
  //    B (slot 3), C (rejected, triggers onUpdateLimitExceeded once).
  //    A and B execute in order before Multi resumes East..South.
  {
    CollectingNeighborUpdater updater(3);
    RecordingHooks hooks{updater};
    const Pos origin{0, 64, 0};
    const Pos posA{10, 64, 0};
    const Pos posB{11, 64, 0};
    const Pos posC{12, 64, 0};

    hooks.onSimple = [&](Pos pos, const BlockRef &) {
      if (pos == origin.relative(Direction::West)) {
        updater.simpleNeighborUpdate(hooks, posA, Blocks::REPEATER);
        updater.simpleNeighborUpdate(hooks, posB, Blocks::COMPARATOR);
        updater.simpleNeighborUpdate(hooks, posC, Blocks::OBSERVER);
      } else if (pos == posA) {
        // Also rejected without re-triggering onUpdateLimitExceeded.
        updater.simpleNeighborUpdate(hooks, {13, 64, 0}, Blocks::TORCH);
      }
    };

    updater.multiNeighborUpdate(hooks, origin, Blocks::STONE);

    const std::vector<TraceEvent> expected{
        {.kind = "simple",
         .pos = origin.relative(Direction::West),
         .source = &Blocks::STONE},
        {.kind = "simple", .pos = posA, .source = &Blocks::REPEATER},
        {.kind = "simple", .pos = posB, .source = &Blocks::COMPARATOR},
        {.kind = "simple",
         .pos = origin.relative(Direction::East),
         .source = &Blocks::STONE},
        {.kind = "simple",
         .pos = origin.relative(Direction::Down),
         .source = &Blocks::STONE},
        {.kind = "simple",
         .pos = origin.relative(Direction::Up),
         .source = &Blocks::STONE},
        {.kind = "simple",
         .pos = origin.relative(Direction::North),
         .source = &Blocks::STONE},
        {.kind = "simple",
         .pos = origin.relative(Direction::South),
         .source = &Blocks::STONE},
    };

    assert(hooks.events == expected);
    assert(hooks.limitExceededPositions == (std::vector<Pos>{posC}));
    assert(!updater.isRunning());
    assert(updater.updateCount() == 0);
  }

  // 2) Swallowing an exception thrown from onUpdateLimitExceeded inside a
  //    nested callback keeps the active chain intact and resets cleanly.
  {
    CollectingNeighborUpdater updater(1);
    RecordingHooks hooks{updater};
    const Pos origin{2, 64, 2};
    int swallowed = 0;

    hooks.onLimit = [&](Pos) {
      throw TestFailureException("swallowed limit throw");
    };
    hooks.onSimple = [&](Pos pos, const BlockRef &) {
      try {
        updater.simpleNeighborUpdate(hooks, pos.offset(0, 5, 0), Blocks::STONE);
      } catch (const TestFailureException &) {
        ++swallowed;
      }
    };

    updater.multiNeighborUpdate(hooks, origin, Blocks::REDSTONE_BLOCK);
    assert(swallowed == 1);
    assert(hooks.events.size() == 6);
    for (std::size_t i = 0; i < 6; ++i) {
      assert(hooks.events[i].pos == origin.relative(kNeighborUpdateOrder[i]));
    }
    assert(hooks.limitExceededPositions ==
           (std::vector<Pos>{origin.relative(Direction::West).offset(0, 5, 0)}));
    assert(!updater.isRunning());
    assert(updater.updateCount() == 0);
  }
}

} // namespace

int main() {
  testMultiOrderAndSkip();
  testNestedMixedDfsAndReverseAddedOrder();
  testFullAndShapePassthrough();
  testUpdateLimitsAndReentrantOnLimitExceeded();
  testExceptionRecovery();
  testSetMaxUpdatesGuard();
  testUpdateNeighboursShapeOrder();
  testPartialLimitTruncationAndSwallowedLimitException();
  std::cout << "standalone_neighbor_updater_test: all assertions passed\n";
  return 0;
}
