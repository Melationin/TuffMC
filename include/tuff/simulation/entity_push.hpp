#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <vector>

namespace tuff::sim {

// EntitySelector.pushableBy. Team lookup and alliance membership belong to
// the host. Either side can block a collision.
template <class Rule> bool teamAllowsPush(Rule own, Rule other, bool allied) {
  if (own == Rule::Never || other == Rule::Never)
    return false;
  if (allied)
    return own != Rule::PushOwnTeam && other != Rule::PushOwnTeam;
  return own != Rule::PushOtherTeams && other != Rule::PushOtherTeams;
}

struct PushRules {
  int maxCramming;
  bool applyPush;
  bool hasTeams;
  bool mayClimb;
#ifdef TUFF_CARPET
  int maxCollisions = 0;
#endif
};

template <class E> struct PushSource {
  double x, z;
  const E *root;
  bool passenger;
  bool canReceive;
};

template <class E> struct PushCandidate {
  E *entity;
  bool simple;
};

struct PushResult {
  double x = 0, z = 0;
  bool received = false;
};

namespace push_detail {

// Preserve Tuff's single-division form of Entity.push on the hot path.
inline bool impulse(double dx, double dz, bool receive, PushResult &result,
                    double &x, double &z) {
  const double distance = std::max(std::abs(dx), std::abs(dz));
  if (distance < 0.01)
    return false;
  const double scale =
      distance <= 1.0 ? 0.05 / std::sqrt(distance) : 0.05 / distance;
  x = dx * scale;
  z = dz * scale;
  if (receive) {
    result.x -= x;
    result.z -= z;
    result.received = true;
  }
  return true;
}

template <class E> inline void addMotion(E &other, double x, double z) {
  other.deltaMovement.x += x;
  other.deltaMovement.z += z;
  ++other.motionRevision;
}

template <class E>
inline void pushSimple(E &other, double x, double z,
                       const PushSource<E> &source, PushResult &result) {
  double dx, dz;
  if (impulse(x - source.x, z - source.z, source.canReceive, result, dx, dz))
    addMotion(other, dx, dz);
}

template <class E, class Hooks>
void pushOther(E &other, const PushSource<E> &source, bool climbing,
               PushResult &result, Hooks &hooks) {
  if (other.isRemoved() || other.noPhysics)
    return;
  if (hooks.specialPush(other, climbing))
    return;
  if ((source.passenger || other.isPassenger()) &&
      source.root == &other.getRootVehicle())
    return;
  double dx, dz;
  if (impulse(other.position.x - source.x, other.position.z - source.z,
              source.canReceive, result, dx, dz) &&
      !other.isVehicle() && other.isPushable())
    addMotion(other, dx, dz);
}

// The baseline search contract is just search(visit), calling visit(other)
// once per nearby candidate. Hosts that can prove a target is ordinary may
// bypass dynamic checks and optionally supply cached horizontal coordinates.
template <class Simple, class Checked> struct Visitor {
  bool separateSimple;
  Simple simple;
  Checked checked;

  template <class E> void operator()(E &other) const { checked(other, false); }
};

// Borrow overflow space per invocation. Damage callbacks can re-enter the
// kernel, so they must not clear the outer pass's candidates.
template <class Candidate> struct Candidates {
  std::array<Candidate, 32> local;
  std::size_t used = 0;
  std::vector<Candidate> overflow;
  std::vector<Candidate> &scratch;

  explicit Candidates(std::vector<Candidate> &buffer) : scratch(buffer) {
    overflow.swap(scratch);
    overflow.clear();
  }
  ~Candidates() {
    overflow.clear();
    if (scratch.capacity() < overflow.capacity())
      scratch.swap(overflow);
  }
  void append(Candidate entry) {
    if (used < local.size())
      local[used++] = entry;
    else
      overflow.push_back(entry);
  }
  std::size_t size() const { return used + overflow.size(); }
};

} // namespace push_detail

// Search excludes self and inactive, hidden or non-intersecting entities.
// Keep candidates alive until return. Filters and special pushes must leave
// the search valid. Damage runs after collection and can move or detach bodies.
template <class E, class Search, class Candidate, class Hooks>
PushResult pushLivingEntities(E &self, PushSource<E> source, PushRules rules,
                              Search &&search, std::vector<Candidate> &scratch,
                              Hooks &&hooks) {
  PushResult result;
#ifdef TUFF_CARPET
  const int cap = rules.maxCollisions;
  const auto collectLimit = static_cast<std::size_t>(std::max(cap, rules.maxCramming));
  if (cap <= 0)
#endif
  if (rules.maxCramming <= 0 && !rules.hasTeams && rules.applyPush &&
      !self.noPhysics && !source.passenger) {
    // Stream impulses without materializing a candidate list.
    const bool climbing = hooks.climbing(self);
    source.canReceive &= !climbing;
    const auto checked = [&](E &other, bool) {
      if (hooks.eligible(other) && !hooks.climbing(other))
        push_detail::pushOther(other, source, climbing, result, hooks);
    };
    const auto stream = [&](E &other, double x, double z) {
      push_detail::pushSimple(other, x, z, source, result);
    };
    if (rules.mayClimb) {
      search(push_detail::Visitor{true,
                                  [&](E &other, double x, double z) {
                                    if (!hooks.climbing(other))
                                      stream(other, x, z);
                                  },
                                  checked});
    } else {
      search(push_detail::Visitor{true, stream, checked});
    }
    return result;
  }

  push_detail::Candidates<Candidate> targets(scratch);
  int nonPassengers = 0;
  const auto collectSimple = [&](E &other, double, double) {
    targets.append({&other, true});
    ++nonPassengers;
  };
  const auto collect = [&](E &other, bool simple) {
#ifdef TUFF_CARPET
    if (cap > 0 && targets.size() >= collectLimit)
      return;
#endif
    if (!simple && !hooks.eligible(other))
      return;
    if ((!simple || rules.mayClimb) && hooks.climbing(other))
      return;
    if (rules.hasTeams && !hooks.teamAllows(other))
      return;
    targets.append({&other, simple});
    if (simple || !other.isPassenger())
      ++nonPassengers;
  };
#ifdef TUFF_CARPET
  // A prefix must preserve mixed simple/special entity order.
  if (cap > 0)
    search(push_detail::Visitor{false, collectSimple, collect});
  else
#endif
  search(push_detail::Visitor{!rules.mayClimb && !rules.hasTeams,
                              collectSimple, collect});
  if (!targets.size())
    return result;

  bool climbing = hooks.climbing(self);
  source.canReceive &= !climbing;
  // LivingEntity.pushEntities rolls against ALL candidates, then excludes
  // passengers for the damage threshold. A hit can move or dismount self.
  const int limit = rules.maxCramming;
  const bool hurt = limit > 0 &&
                    targets.size() >= static_cast<std::size_t>(limit) &&
                    hooks.nextInt(4) == 0 && nonPassengers >= limit;
  if (hurt) {
    hooks.hurt(6.0f);
    climbing = hooks.climbing(self);
    source.x = self.position.x;
    source.z = self.position.z;
    source.canReceive = rules.applyPush && !self.isVehicle() &&
                        self.isPushable() && !climbing && !self.isRemoved() &&
                        !self.noPhysics;
    source.passenger = rules.applyPush && self.isPassenger();
    source.root = source.passenger ? &self.getRootVehicle() : &self;
  }
  if (!rules.applyPush || self.noPhysics)
    return result;

  const bool fast = !hurt && !source.passenger;
  const auto apply = [&](const Candidate &candidate) {
    E &other = *candidate.entity;
    if (fast && candidate.simple)
      push_detail::pushSimple(other, other.position.x, other.position.z, source,
                              result);
    else
      push_detail::pushOther(other, source, climbing, result, hooks);
  };
#ifdef TUFF_CARPET
  if (cap > 0 && targets.size() > static_cast<std::size_t>(cap)) {
    targets.used = std::min(targets.used, static_cast<std::size_t>(cap));
    targets.overflow.resize(static_cast<std::size_t>(cap) - targets.used);
  }
#endif
  for (std::size_t i = 0; i < targets.used; ++i)
    apply(targets.local[i]);
  for (const auto &candidate : targets.overflow)
    apply(candidate);
  return result;
}

} // namespace tuff::sim
