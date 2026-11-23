#pragma once
/// @file fireballs.hpp
/// @brief 26.1 下界火球弹射物体系（`AbstractHurtingProjectile`、`Fireball`、`SmallFireball`、`LargeFireball`）。
///
/// 源码对照：`net.minecraft.world.entity.projectile.hurtingprojectile.{AbstractHurtingProjectile,Fireball,SmallFireball,LargeFireball}`。

#include "redstone/world/entity/entity.hpp"
#include "redstone/world/entity/projectile/projectile.hpp"

#include <cstdint>
#include <string>

namespace redstone {

/// 加速型飞行弹射物基类，对应原版 26.1 `AbstractHurtingProjectile`。
/// 沿飞行方向以 `accelerationPower_` 持续加速并叠加阻力（空气 0.95 / 水中 0.8）。
class AbstractHurtingProjectile : public Projectile {
public:
  static constexpr double kInitialAccelerationPower = 0.1;

  explicit AbstractHurtingProjectile(std::string typeName);

  double accelerationPower() const noexcept { return accelerationPower_; }
  void setAccelerationPower(double power) noexcept {
    accelerationPower_ = power;
  }

  void assignDirectionalMovement(Vec3 dir, double accelerationPower);

  virtual bool shouldBurn() const { return true; }
  virtual bool isDeflectable() const { return false; }

  bool isPickable() const override { return isDeflectable() && !isRemoved(); }
  bool hurtServer(World &world, const DamageSource &source,
                  float damage) override;
  void tick(World &world) override;
  void addAdditionalSaveData(nbt::Tag &compound) const override;
  void readAdditionalSaveData(const nbt::Tag &compound) override;

protected:
  virtual double getInertia() const { return 0.95; }
  virtual double getLiquidInertia() const { return 0.8; }

  double accelerationPower_ = kInitialAccelerationPower;
};

/// 携带物品展示栈（默认 `minecraft:fire_charge`）的火球基类，对应原版 26.1 `Fireball`。
class Fireball : public AbstractHurtingProjectile {
public:
  static constexpr std::uint8_t kDataItemStackId = 8;

  explicit Fireball(std::string typeName);

  void setItem(const ItemStack &stack);
  ItemStack getItem() const;

  void syncDataFields() override;
  void addAdditionalSaveData(nbt::Tag &compound) const override;
  void readAdditionalSaveData(const nbt::Tag &compound) override;

private:
  static ItemStack defaultFireballItem();
};

/// 小火球（`minecraft:small_fireball`），由烈焰人或发射器发射：点燃并伤害命中实体，或引燃命中方块表面。
class SmallFireball final : public Fireball {
public:
  SmallFireball();

protected:
  void onHitEntity(World &world, const EntityHitResult &hit) override;
  void onHitBlock(World &world, const BlockHitResult &hit) override;
};

/// 恶魂大火球（`minecraft:fireball`），可被攻击反弹并改写发射者；命中时造成直击伤害与地形爆炸。
class LargeFireball final : public Fireball {
public:
  LargeFireball();
  explicit LargeFireball(int explosionPower);

  int explosionPower() const noexcept { return explosionPower_; }
  void setExplosionPower(int power) noexcept { explosionPower_ = power; }

  bool isDeflectable() const override { return true; }
  bool shouldBlockExplode(const World &world, Pos pos, const BlockState &state,
                          float power) const override;
  void addAdditionalSaveData(nbt::Tag &compound) const override;
  void readAdditionalSaveData(const nbt::Tag &compound) override;

protected:
  void onHitEntity(World &world, const EntityHitResult &hit) override;
  void onHitBlock(World &world, const BlockHitResult &hit) override;

private:
  void explodeAndDiscard(World &world);

  int explosionPower_ = 1;
};

} // namespace redstone
