#pragma once
#include "tuff/world/entity/mob_base.hpp"
/// @file slime.hpp
/// @brief 定义史莱姆家族体系（`Slime`、`MagmaCube`）。

namespace tuff {

class Slime;

/// 史莱姆跳跃移动控制器，对应原版 26.1 `Slime.SlimeMoveControl`。
class SlimeMoveControl final : public MoveControl {
public:
  explicit SlimeMoveControl(Slime &slime);

  void setDirection(float yRot, bool isAggressive) noexcept;
  void setWantedMovement(double speedModifier) noexcept;
  void tick(World &world) override;

private:
  float yRot_ = 0.0f;
  int jumpDelay_ = 0;
  Slime &slime_;
  bool isAggressive_ = false;
};

/// 史莱姆实体（`minecraft:slime`），持有槽位 16 尺寸同步字段、尺寸属性联动与 0-based `Size` NBT 持久化。
class Slime : public Mob {
public:
  explicit Slime(std::string_view typeId = "minecraft:slime");

  void setSize(int newSize, bool updateHealth) override;
  EntityDimensions getDimensions(Pose pose) const override;
  void syncDataFields() override;
  void tick(World &world) override;
  void onRemovedFromWorld(World &world) override;
  using Mob::push;
  void push(Entity &other) override;
  void playerTouch(World &world, ServerPlayer &player) override;
  using Mob::finalizeSpawn;
  SpawnGroupData finalizeSpawn(Random &random, float specialMultiplier,
                               SpawnGroupData groupData,
                               EntitySpawnReason reason) override;
  void addAdditionalSaveData(nbt::Tag &compound) const override;
  void readAdditionalSaveData(const nbt::Tag &compound) override;

  bool isTiny() const noexcept { return size <= 1; }
  virtual bool isDealsDamage() const noexcept {
    return !isTiny() && isEffectiveAi();
  }
  virtual float getAttackDamage() const {
    return static_cast<float>(attributeValue(AttributeId::AttackDamage));
  }
  virtual int getJumpDelay(World &world) const;

protected:
  void registerGoals() override;
  std::unique_ptr<MoveControl> createMoveControl() override;
  void pushEntities(World &world) override;
  void dealDamage(World &world, LivingEntity &target);
  void splitOnDeath(World &world);

private:
  bool didSplit_ = false;
};

/// 岩浆怪实体（`minecraft:magma_cube`），覆写 `setSize` 以按 `size * 3.0` 同步护甲值。
class MagmaCube final : public Slime {
public:
  explicit MagmaCube(std::string_view typeId = "minecraft:magma_cube");

  void setSize(int newSize, bool updateHealth) override;
  bool isDealsDamage() const noexcept override { return isEffectiveAi(); }
  float getAttackDamage() const override {
    return Slime::getAttackDamage() + 2.0f;
  }
  int getJumpDelay(World &world) const override {
    return Slime::getJumpDelay(world) * 4;
  }
};

} // namespace tuff
