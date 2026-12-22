#pragma once

#include <algorithm>
#include <memory>
#include <type_traits>
#include <utility>
#include <vector>

namespace tuff::sim {

// A non-owning riding tree. The default host keeps bodies at stable addresses
// and calls unRide() before destroying one. Shared owners can use weak links.
template <class E, class Link = E *> class RidingLinks {
  static constexpr bool raw = std::is_same_v<Link, E *>;
  using Handle = std::conditional_t<raw, E *, std::shared_ptr<E>>;

  static Handle lock(const Link &link) {
    if constexpr (raw)
      return link;
    else
      return link.lock();
  }
  static Link reference(E &e) {
    if constexpr (raw)
      return &e;
    else
      return e.weak_from_this();
  }
  static bool expired(const Link &link) {
    if constexpr (raw)
      return !link;
    else
      return link.expired();
  }
  static E *ptr(const Handle &h) { return h ? &*h : nullptr; }
  E &self() { return static_cast<E &>(*this); }
  const E &self() const { return static_cast<const E &>(*this); }

public:
  static constexpr int kBoardingCooldown = 60;
  int boardingCooldown = 0;
  RidingLinks(const RidingLinks &) = delete;
  RidingLinks &operator=(const RidingLinks &) = delete;

  bool isPassenger() const { return hasVehicle_ && !expired(vehicle_); }
  bool isVehicle() const noexcept {
    if constexpr (raw)
      return !passengers_.empty();
    else
      return std::any_of(passengers_.begin(), passengers_.end(),
                         [](const Link &link) { return !expired(link); });
  }
  Handle getVehicle() const { return lock(vehicle_); }
  std::vector<Handle> getPassengers() const {
    std::vector<Handle> result;
    result.reserve(passengers_.size());
    for (const auto &link : passengers_) {
      if (auto p = lock(link); p && !p->isRemoved())
        result.push_back(std::move(p));
    }
    return result;
  }
  Handle getFirstPassenger() const {
    for (const auto &link : passengers_)
      if (auto p = lock(link); p && !p->isRemoved())
        return p;
    return {};
  }
  const E &getRootVehicle() const {
    const E *root = &self();
    while (auto parent = root->getVehicle())
      root = ptr(parent);
    return *root;
  }
  E &getRootVehicle() {
    return const_cast<E &>(
        static_cast<const RidingLinks &>(*this).getRootVehicle());
  }
  bool hasPassenger(const E &other) const {
    for (const auto &link : passengers_)
      if (ptr(lock(link)) == &other)
        return true;
    return false;
  }
  bool hasIndirectPassenger(const E &other) const {
    // Walk parents instead of recursively searching an entire subtree.
    for (auto p = other.getVehicle(); p; p = p->getVehicle())
      if (ptr(p) == &self())
        return true;
    return false;
  }
  int countPlayerPassengers() const {
    int count = 0;
    for (const auto &link : passengers_) {
      if (auto p = lock(link); p && !p->isRemoved()) {
        count += p->isPlayer() ? 1 : 0;
        count += p->countPlayerPassengers();
      }
    }
    return count;
  }
  bool isPassengerOfSameVehicle(const E &other) const {
    return (isPassenger() || other.isPassenger()) &&
           &getRootVehicle() == &other.getRootVehicle();
  }

  void tickRiding() {
    if (hasVehicle_) {
      auto parent = getVehicle();
      if (!parent || parent->isRemoved())
        self().stopRiding();
    }
    if (boardingCooldown > 0)
      --boardingCooldown;
  }
  void ejectPassengers() {
    // stopRiding can also remove or transfer other passengers.
    const auto snapshot = passengers_;
    for (auto it = snapshot.rbegin(); it != snapshot.rend(); ++it)
      if (auto p = lock(*it); p && ptr(p->getVehicle()) == &self())
        p->stopRiding();
    std::erase_if(passengers_, expired);
  }
  void unRide() {
    if (!passengers_.empty())
      ejectPassengers();
    if (hasVehicle_)
      self().stopRiding();
  }

protected:
  RidingLinks() = default;
  ~RidingLinks() = default;

  // Permission checks precede detachment. A forced ride bypasses cooldown
  // and seat limits only, never cycles or the host's hard restrictions.
  template <class Accept, class Prepare, class Changed>
  bool mountVehicle(E &target, bool force, Accept &&accept, Prepare &&prepare,
                    Changed &&changed) {
    E &rider = self();
    if (&rider == &target || ptr(getVehicle()) == &target || !accept(target))
      return false;
    if (hasIndirectPassenger(target))
      return false;
    if (!force && (!rider.canRide(target) || !target.canAddPassenger(rider)))
      return false;
    auto parent = reference(target);
    auto passenger = reference(rider);
    if (expired(parent) || expired(passenger))
      return false;
    if (isPassenger())
      rider.stopRiding();
    prepare();
    auto &seats = target.passengers_;
    std::erase_if(seats, expired);
    const auto first = target.getFirstPassenger();
    const bool front = rider.isPlayer() && first && !first->isPlayer();
    seats.insert(front ? seats.begin() : seats.end(), passenger);
    vehicle_ = parent;
    hasVehicle_ = true;
    changed(rider);
    changed(target);
    return true;
  }

  template <class Changed> Handle detachVehicle(Changed &&changed) {
    auto old = getVehicle();
    vehicle_ = {};
    hasVehicle_ = false;
    if (old) {
      std::erase_if(old->passengers_, [&](const Link &link) {
        auto p = lock(link);
        return !p || ptr(p) == &self();
      });
      boardingCooldown = kBoardingCooldown;
    }
    changed(self());
    if (old)
      changed(*old);
    return old;
  }

  std::vector<Link> passengers_;

private:
  Link vehicle_{};
  bool hasVehicle_ = false;
};

template <class E, class Tick> void rideTick(E &rider, Tick &&tick) {
  rider.setDeltaMovement(0.0, 0.0, 0.0);
  tick();
  if (auto parent = rider.getVehicle())
    parent->positionRider(rider);
}

template <class E> void positionRider(E &vehicle, E &rider) {
  if (!vehicle.hasPassenger(rider))
    return;
  const auto target = vehicle.getPassengerRidingPosition(rider);
  const auto offset = rider.getVehicleAttachmentPoint(vehicle);
  rider.setPos(target.x - offset.x, target.y - offset.y, target.z - offset.z);
}

} // namespace tuff::sim
