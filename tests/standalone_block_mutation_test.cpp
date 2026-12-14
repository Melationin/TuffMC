#include "tuff/core/allocator.hpp"
#include "tuff/core/pos.hpp"
#include "tuff/simulation/block_behaviour_table.hpp"
#include "tuff/simulation/block_mutation.hpp"
#include "tuff/simulation/neighbor_updater.hpp"
#include "tuff/world/block/block.hpp"

#include <cassert>
#include <cstdint>
#include <iostream>
#include <optional>
#include <stdexcept>
#include <string>
#include <type_traits>
#include <vector>

using namespace tuff;

namespace {

// 1. BlockUpdateFlags numeric static assertions.
static_assert(BlockUpdateFlags::kNeighbors == 1);
static_assert(BlockUpdateFlags::kClients == 2);
static_assert(BlockUpdateFlags::kInvisible == 4);
static_assert(BlockUpdateFlags::kImmediate == 8);
static_assert(BlockUpdateFlags::kKnownShape == 16);
static_assert(BlockUpdateFlags::kSuppressDrops == 32);
static_assert(BlockUpdateFlags::kMovedByPiston == 64);
static_assert(BlockUpdateFlags::kSkipShapeUpdateOnWire == 128);
static_assert(BlockUpdateFlags::kSkipBlockEntitySideEffects == 256);
static_assert(BlockUpdateFlags::kSkipOnPlace == 512);
static_assert(BlockUpdateFlags::kNone == 4);
static_assert(BlockUpdateFlags::kAll == 3);
static_assert(BlockUpdateFlags::kAllImmediate == 11);
static_assert(BlockUpdateFlags::kShapeCascadeMask == ~33);

// 2. Concept static assertions (positive and negative).
struct ValidMutationHooks {
  std::optional<BlockState> writeBlockState(Pos, const BlockState &) {
    return std::nullopt;
  }
  BlockState getBlock(Pos) const { return airState(); }
  void onBlockReplaced(Pos, const BlockState &, const BlockState &, int) {}
  void affectNeighborsAfterRemoval(Pos, const BlockState &, bool) {}
  void onBlockWriteCommitted(Pos, const BlockState &, const BlockState &, int) {
  }
  void onPlace(Pos, const BlockState &, const BlockState &, bool) {}
  void onPostPlace(Pos, const BlockState &, const BlockState &, int) {}
  void notifyBlockChanged(Pos, const BlockState &, int) {}
  void updateNeighborsAt(Pos, const Block &) {}
  void updateNeighbourForOutputSignal(Pos, const Block &) {}
  void updateIndirectNeighbourShapes(Pos, const BlockState &, int, int) {}
  void updateNeighbourShapes(Pos, const BlockState &, int, int) {}
};
static_assert(BlockMutationHooks<ValidMutationHooks>);

struct BadMutablePosMutationHooks : ValidMutationHooks {
  std::optional<BlockState> writeBlockState(Pos &, const BlockState &) {
    return std::nullopt;
  }
};
static_assert(!BlockMutationHooks<BadMutablePosMutationHooks>);

struct BadMutableIntMutationHooks : ValidMutationHooks {
  void onBlockReplaced(Pos, const BlockState &, const BlockState &, int &) {}
};
static_assert(!BlockMutationHooks<BadMutableIntMutationHooks>);

struct BadMutableBoolMutationHooks : ValidMutationHooks {
  void onPlace(Pos, const BlockState &, const BlockState &, bool &) {}
};
static_assert(!BlockMutationHooks<BadMutableBoolMutationHooks>);

struct BadMutableLimitMutationHooks : ValidMutationHooks {
  void updateNeighbourShapes(Pos, const BlockState &, int, int &) {}
};
static_assert(!BlockMutationHooks<BadMutableLimitMutationHooks>);

struct DeletedMutableOverloadMutationHooks : ValidMutationHooks {
  BlockState getBlock(const Pos &) const { return airState(); }
  BlockState getBlock(Pos &) const = delete;
  void onPlace(const Pos &, const BlockState &, const BlockState &,
               const bool &) {}
  void onPlace(const Pos &, const BlockState &, const BlockState &,
               bool &&) = delete;
};
static_assert(BlockMutationHooks<DeletedMutableOverloadMutationHooks>);

struct ValidUpdateOrDestroyHooks {
  BlockState getBlock(Pos) const { return airState(); }
  void destroyBlockFromShape(Pos, const BlockState &, int, int) {}
  bool setBlock(Pos, const BlockState &, int, int) { return true; }
};
static_assert(UpdateOrDestroyHooks<ValidUpdateOrDestroyHooks>);

struct BadMutablePosUpdateOrDestroyHooks : ValidUpdateOrDestroyHooks {
  BlockState getBlock(Pos &) const { return airState(); }
};
static_assert(!UpdateOrDestroyHooks<BadMutablePosUpdateOrDestroyHooks>);

struct BadMutableFlagsUpdateOrDestroyHooks : ValidUpdateOrDestroyHooks {
  void destroyBlockFromShape(Pos, const BlockState &, int &, int) {}
};
static_assert(!UpdateOrDestroyHooks<BadMutableFlagsUpdateOrDestroyHooks>);

struct BadMutableLimitUpdateOrDestroyHooks : ValidUpdateOrDestroyHooks {
  bool setBlock(Pos, const BlockState &, int, int &) { return true; }
};
static_assert(!UpdateOrDestroyHooks<BadMutableLimitUpdateOrDestroyHooks>);

struct MutationTraceStep {
  std::string step;
  Pos pos{};
  BlockState::Id stateId = 0;
  BlockState::Id oldStateId = 0;
  const Block *block = nullptr;
  int flags = 0;
  int limit = 0;
  bool movedByPiston = false;

  bool operator==(const MutationTraceStep &) const = default;
};

struct TraceMutationHooks {
  PosMap<BlockState> cells{};
  std::vector<MutationTraceStep> trace{};
  bool rejectWrite = false;
  std::optional<BlockState> overwriteInRemoval{};
  std::optional<BlockState> overwriteInOnPlace{};

  std::optional<BlockState> writeBlockState(Pos pos, const BlockState &state) {
    trace.push_back(MutationTraceStep{
        .step = "writeBlockState",
        .pos = pos,
        .stateId = state.id(),
    });
    if (rejectWrite) {
      return std::nullopt;
    }
    const BlockState old = getBlockDirect(pos);
    if (old == state) {
      return std::nullopt;
    }
    cells[pos] = state;
    return old;
  }

