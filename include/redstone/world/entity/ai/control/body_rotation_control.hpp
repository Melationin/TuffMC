#pragma once
/// @file body_rotation_control.hpp
/// @brief 26.1 生物躯干朝向控制器 `BodyRotationControl`。
///
/// 源码对照：`net.minecraft.world.entity.ai.control.BodyRotationControl`。

namespace redstone {

class Mob;

/// 生物躯干朝向控制器，对应原版 26.1 `BodyRotationControl`。
class BodyRotationControl {
public:
  static constexpr int kHeadStableAngle = 15;
  static constexpr int kDelayUntilStartingToFaceForward = 10;
  static constexpr int kHowLongItTakesToFaceForward = 10;

  explicit BodyRotationControl(Mob &mob);
  virtual ~BodyRotationControl() = default;

  virtual void clientTick();

  int headStableTime() const noexcept { return headStableTime_; }
  float lastStableYHeadRot() const noexcept { return lastStableYHeadRot_; }

private:
  void rotateBodyIfNecessary();
  void rotateHeadIfNecessary();
  void rotateHeadTowardsFront();
  bool notCarryingMobPassengers() const;
  bool isMoving() const;

  Mob &mob_;
  int headStableTime_ = 0;
  float lastStableYHeadRot_ = 0.0f;
};

} // namespace redstone
