#pragma once
#include "tuff/world/entity/mob/pathfinder_mob.hpp"
/// @file ageable_mob.hpp
/// @brief 定义可成长生物体系（`AgeableMob`、`Animal`、`CatOcelot`）。

#include <memory>
#include <string_view>

namespace tuff {

class ServerPlayer;

/// 支持年龄与幼体形态的生物基类，持有槽位 16 幼体、槽位 17 年龄锁定（26.1 `AGE_LOCKED`）与 `Age` NBT 持久化。
class AgeableMob : public PathfinderMob {
public:
  static constexpr std::uint8_t kDataAgeLockedId = 17;

  explicit AgeableMob(std::string_view typeId);

  void setAge(int newAge) override;
  EntityDimensions getDimensions(Pose pose) const override;
  void syncDataFields() override;
  void aiStep(World &world) override;
  using PathfinderMob::finalizeSpawn;
  SpawnGroupData finalizeSpawn(Random &random, float specialMultiplier,
                               SpawnGroupData groupData,
                               EntitySpawnReason reason) override;
  void addAdditionalSaveData(nbt::Tag &compound) const override;
  void readAdditionalSaveData(const nbt::Tag &compound) override;

  bool interact(World &world, ServerPlayer &player) override;
  bool isAgeLocked() const { return entityData_.get<bool>(kDataAgeLockedId); }
  bool canAgeUp() const { return isBaby() && !isAgeLocked(); }
  void setAgeLocked(bool locked) { entityData_.set(kDataAgeLockedId, locked); }
  void ageUp(int seconds, bool forced = false);
  static int getSpeedUpSecondsWhenFeeding(int ticksUntilAdult);

protected:
  bool isAllowedAdditionalSaveField(std::string_view name) const override;
  int forcedAge_ = 0;
  int forcedAgeTimer_ = 0;
  int ageLockCooldown_ = 0;
};

/// 被动动物基类（`Creature` 分类），默认不因距离过远而自然清除。
class Animal : public AgeableMob {
public:
  explicit Animal(std::string_view typeId);

  bool removeWhenFarAway(double distSqr) const override;
  int getBaseExperienceReward(World &world) const override;
  void aiStep(World &world) override;
  bool interact(World &world, ServerPlayer &player) override;
  void addAdditionalSaveData(nbt::Tag &compound) const override;
  void readAdditionalSaveData(const nbt::Tag &compound) override;

  void setInLove(World &world, const ServerPlayer *player = nullptr);
  bool isInLove() const noexcept { return inLove_ > 0; }
  int getInLoveTime() const noexcept { return inLove_; }
  void setInLoveTime(int time) noexcept { inLove_ = time; }
  virtual bool canFallInLove() const noexcept { return inLove_ <= 0; }
  void resetLove() noexcept { inLove_ = 0; }

  virtual bool isFood(const ItemStack &stack) const {
    (void)stack;
    return false;
  }
  virtual bool canMate(const Animal &other) const;
  virtual std::shared_ptr<AgeableMob>
  getBreedOffspring(World &world, const AgeableMob &partner);
  virtual void spawnChildFromBreeding(World &world, Animal &partner);

protected:
  void registerGoals() override;
  void finishBreeding(World &world, Animal &partner);
  virtual void usePlayerItem(World &world, ServerPlayer &player,
                             const ItemStack &held);
  void actuallyHurt(World &world, const DamageSource &source,
                    float damage) override;
  bool isAllowedAdditionalSaveField(std::string_view name) const override;

  int inLove_ = 0;
  std::optional<EntityUuid> loveCause_;
};

/// 猫与豹猫子类（`minecraft:cat` / `minecraft:ocelot`），未驯服且存活超过 2400 刻后可按距离清除。
class CatOcelot final : public Animal {
public:
  explicit CatOcelot(std::string_view typeId);

  bool removeWhenFarAway(double distSqr) const override;
};

class TemptGoal;

/// 炽足兽（`minecraft:strider`），对应 26.1 `Strider.java`：
/// 岩浆表面行走/漂浮、离开温暖方块颤抖减速（`kDataSuffocating = 19`）、
/// 怕水/雨受伤、诡异菌繁殖与引诱、以及岩浆内无阻挡生成。
class Strider final : public Animal {
public:
  static constexpr std::uint8_t kDataBoostTime = 18;
  static constexpr std::uint8_t kDataSuffocating = 19;
  static constexpr std::string_view kSuffocatingModifierId =
      "minecraft:suffocating";

  explicit Strider(std::string_view typeId = "minecraft:strider");

  bool fireImmune() const override { return true; }
  bool isSensitiveToWater() const override { return true; }
  bool canStandOnFluid(const FluidState &fluid) const override;
  float getWalkTargetValue(World &world, Pos pos) const override;
  bool checkSpawnObstruction(World &world) const override;

  bool isSuffocating() const;
  void setSuffocating(bool suffocating);
  int boostTime() const;
  void setBoostTime(int ticks);

  bool isFood(const ItemStack &stack) const override;
  std::shared_ptr<AgeableMob>
  getBreedOffspring(World &world, const AgeableMob &partner) override;

  void tick(World &world) override;
  float computeNextStep() const override {
    return static_cast<float>(moveDist) + 0.6f;
  }
  void travel(World &world, Vec3 input) override;
  void checkFallDamage(World &world, double ya, bool onGroundNow) override;
  void syncDataFields() override;

protected:
  void registerGoals() override;
  std::unique_ptr<PathNavigation> createNavigation() override;

private:
  void floatStrider(World &world);

  TemptGoal *temptGoal_ = nullptr;
};

} // namespace tuff
