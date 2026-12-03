#pragma once
/// @file flying_and_witch.hpp
/// @brief 26.1 主世界波次 O-2 飞行/环境与魔法生物：`Bat`、`Phantom`、`Witch`。
///
/// 源码对照：`net.minecraft.world.entity.ambient.Bat`、
/// `net.minecraft.world.entity.monster.Phantom` 与
/// `net.minecraft.world.entity.monster.Witch`。

#include "tuff/world/entity/ai/goal/ranged_and_special_goals.hpp"

#include <cstdint>
#include <memory>
#include <optional>
#include <string_view>

namespace tuff {

/// 蝙蝠实体（`minecraft:bat`），对应原版 26.1 `Bat.java`。
/// 支持倒挂休息标志（槽位 16）、玩家靠近/上方失去导体/受击唤醒以及洞穴随机飞行转向。
class Bat final : public Mob {
public:
  static constexpr std::uint8_t kDataIdFlags = 16;
  static constexpr std::int8_t kFlagResting = 1;

  explicit Bat(std::string_view typeId = "minecraft:bat");

  bool isResting() const {
    return (entityData_.get<std::int8_t>(kDataIdFlags) & kFlagResting) != 0;
  }
  void setResting(bool value);

  bool isFlapping() const override { return !isResting() && tickCount % 10 == 0; }
  MovementEmission getMovementEmission() const override {
    return MovementEmission::Events;
  }
  bool isPushable() const override { return false; }
  void doPush(Entity &other) override { (void)other; }
  void pushEntities(World &world) override { (void)world; }
  bool isIgnoringBlockTriggers() const override { return true; }
  bool causeFallDamage(World &world, double distance, float damageMultiplier,
                       DamageKind kind) override {
    (void)world;
    (void)distance;
    (void)damageMultiplier;
    (void)kind;
    return false;
  }
  void checkFallDamage(World &world, double ya, bool onGroundNow) override {
    (void)world;
    (void)ya;
    (void)onGroundNow;
  }

  void tick(World &world) override;
  void customServerAiStep(World &world) override;
  bool hurtServer(World &world, const DamageSource &source,
                  float amount) override;
  void syncDataFields() override;
  void addAdditionalSaveData(nbt::Tag &compound) const override;
  void readAdditionalSaveData(const nbt::Tag &compound) override;

protected:
  bool isAllowedAdditionalSaveField(std::string_view name) const override;

private:
  std::optional<Pos> targetPosition_;
};

/// 幻翼实体（`minecraft:phantom`），对应原版 26.1 `Phantom.java`。
/// 支持无重力飞行移动控制、盘旋/俯冲阶段切换、锚点持久化、尺寸与攻击力联动及日光自燃。
class Phantom final : public Mob {
public:
  static constexpr std::uint8_t kDataIdSize = 16;

  enum class AttackPhase : std::uint8_t {
    Circle = 0,
    Swoop = 1,
  };

  explicit Phantom(std::string_view typeId = "minecraft:phantom");

  int getPhantomSize() const { return entityData_.get<int>(kDataIdSize); }
  void setPhantomSize(int size);

  AttackPhase attackPhase() const noexcept { return attackPhase_; }
  void setAttackPhase(AttackPhase phase) noexcept { attackPhase_ = phase; }
  const Vec3 &moveTargetPoint() const noexcept { return moveTargetPoint_; }
  void setMoveTargetPoint(const Vec3 &point) noexcept {
    moveTargetPoint_ = point;
  }
  const std::optional<Pos> &anchorPoint() const noexcept {
    return anchorPoint_;
  }
  void setAnchorPoint(std::optional<Pos> pos) noexcept { anchorPoint_ = pos; }

  int getUniqueFlapTickOffset() const noexcept { return id * 3; }
  bool isFlapping() const override {
    return (getUniqueFlapTickOffset() + tickCount) % 25 == 0;
  }
  bool onClimbable(World &world) override {
    (void)world;
    return false;
  }
  bool causeFallDamage(World &world, double distance, float damageMultiplier,
                       DamageKind kind) override {
    (void)world;
    (void)distance;
    (void)damageMultiplier;
    (void)kind;
    return false;
  }
  void checkFallDamage(World &world, double ya, bool onGroundNow) override {
    (void)world;
    (void)ya;
    (void)onGroundNow;
  }

  void aiStep(World &world) override;
  void travel(World &world, Vec3 input) override;
  EntityDimensions getDimensions(Pose pose) const override;
  void syncDataFields() override;
  using Mob::finalizeSpawn;
  SpawnGroupData finalizeSpawn(World &world, SpawnGroupData groupData,
                               EntitySpawnReason reason) override;
  SpawnGroupData finalizeSpawn(Random &random, float specialMultiplier,
                               SpawnGroupData groupData,
                               EntitySpawnReason reason) override;
  void addAdditionalSaveData(nbt::Tag &compound) const override;
  void readAdditionalSaveData(const nbt::Tag &compound) override;

protected:
  void onSyncedDataUpdated(std::uint8_t id) override;
  void registerGoals() override;
  std::unique_ptr<MoveControl> createMoveControl() override;
  std::unique_ptr<LookControl> createLookControl() override;
  std::unique_ptr<BodyRotationControl> createBodyControl() override;
  bool isAllowedAdditionalSaveField(std::string_view name) const override;

private:
  void updatePhantomSizeInfo();

  Vec3 moveTargetPoint_{};
  std::optional<Pos> anchorPoint_;
  AttackPhase attackPhase_ = AttackPhase::Circle;
};

/// 女巫实体（`minecraft:witch`），对应原版 26.1 `Witch.java`。
/// 支持自饮药水（水肺/抗火/治疗/迅捷与饮用减速）、85% 魔法减伤以及投掷 `ThrownPotion` 远程攻击，继承 `Raider` 以参与袭击波次与治疗友方袭击者。
class Witch final : public Raider, public RangedAttackMob {
public:
  static constexpr std::uint8_t kDataUsingItem = 17;
  static constexpr std::string_view kSpeedModifierDrinkingId =
      "minecraft:drinking";

  explicit Witch(std::string_view typeId = "minecraft:witch");

  bool isUsingItem() const { return entityData_.get<bool>(kDataUsingItem); }
  void setUsingItem(bool usingItem) {
    entityData_.set(kDataUsingItem, usingItem);
  }
  bool isDrinkingPotion() const { return isUsingItem(); }
  int usingTime() const noexcept { return usingTime_; }

  bool canBeLeader() const noexcept override { return false; }
  void applyRaidBuffs(World &world, int wave, bool always) override {
    (void)world;
    (void)wave;
    (void)always;
  }
  using Raider::finalizeSpawn;
  SpawnGroupData finalizeSpawn(World &world, SpawnGroupData groupData,
                               EntitySpawnReason reason) override;

  void aiStep(World &world) override;
  bool hurtServer(World &world, const DamageSource &source,
                  float amount) override;
  void performRangedAttack(World &world, LivingEntity &target,
                           float distanceFactor) override;
  void syncDataFields() override;

protected:
  void registerGoals() override;
  float getDamageAfterMagicAbsorb(const DamageSource &source,
                                  float damage) override;

private:
  enum class SelfPotionKind : std::uint8_t {
    None = 0,
    WaterBreathing,
    FireResistance,
    Healing,
    Swiftness,
  };

  int usingTime_ = 0;
  SelfPotionKind pendingPotion_ = SelfPotionKind::None;
  bool lastDamageWasFire_ = false;
  int lastFireDamageTick_ = -1000;
};

} // namespace tuff
