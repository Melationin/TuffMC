#include "redstone/world/entity/ai/control/look_control.hpp"
#include "redstone/world/entity/mob.hpp"

#include <cmath>
#include <numbers>

namespace redstone {

LookControl::LookControl(Mob &mob) : mob_(mob) {}

void LookControl::setLookAt(Vec3 vec) { setLookAt(vec.x, vec.y, vec.z); }

void LookControl::setLookAt(const Entity &target) {
  setLookAt(target.position.x, target.eyePosition().y, target.position.z);
}

void LookControl::setLookAt(const Entity &target, float yMaxRotSpeed,
                            float xMaxRotAngle) {
  setLookAt(target.position.x, target.eyePosition().y, target.position.z,
            yMaxRotSpeed, xMaxRotAngle);
}

void LookControl::setLookAt(double x, double y, double z) {
  setLookAt(x, y, z, static_cast<float>(mob_.getHeadRotSpeed()),
            static_cast<float>(mob_.getMaxHeadXRot()));
}

void LookControl::setLookAt(double x, double y, double z, float yMaxRotSpeed,
                            float xMaxRotAngle) {
  wantedX_ = x;
  wantedY_ = y;
  wantedZ_ = z;
  yMaxRotSpeed_ = yMaxRotSpeed;
  xMaxRotAngle_ = xMaxRotAngle;
  lookAtCooldown_ = 2;
}

void LookControl::tick(World &world) {
  (void)world;
  if (resetXRotOnTick())
    mob_.pitch = 0.0f;

  if (lookAtCooldown_ > 0) {
    --lookAtCooldown_;
    if (const auto yRotD = getYRotD()) {
      mob_.yHeadRot = rotateTowards(mob_.yHeadRot, *yRotD, yMaxRotSpeed_);
    }
    if (const auto xRotD = getXRotD()) {
      mob_.pitch = rotateTowards(mob_.pitch, *xRotD, xMaxRotAngle_);
    }
  } else {
    mob_.yHeadRot = rotateTowards(mob_.yHeadRot, mob_.yBodyRot, 10.0f);
  }

  clampHeadRotationToBody();
}

bool LookControl::isNavigationActive() const {
  return !mob_.navigation().isDone();
}

void LookControl::clampHeadRotationToBody() {
  if (isNavigationActive()) {
    mob_.yHeadRot = ai_control::rotateIfNecessary(
        mob_.yHeadRot, mob_.yBodyRot,
        static_cast<float>(mob_.getMaxHeadYRot()));
  }
}

std::optional<float> LookControl::getXRotD() const {
  const double xd = wantedX_ - mob_.position.x;
  const double yd = wantedY_ - mob_.eyePosition().y;
  const double zd = wantedZ_ - mob_.position.z;
  const double sd = std::sqrt(xd * xd + zd * zd);
  if (!(std::abs(yd) > 1.0e-5f) && !(std::abs(sd) > 1.0e-5f))
    return std::nullopt;
  return static_cast<float>(
      -(std::atan2(yd, sd) * 180.0 / std::numbers::pi));
}

std::optional<float> LookControl::getYRotD() const {
  const double xd = wantedX_ - mob_.position.x;
  const double zd = wantedZ_ - mob_.position.z;
  if (!(std::abs(zd) > 1.0e-5f) && !(std::abs(xd) > 1.0e-5f))
    return std::nullopt;
  return static_cast<float>(
             std::atan2(zd, xd) * 180.0 / std::numbers::pi) -
         90.0f;
}

} // namespace redstone