  BlockState getBlockDirect(Pos pos) const {
    auto it = cells.find(pos);
    return it == cells.end() ? airState() : it->second;
  }

  BlockState getBlock(Pos pos) {
    const BlockState current = getBlockDirect(pos);
    trace.push_back(MutationTraceStep{
        .step = "getBlock",
        .pos = pos,
        .stateId = current.id(),
    });
    return current;
  }

  void onBlockReplaced(Pos pos, const BlockState &oldState,
                       const BlockState &state, int flags) {
    trace.push_back(MutationTraceStep{
        .step = "onBlockReplaced",
        .pos = pos,
        .stateId = state.id(),
        .oldStateId = oldState.id(),
        .flags = flags,
    });
  }

  void affectNeighborsAfterRemoval(Pos pos, const BlockState &oldState,
                                   bool movedByPiston) {
    trace.push_back(MutationTraceStep{
        .step = "affectNeighborsAfterRemoval",
        .pos = pos,
        .oldStateId = oldState.id(),
        .movedByPiston = movedByPiston,
    });
    if (overwriteInRemoval) {
      cells[pos] = *overwriteInRemoval;
    }
  }

  void onBlockWriteCommitted(Pos pos, const BlockState &oldState,
                             const BlockState &state, int flags) {
    trace.push_back(MutationTraceStep{
        .step = "onBlockWriteCommitted",
        .pos = pos,
        .stateId = state.id(),
        .oldStateId = oldState.id(),
        .flags = flags,
    });
  }

  void onPlace(Pos pos, const BlockState &state, const BlockState &oldState,
               bool movedByPiston) {
    trace.push_back(MutationTraceStep{
        .step = "onPlace",
        .pos = pos,
        .stateId = state.id(),
        .oldStateId = oldState.id(),
        .movedByPiston = movedByPiston,
    });
    if (overwriteInOnPlace) {
      cells[pos] = *overwriteInOnPlace;
    }
  }

  void onPostPlace(Pos pos, const BlockState &oldState, const BlockState &state,
                   int flags) {
    trace.push_back(MutationTraceStep{
        .step = "onPostPlace",
        .pos = pos,
        .stateId = state.id(),
        .oldStateId = oldState.id(),
        .flags = flags,
    });
  }

  void notifyBlockChanged(Pos pos, const BlockState &state, int flags) {
    trace.push_back(MutationTraceStep{
        .step = "notifyBlockChanged",
        .pos = pos,
        .stateId = state.id(),
        .flags = flags,
    });
  }

  void updateNeighborsAt(Pos pos, const Block &block) {
    trace.push_back(MutationTraceStep{
        .step = "updateNeighborsAt",
        .pos = pos,
        .block = &block,
    });
  }

  void updateNeighbourForOutputSignal(Pos pos, const Block &block) {
    trace.push_back(MutationTraceStep{
        .step = "updateNeighbourForOutputSignal",
        .pos = pos,
        .block = &block,
    });
  }

  void updateIndirectNeighbourShapes(Pos pos, const BlockState &state,
                                     int flags, int limit) {
    trace.push_back(MutationTraceStep{
        .step = "updateIndirectNeighbourShapes",
        .pos = pos,
        .stateId = state.id(),
        .flags = flags,
        .limit = limit,
    });
  }

