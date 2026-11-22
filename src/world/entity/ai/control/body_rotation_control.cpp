#include "redstone/world/entity/ai/control/body_rotation_control.hpp"
#include "redstone/world/entity/ai/control/look_control.hpp"
#include "redstone/world/entity/mob.hpp"

#include <algorithm>
#include <cmath>

namespace redstone {

BodyRotationControl::BodyRotationControl(Mob &mob) : mob_(mob) {}

void BodyRotationControl::clientTick() {
  if (isMoving()) {
    mob_.yBodyRot = mob_.yaw;
    rotateHeadIfNecessary();
    lastStableYHeadRot_ = mob_.yHeadRot;
    headStableTime_ = 0;
    return;
  }

  if (notCarryingMobPassengers()) {
    if (std::abs(mob_.yHeadRot - lastStableYHeadRot_) >
        static_cast<float>(kHeadStableAngle)) {
      headStableTime_ = 0;
      lastStableYHeadRot_ = mob_.yHeadRot;
      rotateBodyIfNecessary();
    } else {
      ++headStableTime_;
      if (headStableTime_ > kDelayUntilStartingToFaceForward)
        rotateHeadTowardsFront();
    }
  }
}

void BodyRotationControl::rotateBodyIfNecessary() {
  mob_.yBodyRot = ai_control::rotateIfNecessary(
      mob_.yBodyRot, mob_.yHeadRot, static_cast<float>(mob_.getMaxHeadYRot()));
}

void BodyRotationControl::rotateHeadIfNecessary() {
  mob_.yHeadRot = ai_control::rotateIfNecessary(
      mob_.yHeadRot, mob_.yBodyRot, static_cast<float>(mob_.getMaxHeadYRot()));
}

void BodyRotationControl::rotateHeadTowardsFront() {
  const int timeSinceStartingToFaceForward =
      headStableTime_ - kDelayUntilStartingToFaceForward;
  const float faceForwardFraction =
      std::clamp(static_cast<float>(timeSinceStartingToFaceForward) /
                     static_cast<float>(kHowLongItTakesToFaceForward),
                 0.0f, 1.0f);
  const float angleRemainingUntilFacingForward =
      static_cast<float>(mob_.getMaxHeadYRot()) *
      (1.0f - faceForwardFraction);
  mob_.yBodyRot = ai_control::rotateIfNecessary(
      mob_.yBodyRot, mob_.yHeadRot, angleRemainingUntilFacingForward);
}

bool BodyRotationControl::notCarryingMobPassengers() const {
  const std::shared_ptr<Entity> first = mob_.getFirstPassenger();
  return !first || dynamic_cast<const Mob *>(first.get()) == nullptr;
}

bool BodyRotationControl::isMoving() const {
  const double xd = mob_.position.x - mob_.oldPosition.x;
  const double zd = mob_.position.z - mob_.oldPosition.z;
  return xd * xd + zd * zd > static_cast<double>(2.5000003e-7f);
}

} // namespace redstone
