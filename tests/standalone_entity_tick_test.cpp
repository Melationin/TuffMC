#include "tuff/core/allocator.hpp"
#include "tuff/simulation/entity_tick_list.hpp"
#include "tuff/simulation/entity_tick_pass.hpp"

#include <cassert>
#include <cmath>
#include <cstdint>
#include <functional>
#include <iostream>
#include <set>
#include <stdexcept>
#include <string>
#include <type_traits>
#include <utility>
#include <vector>

using namespace tuff;

namespace {

struct FakeEntity {
  int id = 0;
  std::string name;
  double x = 0.0;
  double y = 64.0;
  double z = 0.0;
  bool removed = false;
  bool player = false;
  bool despawnCandidate = false;
  bool hasLoadedXzChunk = true;
  bool positionReady = true;
  bool vehicleTracksSelf = true;
  FakeEntity *vehicle = nullptr;
  std::vector<FakeEntity *> passengers{};
  int tickCount = 0;
  int rideTickCount = 0;
  int stopRidingCalls = 0;
  std::function<void(FakeEntity &)> onDespawn{};
  std::function<void(FakeEntity &)> onTick{};
  std::function<void(FakeEntity &)> onRideTick{};
};

struct CustomEntityNoIdField {
  int handle = 0;
};

struct PreTickToken {
  int entityId = 0;
  double y = 0.0;
};

struct RecordingTickHooks {
  bool worldFrozen = false;
  bool throwInTick = false;
  int throwOnEntityId = -1;
  std::vector<std::string> trace{};
  bool recordDetailedTrace = false;
  std::set<std::pair<int, int>> loadedChunks{};

  void record(const std::string &step, const FakeEntity &e) {
    if (recordDetailedTrace)
      trace.push_back(step + ":" + e.name);
  }

  void onPassBegin() { trace.push_back("onPassBegin"); }
  void onPassEnd() noexcept { trace.push_back("onPassEnd"); }
  void onPassSweep() { trace.push_back("onPassSweep"); }

  bool isRemoved(const FakeEntity &e) {
    record("isRemoved", e);
    return e.removed;
  }

  bool isFrozen(const FakeEntity &e) {
    record("isFrozen", e);
    if (!worldFrozen || e.player)
      return false;
    for (const FakeEntity *p : e.passengers) {
      if (p && p->player)
        return false;
    }
    return true;
  }

  bool canCheckDespawn(const FakeEntity &e) {
    record("canCheckDespawn", e);
    return e.player || e.positionReady;
  }

  void checkDespawn(FakeEntity &e) {
    record("checkDespawn", e);
    if (e.onDespawn)
      e.onDespawn(e);
    else if (e.despawnCandidate)
      e.removed = true;
  }

  bool canTickEntity(const FakeEntity &e) {
    record("canTickEntity", e);
    if (e.player)
      return true;
    const int cx = static_cast<int>(std::floor(e.x)) >> 4;
    const int cz = static_cast<int>(std::floor(e.z)) >> 4;
    if (!loadedChunks.empty() && !loadedChunks.contains({cx, cz}))
      return false;
    return e.hasLoadedXzChunk && e.positionReady;
  }

  bool shouldSkipBecauseRiding(FakeEntity &e) {
    record("shouldSkipBecauseRiding", e);
    if (e.vehicle != nullptr) {
      if (!e.vehicle->removed && e.vehicleTracksSelf)
        return true;
      e.vehicle = nullptr;
      ++e.stopRidingCalls;
    }
    return false;
  }

  PreTickToken capturePreTickState(const FakeEntity &e) {
    record("capturePreTickState", e);
    return PreTickToken{e.id, e.y};
  }

  void prepareTick(FakeEntity &e) {
    record("prepareTick", e);
    ++e.tickCount;
  }

  void tickEntity(FakeEntity &e) {
    record("tickEntity", e);
    if (throwInTick && (throwOnEntityId < 0 || throwOnEntityId == e.id))
      throw std::runtime_error("boom in tickEntity");
    if (e.onTick)
      e.onTick(e);
  }

  void syncEntityData(FakeEntity &e) { record("syncEntityData", e); }

  void afterRootTick(FakeEntity &e, const PreTickToken &token) {
    assert(token.entityId == e.id);
    record("afterRootTick", e);
  }

  int entityId(const FakeEntity &e) { return e.id; }

