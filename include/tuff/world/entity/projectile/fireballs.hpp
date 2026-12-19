#pragma once
/// @file fireballs.hpp
/// @brief 26.1 下界火球弹射物体系（`AbstractHurtingProjectile`、`Fireball`、`SmallFireball`、`LargeFireball`）。
///
/// 源码对照：`net.minecraft.world.entity.projectile.hurtingprojectile.{AbstractHurtingProjectile,Fireball,SmallFireball,LargeFireball}`。

#include "tuff/world/entity/entity_base.hpp"
#include "tuff/world/entity/projectile/projectile.hpp"

#include <cstdint>
#include <string>

namespace tuff {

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
  void onDeflection(bool byAttack) override;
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

/// 凋灵之首弹射物（`minecraft:wither_skull`），对应原版 26.1 `WitherSkull.java`。
/// 区分普通黑色凋灵头与高爆破力蓝色凋灵头（槽位 8 `DATA_DANGEROUS` / `dangerous` NBT），
/// 命中造成伤害与凋灵效果（击杀时治疗发射者 5 点生命）并触发半径 1.0 爆炸。
class WitherSkull final : public AbstractHurtingProjectile {
public:
  static constexpr std::uint8_t kDataDangerousId = 8;

  WitherSkull();

  bool isDangerous() const;
  void setDangerous(bool value);

  bool shouldBurn() const override { return false; }
  float getBlockExplosionResistance(const World &world, Pos pos,
                                    const BlockState &state,
                                    const FluidState &fluid,
                                    float resistance) const override;
  bool shouldBlockExplode(const World &world, Pos pos, const BlockState &state,
                          float power) const override;
  void syncDataFields() override;
  void addAdditionalSaveData(nbt::Tag &compound) const override;
  void readAdditionalSaveData(const nbt::Tag &compound) override;

protected:
  double getInertia() const override {
    return isDangerous() ? 0.73 : AbstractHurtingProjectile::getInertia();
  }
  void onHitEntity(World &world, const EntityHitResult &hit) override;
  void onHitBlock(World &world, const BlockHitResult &hit) override;

private:
  void explodeAndDiscard(World &world);
};

/// 末影龙火球（`minecraft:dragon_fireball`），对应原版 26.1 `DragonFireball.java`。
/// 不可反弹且不燃烧，命中非发射者实体或方块后在命中点生成持续 600 刻的龙息滞留区域效果云并消失。
class DragonFireball final : public AbstractHurtingProjectile {
public:
  static constexpr float kSplashRange = 4.0f;

  DragonFireball();
  DragonFireball(World &world, LivingEntity &shooter, Vec3 direction);

  bool shouldBurn() const override { return false; }

protected:
  void onHitEntity(World &world, const EntityHitResult &hit) override;
  void onHitBlock(World &world, const BlockHitResult &hit) override;

private:
  void spawnCloudAndDiscard(World &world);
};

} // namespace tuff
