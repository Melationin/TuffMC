#include "tuff/simulation/entity_base_tick.hpp"
#include "tuff/simulation/entity_body.hpp"
#include "tuff/simulation/entity_riding.hpp"

#include <cassert>
#include <functional>
#include <limits>
#include <memory>
#include <string>
#include <vector>

using namespace tuff;

namespace {

// A host can keep the tree in stable stack or pool records. No world,
// section index, shared ownership or entity type registry is required.
struct Body : sim::EntityBody, sim::RidingLinks<Body> {
  bool player = false, allowed = true, crouching = false;
  bool wet = false, lava = false, immune = false, burning = false;
  int changes = 0, removals = 0, hp = 20;
  std::function<void()> onStop;
  std::string trace;

  bool isPlayer() const { return player; }
  bool canRide(const Body &) const {
    return !crouching && boardingCooldown <= 0;
  }
  bool canAddPassenger(const Body &) const { return !isVehicle(); }

  static void changed(Body &b) { ++b.changes; }
  bool mount(Body &target, bool force = false) {
    return mountVehicle(
        target, force, [](const Body &v) { return v.allowed; },
        [&] { trace += "stand "; }, changed);
  }
  void stopRiding() {
    if (detachVehicle(changed) && onStop)
      onStop();
  }
  void discard() {
    discardOnce([&] {
      assert(isRemoved());
      ++removals;
      unRide();
    });
  }
  void setPos(double x, double y, double z) { position = {x, y, z}; }
  Vec3 getPassengerRidingPosition(const Body &) const {
    return position + Vec3{1, 2, 3};
  }
  Vec3 getVehicleAttachmentPoint(const Body &) const {
    return {0.25, 0.5, 0.75};
  }
  void positionRider(Body &p) { sim::positionRider(*this, p); }

