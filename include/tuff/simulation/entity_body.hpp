#pragma once

#include "tuff/core/geometry.hpp"

#include <cmath>
#include <cstdint>

namespace tuff::sim {

// Common body state. Identity, spatial bindings, metadata and world services
// are deliberately supplied by the host. Bodies need not support riding.
struct EntityBody {
  Vec3 position{}, oldPosition{}, deltaMovement{};
  float yaw = 0, pitch = 0, oldYaw = 0, oldPitch = 0;
  std::uint64_t motionRevision = 0;
  int tickCount = 0;
  bool onGround = false;
  bool horizontalCollision = false;
  bool verticalCollision = false;
  bool verticalCollisionBelow = false;
  bool minorHorizontalCollision = false;
  bool noPhysics = false;
  double fallDistance = 0.0;
  int remainingFireTicks = 0;
  bool isInPowderSnow = false;
  bool wasInPowderSnow = false;
  bool wasEyeInWater = false;

  void setDeltaMovement(const Vec3 &value) { deltaMovement = value; }
  void setDeltaMovement(double x, double y, double z) {
    deltaMovement = {x, y, z};
  }
  void addDeltaMovement(const Vec3 &value) { deltaMovement += value; }
  void setOldPosAndRot() {
    oldPosition = position;
    oldYaw = yaw;
    oldPitch = pitch;
  }
  void push(double x, double y, double z) {
    if (std::isfinite(x) && std::isfinite(y) && std::isfinite(z)) {
      deltaMovement.x += x;
      deltaMovement.y += y;
      deltaMovement.z += z;
      ++motionRevision;
    }
  }
  bool isRemoved() const { return removed_; }

protected:
  // Mark first so that dismount and removal callbacks can safely re-enter.
  template <class Remove> void discardOnce(Remove &&remove) {
    if (!removed_) {
      removed_ = true;
      remove();
    }
  }
  bool removed_ = false;
  bool firstTick_ = true;
};

} // namespace tuff::sim
