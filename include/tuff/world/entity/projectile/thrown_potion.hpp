#pragma once
/// @file thrown_potion.hpp
/// @brief 定义喷溅药水投掷物实体 `ThrownPotion`（`minecraft:splash_potion`）。
///
/// 源码对照：`net.minecraft.world.entity.projectile.throwableitemprojectile.AbstractThrownPotion`
/// 与 `ThrownSplashPotion`。

#include "tuff/world/entity/projectiles.hpp"

#include <vector>

namespace tuff {

/// 喷溅药水与喷溅水瓶实体（`minecraft:splash_potion`）。
/// 飞行重力为 0.05，命中方块或实体后对 4x2x4 包围盒内距离平方 `< 16.0` 的生物施加
/// 按距离线性衰减的状态效果、瞬时治疗/伤害或水敏伤害与灭火效果。
class ThrownPotion : public ThrowableItemProjectile {
public:
  ThrownPotion();
  explicit ThrownPotion(ItemStack stack);

  void tick(World &world) override;
  void syncDataFields() override;
  void addAdditionalSaveData(nbt::Tag &compound) const override;
  void readAdditionalSaveData(const nbt::Tag &compound) override;
  std::optional<std::pair<double, double>>
  calculateHorizontalHurtKnockbackDirection(
      const LivingEntity &victim, const DamageSource &source) const override;

  const std::vector<MobEffectInstance> &effects() const noexcept {
    return effects_;
  }
  void addEffect(MobEffectInstance effect) {
    effects_.push_back(std::move(effect));
  }
  void setEffects(std::vector<MobEffectInstance> effects) {
    effects_ = std::move(effects);
  }
  void clearEffects() noexcept { effects_.clear(); }

  bool isWater() const noexcept { return isWater_; }
  void setWater(bool water) noexcept { isWater_ = water; }

  void setItem(ItemStack stack);

protected:
  ThrownPotion(std::string_view typeId, ItemStack stack);
  double getDefaultGravity() const override { return 0.05; }
  void onHitBlock(World &world, const BlockHitResult &hit) override;
  void onHitEntity(World &world, const EntityHitResult &hit) override;
  virtual void onHitPotion(World &world, Entity *directHit, Vec3 hitLocation);

  std::vector<MobEffectInstance> effects_;
  bool isWater_ = false;

private:
  void onHitAsWater(World &world);
  void applySplash(World &world, Vec3 hitLocation);
  void applyFromItemComponents();
  void dowseFire(World &world, Pos pos);
  void finishPotionImpact(World &world, Entity *directHit, Vec3 hitLocation);
};

/// 滞留药水投掷物实体（`minecraft:lingering_potion`），命中后生成区域效果云 `AreaEffectCloud`。
class ThrownLingeringPotion final : public ThrownPotion {
public:
  ThrownLingeringPotion();
  explicit ThrownLingeringPotion(ItemStack stack);

protected:
  void onHitPotion(World &world, Entity *directHit, Vec3 hitLocation) override;
};

} // namespace tuff