  bool isExemptFromTickListGate(const FakeEntity &e) {
    record("isExemptFromTickListGate", e);
    return e.player;
  }

  bool isRidingVehicle(const FakeEntity &passenger, const FakeEntity &vehicle) {
    record("isRidingVehicle", passenger);
    return passenger.vehicle == &vehicle;
  }

  void stopRiding(FakeEntity &e) {
    record("stopRiding", e);
    e.vehicle = nullptr;
    ++e.stopRidingCalls;
  }

  void rideTickEntity(FakeEntity &e) {
    record("rideTickEntity", e);
    ++e.rideTickCount;
    if (e.onRideTick)
      e.onRideTick(e);
  }

  void afterPassengerTick(FakeEntity &e, const PreTickToken &token) {
    assert(token.entityId == e.id);
    record("afterPassengerTick", e);
  }

  template <class Visitor>
  void forEachPassenger(FakeEntity &e, Visitor &&visitor) {
    record("forEachPassenger", e);
    const auto snapshot = e.passengers;
    for (FakeEntity *p : snapshot) {
      if (p)
        visitor(*p);
    }
  }
};

// Concept positive & negative probes.
static_assert(!std::is_copy_constructible_v<EntityTickListOf<FakeEntity>>);
static_assert(!std::is_copy_assignable_v<EntityTickListOf<FakeEntity>>);
static_assert(!std::is_move_constructible_v<EntityTickListOf<FakeEntity>>);
static_assert(!std::is_move_assignable_v<EntityTickListOf<FakeEntity>>);

static_assert(EntityTickPassHooks<RecordingTickHooks, FakeEntity>);

// Probe with deleted mutable overloads for every read-only/const parameter:
// passes ONLY if EntityTickPassHooks supplies exact const lvalue categories.
struct ConstStrictHooks {
  void onPassBegin() {}
  void onPassEnd() noexcept {}
  void onPassSweep() {}

  bool isRemoved(const FakeEntity &) const { return false; }
  bool isRemoved(FakeEntity &) = delete;

  bool isFrozen(const FakeEntity &) const { return false; }
  bool isFrozen(FakeEntity &) = delete;

  bool canCheckDespawn(const FakeEntity &) const { return true; }
  bool canCheckDespawn(FakeEntity &) = delete;

  void checkDespawn(FakeEntity &) {}

  bool canTickEntity(const FakeEntity &) const { return true; }
  bool canTickEntity(FakeEntity &) = delete;

  bool shouldSkipBecauseRiding(FakeEntity &) { return false; }

  PreTickToken capturePreTickState(const FakeEntity &) const { return {}; }
  PreTickToken capturePreTickState(FakeEntity &) = delete;

  void prepareTick(FakeEntity &) {}
  void tickEntity(FakeEntity &) {}
  void syncEntityData(FakeEntity &) {}

  void afterRootTick(FakeEntity &, const PreTickToken &) {}
  void afterRootTick(FakeEntity &, PreTickToken &) = delete;

  int entityId(const FakeEntity &) const { return 0; }
  int entityId(FakeEntity &) = delete;

  bool isExemptFromTickListGate(const FakeEntity &) const { return false; }
  bool isExemptFromTickListGate(FakeEntity &) = delete;

  bool isRidingVehicle(const FakeEntity &, const FakeEntity &) const {
    return true;
  }
  bool isRidingVehicle(FakeEntity &, FakeEntity &) = delete;
  bool isRidingVehicle(const FakeEntity &, FakeEntity &) = delete;
  bool isRidingVehicle(FakeEntity &, const FakeEntity &) = delete;

  void stopRiding(FakeEntity &) {}
  void rideTickEntity(FakeEntity &) {}

  void afterPassengerTick(FakeEntity &, const PreTickToken &) {}
  void afterPassengerTick(FakeEntity &, PreTickToken &) = delete;

