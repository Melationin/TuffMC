#pragma once
#include "tuff/world/entity/mob/monster.hpp"
/// @file overworld_monsters.hpp
/// @brief 26.1 主世界波次 O-1 敌对怪物：`AbstractSkeleton` 家族（`Skeleton`、`Stray`、`Bogged`、`Parched`）
/// 与 `Enderman`。
///
/// 源码对照：`net.minecraft.world.entity.monster.skeleton.*` 与
/// `net.minecraft.world.entity.monster.EnderMan`。

#include "tuff/world/entity/ai/goal/ranged_and_special_goals.hpp"
#include "tuff/world/entity/mob/neutral_mob.hpp"

#include <memory>
#include <optional>
#include <string_view>

namespace tuff {

class Arrow;
class MeleeAttackGoal;
class ServerPlayer;

/// 骷髅抽象基类（`AbstractSkeleton`），对应原版 26.1 `AbstractSkeleton.java`。
/// 持有弓/近战武器动态切换逻辑、惧狼躲避、白天防晒与实时箭矢发射。
class AbstractSkeleton : public Monster, public RangedAttackMob {
public:
  explicit AbstractSkeleton(std::string_view typeId);

  void aiStep(World &world) override;
  virtual bool isSunSensitive() const { return true; }
  void setItemSlot(EquipmentSlot slot, ItemStack stack) override;
  void performRangedAttack(World &world, LivingEntity &target,
                           float distanceFactor) override;
  void reassessWeaponGoal(World *world = nullptr);

  using Monster::finalizeSpawn;
  SpawnGroupData finalizeSpawn(World &world, SpawnGroupData groupData,
                               EntitySpawnReason reason) override;
  SpawnGroupData finalizeSpawn(Random &random, float specialMultiplier,
                               SpawnGroupData groupData,
                               EntitySpawnReason reason) override;
  void readAdditionalSaveData(const nbt::Tag &compound) override;

protected:
  void registerGoals() override;
  virtual void populateDefaultEquipmentSlots(Random &random,
                                             float specialMultiplier);
  virtual int getHardAttackInterval() const { return 20; }
  virtual int getAttackInterval() const { return 40; }
  virtual std::shared_ptr<Arrow> getArrow(World &world, float distanceFactor);

private:
  RangedBowAttackGoal *bowGoal_ = nullptr;
  MeleeAttackGoal *meleeGoal_ = nullptr;
};

/// 普通骷髅（`minecraft:skeleton`），对应原版 26.1 `Skeleton.java`。
class Skeleton final : public AbstractSkeleton {
public:
  static constexpr std::uint8_t kDataStrayConversionId = 16;

  explicit Skeleton(std::string_view typeId = "minecraft:skeleton");

  void tick(World &world) override;
  void syncDataFields() override;
  bool isFreezeConverting() const;
  void setFreezeConverting(bool converting);
  void addAdditionalSaveData(nbt::Tag &compound) const override;
  void readAdditionalSaveData(const nbt::Tag &compound) override;

protected:
  bool isAllowedAdditionalSaveField(std::string_view name) const override;

private:
  int inPowderSnowTime_ = 0;
  int conversionTime_ = -1;
};

/// 流浪者（`minecraft:stray`），射出附带 30 秒缓慢效果的药箭。
class Stray final : public AbstractSkeleton {
public:
  explicit Stray(std::string_view typeId = "minecraft:stray");

protected:
  std::shared_ptr<Arrow> getArrow(World &world, float distanceFactor) override;
};

/// 沼骸（`minecraft:bogged`），攻击间隔较慢且射出附带 5 秒中毒效果的药箭。
class Bogged final : public AbstractSkeleton {
public:
  static constexpr std::uint8_t kDataShearedId = 16;

  explicit Bogged(std::string_view typeId = "minecraft:bogged");

  bool isSheared() const;
  void setSheared(bool sheared);
  bool readyForShearing() const noexcept { return !isSheared() && isAlive(); }
  void shear(World &world, SoundSource source, const ItemStack &tool);
  bool interact(World &world, ServerPlayer &player) override;
  void syncDataFields() override;
  void addAdditionalSaveData(nbt::Tag &compound) const override;
  void readAdditionalSaveData(const nbt::Tag &compound) override;

protected:
  int getHardAttackInterval() const override { return 50; }
  int getAttackInterval() const override { return 70; }
  std::shared_ptr<Arrow> getArrow(World &world, float distanceFactor) override;
  bool isAllowedAdditionalSaveField(std::string_view name) const override;
};

/// 旱骸（`minecraft:parched`），26.1 沙漠变种：日光下不自燃、免疫虚弱并射出附带 30 秒虚弱效果的药箭。
class Parched final : public AbstractSkeleton {
public:
  explicit Parched(std::string_view typeId = "minecraft:parched");

  bool isSunSensitive() const override { return false; }
  bool canBeAffected(MobEffectId id) const override {
    return id == MobEffectId::Weakness ? false
                                       : AbstractSkeleton::canBeAffected(id);
  }

protected:
  int getHardAttackInterval() const override { return 50; }
  int getAttackInterval() const override { return 70; }
  std::shared_ptr<Arrow> getArrow(World &world, float distanceFactor) override;
};

/// 末影人（`minecraft:enderman`），对应原版 26.1 `EnderMan.java`。
/// 支持注视激怒（南瓜头屏蔽）、遇水/雨/弹射物瞬移、搬运与放置方块以及持久仇恨。
class Enderman final : public Monster {
public:
  static constexpr std::uint8_t kDataCarryStateId = 16;
  static constexpr std::uint8_t kDataCreepyId = 17;
  static constexpr std::uint8_t kDataStaredAtId = 18;

  explicit Enderman(std::string_view typeId = "minecraft:enderman");

  float getWalkTargetValue(World &world, Pos pos) const override {
    (void)world;
    (void)pos;
    return 0.0f;
  }
  bool isSensitiveToWater() const override { return true; }
  bool requiresCustomPersistence() const override;
  void setTarget(std::shared_ptr<LivingEntity> target) override;
  void aiStep(World &world) override;
  void customServerAiStep(World &world) override;
  bool hurtServer(World &world, const DamageSource &source,
                  float amount) override;
  void syncDataFields() override;
  void addAdditionalSaveData(nbt::Tag &compound) const override;
  void readAdditionalSaveData(const nbt::Tag &compound) override;

  std::optional<BlockState> getCarriedBlock() const;
  void setCarriedBlock(std::optional<BlockState> state);
  bool isCreepy() const;
  bool hasBeenStaredAt() const;
  void setBeingStaredAt();

  bool isLookingAtMe(World &world, const ServerPlayer &player) const;
  bool teleport(World &world);
  bool teleportTowards(World &world, const Entity &target);
  bool teleportTo(World &world, double x, double y, double z);

  NeutralMobState &angerState() noexcept { return anger_; }
  const NeutralMobState &angerState() const noexcept { return anger_; }

protected:
  void dropCustomDeathLoot(World &world, const DamageSource &source,
                           bool killedByPlayer) override;
  void registerGoals() override;
  bool isAllowedAdditionalSaveField(std::string_view name) const override;

private:
  NeutralMobState anger_;
  int targetChangeTime_ = 0;
};

} // namespace tuff
