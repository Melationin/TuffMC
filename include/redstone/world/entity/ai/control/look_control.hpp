#pragma once
/// @file look_control.hpp
/// @brief 26.1 生物视线控制器 `LookControl` 与 `Control` 角度插值辅助函数。
///
/// 源码对照：`net.minecraft.world.entity.ai.control.Control`、
/// `net.minecraft.world.entity.ai.control.LookControl` 与 `Mth`。

#include "redstone/world/level/engine_types.hpp"

#include <algorithm>
#include <cmath>
#include <optional>

namespace redstone {

class Entity;
class Mob;
class World;

namespace ai_control {

/// 对应 `Mth.wrapDegrees(float)`：将角度折叠回 `[-180, 180)`。
inline float wrapDegrees(float angle) noexcept {
  float f = std::fmod(angle, 360.0f);
  if (f >= 180.0f)
    f -= 360.0f;
  if (f < -180.0f)
    f += 360.0f;
  return f;
}

/// 对应 `Mth.degreesDifference(float, float)`。
inline float degreesDifference(float fromAngle, float toAngle) noexcept {
  return wrapDegrees(toAngle - fromAngle);
}

/// 对应 `Control.rotateTowards(float, float, float)`。
inline float rotateTowards(float fromAngle, float toAngle,
                           float maxRot) noexcept {
  const float diff = degreesDifference(fromAngle, toAngle);
  const float diffClamped = std::clamp(diff, -maxRot, maxRot);
  return fromAngle + diffClamped;
}

/// 对应 `Mth.rotateIfNecessary(float, float, float)`。
inline float rotateIfNecessary(float baseAngle, float targetAngle,
                               float maxAngleDiff) noexcept {
  const float deltaAngle = degreesDifference(baseAngle, targetAngle);
  const float deltaAngleClamped =
      std::clamp(deltaAngle, -maxAngleDiff, maxAngleDiff);
  return targetAngle - deltaAngleClamped;
}

} // namespace ai_control

/// 生物头部注视控制器，对应原版 26.1 `net.minecraft.world.entity.ai.control.LookControl`。
class LookControl {
public:
  explicit LookControl(Mob &mob);
  virtual ~LookControl() = default;

  void setLookAt(Vec3 vec);
  void setLookAt(const Entity &target);
  void setLookAt(const Entity &target, float yMaxRotSpeed, float xMaxRotAngle);
  void setLookAt(double x, double y, double z);
  void setLookAt(double x, double y, double z, float yMaxRotSpeed,
                 float xMaxRotAngle);

  virtual void tick(World &world);

  bool isLookingAtTarget() const noexcept { return lookAtCooldown_ > 0; }
  double wantedX() const noexcept { return wantedX_; }
  double wantedY() const noexcept { return wantedY_; }
  double wantedZ() const noexcept { return wantedZ_; }

protected:
  virtual void clampHeadRotationToBody();
  virtual bool resetXRotOnTick() const { return true; }
  virtual bool isNavigationActive() const;
  virtual std::optional<float> getXRotD() const;
  virtual std::optional<float> getYRotD() const;

  static float rotateTowards(float fromAngle, float toAngle,
                             float maxRot) noexcept {
    return ai_control::rotateTowards(fromAngle, toAngle, maxRot);
  }

  Mob &mob_;
  float yMaxRotSpeed_ = 0.0f;
  float xMaxRotAngle_ = 0.0f;
  int lookAtCooldown_ = 0;
  double wantedX_ = 0.0;
  double wantedY_ = 0.0;
  double wantedZ_ = 0.0;
};

} // namespace redstone
