#pragma once
#include "tuff/world/entity/mob/ageable_mob.hpp"
#include "tuff/world/entity/mob/monster.hpp"
/// @file nether_mobs.hpp
/// @brief 26.1 下界波次 N-1 生物实体：`Blaze`、`Ghast`、`WitherSkeleton`、`ZombifiedPiglin`、`Hoglin`。
///
/// 源码对照：`net.minecraft.world.entity.monster.{Blaze,Ghast}`、
/// `net.minecraft.world.entity.monster.skeleton.WitherSkeleton`、
/// `net.minecraft.world.entity.monster.zombie.ZombifiedPiglin` 与
/// `net.minecraft.world.entity.monster.hoglin.{Hoglin,HoglinBase}`。

#include "tuff/world/entity/ai/brain/brain.hpp"
#include "tuff/world/entity/mob_base.hpp"
#include "tuff/world/entity/mob/neutral_mob.hpp"
#include "tuff/world/entity/mob/overworld_monsters.hpp"

#include <cstdint>
#include <memory>
#include <string_view>

namespace tuff {

/// 烈焰人（`minecraft:blaze`），对应原版 26.1 `Blaze.java`。
/// 支持缓降、接近/悬停目标高度偏置、蓄力燃火标识（槽位 16）与三连发 `SmallFireball` 攻击。
class Blaze final : public Monster {
public:
  static constexpr std::uint8_t kDataFlagsId = 16;
  static constexpr std::int8_t kFlagCharged = 1;

  explicit Blaze(std::string_view typeId = "minecraft:blaze");

  bool isSensitiveToWater() const override { return true; }
  bool fireImmune() const override { return true; }

  bool isCharged() const;
  void setCharged(bool charged);

  void aiStep(World &world) override;
  void customServerAiStep(World &world) override;
  void syncDataFields() override;

protected:
  void registerGoals() override;

private:
  float allowedHeightOffset_ = 0.5f;
  int nextHeightOffsetChangeTick_ = 0;
};

/// 恶魂（`minecraft:ghast`），对应原版 26.1 `Ghast.java`。
/// 支持无重力飞行移动控制、蓄力发射 `LargeFireball`、反弹火球秒杀以及 `ExplosionPower` NBT 持久化。
class Ghast final : public Mob {
public:
  static constexpr std::uint8_t kDataIsCharging = 16;

  explicit Ghast(std::string_view typeId = "minecraft:ghast");

  bool fireImmune() const override { return true; }

  bool isCharging() const;
  void setCharging(bool charging);
  int getExplosionPower() const noexcept { return explosionPower_; }
  void setExplosionPower(int power) noexcept { explosionPower_ = power; }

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

  void travel(World &world, Vec3 input) override;
  bool hurtServer(World &world, const DamageSource &source,
                  float damage) override;
  int getMaxSpawnClusterSize() const override { return 1; }
  void syncDataFields() override;
  void addAdditionalSaveData(nbt::Tag &compound) const override;
  void readAdditionalSaveData(const nbt::Tag &compound) override;

protected:
  void registerGoals() override;
  std::unique_ptr<MoveControl> createMoveControl() override;
  bool isAllowedAdditionalSaveField(std::string_view name) const override;

private:
  int explosionPower_ = 1;
};

/// 凋灵骷髅（`minecraft:wither_skeleton`），对应原版 26.1 `WitherSkeleton.java`。
/// 防火耐晒、免疫凋灵效果、默认持石剑近战并附加 10 秒凋灵效果，且主动攻击猪灵与猪灵蛮兵。
class WitherSkeleton final : public AbstractSkeleton {
public:
  explicit WitherSkeleton(
      std::string_view typeId = "minecraft:wither_skeleton");

  bool fireImmune() const override { return true; }
  bool isSunSensitive() const override { return false; }
  bool canBeAffected(MobEffectId id) const override;
  bool doHurtTarget(World &world, Entity &target) override;

