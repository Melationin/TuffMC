#pragma once
/// @file move_control.hpp
/// @brief 26.1 生物移动控制器 `MoveControl`。
///
/// 源码对照：`net.minecraft.world.entity.ai.control.MoveControl`。

#include <cstdint>

namespace redstone {

class Mob;
class World;

/// 生物移动控制器，对应原版 26.1 `net.minecraft.world.entity.ai.control.MoveControl`。
class MoveControl {
public:
  enum class Operation : std::uint8_t {
    Wait = 0,
    MoveTo,
    Strafe,
    Jump,
  };

  static constexpr float kMinSpeed = 5.0e-4f;
  static constexpr float kMinSpeedSqr = 2.5000003e-7f;
  static constexpr int kMaxTurn = 90;

  explicit MoveControl(Mob &mob);
  virtual ~MoveControl() = default;

  bool hasWanted() const noexcept { return operation_ == Operation::MoveTo; }
  double getSpeedModifier() const noexcept { return speedModifier_; }
  Operation operation() const noexcept { return operation_; }

  virtual void setWantedPosition(double x, double y, double z,
                                 double speedModifier);
  void strafe(float forwards, float right);
  virtual void tick(World &world);

  double getWantedX() const noexcept { return wantedX_; }
  double getWantedY() const noexcept { return wantedY_; }
  double getWantedZ() const noexcept { return wantedZ_; }
  void setWait() noexcept { operation_ = Operation::Wait; }

protected:
  bool isWalkable(World &world, float dx, float dz) const;
  float rotlerp(float a, float b, float max) const noexcept;

  Mob &mob_;
  double wantedX_ = 0.0;
  double wantedY_ = 0.0;
  double wantedZ_ = 0.0;
  double speedModifier_ = 0.0;
  float strafeForwards_ = 0.0f;
  float strafeRight_ = 0.0f;
  Operation operation_ = Operation::Wait;
};

} // namespace redstone
