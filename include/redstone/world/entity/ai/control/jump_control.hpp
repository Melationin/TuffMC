#pragma once
/// @file jump_control.hpp
/// @brief 26.1 生物跳跃控制器 `JumpControl`。
///
/// 源码对照：`net.minecraft.world.entity.ai.control.JumpControl`。

namespace redstone {

class Mob;

/// 生物跳跃控制器，对应原版 26.1 `net.minecraft.world.entity.ai.control.JumpControl`。
class JumpControl {
public:
  explicit JumpControl(Mob &mob);
  virtual ~JumpControl() = default;

  void jump() noexcept { jump_ = true; }
  virtual void tick();

  bool wantsJump() const noexcept { return jump_; }

protected:
  Mob &mob_;
  bool jump_ = false;
};

} // namespace redstone
