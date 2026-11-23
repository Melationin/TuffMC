#pragma once
/// @file smooth_swimming_move_control.hpp
/// @brief 26.1 游泳与飞行移动控制器：`SmoothSwimmingMoveControl`、`FlyingMoveControl`、`SmoothSwimmingLookControl`。
///
/// 源码对照：`net.minecraft.world.entity.ai.control.{SmoothSwimmingMoveControl,FlyingMoveControl,SmoothSwimmingLookControl}`。

#include "redstone/world/entity/ai/control/look_control.hpp"
#include "redstone/world/entity/ai/control/move_control.hpp"

namespace redstone {

/// 平滑 3D 游泳移动控制器，对应原版 26.1 `SmoothSwimmingMoveControl`。
class SmoothSwimmingMoveControl : public MoveControl {
public:
  static constexpr float kFullSpeedTurnThreshold = 10.0f;
  static constexpr float kStopTurnThreshold = 60.0f;

  SmoothSwimmingMoveControl(Mob &mob, int maxTurnX, int maxTurnY,
                            float inWaterSpeedModifier,
                            float outsideWaterSpeedModifier, bool applyGravity);

  void tick(World &world) override;

private:
  static float getTurningSpeedFactor(float leftToTurn) noexcept;

  int maxTurnX_ = 0;
  int maxTurnY_ = 0;
  float inWaterSpeedModifier_ = 1.0f;
  float outsideWaterSpeedModifier_ = 1.0f;
  bool applyGravity_ = false;
};

/// 飞行移动控制器，对应原版 26.1 `FlyingMoveControl`。
class FlyingMoveControl : public MoveControl {
public:
  FlyingMoveControl(Mob &mob, int maxTurn, bool hoversInPlace);

  void tick(World &world) override;

private:
  int maxTurn_ = 0;
  bool hoversInPlace_ = false;
};

/// 平滑游泳视线控制器，对应原版 26.1 `SmoothSwimmingLookControl`。
class SmoothSwimmingLookControl : public LookControl {
public:
  static constexpr int kHeadTiltX = 10;
  static constexpr int kHeadTiltY = 20;

  SmoothSwimmingLookControl(Mob &mob, int maxYRotFromCenter);

  void tick(World &world) override;

private:
  int maxYRotFromCenter_ = 0;
};

} // namespace redstone
