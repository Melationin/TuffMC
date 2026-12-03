#pragma once
/// @file golems.hpp
/// @brief 26.1 主世界波次 O-3 傀儡生物：`IronGolem` 与 `SnowGolem`。
///
/// 源码对照：`net.minecraft.world.entity.animal.golem.{AbstractGolem,IronGolem,SnowGolem}`。

#include "tuff/world/entity/ai/goal/ranged_and_special_goals.hpp"
#include "tuff/world/entity/mob/neutral_mob.hpp"

#include <cstdint>
#include <string_view>

namespace tuff {

class ServerPlayer;

/// 铁傀儡实体（`minecraft:iron_golem`），对应原版 26.1 `IronGolem.java`。
// TODO: Village defense goals (DefendVillageTargetGoal, MoveBackToVillageGoal,
// GolemRandomStrollInVillageGoal, OfferFlowerGoal) once Village/Gossip systems exist.
class IronGolem final : public PathfinderMob {
public:
  static constexpr std::uint8_t kDataFlagsId = 16;
  static constexpr std::int8_t kFlagPlayerCreated = 1;
  static constexpr float kIronIngotHealAmount = 25.0f;

  explicit IronGolem(std::string_view typeId = "minecraft:iron_golem");

  bool isPlayerCreated() const;
  void setPlayerCreated(bool value);
  int attackAnimationTick() const noexcept { return attackAnimationTick_; }
  int offerFlowerTick() const noexcept { return offerFlowerTick_; }

  NeutralMobState &angerState() noexcept { return anger_; }
  const NeutralMobState &angerState() const noexcept { return anger_; }

  bool removeWhenFarAway(double distSqr) const override {
    (void)distSqr;
    return false;
  }
  bool causeFallDamage(World &world, double distance, float damageMultiplier,
                       DamageKind kind) override;
  bool canBreatheUnderwater() const override { return true; }
  bool canAttack(World &world, const LivingEntity &target) const override;
  bool canAttack(const LivingEntity &target) const override;
  bool doHurtTarget(World &world, Entity &target) override;
  bool interact(World &world, ServerPlayer &player) override;
  void aiStep(World &world) override;
  void offerFlower(World &world, bool offer);

  void syncDataFields() override;
  void addAdditionalSaveData(nbt::Tag &compound) const override;
  void readAdditionalSaveData(const nbt::Tag &compound) override;

protected:
  void registerGoals() override;
  void doPush(Entity &other) override;
  bool isAllowedAdditionalSaveField(std::string_view name) const override;

private:
  NeutralMobState anger_;
  int attackAnimationTick_ = 0;
  int offerFlowerTick_ = 0;
};

/// 雪傀儡实体（`minecraft:snow_golem`），对应原版 26.1 `SnowGolem.java`。
class SnowGolem final : public PathfinderMob, public RangedAttackMob {
public:
  static constexpr std::uint8_t kDataPumpkinId = 16;
  static constexpr std::int8_t kFlagPumpkin = 16;

  explicit SnowGolem(std::string_view typeId = "minecraft:snow_golem");

  bool hasPumpkin() const;
  void setPumpkin(bool pumpkin);

  bool removeWhenFarAway(double distSqr) const override {
    (void)distSqr;
    return false;
  }
  bool isSensitiveToWater() const override { return true; }
  void aiStep(World &world) override;
  bool interact(World &world, ServerPlayer &player) override;
  void performRangedAttack(World &world, LivingEntity &target,
                           float distanceFactor) override;

  void syncDataFields() override;
  void addAdditionalSaveData(nbt::Tag &compound) const override;
  void readAdditionalSaveData(const nbt::Tag &compound) override;

protected:
  void registerGoals() override;
  bool isAllowedAdditionalSaveField(std::string_view name) const override;
};

} // namespace tuff
