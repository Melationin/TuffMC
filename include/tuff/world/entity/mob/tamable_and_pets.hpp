#pragma once
#include "tuff/world/entity/mob/livestock.hpp"
/// @file tamable_and_pets.hpp
/// @brief 26.1 主世界波次 O-3 驯服生物、宠物与特殊动物：`TamableAnimal`、驯服相关 AI 目标、
/// `Wolf`、`Cat`、`Ocelot` 与 `Rabbit`（含 `RabbitJumpControl` / `RabbitMoveControl`）。
///
/// 源码对照：`net.minecraft.world.entity.TamableAnimal`、
/// `net.minecraft.world.entity.animal.{wolf.Wolf,feline.Cat,feline.Ocelot,rabbit.Rabbit}`
/// 以及 `net.minecraft.world.entity.ai.goal.*`。

#include "tuff/world/entity/ai/goal/goal.hpp"
#include "tuff/world/entity/ai/goal/target_goals.hpp"
#include "tuff/world/entity/mob/neutral_mob.hpp"

#include <array>
#include <cstdint>
#include <memory>
#include <optional>
#include <string_view>

namespace tuff {

class ServerPlayer;

/// 可驯服动物基类，对应原版 26.1 `net.minecraft.world.entity.TamableAnimal`。
/// 持有驯服/坐下标志（槽位 18）、主人引用（槽位 19）、主人查询、安全传送与 `"Owner"` / `"Sitting"` NBT 持久化。
class TamableAnimal : public Animal {
public:
  static constexpr std::uint8_t kDataFlagsId = 18;
  static constexpr std::uint8_t kDataOwnerUuidId = 19;
  static constexpr std::int8_t kFlagSitting = 1;
  static constexpr std::int8_t kFlagTamed = 4;
  static constexpr int kTeleportWhenDistanceIsSq = 144;

  explicit TamableAnimal(std::string_view typeId);

  bool isTame() const;
  virtual void setTame(bool tame, bool applySideEffects);
  bool isInSittingPose() const;
  void setInSittingPose(bool sitting);
  bool isOrderedToSit() const noexcept { return orderedToSit_; }
  void setOrderedToSit(bool orderedToSit) noexcept {
    orderedToSit_ = orderedToSit;
  }

  const std::optional<EntityUuid> &ownerUuid() const noexcept {
    return ownerUuid_;
  }
  void setOwnerUuid(std::optional<EntityUuid> uuid);
  void setOwner(const LivingEntity *owner);
  void tame(const ServerPlayer &player);

  std::shared_ptr<LivingEntity> getOwner(World &world) const;
  bool isOwnedBy(const LivingEntity &entity) const;

  bool canAttack(World &world, const LivingEntity &target) const override;
  bool canAttack(const LivingEntity &target) const override;
  virtual bool wantsToAttack(const LivingEntity &target,
                             const LivingEntity &owner) const {
    (void)target;
    (void)owner;
    return true;
  }

  bool unableToMoveToOwner(World &world) const;
  bool shouldTryTeleportToOwner(World &world) const;
  void tryToTeleportToOwner(World &world);

  void syncDataFields() override;
  void addAdditionalSaveData(nbt::Tag &compound) const override;
  void readAdditionalSaveData(const nbt::Tag &compound) override;

protected:
  virtual void applyTamingSideEffects() {}
  virtual bool canFlyToOwner() const { return false; }
  void feed(ServerPlayer &player, const ItemStack &stack, float healingFactor,
            float defaultHeal);
  bool isAllowedAdditionalSaveField(std::string_view name) const override;

  std::optional<EntityUuid> ownerUuid_;
  bool orderedToSit_ = false;

private:
  bool maybeTeleportTo(World &world, int x, int y, int z);
  bool canTeleportTo(World &world, Pos pos) const;
};

/// 命令坐下 AI 目标，对应原版 26.1 `SitWhenOrderedToGoal`。
class SitWhenOrderedToGoal final : public Goal {
public:
  explicit SitWhenOrderedToGoal(TamableAnimal &mob);

  bool canUse(World &world) override;
  bool canContinueToUse(World &world) override;
  void start(World &world) override;
  void stop(World &world) override;

private:
  TamableAnimal &mob_;
};

/// 驯服宠物跟随主人 AI 目标（超出 12 格安全传送），对应原版 26.1 `FollowOwnerGoal`。
class FollowOwnerGoal final : public Goal {
public:
  FollowOwnerGoal(TamableAnimal &tamable, double speedModifier,
                  float startDistance, float stopDistance);

  bool canUse(World &world) override;
  bool canContinueToUse(World &world) override;
  void start(World &world) override;
  void stop(World &world) override;
  void tick(World &world) override;

private:
  TamableAnimal &tamable_;
  std::weak_ptr<LivingEntity> owner_;
  double speedModifier_ = 1.0;
  float startDistance_ = 10.0f;
  float stopDistance_ = 2.0f;
  int timeToRecalcPath_ = 0;
  float oldWaterCost_ = 0.0f;
};

/// 主人受击反击目标，对应原版 26.1 `OwnerHurtByTargetGoal`。
class OwnerHurtByTargetGoal final : public TargetGoal {
public:
  explicit OwnerHurtByTargetGoal(TamableAnimal &tameAnimal);