  void updateNeighbourShapes(Pos pos, const BlockState &state, int flags,
                             int limit) {
    trace.push_back(MutationTraceStep{
        .step = "updateNeighbourShapes",
        .pos = pos,
        .stateId = state.id(),
        .flags = flags,
        .limit = limit,
    });
  }
};
static_assert(BlockMutationHooks<TraceMutationHooks>);

int dummyAnalogOutputSignal(World &, Pos, const BlockState &, Direction) {
  return 7;
}

void ensureComparatorAnalogFlagForTest() {
  registerBlockBinder([](Block &block) {
    if (block.is(Blocks::COMPARATOR)) {
      block.mutableSignalBehaviours().getAnalogOutputSignal =
          &dummyAnalogOutputSignal;
    }
  });
  assert(Blocks::COMPARATOR.hasAnalogOutputSignal());
}

void testOrderedSetBlockTraceWithAnalogOutput() {
  ensureComparatorAnalogFlagForTest();

  TraceMutationHooks hooks;
  const Pos p{3, 64, -2};
  const BlockState oldState = Blocks::STONE.defaultState();
  const BlockState newState = Blocks::COMPARATOR.defaultState();
  hooks.cells[p] = oldState;

  const int flags = BlockUpdateFlags::kAll | BlockUpdateFlags::kSuppressDrops;
  const int expectedShapeFlags = flags & BlockUpdateFlags::kShapeCascadeMask;
  assert(expectedShapeFlags == BlockUpdateFlags::kClients);

  const bool changed = executeSetBlock(hooks, p, newState, flags, 512);
  assert(changed);

  const std::vector<MutationTraceStep> expected{
      {.step = "writeBlockState", .pos = p, .stateId = newState.id()},
      {.step = "onBlockReplaced",
       .pos = p,
       .stateId = newState.id(),
       .oldStateId = oldState.id(),
       .flags = flags},
      {.step = "affectNeighborsAfterRemoval",
       .pos = p,
       .oldStateId = oldState.id(),
       .movedByPiston = false},
      {.step = "getBlock", .pos = p, .stateId = newState.id()},
      {.step = "onBlockWriteCommitted",
       .pos = p,
       .stateId = newState.id(),
       .oldStateId = oldState.id(),
       .flags = flags},
      {.step = "onPlace",
       .pos = p,
       .stateId = newState.id(),
       .oldStateId = oldState.id(),
       .movedByPiston = false},
      {.step = "onPostPlace",
       .pos = p,
       .stateId = newState.id(),
       .oldStateId = oldState.id(),
       .flags = flags},
      {.step = "getBlock", .pos = p, .stateId = newState.id()},
      {.step = "notifyBlockChanged",
       .pos = p,
       .stateId = newState.id(),
       .flags = flags},
      {.step = "updateNeighborsAt", .pos = p, .block = &Blocks::STONE},
      {.step = "updateNeighbourForOutputSignal",
       .pos = p,
       .block = &Blocks::COMPARATOR},
      {.step = "updateIndirectNeighbourShapes",
       .pos = p,
       .stateId = oldState.id(),
       .flags = expectedShapeFlags,
       .limit = 511},
      {.step = "updateNeighbourShapes",
       .pos = p,
       .stateId = newState.id(),
       .flags = expectedShapeFlags,
       .limit = 511},
      {.step = "updateIndirectNeighbourShapes",
       .pos = p,
       .stateId = newState.id(),
       .flags = expectedShapeFlags,
       .limit = 511},
  };
  assert(hooks.trace == expected);
}

void testSameStateRailFlagsAndEdgeCases() {
  const Pos p{0, 64, 0};

  // 1) Same state write returns false with zero subsequent callbacks.
  {
    TraceMutationHooks hooks;
    const BlockState stone = Blocks::STONE.defaultState();
    hooks.cells[p] = stone;
    assert(!executeSetBlock(hooks, p, stone, BlockUpdateFlags::kAll, 512));
    assert(hooks.trace.size() == 1);
    assert(hooks.trace[0].step == "writeBlockState");
  }

  // 2) Same-block non-rail state change skips affectNeighborsAfterRemoval.
  {
    TraceMutationHooks hooks;
    const BlockState repeaterA =
        Blocks::REPEATER.defaultState().with("delay", "1");
    const BlockState repeaterB =
        Blocks::REPEATER.defaultState().with("delay", "2");
    hooks.cells[p] = repeaterA;
    assert(executeSetBlock(hooks, p, repeaterB, BlockUpdateFlags::kAll, 512));
    for (const auto &entry : hooks.trace) {
      assert(entry.step != "affectNeighborsAfterRemoval");
      assert(entry.step != "updateNeighbourForOutputSignal");
    }
  }

  // 3) Same-block rail state change DOES invoke affectNeighborsAfterRemoval.
  {
    TraceMutationHooks hooks;
    const BlockState railA =
        Blocks::RAIL.defaultState().with("shape", "north_south");
    const BlockState railB =
        Blocks::RAIL.defaultState().with("shape", "east_west");
    hooks.cells[p] = railA;
    assert(executeSetBlock(
        hooks, p, railB,
        BlockUpdateFlags::kMovedByPiston | BlockUpdateFlags::kKnownShape, 512));
    bool sawRemoval = false;
    bool sawOnPlace = false;
    bool sawNeighbors = false;
    bool sawClients = false;
    bool sawShape = false;
    for (const auto &entry : hooks.trace) {
      if (entry.step == "affectNeighborsAfterRemoval") {
        sawRemoval = true;
        assert(entry.movedByPiston);
      } else if (entry.step == "onPlace") {
        sawOnPlace = true;
        assert(entry.movedByPiston);
      } else if (entry.step == "updateNeighborsAt") {
        sawNeighbors = true;
      } else if (entry.step == "notifyBlockChanged") {
        sawClients = true;
      } else if (entry.step == "updateNeighbourShapes" ||
                 entry.step == "updateIndirectNeighbourShapes") {
        sawShape = true;
      }
    }
    assert(sawRemoval && sawOnPlace && !sawNeighbors && !sawClients && !sawShape);
  }

  // 4) kSkipOnPlace skips onPlace, kKnownShape and limit <= 0 skip shape cascade,
  //    air oldState skips affectNeighborsAfterRemoval, air newState skips onPlace.
  {
    TraceMutationHooks hooks;
    const BlockState stone = Blocks::STONE.defaultState();
    assert(executeSetBlock(
        hooks, p, stone,
        BlockUpdateFlags::kSkipOnPlace | BlockUpdateFlags::kClients, 0));
    bool sawOnPlace = false;
    bool sawRemoval = false;
    bool sawClients = false;
    bool sawShape = false;
    for (const auto &entry : hooks.trace) {
      if (entry.step == "onPlace")
        sawOnPlace = true;
      if (entry.step == "affectNeighborsAfterRemoval")
        sawRemoval = true;
      if (entry.step == "notifyBlockChanged")
        sawClients = true;
      if (entry.step == "updateNeighbourShapes" ||
          entry.step == "updateIndirectNeighbourShapes")
        sawShape = true;
    }
    assert(!sawOnPlace && !sawRemoval && sawClients && !sawShape);

    hooks.trace.clear();
    assert(executeSetBlock(hooks, p, airState(), BlockUpdateFlags::kAll, 0));
    sawOnPlace = false;
    sawRemoval = false;
    sawShape = false;
    for (const auto &entry : hooks.trace) {
      if (entry.step == "onPlace")
        sawOnPlace = true;
      if (entry.step == "affectNeighborsAfterRemoval")
        sawRemoval = true;
      if (entry.step == "updateNeighbourShapes" ||
          entry.step == "updateIndirectNeighbourShapes")
        sawShape = true;
    }
    assert(!sawOnPlace && sawRemoval && !sawShape);
  }
}

void testReReadGuards() {
  const Pos p{5, 70, 5};

  // 5) First re-read failure: affectNeighborsAfterRemoval replaces block with
  //    a different block type -> returns false and aborts before commit/onPlace.
  {
    TraceMutationHooks hooks;
    const BlockState oldState = Blocks::STONE.defaultState();
    const BlockState targetState = Blocks::OAK_PLANKS.defaultState();
    const BlockState hijackedState = Blocks::GLASS.defaultState();
    hooks.cells[p] = oldState;
    hooks.overwriteInRemoval = hijackedState;

    const bool ok =
        executeSetBlock(hooks, p, targetState, BlockUpdateFlags::kAll, 512);
    assert(!ok);
    const std::vector<MutationTraceStep> expected{
        {.step = "writeBlockState", .pos = p, .stateId = targetState.id()},
        {.step = "onBlockReplaced",
         .pos = p,
         .stateId = targetState.id(),
         .oldStateId = oldState.id(),
         .flags = BlockUpdateFlags::kAll},
        {.step = "affectNeighborsAfterRemoval",
         .pos = p,
         .oldStateId = oldState.id(),
         .movedByPiston = false},
        {.step = "getBlock", .pos = p, .stateId = hijackedState.id()},
    };
    assert(hooks.trace == expected);
  }

  // 6) Second re-read failure: onPlace mutates property of the SAME block ->
  //    returns true after onPostPlace, skipping client/neighbor/shape cascade.
  {
    TraceMutationHooks hooks;
    const BlockState oldState = Blocks::STONE.defaultState();
    const BlockState targetState =
        Blocks::REPEATER.defaultState().with("delay", "1");
    const BlockState mutatedState =
        Blocks::REPEATER.defaultState().with("delay", "4");
    hooks.cells[p] = oldState;
    hooks.overwriteInOnPlace = mutatedState;

    const bool ok =
        executeSetBlock(hooks, p, targetState, BlockUpdateFlags::kAll, 512);
    assert(ok);
    const std::vector<MutationTraceStep> expected{
        {.step = "writeBlockState", .pos = p, .stateId = targetState.id()},
        {.step = "onBlockReplaced",
         .pos = p,
         .stateId = targetState.id(),
         .oldStateId = oldState.id(),
         .flags = BlockUpdateFlags::kAll},
        {.step = "affectNeighborsAfterRemoval",
         .pos = p,
         .oldStateId = oldState.id(),
         .movedByPiston = false},
        {.step = "getBlock", .pos = p, .stateId = targetState.id()},
        {.step = "onBlockWriteCommitted",
         .pos = p,
         .stateId = targetState.id(),
         .oldStateId = oldState.id(),
         .flags = BlockUpdateFlags::kAll},
        {.step = "onPlace",
         .pos = p,
         .stateId = targetState.id(),
         .oldStateId = oldState.id(),
         .movedByPiston = false},
        {.step = "onPostPlace",
         .pos = p,
         .stateId = targetState.id(),
         .oldStateId = oldState.id(),
         .flags = BlockUpdateFlags::kAll},
        {.step = "getBlock", .pos = p, .stateId = mutatedState.id()},
    };
    assert(hooks.trace == expected);
  }
}

struct TraceUpdateOrDestroyHooks {
  struct Event {
    std::string kind;
    Pos pos{};
    BlockState::Id stateId = 0;
    int flags = 0;
    int limit = 0;
    bool operator==(const Event &) const = default;
  };