  using AbstractSkeleton::finalizeSpawn;
  SpawnGroupData finalizeSpawn(World &world, SpawnGroupData groupData,
                               EntitySpawnReason reason) override;
  SpawnGroupData finalizeSpawn(Random &random, float specialMultiplier,
                               SpawnGroupData groupData,
                               EntitySpawnReason reason) override;

protected:
  void registerGoals() override;
  void populateDefaultEquipmentSlots(Random &random,
                                     float specialMultiplier) override;
  std::shared_ptr<Arrow> getArrow(World &world, float distanceFactor) override;
};

/// 僵尸猪灵（`minecraft:zombified_piglin`），对应原版 26.1 `ZombifiedPiglin.java`。
/// 中立持久仇恨、群体激怒传播（`alertOthers`）、激怒移速加成（+0.05 `minecraft:attacking`）与防火不畏日光。
class ZombifiedPiglin final : public Zombie {
public:
  static constexpr std::string_view kSpeedModifierAttackingId =
      "minecraft:attacking";

  explicit ZombifiedPiglin(
      std::string_view typeId = "minecraft:zombified_piglin");

  bool fireImmune() const override { return true; }
  bool isSunSensitive() const override { return false; }
  EntityDimensions getDimensions(Pose pose) const override;
  void setTarget(std::shared_ptr<LivingEntity> target) override;
  void customServerAiStep(World &world) override;
  void alertOthers(World &world);

  using Zombie::finalizeSpawn;
  SpawnGroupData finalizeSpawn(Random &random, float specialMultiplier,
                               SpawnGroupData groupData,
                               EntitySpawnReason reason) override;
  void addAdditionalSaveData(nbt::Tag &compound) const override;
  void readAdditionalSaveData(const nbt::Tag &compound) override;

  NeutralMobState &angerState() noexcept { return anger_; }
  const NeutralMobState &angerState() const noexcept { return anger_; }

protected:
  void registerGoals() override;
  bool isAllowedAdditionalSaveField(std::string_view name) const override;

private:
  void maybeAlertOthers(World &world);

  NeutralMobState anger_;
  int ticksUntilNextAlert_ = 80;
};

/// 疣猪兽（`minecraft:hoglin`），对应原版 26.1 `Hoglin.java` 与 `HoglinBase.java`。
/// 支持绯红菌繁殖喂食、挑飞近战击退与实体事件 4、幼体逃跑/成体主动攻击，以及主世界 300 刻尸化计时。
class Hoglin final : public Animal {
public:
  static constexpr std::uint8_t kDataImmuneToZombification = 18;
  static constexpr int kConversionTime = 300;

  explicit Hoglin(std::string_view typeId = "minecraft:hoglin");

  bool isImmuneToZombification() const;
  void setImmuneToZombification(bool immune);
  int timeInOverworld() const noexcept { return timeInOverworld_; }
  void setTimeInOverworld(int ticks) noexcept { timeInOverworld_ = ticks; }
  bool cannotBeHunted() const noexcept { return cannotBeHunted_; }
  void setCannotBeHunted(bool value) noexcept { cannotBeHunted_ = value; }
  bool canBeHunted() const noexcept { return !isBaby() && !cannotBeHunted_; }
  bool canFallInLove() const noexcept override {
    return pacifiedTicks_ == 0 && Animal::canFallInLove();
  }
  int getAttackAnimationRemainingTicks() const noexcept {
    return attackAnimationRemainingTicks_;
  }
  bool isConverting(World &world) const;
  const std::optional<Pos> &nearestRepellent() const noexcept {
    return nearestRepellent_;
  }
  bool canAttack(World &world, const LivingEntity &target) const override;
  bool canAttack(const LivingEntity &target) const override;