  template <class Visitor>
  void forEachPassenger(FakeEntity &, const Visitor &) {}
};
static_assert(EntityTickPassHooks<ConstStrictHooks, FakeEntity>);

// Negative probe: returning const unique_ptr& cannot be captured by value.
struct NonCopyableTokenRefHooks : RecordingTickHooks {
  std::unique_ptr<int> token = std::make_unique<int>(1);
  const std::unique_ptr<int> &capturePreTickState(const FakeEntity &) const {
    return token;
  }
  void afterRootTick(FakeEntity &, const std::unique_ptr<int> &) {}
  void afterPassengerTick(FakeEntity &, const std::unique_ptr<int> &) {}
};
static_assert(!EntityTickPassHooks<NonCopyableTokenRefHooks, FakeEntity>);

// Negative probe: non-noexcept onPassEnd() must be rejected.
struct ThrowingOnPassEndHooks : RecordingTickHooks {
  void onPassEnd() {}
};
static_assert(!EntityTickPassHooks<ThrowingOnPassEndHooks, FakeEntity>);

// Negative probe: mutable lvalue parameter on isRemoved() must be rejected.
struct MutableIsRemovedHooks : RecordingTickHooks {
  bool isRemoved(FakeEntity &e) { return e.removed; }
};
static_assert(!EntityTickPassHooks<MutableIsRemovedHooks, FakeEntity>);

// Negative probe: mutable lvalue token on afterRootTick() must be rejected.
struct MutableTokenHooks : RecordingTickHooks {
  void afterRootTick(FakeEntity &, PreTickToken &) {}
};
static_assert(!EntityTickPassHooks<MutableTokenHooks, FakeEntity>);

// Negative probe: mutable lvalue passenger/vehicle on isRidingVehicle().
struct MutableVehicleHooks : RecordingTickHooks {
  bool isRidingVehicle(const FakeEntity &p, FakeEntity &v) {
    return p.vehicle == &v;
  }
};
static_assert(!EntityTickPassHooks<MutableVehicleHooks, FakeEntity>);

void testTickListBasicsAndReuse() {
  EntityTickListOf<FakeEntity> list;
  assert(list.empty());
  assert(list.size() == 0u);
  assert(!list.isIterating());

  // Ignore nullptr.
  list.add(nullptr);
  list.add(99, nullptr);
  assert(list.empty());

  FakeEntity e1{.id = 10, .name = "e1"};
  FakeEntity e2{.id = 20, .name = "e2"};
  FakeEntity e3{.id = 30, .name = "e3"};
  FakeEntity e4{.id = 40, .name = "e4"};
  FakeEntity e2Replacement{.id = 20, .name = "e2_new"};

  list.add(&e1);
  list.add(&e2);
  list.add(&e3);
  assert(list.size() == 3u);
  assert(list.contains(10) && list.contains(20) && list.contains(30));

  // Duplicate ID updates pointer in-place without duplicating entry or changing order.
  list.add(20, &e2Replacement);
  assert(list.size() == 3u);

  std::vector<std::string> visited;
  list.forEach([&](FakeEntity &e) { visited.push_back(e.name); });
  assert((visited == std::vector<std::string>{"e1", "e2_new", "e3"}));

  // O(1) remove head, middle, tail and reuse freed slots.
  list.remove(20);
  list.remove(10);
  list.remove(999); // non-existent no-op
  assert(list.size() == 1u);
  assert(!list.contains(10));
  assert(!list.contains(20));
  assert(list.contains(30));

  list.add(&e4);
  list.add(&e1);
  assert(list.size() == 3u);
  visited.clear();
  list.forEach([&](FakeEntity &e) { visited.push_back(e.name); });
  assert((visited == std::vector<std::string>{"e3", "e4", "e1"}));

  list.clear();
  assert(list.empty());
  assert(list.size() == 0u);

  // Works for custom types without `.id` via explicit add(int, E*).
  EntityTickListOf<CustomEntityNoIdField> customList;
  CustomEntityNoIdField c1{101};
  CustomEntityNoIdField c2{202};
  customList.add(c1.handle, &c1);
  customList.add(c2.handle, &c2);
  std::vector<int> customHandles;
  customList.forEach(
      [&](CustomEntityNoIdField &c) { customHandles.push_back(c.handle); });
  assert((customHandles == std::vector<int>{101, 202}));
}

void testTickListCowAndClearSafety() {
  // 1) add and remove during forEach: snapshot stays intact, next pass sees mutations.
  {
    EntityTickListOf<FakeEntity> list;
    FakeEntity e1{.id = 1, .name = "e1"};
    FakeEntity e2{.id = 2, .name = "e2"};
    FakeEntity e3{.id = 3, .name = "e3"};
    FakeEntity e4{.id = 4, .name = "e4"};
    list.add(&e1);
    list.add(&e2);
    list.add(&e3);

    std::vector<int> pass1;
    list.forEach([&](FakeEntity &e) {
      assert(list.isIterating());
      pass1.push_back(e.id);
      if (e.id == 1) {
        list.remove(2);
        list.add(&e4);
        assert(!list.contains(2));
        assert(list.contains(4));
      }
    });
    assert(!list.isIterating());
    // Snapshot of pass1 still iterates {1, 2, 3} because remove(2) copied to passive.
    assert((pass1 == std::vector<int>{1, 2, 3}));

    std::vector<int> pass2;
    list.forEach([&](FakeEntity &e) { pass2.push_back(e.id); });
    assert((pass2 == std::vector<int>{1, 3, 4}));
  }

  // 2) clear() during forEach is CoW-safe: current round finishes full snapshot, then empty.
  {
    EntityTickListOf<FakeEntity> list;
    FakeEntity e1{.id = 1, .name = "e1"};
    FakeEntity e2{.id = 2, .name = "e2"};
    FakeEntity e3{.id = 3, .name = "e3"};
    list.add(&e1);
    list.add(&e2);
    list.add(&e3);

    std::vector<int> pass1;
    list.forEach([&](FakeEntity &e) {
      pass1.push_back(e.id);
      if (e.id == 1) {
        list.clear();
        assert(list.empty());
        // Calling clear() a second time while iterating must also stay safe.
        list.clear();
        assert(list.empty());
      }
    });
    assert(!list.isIterating());
    assert((pass1 == std::vector<int>{1, 2, 3}));
    assert(list.empty());
    assert(list.size() == 0u);

    // Subsequent add/forEach works cleanly.
    list.add(&e2);
    std::vector<int> pass2;
    list.forEach([&](FakeEntity &e) { pass2.push_back(e.id); });
    assert((pass2 == std::vector<int>{2}));
  }

  // 3) Nested forEach throws std::logic_error, and exception resets isIterating().
  {
    EntityTickListOf<FakeEntity> list;
    FakeEntity e1{.id = 1, .name = "e1"};
    list.add(&e1);

    bool threwNested = false;
    try {
      list.forEach([&](FakeEntity &) {
        list.forEach([&](FakeEntity &) {});
      });
    } catch (const std::logic_error &) {
      threwNested = true;
    }
    assert(threwNested);
    assert(!list.isIterating());

    // Normal iteration works again after exception.
    int count = 0;
    list.forEach([&](FakeEntity &) { ++count; });
    assert(count == 1);
  }
}

void testExactOrderTraceWithHierarchy() {
  EntityTickListOf<FakeEntity> list;
  FakeEntity root{.id = 1, .name = "root"};
  FakeEntity child{.id = 2, .name = "child", .vehicle = &root};
  FakeEntity grand{.id = 3, .name = "grand", .vehicle = &child};
  root.passengers = {&child};
  child.passengers = {&grand};

  list.add(&root);
  list.add(&child);
  list.add(&grand);

  RecordingTickHooks hooks;
  hooks.recordDetailedTrace = true;

  runEntityTickPass(list, hooks);

  // Root ticks first, then passenger hierarchy (afterPassengerTick precedes child recursion!),
  // then afterRootTick(root), then child & grand root passes skip because riding, then sweep & end.
  const std::vector<std::string> expected{
      "onPassBegin",
      // Root pass:
      "isRemoved:root",
      "isFrozen:root",
      "canCheckDespawn:root",
      "checkDespawn:root",
      "isRemoved:root",
      "canTickEntity:root",
      "shouldSkipBecauseRiding:root",
      "capturePreTickState:root",
      "prepareTick:root",
      "tickEntity:root",
      "syncEntityData:root",
      "forEachPassenger:root",
      // Child passenger:
      "isRemoved:child",
      "isRidingVehicle:child",
      "isExemptFromTickListGate:child",
      "capturePreTickState:child",
      "prepareTick:child",
      "rideTickEntity:child",
      "syncEntityData:child",
      "isRemoved:child",
      "afterPassengerTick:child",
      "forEachPassenger:child",
      // Grandchild passenger:
      "isRemoved:grand",
      "isRidingVehicle:grand",
      "isExemptFromTickListGate:grand",
      "capturePreTickState:grand",
      "prepareTick:grand",
      "rideTickEntity:grand",
      "syncEntityData:grand",
      "isRemoved:grand",
      "afterPassengerTick:grand",
      "forEachPassenger:grand",
      // Root post-tick AFTER passenger recursion:
      "isRemoved:root",
      "afterRootTick:root",
      // Child in tickList skips root tick because riding:
      "isRemoved:child",
      "isFrozen:child",
      "canCheckDespawn:child",
      "checkDespawn:child",
      "isRemoved:child",
      "canTickEntity:child",
      "shouldSkipBecauseRiding:child",
      // Grandchild in tickList skips root tick because riding:
      "isRemoved:grand",
      "isFrozen:grand",
      "canCheckDespawn:grand",
      "checkDespawn:grand",
      "isRemoved:grand",
      "canTickEntity:grand",
      "shouldSkipBecauseRiding:grand",
      // End of pass:
      "onPassSweep",
      "onPassEnd",
  };
  assert(hooks.trace == expected);
  assert(root.tickCount == 1);
  assert(child.tickCount == 1 && child.rideTickCount == 1);
  assert(grand.tickCount == 1 && grand.rideTickCount == 1);
}

void testGatingDespawnFrozenAndRiding() {
  EntityTickListOf<FakeEntity> list;

  // 1) Pre-removed skipped; despawn-not-ready skips checkDespawn & tickEntity;
  //    checkDespawn removing entity aborts before canTickEntity;
  //    below-world y=-200 with loaded XZ chunk still ticks.
  FakeEntity preRemoved{.id = 1, .name = "preRemoved", .removed = true};
  FakeEntity notDespawnReady{.id = 2, .name = "notDespawnReady", .positionReady = false};
  FakeEntity despawned{.id = 3, .name = "despawned", .despawnCandidate = true};
  FakeEntity belowWorld{
      .id = 4, .name = "belowWorld", .x = 8.0, .y = -200.0, .z = 8.0};
  FakeEntity unloadedXz{
      .id = 5, .name = "unloadedXz", .x = 64.0, .y = 64.0, .z = 64.0};

  bool notDespawnReadyDespawnCalled = false;
  notDespawnReady.onDespawn = [&](FakeEntity &) {
    notDespawnReadyDespawnCalled = true;
  };
  bool despawnedTickCalled = false;
  despawned.onTick = [&](FakeEntity &) { despawnedTickCalled = true; };

  list.add(&preRemoved);
  list.add(&notDespawnReady);
  list.add(&despawned);
  list.add(&belowWorld);
  list.add(&unloadedXz);

  RecordingTickHooks hooks;
  hooks.loadedChunks.insert({0, 0}); // (8,8) is in chunk (0,0); (64,64) is in (4,4).
  runEntityTickPass(list, hooks);

  assert(preRemoved.tickCount == 0);
  assert(!notDespawnReadyDespawnCalled && notDespawnReady.tickCount == 0);
  assert(despawned.removed && !despawnedTickCalled && despawned.tickCount == 0);
  assert(belowWorld.tickCount == 1);
  assert(unloadedXz.tickCount == 0);

  // 2) Frozen world: regular mob frozen; player & vehicle carrying player tick.
  list.clear();
  FakeEntity mob{.id = 10, .name = "mob"};
  FakeEntity player{.id = 11, .name = "player", .player = true};
  FakeEntity boat{.id = 12, .name = "boat"};
  FakeEntity riderPlayer{.id = 13, .name = "riderPlayer", .player = true, .vehicle = &boat};
  boat.passengers = {&riderPlayer};

  list.add(&mob);
  list.add(&player);
  list.add(&boat);
  list.add(&riderPlayer);

  hooks = RecordingTickHooks{};
  hooks.worldFrozen = true;
  runEntityTickPass(list, hooks);

  assert(mob.tickCount == 0);
  assert(player.tickCount == 1);
  assert(boat.tickCount == 1);
  assert(riderPlayer.rideTickCount == 1);
  assert(riderPlayer.tickCount == 1);

  // 3) Stale vehicle reference triggers stopRiding() and then ticks as root.
  list.clear();
  FakeEntity deadVehicle{.id = 20, .name = "deadVehicle", .removed = true};
  FakeEntity orphanRider{.id = 21, .name = "orphanRider", .vehicle = &deadVehicle};
  FakeEntity liveVehicle{.id = 22, .name = "liveVehicle", .removed = false};
  FakeEntity untrackedRider{
      .id = 23,
      .name = "untrackedRider",
      .vehicleTracksSelf = false,
      .vehicle = &liveVehicle,
  };
  list.add(&orphanRider);
  list.add(&untrackedRider);

  hooks = RecordingTickHooks{};
  runEntityTickPass(list, hooks);
  assert(orphanRider.vehicle == nullptr && orphanRider.stopRidingCalls == 1);
  assert(orphanRider.tickCount == 1);
  assert(untrackedRider.vehicle == nullptr && untrackedRider.stopRidingCalls == 1);
  assert(untrackedRider.tickCount == 1);
}

void testPassengerGatesAndCycleTruncation() {
  // 1) Non-player passenger absent from tickList is skipped;
  //    exempt (player) passenger absent from tickList still ticks;
  //    mismatched vehicle passenger gets stopRiding().
  {
    EntityTickListOf<FakeEntity> list;
    FakeEntity root{.id = 1, .name = "root"};
    FakeEntity otherVehicle{.id = 2, .name = "other"};
    FakeEntity nonPlayerNotInList{
        .id = 3, .name = "nonPlayerNotInList", .vehicle = &root};
    FakeEntity playerNotInList{
        .id = 4, .name = "playerNotInList", .player = true, .vehicle = &root};
    FakeEntity mismatchedPassenger{
        .id = 5, .name = "mismatchedPassenger", .vehicle = &otherVehicle};
    root.passengers = {&nonPlayerNotInList, &playerNotInList,
                       &mismatchedPassenger};
    list.add(&root);

    RecordingTickHooks hooks;
    runEntityTickPass(list, hooks);

    assert(root.tickCount == 1);
    assert(nonPlayerNotInList.rideTickCount == 0);
    assert(playerNotInList.rideTickCount == 1);
    assert(mismatchedPassenger.rideTickCount == 0);
    assert(mismatchedPassenger.vehicle == nullptr);
    assert(mismatchedPassenger.stopRidingCalls == 1);
  }

  // 2) Pathological passenger cycle p1 -> p2 -> p1 must terminate safely at maxPassengerDepth.
  {
    EntityTickListOf<FakeEntity> list;
    FakeEntity root{.id = 12, .name = "root"};
    FakeEntity p1{.id = 13, .name = "p1", .vehicle = &root};
    FakeEntity p2{.id = 14, .name = "p2", .vehicle = &p1};
    // Force cycle p2 -> p1 -> p2 via custom hook where isRidingVehicle is always true.
    root.passengers = {&p1};
    p1.passengers = {&p2};
    p2.passengers = {&p1};

    list.add(&root);
    list.add(&p1);
    list.add(&p2);

    struct CycleHooks : RecordingTickHooks {
      bool isRidingVehicle(const FakeEntity &, const FakeEntity &) {
        return true;
      }
    } hooks;

    runEntityTickPass(list, hooks, /*maxPassengerDepth=*/6);
    assert(root.tickCount == 1);
    assert(p1.rideTickCount == 3); // depths 0, 2, 4
    assert(p2.rideTickCount == 3); // depths 1, 3, 5
  }
}

void testExceptionRecoveryInPass() {
  EntityTickListOf<FakeEntity> list;
  FakeEntity e1{.id = 1, .name = "e1"};
  FakeEntity e2{.id = 2, .name = "e2"};
  list.add(&e1);
  list.add(&e2);

  RecordingTickHooks hooks;
  hooks.throwInTick = true;
  hooks.throwOnEntityId = 1;

  bool caught = false;
  try {
    runEntityTickPass(list, hooks);
  } catch (const std::runtime_error &) {
    caught = true;
  }
  assert(caught);
  assert(!list.isIterating());
  assert((hooks.trace == std::vector<std::string>{"onPassBegin", "onPassEnd"}));
  assert(e1.tickCount == 1);
  assert(e2.tickCount == 0);

  // Subsequent pass executes normally.
  hooks.throwInTick = false;
  hooks.trace.clear();
  runEntityTickPass(list, hooks);
  assert(!list.isIterating());
  assert((hooks.trace ==
          std::vector<std::string>{"onPassBegin", "onPassSweep", "onPassEnd"}));
  assert(e1.tickCount == 2);
  assert(e2.tickCount == 1);
}

} // namespace

int main() {
  assert(defaultMaxPassengerDepth() == 256u);
  testTickListBasicsAndReuse();
  testTickListCowAndClearSafety();
  testExactOrderTraceWithHierarchy();
  testGatingDespawnFrozenAndRiding();
  testPassengerGatesAndCycleTruncation();
  testExceptionRecoveryInPass();
  std::cout << "standalone_entity_tick_test passed\n";
  return 0;
}