  BlockState current = airState();
  std::vector<Event> events{};

  BlockState getBlock(Pos pos) {
    events.push_back(Event{.kind = "getBlock", .pos = pos, .stateId = current.id()});
    return current;
  }

  void destroyBlockFromShape(Pos pos, const BlockState &state, int flags,
                             int limit) {
    events.push_back(Event{
        .kind = "destroyBlockFromShape",
        .pos = pos,
        .stateId = state.id(),
        .flags = flags,
        .limit = limit,
    });
  }

  bool setBlock(Pos pos, const BlockState &state, int flags, int limit) {
    events.push_back(Event{
        .kind = "setBlock",
        .pos = pos,
        .stateId = state.id(),
        .flags = flags,
        .limit = limit,
    });
    return true;
  }
};
static_assert(UpdateOrDestroyHooks<TraceUpdateOrDestroyHooks>);

void testExecuteUpdateOrDestroy() {
  const Pos p{1, 65, 2};
  const BlockState stone = Blocks::STONE.defaultState();
  const BlockState planks = Blocks::OAK_PLANKS.defaultState();

  // Same state: no-op.
  {
    TraceUpdateOrDestroyHooks hooks;
    executeUpdateOrDestroy(hooks, p, stone, stone, BlockUpdateFlags::kAll, 128);
    assert(hooks.events.empty());
  }

  // Non-air newState: clears kSuppressDrops and invokes setBlock.
  {
    TraceUpdateOrDestroyHooks hooks;
    const int flags = BlockUpdateFlags::kAll | BlockUpdateFlags::kSuppressDrops |
                      BlockUpdateFlags::kKnownShape;
    executeUpdateOrDestroy(hooks, p, stone, planks, flags, 77);
    assert(hooks.events == (std::vector<TraceUpdateOrDestroyHooks::Event>{
                               {.kind = "setBlock",
                                .pos = p,
                                .stateId = planks.id(),
                                .flags = BlockUpdateFlags::kAll |
                                         BlockUpdateFlags::kKnownShape,
                                .limit = 77},
                           }));
  }

  // Air newState when current cell is already air: returns after getBlock.
  {
    TraceUpdateOrDestroyHooks hooks;
    hooks.current = airState();
    executeUpdateOrDestroy(hooks, p, stone, airState(),
                           BlockUpdateFlags::kAll, 64);
    assert(hooks.events == (std::vector<TraceUpdateOrDestroyHooks::Event>{
                               {.kind = "getBlock",
                                .pos = p,
                                .stateId = airState().id()},
                           }));
  }

  // Air newState when current cell is non-air (and differs from oldState):
  // passes current state and original flags (preserving kSuppressDrops).
  {
    TraceUpdateOrDestroyHooks hooks;
    hooks.current = planks;
    const int flags = BlockUpdateFlags::kAll | BlockUpdateFlags::kSuppressDrops;
    executeUpdateOrDestroy(hooks, p, stone, airState(), flags, 42);
    assert(hooks.events == (std::vector<TraceUpdateOrDestroyHooks::Event>{
                               {.kind = "getBlock",
                                .pos = p,
                                .stateId = planks.id()},
                               {.kind = "destroyBlockFromShape",
                                .pos = p,
                                .stateId = planks.id(),
                                .flags = flags,
                                .limit = 42},
                           }));
  }
}

struct DummyWorld {
  std::vector<std::string> calls{};
};

void dummyOnPlace(DummyWorld &w, Pos, const BlockState &, const BlockState &,
                  bool moved) {
  w.calls.push_back(moved ? "onPlace:moved" : "onPlace");
}
void dummyAffectRemoval(DummyWorld &w, Pos, const BlockState &, bool moved) {
  w.calls.push_back(moved ? "affectRemoval:moved" : "affectRemoval");
}
void dummyNeighborChanged(DummyWorld &w, Pos, const BlockState &,
                          const BlockRef &src, bool) {
  w.calls.push_back("neighborChanged:" + std::string(src.view()));
}
BlockState dummyUpdateShape(DummyWorld &w, Pos, const BlockState &, Direction,
                            Pos, const BlockState &neighbor) {
  w.calls.push_back("updateShape");
  return neighbor;
}
void dummyUpdateIndirect(DummyWorld &w, Pos, const BlockState &, int flags,
                         int limit) {
  w.calls.push_back("updateIndirect:" + std::to_string(flags) + ":" +
                    std::to_string(limit));
}
void dummyTick(DummyWorld &w, Pos, const BlockState &) {
  w.calls.push_back("tick");
}
bool dummyTriggerEvent(DummyWorld &w, Pos, const BlockState &, int type,
                       int data) {
  w.calls.push_back("triggerEvent:" + std::to_string(type) + ":" +
                    std::to_string(data));
  return type == 1;
}
bool dummyIsSignalSource(const DummyWorld &, const BlockState &) {
  return true;
}
int dummyGetSignal(const DummyWorld &, Pos, const BlockState &, Direction d) {
  return d == Direction::Up ? 11 : 3;
}
int dummyGetDirectSignal(const DummyWorld &, Pos, const BlockState &,
                         Direction d) {
  return d == Direction::Down ? 15 : 0;
}

template <typename Fn> void assertThrowsLogicError(Fn &&fn) {
  bool threw = false;
  try {
    fn();
  } catch (const std::logic_error &) {
    threw = true;
  }
  assert(threw);
}

void testBlockBehaviourTableTriState() {
  BlockBehaviourTable<DummyWorld> table;
  DummyWorld w;
  const Pos p{0, 64, 0};
  const BlockState stone = Blocks::STONE.defaultState();
  const BlockState glass = Blocks::GLASS.defaultState();
  const BlockState wire = Blocks::REDSTONE_WIRE.defaultState();
  const BlockState torch = Blocks::REDSTONE_TORCH.defaultState();

  assert(!table.isFinalized());
  assert(table.capacity() == 0);
  assert(table.supportedCount() == 0);
  assert(table.implementedCount() == 0);
  assert(std::string(behaviourSupportName(BehaviourSupport::Unavailable)) ==
         "unavailable");
  assert(std::string(behaviourSupportName(BehaviourSupport::NoOverride)) ==
         "no_override");
  assert(std::string(behaviourSupportName(BehaviourSupport::Implemented)) ==
         "implemented");

  // Out-of-bounds / Unavailable queries.
  assert(table.supportOf(Blocks::STONE) == BehaviourSupport::Unavailable);
  assert(!table.isSupported(Blocks::STONE));
  assert(!table.entryFor(Blocks::STONE).hasAnyCallback());
  assertThrowsLogicError([&] { table.requireSupported(Blocks::STONE); });
  assertThrowsLogicError([&] {
    table.onPlace(w, p, stone, airState(), false);
  });
  assertThrowsLogicError([&] {
    table.affectNeighborsAfterRemoval(w, p, stone, false);
  });
  assertThrowsLogicError([&] {
    table.neighborChanged(w, p, stone, Blocks::AIR, false);
  });
  assertThrowsLogicError([&] {
    (void)table.updateShape(w, p, stone, Direction::North, p, glass);
  });
  assertThrowsLogicError([&] {
    table.updateIndirectNeighbourShapes(w, p, stone, 0, 1);
  });
  assertThrowsLogicError([&] { table.tick(w, p, stone); });
  assertThrowsLogicError([&] { (void)table.triggerEvent(w, p, stone, 0, 0); });
  assertThrowsLogicError([&] { (void)table.isSignalSource(w, stone); });
  assertThrowsLogicError([&] {
    (void)table.getSignal(w, p, stone, Direction::Up);
  });
  assertThrowsLogicError([&] {
    (void)table.getDirectSignal(w, p, stone, Direction::Up);
  });

  // Unavailable with Ignore policy returns vanilla defaults safely.
  table.onPlace(w, p, stone, airState(), false,
                UnavailableBehaviourPolicy::Ignore);
  table.affectNeighborsAfterRemoval(w, p, stone, false,
                                    UnavailableBehaviourPolicy::Ignore);
  table.neighborChanged(w, p, stone, Blocks::AIR, false,
                        UnavailableBehaviourPolicy::Ignore);
  assert(table.updateShape(w, p, stone, Direction::North, p, glass,
                           UnavailableBehaviourPolicy::Ignore) == stone);
  table.updateIndirectNeighbourShapes(w, p, stone, 0, 1,
                                      UnavailableBehaviourPolicy::Ignore);
  table.tick(w, p, stone, UnavailableBehaviourPolicy::Ignore);
  assert(!table.triggerEvent(w, p, stone, 1, 2,
                             UnavailableBehaviourPolicy::Ignore));
  assert(!table.isSignalSource(w, stone, UnavailableBehaviourPolicy::Ignore));
  assert(table.getSignal(w, p, stone, Direction::Up,
                         UnavailableBehaviourPolicy::Ignore) == 0);
  assert(table.getDirectSignal(w, p, stone, Direction::Down,
                               UnavailableBehaviourPolicy::Ignore) == 0);
  assert(w.calls.empty());

  // NoOverride via registerNoOverride and empty registerBlock.
  table.registerNoOverride(Blocks::STONE);
  table.registerNoOverride(Blocks::STONE); // idempotent
  table.registerBlock(Blocks::GLASS, BlockSimulationBehaviours<DummyWorld>{});
  assert(table.supportOf(Blocks::STONE) == BehaviourSupport::NoOverride);
  assert(table.supportOf(Blocks::GLASS) == BehaviourSupport::NoOverride);
  assert(table.isSupported(Blocks::STONE));
  table.requireSupported(Blocks::STONE);
  assert(table.supportedCount() == 2);
  assert(table.implementedCount() == 0);

  table.onPlace(w, p, stone, airState(), false);
  assert(table.updateShape(w, p, glass, Direction::Up, p, stone) == glass);
  assert(!table.triggerEvent(w, p, stone, 1, 0));
  assert(!table.isSignalSource(w, stone));
  assert(table.getSignal(w, p, stone, Direction::Up) == 0);
  assert(table.getDirectSignal(w, p, stone, Direction::Down) == 0);
  assert(w.calls.empty());

  // Implemented block with all 10 slots.
  BlockSimulationBehaviours<DummyWorld> full{};
  full.onPlace = &dummyOnPlace;
  full.affectNeighborsAfterRemoval = &dummyAffectRemoval;
  full.neighborChanged = &dummyNeighborChanged;
  full.updateShape = &dummyUpdateShape;
  full.updateIndirectNeighbourShapes = &dummyUpdateIndirect;
  full.tick = &dummyTick;
  full.triggerEvent = &dummyTriggerEvent;
  full.isSignalSource = &dummyIsSignalSource;
  full.getSignal = &dummyGetSignal;
  full.getDirectSignal = &dummyGetDirectSignal;
  // Even if caller passes Unavailable support with callbacks, registerBlock
  // promotes it to Implemented.
  full.support = BehaviourSupport::Unavailable;
  table.registerBlock(Blocks::REDSTONE_WIRE, full);

  assert(table.supportOf(Blocks::REDSTONE_WIRE) ==
         BehaviourSupport::Implemented);
  assert(table.supportedCount() == 3);
  assert(table.implementedCount() == 1);

  table.onPlace(w, p, wire, stone, true);
  table.affectNeighborsAfterRemoval(w, p, wire, true);
  table.neighborChanged(w, p, wire, Blocks::STONE, false);
  assert(table.updateShape(w, p, wire, Direction::Up, p, stone) == stone);
  table.updateIndirectNeighbourShapes(w, p, wire, 2, 16);
  table.tick(w, p, wire);
  assert(table.triggerEvent(w, p, wire, 1, 9));
  assert(!table.triggerEvent(w, p, wire, 2, 9));
  assert(table.isSignalSource(w, wire));
  assert(table.getSignal(w, p, wire, Direction::Up) == 11);
  assert(table.getDirectSignal(w, p, wire, Direction::Down) == 15);
  assert(w.calls == (std::vector<std::string>{
                        "onPlace:moved",
                        "affectRemoval:moved",
                        "neighborChanged:minecraft:stone",
                        "updateShape",
                        "updateIndirect:2:16",
                        "tick",
                        "triggerEvent:1:9",
                        "triggerEvent:2:9",
                    }));

  // Partial Implemented entry: unset sub-slots return defaults cleanly.
  BlockSimulationBehaviours<DummyWorld> partial{};
  partial.tick = &dummyTick;
  table.registerBlock(Blocks::REDSTONE_TORCH, partial);
  w.calls.clear();
  table.onPlace(w, p, torch, airState(), false);
  assert(table.updateShape(w, p, torch, Direction::Down, p, stone) == torch);
  assert(table.getSignal(w, p, torch, Direction::Up) == 0);
  table.tick(w, p, torch);
  assert(w.calls == (std::vector<std::string>{"tick"}));

  // Strict conflict detection preserves original slot.
  assertThrowsLogicError([&] {
    table.registerBlock(Blocks::REDSTONE_WIRE, partial,
                        BehaviourRegistrationMode::Strict);
  });
  assertThrowsLogicError([&] {
    table.registerBlock(Blocks::REDSTONE_WIRE,
                        BlockSimulationBehaviours<DummyWorld>{},
                        BehaviourRegistrationMode::Strict);
  });
  assertThrowsLogicError([&] { table.registerNoOverride(Blocks::REDSTONE_WIRE); });
  assert(table.entryFor(Blocks::REDSTONE_WIRE).onPlace == &dummyOnPlace);
  assert(table.supportOf(Blocks::REDSTONE_WIRE) ==
         BehaviourSupport::Implemented);

  // AllowOverride succeeds.
  table.registerBlock(Blocks::REDSTONE_WIRE, partial,
                      BehaviourRegistrationMode::AllowOverride);
  assert(table.entryFor(Blocks::REDSTONE_WIRE).onPlace == nullptr);
  assert(table.entryFor(Blocks::REDSTONE_WIRE).tick == &dummyTick);

  // markUnavailable resets entry; out-of-range block is a no-op.
  table.markUnavailable(Blocks::REDSTONE_TORCH);
  assert(table.supportOf(Blocks::REDSTONE_TORCH) ==
         BehaviourSupport::Unavailable);
  const Block &highIndexBlock =
      blockByName("custom:high_index_unregistered_for_mutation_test");
  assert(highIndexBlock.index() >= table.capacity());
  assert(table.supportOf(highIndexBlock) == BehaviourSupport::Unavailable);
  assert(!table.isSupported(highIndexBlock));
  assert(!table.entryFor(highIndexBlock).hasAnyCallback());
  table.markUnavailable(highIndexBlock); // safe no-op

  // Finalize freezes all mutations.
  table.finalize();
  assert(table.isFinalized());
  assertThrowsLogicError([&] { table.registerNoOverride(Blocks::AIR); });
  assertThrowsLogicError([&] {
    table.registerBlock(Blocks::AIR, partial,
                        BehaviourRegistrationMode::AllowOverride);
  });
  assertThrowsLogicError([&] { table.markUnavailable(Blocks::REDSTONE_WIRE); });
}

// 9. End-to-end mini-world integration:
//    CollectingNeighborUpdater + executeSetBlock + BlockBehaviourTable<MiniWorld>
struct MiniWorld {
  PosMap<BlockState> blocks{};
  CollectingNeighborUpdater updater{};
  BlockBehaviourTable<MiniWorld> behaviours{};
  std::vector<std::string> events{};