  bool canUse(World &world) override;
  void start(World &world) override;

private:
  TamableAnimal &tameAnimal_;
  std::weak_ptr<LivingEntity> ownerLastHurtBy_;
  int timestamp_ = -1;
};

/// 协助主人攻击目标，对应原版 26.1 `OwnerHurtTargetGoal`。
class OwnerHurtTargetGoal final : public TargetGoal {
public:
  explicit OwnerHurtTargetGoal(TamableAnimal &tameAnimal);

  bool canUse(World &world) override;
  void start(World &world) override;

private:
  TamableAnimal &tameAnimal_;
  std::weak_ptr<LivingEntity> ownerLastHurt_;
  int timestamp_ = -1;
  int pendingTimestamp_ = -1;
  int lastTargetId_ = 0;
};

class Wolf;

/// 狼乞食歪头注视玩家目标，对应原版 26.1 `BegGoal`。
class BegGoal final : public Goal {
public:
  BegGoal(Wolf &wolf, float lookDistance);

  bool canUse(World &world) override;
  bool canContinueToUse(World &world) override;
  void start(World &world) override;
  void stop(World &world) override;
  void tick(World &world) override;

private:
  bool playerHoldingInteresting(const ServerPlayer &player) const;

  Wolf &wolf_;
  std::weak_ptr<ServerPlayer> player_;
  float lookDistance_ = 8.0f;
  int lookTime_ = 0;
};

/// 狼实体（`minecraft:wolf`），对应原版 26.1 `Wolf.java`。
// TODO: WolfVariant/WolfSoundVariant biome selection and wolf_armor durability absorption.
class Wolf final : public TamableAnimal {
public:
  static constexpr std::uint8_t kDataInterestedId = 20;
  static constexpr std::uint8_t kDataCollarColor = 21;
  static constexpr std::uint8_t kDataAngerEndTime = 22;
  static constexpr std::uint8_t kDataVariantId = 23;
  static constexpr std::uint8_t kDataSoundVariantId = 24;
  static constexpr int kDefaultCollarColor = 14; // DyeColor::RED

  explicit Wolf(std::string_view typeId = "minecraft:wolf");

  bool isInterested() const;
  void setIsInterested(bool value);
  int collarColor() const;
  void setCollarColor(int colorId);
  bool isAngry() const noexcept { return anger_.isAngry(); }

  NeutralMobState &angerState() noexcept { return anger_; }
  const NeutralMobState &angerState() const noexcept { return anger_; }

  int getMaxSpawnClusterSize() const override { return 8; }
  int getMaxHeadXRot() const override;
  bool requiresCustomPersistence() const override;

  void onAddedToWorld(World &world) override;
  void tick(World &world) override;
  void aiStep(World &world) override;
  bool hurtServer(World &world, const DamageSource &source,
                  float amount) override;
  bool interact(World &world, ServerPlayer &player) override;
  bool isFood(const ItemStack &stack) const override;
  bool canMate(const Animal &other) const override;
  std::shared_ptr<AgeableMob>
  getBreedOffspring(World &world, const AgeableMob &partner) override;
  bool wantsToAttack(const LivingEntity &target,
                     const LivingEntity &owner) const override;

  bool isWet() const noexcept { return isWet_; }
  bool isShaking() const noexcept { return isShaking_; }
  void cancelShake() noexcept {
    isShaking_ = false;
    shakeAnim_ = 0.0f;
    shakeAnimO_ = 0.0f;
  }

  void syncDataFields() override;
  void addAdditionalSaveData(nbt::Tag &compound) const override;
  void readAdditionalSaveData(const nbt::Tag &compound) override;

protected:
  void registerGoals() override;
  void applyTamingSideEffects() override;
  void actuallyHurt(World &world, const DamageSource &source,
                    float damage) override;
  bool isAllowedAdditionalSaveField(std::string_view name) const override;

private:
  NeutralMobState anger_;
  bool isWet_ = false;
  bool isShaking_ = false;
  float shakeAnim_ = 0.0f;
  float shakeAnimO_ = 0.0f;
};

/// 猫实体（`minecraft:cat`），对应原版 26.1 `Cat.java`。
// TODO: CatVariant/CatSoundVariant selection, CatLieOnBedGoal, CatSitOnBlockGoal, and morning gift loot table.
class Cat final : public TamableAnimal {
public:
  static constexpr std::uint8_t kDataVariantId = 20;
  static constexpr std::uint8_t kDataIsLyingId = 21;
  static constexpr std::uint8_t kDataRelaxStateOneId = 22;
  static constexpr std::uint8_t kDataCollarColor = 23;
  static constexpr std::uint8_t kDataSoundVariantId = 24;
  static constexpr int kDefaultCollarColor = 14; // DyeColor::RED

  explicit Cat(std::string_view typeId = "minecraft:cat");

  bool isLying() const;
  void setLying(bool value);
  int collarColor() const;
  void setCollarColor(int colorId);

