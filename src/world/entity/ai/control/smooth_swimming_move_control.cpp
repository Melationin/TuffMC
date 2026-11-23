#include "redstone/world/entity/ai/control/smooth_swimming_move_control.hpp"

#include "redstone/world/entity/mob.hpp"

#include <algorithm>
#include <cmath>
#include <numbers>

namespace redstone {

// ===========================================================================
// SmoothSwimmingMoveControl
// ===========================================================================

SmoothSwimmingMoveControl::SmoothSwimmingMoveControl(
    Mob &mob, int maxTurnX, int maxTurnY, float inWaterSpeedModifier,
    float outsideWaterSpeedModifier, bool applyGravity)
    : MoveControl(mob), maxTurnX_(maxTurnX), maxTurnY_(maxTurnY),
      inWaterSpeedModifier_(inWaterSpeedModifier),
      outsideWaterSpeedModifier_(outsideWaterSpeedModifier),
      applyGravity_(applyGravity) {}

void SmoothSwimmingMoveControl::tick(World &world) {
  (void)world;
  if (applyGravity_ && mob_.isInWater()) {
    // 抵消 `LivingEntity::getFluidFallingAdjustedMovement` 在水中的 -0.005 下沉重力。
    mob_.addDeltaMovement({0.0, 0.005, 0.0});
  }

  if (operation_ == Operation::MoveTo && !mob_.navigation().isDone()) {
    const double xd = wantedX_ - mob_.position.x;
    const double yd = wantedY_ - mob_.position.y;
    const double zd = wantedZ_ - mob_.position.z;
    const double dd = xd * xd + yd * yd + zd * zd;
    if (dd < static_cast<double>(kMinSpeedSqr)) {
      mob_.zza = 0.0f;
      return;
    }

    const float yRotD =
        static_cast<float>(std::atan2(zd, xd) * 180.0 / std::numbers::pi) -
        90.0f;
    mob_.yaw = rotlerp(mob_.yaw, yRotD, static_cast<float>(maxTurnY_));
    mob_.yBodyRot = mob_.yaw;
    mob_.yHeadRot = mob_.yaw;

    const float speed = static_cast<float>(
        speedModifier_ * mob_.attributeValue(AttributeId::MovementSpeed));
    if (mob_.isInWater()) {
      mob_.setSpeed(speed * inWaterSpeedModifier_);
      const double sqrtHoriz = std::sqrt(xd * xd + zd * zd);
      if (std::abs(yd) > 1.0e-5f || std::abs(sqrtHoriz) > 1.0e-5f) {
        float xRotD = -static_cast<float>(std::atan2(yd, sqrtHoriz) * 180.0 /
                                          std::numbers::pi);
        xRotD = std::clamp(ai_control::wrapDegrees(xRotD),
                           static_cast<float>(-maxTurnX_),
                           static_cast<float>(maxTurnX_));
        mob_.pitch = ai_control::rotateTowards(mob_.pitch, xRotD, 5.0f);
      }

      const float rad =
          mob_.pitch * (static_cast<float>(std::numbers::pi) / 180.0f);
      const float cosPitch = std::cos(rad);
      const float sinPitch = std::sin(rad);
      mob_.zza = cosPitch * speed;
      mob_.yya = -sinPitch * speed;
    } else {
      const float leftToTurn =
          std::abs(ai_control::wrapDegrees(mob_.yaw - yRotD));
      const float turningSpeedFactor = getTurningSpeedFactor(leftToTurn);
      mob_.setSpeed(speed * outsideWaterSpeedModifier_ * turningSpeedFactor);
    }
  } else {
    mob_.setSpeed(0.0f);
    mob_.xxa = 0.0f;
    mob_.yya = 0.0f;
    mob_.zza = 0.0f;
  }
}

float SmoothSwimmingMoveControl::getTurningSpeedFactor(
    float leftToTurn) noexcept {
  return 1.0f - std::clamp((leftToTurn - kFullSpeedTurnThreshold) /
                               (kStopTurnThreshold - kFullSpeedTurnThreshold),
                           0.0f, 1.0f);
}

// ===========================================================================
// FlyingMoveControl
// ===========================================================================

FlyingMoveControl::FlyingMoveControl(Mob &mob, int maxTurn, bool hoversInPlace)
    : MoveControl(mob), maxTurn_(maxTurn), hoversInPlace_(hoversInPlace) {}

void FlyingMoveControl::tick(World &world) {
  (void)world;
  if (operation_ == Operation::MoveTo) {
    operation_ = Operation::Wait;
    mob_.setNoGravity(true);

    const double xd = wantedX_ - mob_.position.x;
    const double yd = wantedY_ - mob_.position.y;
    const double zd = wantedZ_ - mob_.position.z;
    const double dd = xd * xd + yd * yd + zd * zd;
    if (dd < static_cast<double>(kMinSpeedSqr)) {
      mob_.yya = 0.0f;
      mob_.zza = 0.0f;
      return;
    }

    const float yRotD =
        static_cast<float>(std::atan2(zd, xd) * 180.0 / std::numbers::pi) -
        90.0f;
    mob_.yaw = rotlerp(mob_.yaw, yRotD, 90.0f);

    double attrSpeed = mob_.onGround
                           ? mob_.attributeValue(AttributeId::MovementSpeed)
                           : mob_.attributeValue(AttributeId::FlyingSpeed);
    if (attrSpeed <= 0.0) {
      attrSpeed = mob_.attributeValue(AttributeId::MovementSpeed);
    }
    const float speed = static_cast<float>(speedModifier_ * attrSpeed);
    mob_.setSpeed(speed);

    const double sd = std::sqrt(xd * xd + zd * zd);
    if (std::abs(yd) > 1.0e-5f || std::abs(sd) > 1.0e-5f) {
      const float xRotD =
          -static_cast<float>(std::atan2(yd, sd) * 180.0 / std::numbers::pi);
      mob_.pitch = rotlerp(mob_.pitch, xRotD, static_cast<float>(maxTurn_));
      mob_.yya = yd > 0.0 ? speed : -speed;
    }
  } else {
    if (!hoversInPlace_) {
      mob_.setNoGravity(false);
    }
    mob_.yya = 0.0f;
    mob_.zza = 0.0f;
  }
}

// ===========================================================================
// SmoothSwimmingLookControl
// ===========================================================================

SmoothSwimmingLookControl::SmoothSwimmingLookControl(Mob &mob,
                                                     int maxYRotFromCenter)
    : LookControl(mob), maxYRotFromCenter_(maxYRotFromCenter) {}

void SmoothSwimmingLookControl::tick(World &world) {
  (void)world;
  if (lookAtCooldown_ > 0) {
    --lookAtCooldown_;
    if (const auto yRotD = getYRotD()) {
      mob_.yHeadRot = rotateTowards(
          mob_.yHeadRot, *yRotD + static_cast<float>(kHeadTiltY), yMaxRotSpeed_);
    }
    if (const auto xRotD = getXRotD()) {
      mob_.pitch = rotateTowards(
          mob_.pitch, *xRotD + static_cast<float>(kHeadTiltX), xMaxRotAngle_);
    }
  } else {
    if (!isNavigationActive()) {
      mob_.pitch = rotateTowards(mob_.pitch, 0.0f, 5.0f);
    }
    mob_.yHeadRot =
        rotateTowards(mob_.yHeadRot, mob_.yBodyRot, yMaxRotSpeed_);
  }

  const float headDiffBody =
      ai_control::wrapDegrees(mob_.yHeadRot - mob_.yBodyRot);
  if (headDiffBody < -static_cast<float>(maxYRotFromCenter_)) {
    mob_.yBodyRot -= 4.0f;
  } else if (headDiffBody > static_cast<float>(maxYRotFromCenter_)) {
    mob_.yBodyRot += 4.0f;
  }
}

} // namespace redstone