  BlockState getBlock(Pos pos) const {
    auto it = blocks.find(pos);
    return it == blocks.end() ? airState() : it->second;
  }

  bool hasNeighborSignal(Pos pos) const {
    for (Direction d : kNeighborUpdateOrder) {
      const Pos nPos = pos.relative(d);
      const BlockState nState = getBlock(nPos);
      if (behaviours.getSignal(*this, nPos, nState, d,
                               UnavailableBehaviourPolicy::Ignore) > 0) {
        return true;
      }
    }
    return false;
  }

  bool setBlock(Pos pos, const BlockState &state,
                int flags = BlockUpdateFlags::kAll, int limit = 512);
};

struct MiniNeighborHooks {
  MiniWorld &world;

  void executeSimpleNeighbor(Pos pos, const BlockRef &source) {
    const BlockState state = world.getBlock(pos);
    world.events.push_back("neighbor:" + std::string(state.shortName()) +
                           "<-" + std::string(source.block()->shortName()));
    if (!state.isAir()) {
      world.behaviours.neighborChanged(world, pos, state, source, false);
    }
  }

  void executeFullNeighbor(Pos pos, const BlockState &capturedState,
                           const BlockRef &source, bool movedByPiston) {
    if (!capturedState.isAir()) {
      world.behaviours.neighborChanged(world, pos, capturedState, source,
                                       movedByPiston);
    }
  }