  bool causeFallDamage(World &world, double distance, float damageMultiplier,
                       DamageKind kind) override;
  bool removeWhenFarAway(double distSqr) const override;
  void customServerAiStep(World &world) override;
  bool interact(World &world, ServerPlayer &player) override;
  bool isFood(const ItemStack &stack) const override;
  bool canMate(const Animal &other) const override;
  std::shared_ptr<AgeableMob>
  getBreedOffspring(World &world, const AgeableMob &partner) override;

  void syncDataFields() override;
  void addAdditionalSaveData(nbt::Tag &compound) const override;
  void readAdditionalSaveData(const nbt::Tag &compound) override;

protected:
  void registerGoals() override;
  bool isAllowedAdditionalSaveField(std::string_view name) const override;
};

class TemptGoal;

/// 豹猫实体（`minecraft:ocelot`），对应原版 26.1 `Ocelot.java`。
class Ocelot final : public Animal {
public:
  static constexpr std::uint8_t kDataTrusting = 18;

  explicit Ocelot(std::string_view typeId = "minecraft:ocelot");

  bool isTrusting() const;
  void setTrusting(bool trusting);

  bool causeFallDamage(World &world, double distance, float damageMultiplier,
                       DamageKind kind) override;
  bool removeWhenFarAway(double distSqr) const override;
  void customServerAiStep(World &world) override;
  bool interact(World &world, ServerPlayer &player) override;
  bool isFood(const ItemStack &stack) const override;
  std::shared_ptr<AgeableMob>
  getBreedOffspring(World &world, const AgeableMob &partner) override;

  void syncDataFields() override;
  void addAdditionalSaveData(nbt::Tag &compound) const override;
  void readAdditionalSaveData(const nbt::Tag &compound) override;

protected:
  void registerGoals() override;
  bool isAllowedAdditionalSaveField(std::string_view name) const override;

private:
  TemptGoal *temptGoal_ = nullptr;
};

class Rabbit;

/// 兔子专用跳跃控制器，对应原版 26.1 `Rabbit.RabbitJumpControl`。
class RabbitJumpControl final : public JumpControl {
public:
  explicit RabbitJumpControl(Rabbit &rabbit);

  bool wantJump() const noexcept { return jump_; }
  bool canJump() const noexcept { return canJump_; }
  void setCanJump(bool canJump) noexcept { canJump_ = canJump; }
  void tick() override;

private:
  Rabbit &rabbit_;
  bool canJump_ = false;
};

/// 兔子专用移动控制器，对应原版 26.1 `Rabbit.RabbitMoveControl`。
class RabbitMoveControl final : public MoveControl {
public:
  explicit RabbitMoveControl(Rabbit &rabbit);

  void tick(World &world) override;
  void setWantedPosition(double x, double y, double z,
                         double speedModifier) override;

private:
  Rabbit &rabbit_;
  double nextJumpSpeed_ = 0.0;
};

/// 兔子实体（`minecraft:rabbit`），对应原版 26.1 `Rabbit.java`。
// TODO: RaidGardenGoal carrot crop raiding and biome-based rabbit variant selection.
class Rabbit final : public Animal {
public:
  static constexpr std::uint8_t kDataTypeId = 18;
  static constexpr int kVariantBrown = 0;
  static constexpr int kVariantWhite = 1;
  static constexpr int kVariantBlack = 2;
  static constexpr int kVariantWhiteSplotched = 3;
  static constexpr int kVariantGold = 4;
  static constexpr int kVariantSalt = 5;
  static constexpr int kVariantEvil = 99;

  explicit Rabbit(std::string_view typeId = "minecraft:rabbit");

  int rabbitVariant() const;
  void setRabbitVariant(int variant);
  int moreCarrotTicks() const noexcept { return moreCarrotTicks_; }
  void setMoreCarrotTicks(int ticks) noexcept { moreCarrotTicks_ = ticks; }

  void startJumping();
  void setJumpingState(bool jump);
  void setSpeedModifier(double speed);

  void aiStep(World &world) override;
  void customServerAiStep(World &world) override;
  bool isFood(const ItemStack &stack) const override;
  std::shared_ptr<AgeableMob>
  getBreedOffspring(World &world, const AgeableMob &partner) override;
  using Animal::finalizeSpawn;
  SpawnGroupData finalizeSpawn(Random &random, float specialMultiplier,
                               SpawnGroupData groupData,
                               EntitySpawnReason reason) override;

  void syncDataFields() override;
  void addAdditionalSaveData(nbt::Tag &compound) const override;
  void readAdditionalSaveData(const nbt::Tag &compound) override;

protected:
  void registerGoals() override;
  std::unique_ptr<JumpControl> createJumpControl() override;
  std::unique_ptr<MoveControl> createMoveControl() override;
  bool isAllowedAdditionalSaveField(std::string_view name) const override;

private:
  void facePoint(double faceX, double faceZ);
  void checkLandingDelay();

  int jumpTicks_ = 0;
  int jumpDuration_ = 0;
  bool wasOnGround_ = false;
  int jumpDelayTicks_ = 0;
  int moreCarrotTicks_ = 0;
  bool evilGoalsInstalled_ = false;
};

} // namespace tuff