  bool removeWhenFarAway(double distSqr) const override;
  bool shouldDropExperience() const override { return true; }
  int getBaseExperienceReward(World &world) const override {
    (void)world;
    return xpReward_;
  }
  float getWalkTargetValue(World &world, Pos pos) const override;
  bool isFood(const ItemStack &stack) const override;
  std::shared_ptr<AgeableMob>
  getBreedOffspring(World &world, const AgeableMob &partner) override;
  void setAge(int newAge) override;
  void tick(World &world) override;
  void aiStep(World &world) override;
  void customServerAiStep(World &world) override;
  bool doHurtTarget(World &world, Entity &target) override;

  using Animal::finalizeSpawn;
  SpawnGroupData finalizeSpawn(Random &random, float specialMultiplier,
                               SpawnGroupData groupData,
                               EntitySpawnReason reason) override;
  void syncDataFields() override;
  void addAdditionalSaveData(nbt::Tag &compound) const override;
  void readAdditionalSaveData(const nbt::Tag &compound) override;

protected:
  void registerGoals() override;
  void blockedByItem(World &world, LivingEntity &defender) override;
  bool isAllowedAdditionalSaveField(std::string_view name) const override;

private:
  void updateAttackDamageForAge();
  void updateRepellent(World &world);

  std::optional<Pos> nearestRepellent_;
  int repellentScanTicks_ = 0;
  int pacifiedTicks_ = 0;
  int timeInOverworld_ = 0;
  bool cannotBeHunted_ = false;
  int attackAnimationRemainingTicks_ = 0;
};

/// 僵尸疣猪兽（`minecraft:zoglin`），对应原版 26.1 `Zoglin.java` 与 `HoglinBase.java`。
/// 支持：40 HP / 0.3 移速 / 0.6 击退抗性 / 火焰免疫 / 亡灵治疗倒置、
/// 主动敌视除其他 `Zoglin` 与 `Creeper` 外的全部存活生物、成年挑飞近战（6.0 伤害）与幼体（0.5 伤害）`IsBaby` 同步持久化。
class Zoglin final : public Monster {
public:
  static constexpr std::uint8_t kDataBabyId = 16;
  static constexpr int kAttackInterval = 40;
  static constexpr int kBabyAttackInterval = 15;
  static constexpr int kAttackDuration = 200;

  explicit Zoglin(std::string_view typeId = "minecraft:zoglin");
  ~Zoglin() override = default;

  Brain &brain() noexcept { return brain_; }
  const Brain &brain() const noexcept { return brain_; }

  bool isAdult() const noexcept { return !isBaby(); }
  int getAttackAnimationRemainingTicks() const noexcept {
    return attackAnimationRemainingTicks_;
  }
  bool isInvertedHealAndHarm() const override { return true; }
  bool canBeLeashed() const noexcept { return true; }
  bool removeWhenFarAway(double distSqr) const override {
    (void)distSqr;
    return false;
  }

  void setBaby(bool baby) override;
  void aiStep(World &world) override;
  void customServerAiStep(World &world) override;
  bool doHurtTarget(World &world, Entity &target) override;
  bool hurtServer(World &world, const DamageSource &source,
                  float damage) override;

  using Monster::finalizeSpawn;
  SpawnGroupData finalizeSpawn(World &world, SpawnGroupData groupData,
                               EntitySpawnReason reason) override;
  SpawnGroupData finalizeSpawn(Random &random, float specialMultiplier,
                               SpawnGroupData groupData,
                               EntitySpawnReason reason) override;
  void syncDataFields() override;
  void addAdditionalSaveData(nbt::Tag &compound) const override;
  void readAdditionalSaveData(const nbt::Tag &compound) override;

protected:
  void registerGoals() override {}
  void blockedByItem(World &world, LivingEntity &defender) override;
  bool isAllowedAdditionalSaveField(std::string_view name) const override;

private:
  void initBrain();

  Brain brain_;
  int attackAnimationRemainingTicks_ = 0;
};

} // namespace tuff