  bool isEyeInWater() const { return wet; }
  bool isInLava() const { return lava; }
  bool fireImmune() const { return immune; }
  void clearFire() { remainingFireTicks = 0; }
  void setSharedFlagOnFire(bool fire) {
    burning = fire;
    trace += "flags ";
  }
  void updateSwimming() { trace += "swim "; }
  void beforeEnvironment() { trace += "prepare "; }
  void updateFluids() {
    wet = false;
    trace += "fluid ";
  }
  void onFireDamage(float amount) {
    assert(amount == 1.0f);
    --hp;
    trace += "hurt ";
  }
  void checkBelowWorld() { trace += "void "; }
};

void testTreeAndCooldown() {
  Body cart, rider, child, other, denied;
  denied.allowed = false;
  child.player = true;
  assert(!rider.mount(rider, true));
  assert(rider.mount(cart));
  assert(!rider.mount(cart, true));
  assert(child.mount(rider));
  assert(!cart.mount(child, true));
  assert(!rider.mount(denied, true));
  assert(cart.hasPassenger(rider) && !cart.hasPassenger(child));
  assert(cart.hasIndirectPassenger(child) && !child.hasIndirectPassenger(cart));
  assert(&child.getRootVehicle() == &cart &&
         child.isPassengerOfSameVehicle(cart));
  assert(cart.countPlayerPassengers() == 1 && !other.mount(cart));
  assert(rider.changes == 2 && cart.changes == 1);
  assert(rider.mount(other));
  assert(!cart.isVehicle() && &child.getRootVehicle() == &other);
  rider.stopRiding();
  assert(rider.boardingCooldown == 60 && !rider.mount(cart));
  for (int i = 0; i < 59; ++i)
    rider.tickRiding();
  assert(!rider.mount(cart));
  rider.tickRiding();
  rider.crouching = true;
  assert(!rider.mount(cart));
  assert(rider.mount(cart, true));
  child.onStop = [&] { rider.discard(); };
  rider.discard();
  rider.discard();
  assert(rider.removals == 1 && !cart.isVehicle() && !child.isPassenger());
  assert(!rider.isPassenger() && !rider.isVehicle());
}

void testPassengerOrderAndNestedEjection() {
  Body cart, other, mob, player, last;
  player.player = true;
  last.player = true;
  assert(mob.mount(cart));
  assert(player.mount(cart, true) && last.mount(cart, true));
  assert(cart.getFirstPassenger() == &player);
  assert((cart.getPassengers() == std::vector<Body *>{&player, &mob, &last}));
  std::string order;
  last.onStop = [&] {
    order += 'L';
    assert(mob.mount(other, true));
  };
  mob.onStop = [&] { order += 'M'; };
  player.onStop = [&] { order += 'P'; };
  cart.ejectPassengers();
  assert(order == "LMP" && !cart.isVehicle());
  assert(mob.getVehicle() == &other && other.hasPassenger(mob));
  other.unRide();
}

void testRideTickAndOffsets() {
  Body cart, rider, other;
  cart.position = {10, 20, 30};
  other.position = {40, 50, 60};
  cart.positionRider(rider);
  assert(rider.position.lengthSqr() == 0);
  assert(rider.mount(cart));
  rider.push(1, 2, 3);
  rider.push(std::numeric_limits<double>::infinity(), 0, 0);
  assert(rider.motionRevision == 1 && rider.deltaMovement.x == 1);
  sim::rideTick(rider, [&] {
    assert(rider.deltaMovement.lengthSqr() == 0);
    assert(rider.mount(other, true));
  });
  assert(rider.position.x == 40.75 && rider.position.y == 51.5 &&
         rider.position.z == 62.25);
  rider.yaw = 45;
  rider.setOldPosAndRot();
  sim::rideTick(rider, [&] {
    rider.stopRiding();
    rider.setPos(1, 2, 3);
  });
  assert(rider.position.x == 1 && rider.oldPosition.x == 40.75 &&
         rider.oldYaw == 45);
}

void testBaseTick() {
  Body b;
  b.boardingCooldown = 2;
  b.wet = b.isInPowderSnow = true;
  b.remainingFireTicks = 20;
  sim::tickEntityBase(b, b);
  assert(b.trace == "prepare fluid swim hurt void flags ");
  assert(b.wasEyeInWater && b.wasInPowderSnow && !b.isInPowderSnow);
  assert(b.hp == 19 && b.burning && b.remainingFireTicks == 19);
  assert(b.boardingCooldown == 1);
  b.remainingFireTicks = 20;
  b.lava = true;
  b.fallDistance = 10;
  sim::tickEntityBase(b, b);
  assert(b.hp == 19 && b.fallDistance == 5 && !b.wasEyeInWater);
  b.immune = true;
  sim::tickEntityBase(b, b);
  assert(!b.burning && b.remainingFireTicks == 0 && b.boardingCooldown == 0);
}

struct SharedBody : std::enable_shared_from_this<SharedBody>,
                    sim::RidingLinks<SharedBody, std::weak_ptr<SharedBody>> {
  bool removed = false;
  bool isRemoved() const { return removed; }
  bool isPlayer() const { return false; }
  bool canRide(const SharedBody &) const { return true; }
  bool canAddPassenger(const SharedBody &) const { return !isVehicle(); }
  bool mount(SharedBody &target) {
    return mountVehicle(
        target, false, [](auto &) { return true; }, [] {}, [](auto &) {});
  }
  void stopRiding() {
    detachVehicle([](auto &) {});
  }
};

void testWeakLifetimes() {
  auto cart = std::make_shared<SharedBody>();
  auto rider = std::make_shared<SharedBody>();
  SharedBody unmanaged;
  assert(!unmanaged.mount(*cart) && !rider->mount(unmanaged));
  assert(rider->mount(*cart));
  rider.reset();
  assert(!cart->isVehicle() && !cart->getFirstPassenger());
  rider = std::make_shared<SharedBody>();
  assert(rider->mount(*cart));
  cart->removed = true;
  rider->tickRiding();
  assert(!rider->isPassenger() && rider->boardingCooldown == 59);
  cart = std::make_shared<SharedBody>();
  assert(rider->mount(*cart));
  cart.reset();
  rider->tickRiding();
  assert(!rider->isPassenger() && &rider->getRootVehicle() == rider.get());
}

} // namespace

int main() {
  testTreeAndCooldown();
  testPassengerOrderAndNestedEjection();
  testRideTickAndOffsets();
  testBaseTick();
  testWeakLifetimes();
}