  void executeShapeUpdate(Pos pos, Direction direction, Pos neighborPos,
                          const BlockState &neighborState, int flags,
                          int limit) {
    const BlockState current = world.getBlock(pos);
    const BlockState next = world.behaviours.updateShape(
        world, pos, current, direction, neighborPos, neighborState);
    struct MiniUpdateOrDestroy {
      MiniWorld &w;
      BlockState getBlock(Pos p) const { return w.getBlock(p); }
      void destroyBlockFromShape(Pos p, const BlockState &, int f, int l) {
        w.setBlock(p, airState(), f, l);
      }
      bool setBlock(Pos p, const BlockState &s, int f, int l) {
        return w.setBlock(p, s, f, l);
      }
    };
    MiniUpdateOrDestroy hooks{world};
    executeUpdateOrDestroy(hooks, pos, current, next, flags, limit);
  }

  void onUpdateLimitExceeded(Pos) {}
};
static_assert(NeighborUpdateHooks<MiniNeighborHooks>);

struct MiniMutationHooks {
  MiniWorld &world;

  std::optional<BlockState> writeBlockState(Pos pos, const BlockState &state) {
    const BlockState old = world.getBlock(pos);
    if (old == state) {
      return std::nullopt;
    }
    if (state.isAir()) {
      world.blocks.erase(pos);
    } else {
      world.blocks[pos] = state;
    }
    return old;
  }

