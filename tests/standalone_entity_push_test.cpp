#include "tuff/simulation/entity_push.hpp"

#include <cassert>
#include <cmath>
#include <cstdint>
#include <deque>
#include <functional>

using namespace tuff;

namespace {

struct Body {
  struct Vector {
    double x, y, z;
  };
  Vector position{}, deltaMovement{};
  std::uint64_t motionRevision = 0;
  bool visible = true;
  Body *mount = nullptr;
  bool noPhysics = false, vehicle = false, special = false;
  bool climbing = false, removed = false, spectator = false, blocked = false;

  bool isRemoved() const { return removed; }
  bool isPushable() const { return !removed && !spectator; }
  bool isPassenger() const { return mount != nullptr; }
  bool isVehicle() const { return vehicle; }
  const Body &getRootVehicle() const { return mount ? *mount : *this; }
};

struct Host {
  std::deque<Body> bodies;
  std::vector<sim::PushCandidate<Body>> scratch;
  int draws = 0, roll = 0, hits = 0, specials = 0;
  std::function<void()> onHurt;

  Body &add(double x, Body *mount = nullptr, bool special = false) {
    auto &b = bodies.emplace_back();
    b.position = {x, 8, 8};
    b.mount = mount;
    b.special = special;
    return b;
  }
  bool climbing(const Body &b) { return b.climbing; }
  bool eligible(const Body &b) { return b.isPushable(); }
  bool teamAllows(const Body &b) { return !b.blocked; }
  bool specialPush(Body &b, bool) {
    if (b.special)
      ++specials;
    return b.special;
  }
  int nextInt(int bound) {
    assert(bound == 4);
    ++draws;
    return roll;
  }
  void hurt(float amount) {
    assert(amount == 6.0f);
    ++hits;
    if (onHurt)
      onHurt();
  }
  sim::PushResult run(Body &b, int limit, bool apply = true, bool teams = false,
                      bool mayClimb = false) {
    // No section keys, bitmaps or cached bounding boxes in this host.
    const auto search = [&](const auto &visit) {
      for (auto &other : bodies) {
        if (&other != &b && other.visible && !other.removed &&
            std::abs(b.position.x - other.position.x) < 0.8 &&
            std::abs(b.position.z - other.position.z) < 0.8 &&
            std::abs(b.position.y - other.position.y) < 1.8)
          visit(other);
      }
    };
    return sim::pushLivingEntities(
        b,
        sim::PushSource<Body>{b.position.x, b.position.z, &b.getRootVehicle(),
                              b.isPassenger(), !b.vehicle},
        {limit, apply, teams, mayClimb}, search, scratch, *this);
  }
};

void testStreamingAndVisibility() {
  Host h;
  auto &self = h.add(15.9);
  auto &other = h.add(16.15);
  other.visible = false;
  h.add(24.0);
  assert(!h.run(self, 0).received);
  other.visible = true;
  auto push = h.run(self, 0);
  assert(push.received && std::abs(push.x + 0.025) < 1e-12 && push.z == 0);
  assert(other.deltaMovement.x == -push.x && other.motionRevision == 1);
  assert(self.motionRevision == 0 && h.draws == 0 && h.scratch.capacity() == 0);
  other.climbing = true;
  assert(!h.run(self, 0, true, false, true).received);
  other.climbing = false;
  self.climbing = true;
  assert(!h.run(self, 0, true, false, true).received);
  assert(other.motionRevision == 2);
  self.climbing = false;
  auto &near = h.add(15.905);
  h.add(15.7, nullptr, true);
  h.run(self, 0);
  assert(h.specials == 1 && near.motionRevision == 0);
}

void testRollAndExclusions() {
  Host h;
  auto &self = h.add(8.0);
  auto &plain = h.add(8.1);
  assert(!h.run(self, 2, false).received && h.draws == 0);
  auto &passenger = h.add(8.2, &self);
  assert(h.run(self, 2).received);
  assert(h.draws == 1 && h.hits == 0);
  assert(passenger.motionRevision == 0 && plain.motionRevision == 1);
  auto &extra = h.add(8.3);
  extra.blocked = true;
  h.run(self, 2, false, true);
  assert(h.draws == 2 && h.hits == 0);
  extra.blocked = false;
  extra.climbing = true;
  h.run(self, 2, false, false, true);
  assert(h.draws == 3 && h.hits == 0);
  extra.climbing = false;
  h.roll = 1;
  h.run(self, 2, false);
  assert(h.draws == 4 && h.hits == 0);
  h.roll = 0;
  h.run(self, 2, false);
  assert(h.draws == 5 && h.hits == 1 && extra.motionRevision == 0);
  assert(plain.motionRevision == 1);
}

void testDamageBeforePushAndReentry() {
  Host h;
  auto &self = h.add(8.0);
  for (int i = 0; i < 70; ++i)
    h.add(8.25);
  auto &last = h.bodies.back();
  h.onHurt = [&] {
    assert(h.scratch.empty() && last.motionRevision == 0);
    assert(h.bodies[1].motionRevision == 0);
    // Nested collection uses the same host scratch, with a different source.
    h.run(last, 100, false);
    self.position.x = 8.5;
    h.bodies[1].removed = true;
  };
  auto push = h.run(self, 70);
  assert(h.draws == 1 && h.hits == 1 && push.received);
  assert(std::abs(push.x - 69 * 0.025) < 1e-12);
  assert(h.bodies[1].motionRevision == 0);
  for (std::size_t i = 2; i < h.bodies.size(); ++i) {
    assert(h.bodies[i].motionRevision == 1);
    assert(std::abs(h.bodies[i].deltaMovement.x + 0.025) < 1e-12);
  }
  assert(h.scratch.empty() && h.scratch.capacity() >= 38);
}

void testDismountAndNewPassengerAfterDamage() {
  Host h;
  auto &mount = h.add(8.25);
  auto &self = h.add(8.0, &mount);
  assert(!h.run(self, 2).received);
  assert(mount.motionRevision == 0 && h.draws == 0);
  h.onHurt = [&] { self.mount = nullptr; };
  assert(h.run(self, 1).received);
  assert(mount.motionRevision == 1 && h.hits == 1);
  h.onHurt = [&] { self.mount = &mount; };
  assert(!h.run(self, 1).received);
  assert(mount.motionRevision == 1 && h.hits == 2);
}

void testTeams() {
  enum class Rule { Always, Never, PushOtherTeams, PushOwnTeam };
  for (auto other :
       {Rule::Always, Rule::Never, Rule::PushOtherTeams, Rule::PushOwnTeam}) {
    for (bool same : {true, false}) {
      assert(!sim::teamAllowsPush(Rule::Never, other, same));
      assert(!sim::teamAllowsPush(other, Rule::Never, same));
      assert(sim::teamAllowsPush(other, Rule::Always, same) ==
             sim::teamAllowsPush(Rule::Always, other, same));
    }
  }
  assert(!sim::teamAllowsPush(Rule::PushOwnTeam, Rule::Always, true));
  assert(sim::teamAllowsPush(Rule::PushOwnTeam, Rule::Always, false));
  assert(sim::teamAllowsPush(Rule::PushOtherTeams, Rule::Always, true));
  assert(!sim::teamAllowsPush(Rule::PushOtherTeams, Rule::Always, false));
}

} // namespace

int main() {
  testStreamingAndVisibility();
  testRollAndExclusions();
  testDamageBeforePushAndReentry();
  testDismountAndNewPassengerAfterDamage();
  testTeams();
}
