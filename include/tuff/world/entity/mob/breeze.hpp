#pragma once
/// @file breeze.hpp
/// @brief 26.1 旋风人实体（`minecraft:breeze`），对应原版 `net.minecraft.world.entity.monster.breeze.Breeze` 及 `BreezeAi`。

#include "tuff/world/entity/ai/brain/brain.hpp"
#include "tuff/world/entity/mob/monster.hpp"

#include <cstdint>
#include <string_view>

namespace tuff {

/// 26.1 旋风人实体（`minecraft:breeze`），对应 `Breeze.java`、`BreezeAi.java`、`LongJump.java`、`Slide.java`、`Shoot.java`、`ShootWhenStuck.java`。
/// 支持：非风弹弹射物 `REVERSE` 偏转、同族伤害免疫、蓄力跳跃（`LongJump`）、侧向滑步（`Slide`）与发射 `BreezeWindCharge`。
class Breeze final : public Monster {
public:
  static constexpr double kInnerCircleRadius = 4.0;
  static constexpr double kMiddleCircleRadius = 8.0;
  static constexpr double kOuterCircleRadius = 24.0;

  explicit Breeze(std::string_view typeId = "minecraft:breeze");
  ~Breeze() override = default;

  Brain &brain() noexcept { return brain_; }
  const Brain &brain() const noexcept { return brain_; }

  double getFiringYPosition() const noexcept {
    return position.y + static_cast<double>(dimensions().height) / 2.0 + 0.3;
  }

  bool withinInnerCircleRange(Vec3 target) const noexcept;
  bool discardFriction() const noexcept { return discardFriction_; }
  void setDiscardFriction(bool value) noexcept { discardFriction_ = value; }

  ProjectileDeflection
  deflection(const Projectile &projectile) const override;
  bool canAttack(const LivingEntity &target) const override;
  bool canAttack(World &world, const LivingEntity &target) const override;
  bool hurtServer(World &world, const DamageSource &source,
                  float damage) override;
  bool causeFallDamage(World &world, double fallDistance,
                       float damageMultiplier, DamageKind kind) override;
  int getMaxHeadYRot() const override { return 30; }
  int getHeadRotSpeed() const override { return 25; }
  double getFluidJumpThreshold() const override { return eyeHeight(); }

  void tick(World &world) override;
  MovementEmission getMovementEmission() const override {
    return MovementEmission::Events;
  }
  void customServerAiStep(World &world) override;

protected:
  void registerGoals() override {}

private:
  void initBrain();

  Brain brain_;
  bool discardFriction_ = false;
  int soundTick_ = 0;
};

} // namespace tuff
