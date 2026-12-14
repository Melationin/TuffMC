#include "tuff/core/allocator.hpp"
#include "tuff/core/pos.hpp"
#include "tuff/simulation/block_event.hpp"
#include "tuff/simulation/block_event_queue.hpp"
#include "tuff/simulation/scheduled_tick.hpp"
#include "tuff/simulation/tick_queue.hpp"
#include "tuff/world/block/block.hpp"

#include <algorithm>
#include <array>
#include <cassert>
#include <cstdint>
#include <iostream>
#include <limits>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace tuff {
class Fluid;
}

using namespace tuff;

namespace {

constexpr Pos minimum{-33554432, -2048, -33554432};
constexpr Pos maximum{33554431, 2047, 33554431};
static_assert(unpackTickPos(packTickPos(minimum)) == minimum);
static_assert(unpackTickPos(packTickPos(maximum)) == maximum);

void testValueTypesAndPosHelpers() {
  assert(opposite(Direction::Down) == Direction::Up);
  assert(opposite(Direction::Up) == Direction::Down);
  assert(opposite(Direction::North) == Direction::South);
  assert(opposite(Direction::South) == Direction::North);
  assert(opposite(Direction::West) == Direction::East);
  assert(opposite(Direction::East) == Direction::West);
  assert(directionFromString("east") == Direction::East);
  assert(directionName(Direction::North) == "north");

  const Pos origin{10, 64, -5};
  assert(origin.relative(Direction::East) == (Pos{11, 64, -5}));
  assert(origin.offset(-2, 3, 5) == (Pos{8, 67, 0}));

  const Pos negPos{-1024, -64, -33};
  assert(unpackTickPos(packTickPos(negPos)) == negPos);
  const Pos maxPos{1023, 319, 1023};
  assert(unpackTickPos(packTickPos(maxPos)) == maxPos);

  assert(nextSubTick(std::numeric_limits<std::int64_t>::max()) ==
         std::numeric_limits<std::int64_t>::min());

  ScheduledTick a{origin, Blocks::STONE, 10, 0, 1};
  ScheduledTick b{origin, Blocks::STONE, 10, -1, 2};
  assert(ScheduledTickDrainOrder{}(a, b));
  assert(ScheduledTickIntraOrder{}(a, b));
}

void testTickQueueMergeOrderAnd64BitSubTick() {
  BlockTickQueue queue;
  const std::uint64_t c0 = packChunkKey(0, 0);
  const std::uint64_t c1 = packChunkKey(1, 0);
  const std::uint64_t c2 = packChunkKey(-1, -1);
  queue.addContainer(c0);
  queue.addContainer(c1);
  queue.addContainer(c2);

  constexpr std::int64_t kI32Max = std::numeric_limits<std::int32_t>::max();
  // Cross-chunk merge with same trigger=100, priority ties, and 64-bit order crossing INT32_MAX
  assert(queue.schedule(c0,
                        ScheduledTick{{1, 64, 1}, Blocks::REPEATER, 100, 0,
                                      kI32Max + 2},
                        &Blocks::REPEATER));
  assert(queue.schedule(c1,
                        ScheduledTick{{17, 64, 1}, Blocks::COMPARATOR, 100, 0,
                                      kI32Max - 1},
                        &Blocks::COMPARATOR));
  assert(queue.schedule(c2,
                        ScheduledTick{{-1, 64, -1}, Blocks::OBSERVER, 100, -2,
                                      kI32Max + 10},
                        &Blocks::OBSERVER));
  assert(queue.schedule(c0,
                        ScheduledTick{{2, 64, 2}, Blocks::PISTON, 100, 0,
                                      kI32Max + 1},
                        &Blocks::PISTON));
  // Future tick should not run at gameTime=100
  assert(queue.schedule(c1,
                        ScheduledTick{{18, 64, 2}, Blocks::TORCH, 105, -3, 1},
                        &Blocks::TORCH));

  std::vector<std::pair<Pos, const Block *>> ran;
  queue.tick(
      100, 65536, [](Pos) { return TickReadyStatus::Ready; },
      [&](Pos pos, const Block *b) { ran.emplace_back(pos, b); });

  assert(ran.size() == 4);
  assert(ran[0].first == (Pos{-1, 64, -1}) && ran[0].second == &Blocks::OBSERVER);
  assert(ran[1].first == (Pos{17, 64, 1}) && ran[1].second == &Blocks::COMPARATOR);
  assert(ran[2].first == (Pos{2, 64, 2}) && ran[2].second == &Blocks::PISTON);
  assert(ran[3].first == (Pos{1, 64, 1}) && ran[3].second == &Blocks::REPEATER);
  assert(queue.count() == 1);

  ran.clear();
  queue.tick(
      105, 65536, [](Pos) { return TickReadyStatus::Ready; },
      [&](Pos pos, const Block *b) { ran.emplace_back(pos, b); });
  assert(ran.size() == 1);
  assert(ran[0].first == (Pos{18, 64, 2}) && ran[0].second == &Blocks::TORCH);
  assert(queue.count() == 0);
}

void testTickQueueBudgetRescheduleAndDedupVsRestore() {
  BlockTickQueue queue;
  const std::uint64_t c0 = packChunkKey(0, 0);
  const std::uint64_t c1 = packChunkKey(1, 0);
  queue.addContainer(c0);
  queue.addContainer(c1);

  const Pos p0{1, 10, 1};
  assert(queue.schedule(c0, ScheduledTick{p0, Blocks::REPEATER, 10, 0, 1},
                        &Blocks::REPEATER));
  // Regular schedule deduplicates by (pos, target)
  assert(!queue.schedule(c0, ScheduledTick{p0, Blocks::REPEATER, 11, -1, 2},
                         &Blocks::REPEATER));
  // Restore (scheduleUnchecked) preserves duplicates while keeping key reserved
  assert(queue.restore(c0, ScheduledTick{p0, Blocks::REPEATER, 10, 0, 3},
                       &Blocks::REPEATER));
  assert(!queue.schedule(c0, ScheduledTick{p0, Blocks::REPEATER, 10, 0, 4},
                         &Blocks::REPEATER));
  assert(queue.schedule(c1, ScheduledTick{{16, 10, 1}, Blocks::OBSERVER, 10, 0, 2},
                        &Blocks::OBSERVER));

  // Budget=2 drains 2 out of 3 due ticks; leftover chunk stays scheduled for next tick
  std::vector<std::pair<Pos, const Block *>> ran;
  queue.tick(
      10, 2, [](Pos) { return TickReadyStatus::Ready; },
      [&](Pos pos, const Block *b) { ran.emplace_back(pos, b); });
  assert(ran.size() == 2);
  assert(ran[0].first == p0);
  assert(ran[1].first == (Pos{16, 10, 1}));
  assert(queue.count() == 1);
  assert(queue.has(c0, p0, &Blocks::REPEATER));
  assert(!queue.schedule(c0, {p0, Blocks::REPEATER, 10, 0, 4},
                         &Blocks::REPEATER));

  ran.clear();
  queue.tick(
      10, 65536, [](Pos) { return TickReadyStatus::Ready; },
      [&](Pos pos, const Block *b) { ran.emplace_back(pos, b); });
  assert(ran.size() == 1);
  assert(ran[0].first == p0);
  assert(queue.count() == 0);
  assert(!queue.has(c0, p0, &Blocks::REPEATER));
}

void testTickQueueReentrantAndWillTickThisTick() {
  BlockTickQueue queue;
  const std::uint64_t c0 = packChunkKey(0, 0);
  queue.addContainer(c0);

  const Pos p1{1, 64, 1};
  const Pos p2{2, 64, 1};
  const Pos p3{3, 64, 1};
  assert(queue.schedule(c0, ScheduledTick{p1, Blocks::REPEATER, 20, 0, 1},
                        &Blocks::REPEATER));
  assert(queue.schedule(c0, ScheduledTick{p2, Blocks::COMPARATOR, 20, 0, 2},
                        &Blocks::COMPARATOR));

  bool sawP2Pending = false;
  bool sawP1AlreadyPopped = false;
  bool sawP3Deferred = false;
  std::vector<Pos> ran;

  queue.tick(
      20, 65536, [](Pos) { return TickReadyStatus::Ready; },
      [&](Pos pos, const Block *) {
        ran.push_back(pos);
        if (pos == p1) {
          sawP1AlreadyPopped = !queue.willTickThisTick(p1, &Blocks::REPEATER);
          sawP2Pending = queue.willTickThisTick(p2, &Blocks::COMPARATOR);
          // Re-entrant same-tick schedule must NOT execute in the same tick
          assert(queue.schedule(
              c0, ScheduledTick{p3, Blocks::OBSERVER, 20, -3, 3},
              &Blocks::OBSERVER));
          sawP3Deferred = !queue.willTickThisTick(p3, &Blocks::OBSERVER);
        }
      });

  assert(sawP1AlreadyPopped);
  assert(sawP2Pending);
  assert(sawP3Deferred);
  assert(ran.size() == 2);
  assert(ran[0] == p1 && ran[1] == p2);
  assert(queue.count() == 1);

  ran.clear();
  queue.tick(
      20, 65536, [](Pos) { return TickReadyStatus::Ready; },
      [&](Pos pos, const Block *) { ran.push_back(pos); });
  assert(ran.size() == 1 && ran[0] == p3);
}

void testTickQueueThreeStateReadiness() {
  BlockTickQueue queue;
  const std::uint64_t cNotLoaded = packChunkKey(0, 0);
  const std::uint64_t cDeferred = packChunkKey(1, 0);
  const std::uint64_t cReady = packChunkKey(2, 0);
  queue.addContainer(cNotLoaded);
  queue.addContainer(cDeferred);
  queue.addContainer(cReady);

  assert(queue.schedule(
      cNotLoaded, ScheduledTick{{1, 64, 1}, Blocks::STONE, 10, 0, 1},
      &Blocks::STONE));
  assert(queue.schedule(
      cDeferred, ScheduledTick{{17, 64, 1}, Blocks::SAND, 10, 0, 2},
      &Blocks::SAND));
  assert(queue.schedule(
      cReady, ScheduledTick{{33, 64, 1}, Blocks::GRAVEL, 10, 0, 3},
      &Blocks::GRAVEL));

  // Set synthetic stale nextTick values (<= gameTime=10) to verify the exact
  // difference between NotLoaded (leaves nextTickForContainer untouched) and
  // Deferred (rewrites nextTickForContainer to head->trigger=10).
  queue.updateContainerScheduling(cNotLoaded, 3);
  queue.updateContainerScheduling(cDeferred, 4);

  std::vector<Pos> ran;
  queue.tick(
      10, 65536,
      [](Pos p) {
        const int cx = p.x >> 4;
        if (cx == 0)
          return TickReadyStatus::NotLoaded;
        if (cx == 1)
          return TickReadyStatus::Deferred;
        return TickReadyStatus::Ready;
      },
      [&](Pos p, const Block *) { ran.push_back(p); });

  assert(ran.size() == 1 && ran[0] == (Pos{33, 64, 1}));
  const auto *notLoadedNext = queue.nextTickForContainer.find(cNotLoaded);
  const auto *deferredNext = queue.nextTickForContainer.find(cDeferred);
  assert(notLoadedNext && *notLoadedNext == 3);
  assert(deferredNext && *deferredNext == 10);
  assert(queue.nextTickForContainer.find(cReady) == nullptr);

  ran.clear();
  queue.tick(
      10, 65536, [](Pos) { return TickReadyStatus::Ready; },
      [&](Pos p, const Block *) { ran.push_back(p); });
  assert(ran.size() == 2);
}

void testTickQueueLifecycleClearInBoxAndCompact() {
  BlockTickQueue queue;
  const std::uint64_t c0 = packChunkKey(0, 0);
  const std::uint64_t c1 = packChunkKey(1, 0);
  queue.addContainer(c0);
  queue.addContainer(c1);

  const Pos inside{2, 64, 2};
  const Pos outside{15, 64, 15};
  const Pos reservedPending{4, 64, 4};
  assert(queue.schedule(c0, ScheduledTick{inside, Blocks::REPEATER, 5, 0, 1},
                        &Blocks::REPEATER));
  assert(queue.schedule(c0, ScheduledTick{outside, Blocks::OBSERVER, 8, 0, 2},
                        &Blocks::OBSERVER));
  assert(queue.schedule(c1, ScheduledTick{{18, 64, 2}, Blocks::PISTON, 6, 0, 3},
                        &Blocks::PISTON));

  bool mutatedC0 = false;
  const std::size_t cleared = queue.clearInBox(
      Pos{5, 70, 5}, Pos{0, 60, 0},
      [&](int cx, int cz, auto &&reserve) {
        if (cx == 0 && cz == 0)
          reserve(reservedPending, &Blocks::TORCH);
      },
      [&](int cx, int cz) {
        if (cx == 0 && cz == 0)
          mutatedC0 = true;
      });

  assert(cleared == 1);
  assert(mutatedC0);
  assert(!queue.has(c0, inside, &Blocks::REPEATER));
  assert(queue.has(c0, outside, &Blocks::OBSERVER));
  assert(queue.has(c0, reservedPending, &Blocks::TORCH));
  assert(!queue.schedule(
      c0, ScheduledTick{reservedPending, Blocks::TORCH, 9, 0, 4},
      &Blocks::TORCH));
  const auto *nextC0 = queue.nextTickForContainer.find(c0);
  assert(nextC0 && *nextC0 == 8);

  // Also test removeContainer cleans up collected toRunThisTick entries
  queue.collectTicks(10, 65536, [](Pos) { return TickReadyStatus::Ready; });
  assert(queue.willTickThisTick(outside, &Blocks::OBSERVER));
  assert(queue.willTickThisTick({18, 64, 2}, &Blocks::PISTON));
  queue.removeContainer(c0);
  assert(!queue.hasContainer(c0));
  assert(!queue.willTickThisTick(outside, &Blocks::OBSERVER));
  assert(queue.willTickThisTick({18, 64, 2}, &Blocks::PISTON));
  queue.cleanupAfterTick();

  // Compact after high-water mark
  for (int i = 0; i < 200; ++i) {
    assert(queue.schedule(
        c1, ScheduledTick{{16 + (i % 16), i / 16, 1}, Blocks::STONE, 20, 0, i},
        &Blocks::STONE));
  }
  queue.tick(
      20, 65536, [](Pos) { return TickReadyStatus::Ready; },
      [](Pos, const Block *) {});
  assert(queue.count() == 0);
  queue.compactContainers();
  assert(queue.schedule(c1, ScheduledTick{{17, 0, 1}, Blocks::STONE, 21, 0, 1},
                        &Blocks::STONE));
}

void testBlockEventQueueSemantics() {
  BlockEventQueue q;
  const BlockEvent ev1{{1, 64, 1}, Blocks::PISTON, 0, 2};
  const BlockEvent ev2{{17, 64, 1}, Blocks::NOTE_BLOCK, 1, 3};
  const BlockEvent ev3{{2, 64, 2}, Blocks::PISTON, 1, 4};

  assert(q.add(ev1));
  assert(!q.add(ev1)); // deduplicated
  assert(q.enqueue(ev2));
  assert(q.add(ev3));
  assert(q.size() == 3);

  std::vector<BlockEvent> dispatched;
  std::vector<BlockEvent> accepted;
  int ev1Count = 0;
  bool allowChunk1 = false;
  bool sawDeferredPendingInChunk1 = false;

  q.runEvents(
      [&](Pos pos) { return (pos.x >> 4) != 1 || allowChunk1; },
      [&](const BlockEvent &e) -> bool {
        dispatched.push_back(e);
        if (e == ev1) {
          ++ev1Count;
          if (ev1Count == 1) {
            // Re-enqueuing the same event inside dispatch runs in the SAME round
            assert(q.add(ev1));
            // Enqueuing a new event also runs in the same round
            assert(q.add(BlockEvent{{3, 64, 3}, Blocks::CHEST, 1, 1}));
          }
          return true;
        }
        if (e == ev3) {
          // ev2 was deferred into toReschedule_; hasPendingInChunk must see it!
          sawDeferredPendingInChunk1 =
              q.hasPendingInChunk(packChunkKey(1, 0));
          // Returning false must suppress accepted()
          return false;
        }
        return true;
      },
      [&](const BlockEvent &e) { accepted.push_back(e); });

  assert(sawDeferredPendingInChunk1);
  assert(dispatched.size() == 4);
  assert(dispatched[0] == ev1);
  assert(dispatched[1] == ev3);
  assert(dispatched[2] == ev1);
  assert(dispatched[3].pos == (Pos{3, 64, 3}));
  assert(accepted.size() == 3); // ev3 returned false -> not accepted
  assert(q.size() == 1);
  assert(q.snapshot().front() == ev2);

  // Next round with chunk 1 ready executes the deferred event
  allowChunk1 = true;
  dispatched.clear();
  accepted.clear();
  q.runEvents(
      [&](Pos pos) { return (pos.x >> 4) != 1 || allowChunk1; },
      [&](const BlockEvent &e) {
        dispatched.push_back(e);
        return true;
      },
      [&](const BlockEvent &e) { accepted.push_back(e); });
  assert(dispatched.size() == 1 && dispatched[0] == ev2);
  assert(accepted.size() == 1 && accepted[0] == ev2);
  assert(q.empty());

  // eraseInChunk & eraseInBox
  assert(q.add(ev1));
  assert(q.add(ev2));
  assert(q.add(ev3));
  assert(q.eraseInChunk(packChunkKey(1, 0)) == 1);
  assert(!q.hasPendingInChunk(packChunkKey(1, 0)));
  assert(q.size() == 2);
  assert(q.eraseInBox(Pos{2, 65, 2}, Pos{2, 63, 2}) == 1);
  assert(q.size() == 1 && q.snapshot().front() == ev1);
}

constexpr auto alwaysReady = [](Pos) { return true; };
constexpr auto unexpectedTick = [](Pos, const Block *) { assert(false); };
constexpr auto ignoreEvent = [](const BlockEvent &) {};

void scheduleStone(BlockTickQueue &queue, Pos pos, int order = 0) {
  const auto key = chunkKeyForPos(pos);
  queue.addContainer(key);
  assert(queue.schedule(key, {pos, Blocks::STONE, 1, 0, order}, &Blocks::STONE));
}

void testTickReadyRemovesCurrentContainer() {
  const Pos pos{1, 2, 3};
  const auto key = chunkKeyForPos(pos);
  for (auto status : {TickReadyStatus::Ready, TickReadyStatus::Deferred}) {
    BlockTickQueue q;
    scheduleStone(q, pos);
    q.tick(1, 1, [&](Pos p) {
      assert(p == pos);
      q.removeContainer(key);
      return status;
    }, unexpectedTick);
    assert(!q.hasContainer(key) && !q.nextTickForContainer.find(key));
  }

  BlockTickQueue q;
  scheduleStone(q, pos);
  q.tick(1, 1, [&](Pos) {
    q.removeContainer(key);
    scheduleStone(q, pos);
    return true;
  }, unexpectedTick);
  assert(q.count() == 1);
  q.tick(1, 1, [&](Pos p) {
    assert(q.clearInBox(p, p) == 1);
    return true;
  }, unexpectedTick);
  assert(q.count() == 0 && !q.nextTickForContainer.find(key));

  scheduleStone(q, pos);
  const Pos later{2, 2, 3};
  assert(q.schedule(key, {later, Blocks::STONE, 5, 0, 1}, &Blocks::STONE));
  q.tick(1, 1, [&](Pos p) {
    assert(q.clearInBox(p, p) == 1);
    return true;
  }, unexpectedTick);
  const auto *next = q.nextTickForContainer.find(key);
  assert(next && *next == 5);
  assert(q.has(key, later, &Blocks::STONE));
}

void testTickReadyRehashesContainerMap() {
  BlockTickQueue q;
  scheduleStone(q, {0, 0, 0});
  int ran = 0;
  q.tick(1, 2, [&](Pos) {
    for (int i = 1; i <= 4096; ++i)
      q.addContainer(packChunkKey(i, 0));
    return true;
  }, [&](Pos, const Block *) { ++ran; });
  assert(ran == 1 && q.count() == 0);

  // The second ready callback invalidates the first candidate.
  scheduleStone(q, {0, 0, 0});
  scheduleStone(q, {16, 0, 0});
  Pos first{};
  int checks = 0;
  q.tick(1, 2, [&](Pos p) {
    if (++checks == 1)
      first = p;
    else
      assert(q.clearInBox(first, first) == 1);
    return true;
  }, [&](Pos p, const Block *) {
    assert(p != first);
    ++ran;
  });
  assert(checks == 2 && ran == 2 && q.count() == 0);
}

void testTickExceptionWithLeftoverContainers() {
  BlockTickQueue q;
  for (int i = 0; i < 4; ++i)
    scheduleStone(q, {16 * i, 0, 0}, i);
  int checks = 0;
  try {
    q.collectTicks(1, 2, [&](Pos) {
      q.collectTicks(1, 1, alwaysReady);
      return true;
    });
    assert(false);
  } catch (const std::logic_error &) {
  }
  try {
    q.tick(1, 2, [&](Pos) {
      if (++checks == 2)
        throw std::runtime_error("ready");
      return true;
    }, unexpectedTick);
    assert(false);
  } catch (const std::runtime_error &) {
  }
  assert(q.count() == 4 && q.containersToTick.empty());
  try {
    q.tick(1, 2, alwaysReady, [&](Pos p, const Block *) {
      assert(p.x == 0);
      assert(q.willTickThisTick({16, 0, 0}, &Blocks::STONE));
      throw std::runtime_error("run");
    });
    assert(false);
  } catch (const std::runtime_error &) {
  }
  assert(q.containersToTick.empty());
  q.collectTicks(1, 2, alwaysReady);
  assert(q.containersToTick.empty());
  assert(q.willTickThisTick({32, 0, 0}, &Blocks::STONE));
  q.collectTicks(1, 2, alwaysReady);
  assert(q.count() == 1 && q.containersToTick.empty());
  std::vector<int> ran;
  q.tick(1, 3, alwaysReady, [&](Pos p, const Block *) {
    ran.push_back(p.x);
    try {
      q.tick(1, 3, alwaysReady, unexpectedTick);
      assert(false);
    } catch (const std::logic_error &) {
    }
  });
  assert((ran == std::vector<int>{16, 32, 48}));
  assert(q.count() == 0);
  try {
    ChunkTicksOf<Block>{}.poll();
    assert(false);
  } catch (const std::out_of_range &) {
  }
}

void testTickCompactDuringExecution() {
  BlockTickQueue q;
  for (int i = 0; i < 1500; ++i)
    scheduleStone(q, {0, i, 0}, i);
  int ran = 0;
  q.tick(1, 1500, alwaysReady, [&](Pos p, const Block *) {
    assert(p.y == ran);
    ++ran;
    if (p.y == 0) {
      const Pos last{0, 1499, 0};
      assert(q.willTickThisTick(last, &Blocks::STONE));
      assert(q.toRunThisTickSet.capacity() > 1024);
      q.compactContainers();
      assert(q.willTickThisTick(last, &Blocks::STONE));
    } else if (p.y == 1499) {
      q.compactContainers();
      assert(!q.toRunSetBuilt);
    }
  });
  q.compactContainers();
  assert(!q.toRunSetBuilt && ran == 1500);
}

void testFluidTickQueue() {
  // The scheduler treats Fluid as an opaque identity. No gameplay symbols
  // or World construction are needed for this specialization.
  TickQueueOf<Fluid> q;
  const Pos p{-1, 64, 0};
  const auto key = chunkKeyForPos(p);
  const ScheduledTick tick{p, BlockRef{}, 2, 0, 1};
  q.addContainer(key);
  assert(q.reserveKey(key, p, nullptr));
  assert(q.restore(key, tick, nullptr));
  assert(!q.schedule(key, tick, nullptr));
  int ran = 0;
  q.tick(2, 1, alwaysReady, [&](Pos pos, const Fluid *target) {
    assert(pos == p && target == nullptr);
    ++ran;
  });
  assert(ran == 1 && !q.has(key, p, nullptr));
}

void testEventDeferredThenDispatchThrows() {
  BlockEventQueue q;
  const BlockEvent deferred{{0, 0, 0}, Blocks::PISTON, 0, 1};
  const BlockEvent failing{{16, 0, 0}, Blocks::PISTON, 1, 1};
  const BlockEvent pending{{32, 0, 0}, Blocks::PISTON, 1, 2};
  assert(q.add(deferred) && q.add(failing) && q.add(pending));
  try {
    q.runEvents([](Pos p) { return p.x != 0; },
                [&](const BlockEvent &e) -> bool {
                  assert(e == failing);
                  throw std::runtime_error("dispatch");
                }, ignoreEvent);
    assert(false);
  } catch (const std::runtime_error &) {
  }
  assert((q.snapshot() == std::vector<BlockEvent>{pending, deferred}));
  assert(!q.add(deferred));
  int ran = 0;
  q.runEvents(alwaysReady, [&](const BlockEvent &) {
    ++ran;
    return true;
  }, ignoreEvent);
  assert(ran == 2 && q.empty());
}

void testEventNestedRunEvents() {
  BlockEventQueue q;
  assert(q.add({{0, 0, 0}, Blocks::PISTON, 0, 1}));
  assert(q.add({{1, 0, 0}, Blocks::PISTON, 1, 1}));
  int ran = 0;
  q.runEvents(alwaysReady, [&](const BlockEvent &) {
    try {
      q.runEvents(alwaysReady, [](const BlockEvent &) { return false; },
                  ignoreEvent);
      assert(false);
    } catch (const std::logic_error &) {
      ++ran;
    }
    return true;
  }, ignoreEvent);
  assert(ran == 2 && q.empty());
}

void testEventEraseDuringDispatch() {
  for (bool byBox : {false, true}) {
    BlockEventQueue q;
    const BlockEvent deferred{{1, 0, 0}, Blocks::PISTON, 0, 1};
    const BlockEvent current{{16, 0, 0}, Blocks::PISTON, 1, 1};
    const BlockEvent pending{{2, 0, 0}, Blocks::PISTON, 1, 2};
    assert(q.add(deferred) && q.add(current) && q.add(pending));
    const auto key = packChunkKey(0, 0);
    q.runEvents([](Pos p) { return p.x != 1; }, [&](const BlockEvent &e) {
      assert(e == current);
      assert(q.hasDeferredInChunk(key) && q.hasQueuedInChunk(key));
      const auto removed = byBox ? q.eraseInBox(pending.pos, deferred.pos)
                                 : q.eraseInChunk(key);
      assert(removed == 2 && !q.hasPendingInChunk(key));
      return true;
    }, ignoreEvent);
    assert(q.empty() && q.add(pending) && q.add(deferred));
  }
}

struct TinyGridWorld {
  std::array<BlockState, 8 * 4 * 8> grid{};
  BlockTickQueue ticks;
  BlockEventQueue events;
  std::int64_t time = 0;
  std::int64_t subTick = 0;
  std::vector<BlockEvent> acceptedEvents;