  BlockState getBlock(Pos pos) const { return world.getBlock(pos); }

  void onBlockReplaced(Pos pos, const BlockState &oldState,
                       const BlockState &state, int) {
    world.events.push_back("replaced:" + std::string(oldState.shortName()) +
                           "->" + std::string(state.shortName()) + "@" +
                           std::to_string(pos.x));
  }

  void affectNeighborsAfterRemoval(Pos pos, const BlockState &oldState,
                                   bool movedByPiston) {
    world.behaviours.affectNeighborsAfterRemoval(world, pos, oldState,
                                                 movedByPiston);
  }

  void onBlockWriteCommitted(Pos, const BlockState &, const BlockState &, int) {
  }

  void onPlace(Pos pos, const BlockState &state, const BlockState &oldState,
               bool movedByPiston) {
    world.events.push_back("onPlace:" + std::string(state.shortName()) + "@" +
                           std::to_string(pos.x));
    world.behaviours.onPlace(world, pos, state, oldState, movedByPiston);
  }

  void onPostPlace(Pos, const BlockState &, const BlockState &, int) {}

  void notifyBlockChanged(Pos pos, const BlockState &state, int) {
    world.events.push_back("notify:" + std::string(state.shortName()) + "@" +
                           std::to_string(pos.x));
  }

  void updateNeighborsAt(Pos pos, const Block &block) {
    MiniNeighborHooks nh{world};
    world.updater.multiNeighborUpdate(nh, pos, block);
  }

  void updateNeighbourForOutputSignal(Pos, const Block &) {}

  void updateIndirectNeighbourShapes(Pos pos, const BlockState &state,
                                     int flags, int limit) {
    if (!state.isAir()) {
      world.behaviours.updateIndirectNeighbourShapes(world, pos, state, flags,
                                                     limit);
    }
  }