  TinyGridWorld() { ticks.addContainer(packChunkKey(0, 0)); }
  std::size_t idx(Pos p) const {
    return static_cast<std::size_t>((p.y * 8 + p.z) * 8 + p.x);
  }
  BlockState get(Pos p) const { return grid[idx(p)]; }
  void set(Pos p, BlockState s) { grid[idx(p)] = s; }
  void schedule(Pos p, const Block &b, int delay, int prio = 0) {
    subTick = nextSubTick(subTick);
    ticks.schedule(packChunkKey(p.x >> 4, p.z >> 4),
                   ScheduledTick{p, b, time + delay, prio, subTick}, &b);
  }
  void step() {
    ++time;
    ticks.tick(
        time, 65536, [](Pos) { return TickReadyStatus::Ready; },
        [&](Pos pos, const Block *expected) {
          if (get(pos).blockOrNull() != expected)
            return;
          if (expected == &Blocks::REPEATER) {
            set(pos, Blocks::REPEATER.defaultState().with("powered", "true"));
            events.add(BlockEvent{{pos.x + 1, pos.y, pos.z},
                                  Blocks::PISTON, 0, 1});
          } else if (expected == &Blocks::REDSTONE_LAMP) {
            set(pos, Blocks::REDSTONE_LAMP.defaultState().with("lit", "true"));
          }
        });
    events.runEvents(
        [](Pos) { return true; },
        [&](const BlockEvent &e) {
          if (get(e.pos).blockOrNull() != e.block.block())
            return false;
          set(e.pos, Blocks::PISTON.defaultState().with("extended", "true"));
          schedule({e.pos.x + 1, e.pos.y, e.pos.z}, Blocks::REDSTONE_LAMP, 1);
          return true;
        },
        [&](const BlockEvent &e) { acceptedEvents.push_back(e); });
  }
};

void testTinyGridWorldEndToEnd() {
  TinyGridWorld w;
  const Pos repeaterPos{1, 1, 1};
  const Pos pistonPos{2, 1, 1};
  const Pos lampPos{3, 1, 1};
  w.set(repeaterPos, Blocks::REPEATER.defaultState());
  w.set(pistonPos, Blocks::PISTON.defaultState());
  w.set(lampPos, Blocks::REDSTONE_LAMP.defaultState());

  w.schedule(repeaterPos, Blocks::REPEATER, 1);
  w.step();
  assert(w.get(repeaterPos).getView("powered") == "true");
  assert(w.get(pistonPos).getView("extended") == "true");
  assert(w.get(lampPos).getView("lit") == "false");
  assert(w.acceptedEvents.size() == 1);

  w.step();
  assert(w.get(lampPos).getView("lit") == "true");
}

} // namespace

int main() {
  testValueTypesAndPosHelpers();
  testTickQueueMergeOrderAnd64BitSubTick();
  testTickQueueBudgetRescheduleAndDedupVsRestore();
  testTickQueueReentrantAndWillTickThisTick();
  testTickQueueThreeStateReadiness();
  testTickQueueLifecycleClearInBoxAndCompact();
  testTickReadyRemovesCurrentContainer();
  testTickReadyRehashesContainerMap();
  testTickExceptionWithLeftoverContainers();
  testTickCompactDuringExecution();
  testFluidTickQueue();
  testBlockEventQueueSemantics();
  testEventDeferredThenDispatchThrows();
  testEventNestedRunEvents();
  testEventEraseDuringDispatch();
  testTinyGridWorldEndToEnd();

  std::cout << "standalone_scheduling_test passed\n";
  return 0;
}