  void updateNeighbourShapes(Pos pos, const BlockState &state, int flags,
                             int limit) {
    MiniNeighborHooks nh{world};
    world.updater.updateNeighboursShape(nh, pos, state, flags, limit);
  }
};
static_assert(BlockMutationHooks<MiniMutationHooks>);

bool MiniWorld::setBlock(Pos pos, const BlockState &state, int flags,
                         int limit) {
  MiniMutationHooks hooks{*this};
  return executeSetBlock(hooks, pos, state, flags, limit);
}

void toyRedstoneBlockOnPlace(MiniWorld &w, Pos pos, const BlockState &,
                             const BlockState &, bool) {
  MiniNeighborHooks nh{w};
  w.updater.multiNeighborUpdate(nh, pos, Blocks::REDSTONE_BLOCK);
}

void toyRedstoneBlockAffectRemoval(MiniWorld &w, Pos pos, const BlockState &,
                                   bool) {
  MiniNeighborHooks nh{w};
  w.updater.multiNeighborUpdate(nh, pos, Blocks::REDSTONE_BLOCK);
}

bool toyRedstoneBlockIsSignalSource(const MiniWorld &, const BlockState &) {
  return true;
}

int toyRedstoneBlockGetSignal(const MiniWorld &, Pos, const BlockState &,
                              Direction) {
  return 15;
}

void toyLampSync(MiniWorld &w, Pos pos, const BlockState &state) {
  const bool shouldBeLit = w.hasNeighborSignal(pos);
  if (litOf(state) != shouldBeLit) {
    w.events.push_back(std::string("lampToggle:") +
                       (shouldBeLit ? "on" : "off"));
    w.setBlock(pos, state.with("lit", shouldBeLit ? "true" : "false"),
               BlockUpdateFlags::kClients);
  }
}

void toyLampOnPlace(MiniWorld &w, Pos pos, const BlockState &state,
                    const BlockState &, bool) {
  toyLampSync(w, pos, state);
}

void toyLampNeighborChanged(MiniWorld &w, Pos pos, const BlockState &state,
                            const BlockRef &, bool) {
  toyLampSync(w, pos, state);
}

void testMiniWorldRedstoneIntegration() {
  MiniWorld world;
  world.behaviours.registerNoOverride(Blocks::AIR);
  world.behaviours.registerNoOverride(Blocks::STONE);

  BlockSimulationBehaviours<MiniWorld> rb{};
  rb.onPlace = &toyRedstoneBlockOnPlace;
  rb.affectNeighborsAfterRemoval = &toyRedstoneBlockAffectRemoval;
  rb.isSignalSource = &toyRedstoneBlockIsSignalSource;
  rb.getSignal = &toyRedstoneBlockGetSignal;
  world.behaviours.registerBlock(Blocks::REDSTONE_BLOCK, rb);

  BlockSimulationBehaviours<MiniWorld> lamp{};
  lamp.onPlace = &toyLampOnPlace;
  lamp.neighborChanged = &toyLampNeighborChanged;
  world.behaviours.registerBlock(Blocks::REDSTONE_LAMP, lamp);
  world.behaviours.finalize();

  const Pos lampPos{0, 64, 0};
  const Pos powerPos{1, 64, 0}; // East of lamp

  assert(world.setBlock(lampPos, Blocks::REDSTONE_LAMP.defaultState()));
  assert(!litOf(world.getBlock(lampPos)));

  world.events.clear();
  assert(world.setBlock(powerPos, Blocks::REDSTONE_BLOCK.defaultState()));
  assert(litOf(world.getBlock(lampPos)));

  // Verify key ordered milestones:
  // 1) redstone_block replaced & onPlace
  // 2) multiNeighborUpdate reaches West (lampPos) and toggles lamp on
  // 3) lamp notifies clients
  // 4) redstone_block notifies clients & updates neighbors after onPlace
  assert(world.events.size() >= 7);
  assert(world.events[0] == "replaced:air->redstone_block@1");
  assert(world.events[1] == "onPlace:redstone_block@1");
  assert(world.events[2] == "neighbor:redstone_lamp<-redstone_block");
  assert(world.events[3] == "lampToggle:on");
  assert(world.events[4] == "replaced:redstone_lamp->redstone_lamp@0");
  assert(world.events[5] == "onPlace:redstone_lamp@0");
  assert(world.events[6] == "notify:redstone_lamp@0");

  // Break the redstone block -> lamp turns off via neighbor update.
  world.events.clear();
  assert(world.setBlock(powerPos, airState()));
  assert(!litOf(world.getBlock(lampPos)));
  assert(world.events.size() >= 3);
  assert(world.events[0] == "replaced:redstone_block->air@1");
  assert(world.events[1] == "neighbor:redstone_lamp<-redstone_block");
  assert(world.events[2] == "lampToggle:off");
}

void testReviewRegressionCases() {
  const Pos p{7, 64, -3};

  // 1) Deleted mutable-ref overload compiles cleanly inside executeSetBlock.
  {
    DeletedMutableOverloadMutationHooks probe{};
    assert(!executeSetBlock(probe, p, Blocks::STONE.defaultState()));
  }

  // 2) rejectWrite = true returns false with zero follow-up hooks.
  {
    TraceMutationHooks hooks{};
    hooks.rejectWrite = true;
    assert(!executeSetBlock(hooks, p, Blocks::STONE.defaultState()));
    assert(hooks.trace.size() == 1);
    assert(hooks.trace[0].step == "writeBlockState");
  }

  // 3) First re-read changing to same block with different property continues
  //    to onBlockWriteCommitted / onPlace / onPostPlace, returns true, and
  //    skips final notifications because exact state != target.
  {
    TraceMutationHooks hooks{};
    const BlockState lampOff = Blocks::REDSTONE_LAMP.defaultState();
    const BlockState lampOn = lampOff.with("lit", "true");
    hooks.cells[p] = Blocks::STONE.defaultState();
    hooks.overwriteInRemoval = lampOn;
    assert(executeSetBlock(hooks, p, lampOff, BlockUpdateFlags::kAll, 16));
    assert(hooks.getBlock(p) == lampOn);
    bool sawCommit = false;
    bool sawOnPlace = false;
    bool sawPostPlace = false;
    bool sawNotify = false;
    for (const auto &s : hooks.trace) {
      if (s.step == "onBlockWriteCommitted")
        sawCommit = true;
      if (s.step == "onPlace")
        sawOnPlace = true;
      if (s.step == "onPostPlace")
        sawPostPlace = true;
      if (s.step == "notifyBlockChanged" || s.step == "updateNeighborsAt")
        sawNotify = true;
    }
    assert(sawCommit && sawOnPlace && sawPostPlace && !sawNotify);
  }

  // 4) Non-air replacement with flags & (1 | 64) == 0 skips removal callback.
  {
    TraceMutationHooks hooks{};
    hooks.cells[p] = Blocks::STONE.defaultState();
    assert(executeSetBlock(hooks, p, Blocks::DIRT.defaultState(),
                           BlockUpdateFlags::kClients, 16));
    for (const auto &s : hooks.trace) {
      assert(s.step != "affectNeighborsAfterRemoval");
    }
  }

  // 5) kSkipOnPlace skips onPlace while still invoking onPostPlace.
  {
    TraceMutationHooks hooks{};
    hooks.cells[p] = Blocks::STONE.defaultState();
    assert(executeSetBlock(
        hooks, p, Blocks::DIRT.defaultState(),
        BlockUpdateFlags::kAll | BlockUpdateFlags::kSkipOnPlace, 16));
    bool sawOnPlace = false;
    bool sawPostPlace = false;
    for (const auto &s : hooks.trace) {
      if (s.step == "onPlace")
        sawOnPlace = true;
      if (s.step == "onPostPlace")
        sawPostPlace = true;
    }
    assert(!sawOnPlace && sawPostPlace);
  }

  // 6) BlockBehaviourTable support normalization and finalized assignment guard.
  {
    struct EmptyWorld {};
    BlockBehaviourTable<EmptyWorld> table;
    BlockSimulationBehaviours<EmptyWorld> emptyMarkedImpl{};
    emptyMarkedImpl.support = BehaviourSupport::Implemented;
    table.registerBlock(Blocks::STONE, emptyMarkedImpl);
    assert(table.supportOf(Blocks::STONE) == BehaviourSupport::NoOverride);

    BlockSimulationBehaviours<EmptyWorld> cbMarkedNoOverride{};
    cbMarkedNoOverride.support = BehaviourSupport::NoOverride;
    cbMarkedNoOverride.isSignalSource = [](const EmptyWorld &,
                                           const BlockState &) { return true; };
    table.registerBlock(Blocks::REDSTONE_BLOCK, cbMarkedNoOverride);
    assert(table.supportOf(Blocks::REDSTONE_BLOCK) ==
           BehaviourSupport::Implemented);

    table.finalize();
    // Assigning to an unfinalized target succeeds and copies finalized state.
    BlockBehaviourTable<EmptyWorld> copyTarget;
    copyTarget = table;
    assert(copyTarget.isFinalized());
    assert(copyTarget.supportOf(Blocks::REDSTONE_BLOCK) ==
           BehaviourSupport::Implemented);

    // Overwriting an already-finalized table throws std::logic_error.
    BlockBehaviourTable<EmptyWorld> fresh;
    bool threwCopyAssign = false;
    try {
      copyTarget = fresh;
    } catch (const std::logic_error &) {
      threwCopyAssign = true;
    }
    assert(threwCopyAssign);

    bool threwMoveAssign = false;
    try {
      copyTarget = std::move(fresh);
    } catch (const std::logic_error &) {
      threwMoveAssign = true;
    }
    assert(threwMoveAssign);
  }
}

} // namespace

int main() {
  testOrderedSetBlockTraceWithAnalogOutput();
  testSameStateRailFlagsAndEdgeCases();
  testReReadGuards();
  testExecuteUpdateOrDestroy();
  testBlockBehaviourTableTriState();
  testMiniWorldRedstoneIntegration();
  testReviewRegressionCases();
  std::cout << "standalone_block_mutation_test: all assertions passed\n";
  return 0;
}
