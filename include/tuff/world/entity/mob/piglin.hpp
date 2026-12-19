#pragma once
#include "tuff/world/entity/mob/monster.hpp"
/// @file piglin.hpp
/// @brief 26.1 猪灵家族体系：`AbstractPiglin`、`Piglin`、`PiglinBrute`、
/// `PiglinSpecificSensor`、`PiglinBruteSpecificSensor`、`PiglinAi` 与 `PiglinBruteAi`。
///
/// 源码对照：`net.minecraft.world.entity.monster.piglin.*` 与
/// `net.minecraft.world.entity.ai.sensing.{PiglinSpecificSensor,PiglinBruteSpecificSensor}`。

#include "tuff/world/entity/ai/brain/brain.hpp"
#include "tuff/world/entity/ai/goal/ranged_and_special_goals.hpp"
#include "tuff/world/entity/mob/piglin_bartering.hpp"

#include <cstdint>
#include <memory>
#include <string_view>
#include <vector>

namespace tuff {

class ItemEntity;
class ServerPlayer;

/// 对应 26.1 `PiglinArmPose`。
enum class PiglinArmPose : std::uint8_t {
  AttackingWithMeleeWeapon = 0,
  CrossbowHold,
  CrossbowCharge,
  AdmiringItem,
  Dancing,
  Default,
};

/// 猪灵与猪灵蛮兵公共基类，对应原版 26.1 `AbstractPiglin`。
/// 承担免疫尸化同步字段（槽位 16）、主世界 300 刻尸化为僵尸猪灵以及大脑目标桥接。
class AbstractPiglin : public Monster {
public:
  static constexpr std::uint8_t kDataImmuneToZombification = 16;
  static constexpr int kConversionTime = 300;

  explicit AbstractPiglin(std::string_view typeId);

  bool isImmuneToZombification() const;
  void setImmuneToZombification(bool immune);
  int timeInOverworld() const noexcept { return timeInOverworld_; }
  void setTimeInOverworld(int ticks) noexcept { timeInOverworld_ = ticks; }
  bool isAdult() const noexcept { return !isBaby(); }
  bool isConverting(World &world) const;

  virtual PiglinArmPose getArmPose() const = 0;
  virtual bool canHunt() const { return false; }

  virtual Brain &brain() noexcept = 0;
  virtual const Brain &brain() const noexcept = 0;

  bool isHoldingMeleeWeapon() const;
  std::shared_ptr<LivingEntity> getAttackTargetFromBrain() const;

  void customServerAiStep(World &world) override;
  virtual void finishConversion(World &world);
  void syncDataFields() override;
  void addAdditionalSaveData(nbt::Tag &compound) const override;
  void readAdditionalSaveData(const nbt::Tag &compound) override;

protected:
  bool isAllowedAdditionalSaveField(std::string_view name) const override;

  int timeInOverworld_ = 0;
};

/// 猪灵实体（`minecraft:piglin`），对应原版 26.1 `Piglin.java`。
/// 完整由 `Brain` + `PiglinAi` 驱动：以物易物、拾取爱物/食物、金甲中立、弩/剑切换、畏惧灵魂火与狩猎疣猪兽。
class Piglin final : public AbstractPiglin, public RangedAttackMob {
public:
  static constexpr std::uint8_t kDataBabyId = 17;
  static constexpr std::uint8_t kDataIsChargingCrossbow = 18;
  static constexpr std::uint8_t kDataIsDancing = 19;
  static constexpr std::size_t kInventorySize = 8;
  static constexpr std::string_view kSpeedModifierBabyId = "minecraft:baby";

  explicit Piglin(std::string_view typeId = "minecraft:piglin");

  Brain &brain() noexcept override { return brain_; }
  const Brain &brain() const noexcept override { return brain_; }

  bool canHunt() const override { return !cannotHunt_; }
  bool cannotHunt() const noexcept { return cannotHunt_; }
  void setCannotHunt(bool value) noexcept { cannotHunt_ = value; }

  bool isChargingCrossbow() const;
  void setChargingCrossbow(bool charging);
  bool isDancing() const;
  void setDancing(bool dancing);
  bool isAdmiringItem() const;
  PiglinArmPose getArmPose() const override;

  const std::vector<ItemStack> &inventory() const noexcept {
    return inventory_;
  }
  ItemStack addToInventory(ItemStack stack);
  bool canAddToInventory(const ItemStack &stack) const;
  bool canReplaceCurrentItem(const ItemStack &newItem,
                             const ItemStack &currentItem,
                             EquipmentSlot slot) const;
  ItemStack equipItemIfPossible(World &world, const ItemStack &stack);
  bool wantsToPickUp(World &world, const ItemStack &stack) const;

  void setAge(int newAge) override;
  EntityDimensions getDimensions(Pose pose) const override;
  bool removeWhenFarAway(double distSqr) const override;
  int getBaseExperienceReward(World &world) const override {
    (void)world;
    return xpReward_;
  }
  bool checkSpawnRules(World &world, EntitySpawnReason reason) const override;

  void aiStep(World &world) override;
  void customServerAiStep(World &world) override;
  bool interact(World &world, ServerPlayer &player) override;
  bool interact(World &world, ServerPlayer &player, bool offhand);
  bool hurtServer(World &world, const DamageSource &source,
                  float damage) override;
  void die(World &world, const DamageSource &source) override;
  void performRangedAttack(World &world, LivingEntity &target,
                           float distanceFactor) override;

  using AbstractPiglin::finalizeSpawn;
  SpawnGroupData finalizeSpawn(Random &random, float specialMultiplier,
                               SpawnGroupData groupData,
                               EntitySpawnReason reason) override;

  void syncDataFields() override;
  void addAdditionalSaveData(nbt::Tag &compound) const override;
  void readAdditionalSaveData(const nbt::Tag &compound) override;

protected:
  void registerGoals() override;
  void finishConversion(World &world) override;
  void dropCustomDeathLoot(World &world, const DamageSource &source,
                           bool killedByPlayer) override;
  bool isAllowedAdditionalSaveField(std::string_view name) const override;

private:
  void dropInventory(World &world);

  Brain brain_;
  std::vector<ItemStack> inventory_;
  bool cannotHunt_ = false;
};

/// 猪灵蛮兵实体（`minecraft:piglin_brute`），对应原版 26.1 `PiglinBrute.java`。
/// 持有金斧、无视金甲与灵魂火、拒绝以物易物并主动攻击所有非创造/旁观玩家与凋灵骷髅。
class PiglinBrute final : public AbstractPiglin {
public:
  explicit PiglinBrute(std::string_view typeId = "minecraft:piglin_brute");

  Brain &brain() noexcept override { return brain_; }
  const Brain &brain() const noexcept override { return brain_; }

  bool canHunt() const override { return false; }
  PiglinArmPose getArmPose() const override;

  bool wantsToPickUp(World &world, const ItemStack &stack) const;
  void aiStep(World &world) override;
  void customServerAiStep(World &world) override;
  bool interact(World &world, ServerPlayer &player) override;
  bool hurtServer(World &world, const DamageSource &source,
                  float damage) override;

  using AbstractPiglin::finalizeSpawn;
  SpawnGroupData finalizeSpawn(Random &random, float specialMultiplier,
                               SpawnGroupData groupData,
                               EntitySpawnReason reason) override;

protected:
  void registerGoals() override;

private:
  Brain brain_;
};

/// 猪灵专属传感器，对应原版 26.1 `PiglinSpecificSensor`。
/// 扫描 16 格内可见实体与 `±8` XZ / `±4` Y 内的灵魂火驱避方块，并同步 8 格内可拾取物品。
class PiglinSpecificSensor final : public Sensor {
public:
  explicit PiglinSpecificSensor(int scanRate = 10);
  void doTick(World &world, LivingEntity &body) override;
  std::vector<MemoryModuleType> requiredMemories() const override;
};

/// 猪灵蛮兵专属传感器，对应原版 26.1 `PiglinBruteSpecificSensor`。
class PiglinBruteSpecificSensor final : public Sensor {
public:
  explicit PiglinBruteSpecificSensor(int scanRate = 10);
  void doTick(World &world, LivingEntity &body) override;
  std::vector<MemoryModuleType> requiredMemories() const override;
};

/// 猪灵大脑调度与行为静态规则，对应原版 26.1 `PiglinAi`。
struct PiglinAi {
  static void initBrain(Piglin &piglin, Brain &brain);
  static void initMemories(Piglin &body, Random &random);
  static void updateActivity(Piglin &body);

  static bool isIdle(const AbstractPiglin &body);
  static bool isAdmiringItem(const Piglin &body);
  static bool isAdmiringDisabled(const Piglin &body);
  static bool isLovedItem(const ItemStack &stack);
  static bool isWearingSafeArmor(const LivingEntity &entity);
  static bool isPlayerHoldingLovedItem(const LivingEntity &entity);
  static bool isZombified(const Entity &entity);
  static bool wantsToPickup(const Piglin &body, const ItemStack &stack);

  static bool mobInteract(World &world, Piglin &body, ServerPlayer &player,
                          bool offhand);
  static void pickUpItem(World &world, Piglin &body, ItemEntity &itemEntity);
  static void stopHoldingOffHandItem(World &world, Piglin &body,
                                     bool barteringEnabled);
  static void cancelAdmiring(World &world, Piglin &body);
  static void wasHurtBy(World &world, Piglin &body, LivingEntity &attacker);

  static void angerNearbyPiglins(World &world, ServerPlayer &player,
                                 bool onlyIfCanSee);
  static void maybeRetaliate(World &world, AbstractPiglin &body,
                             LivingEntity &attacker);
  static void setAngerTarget(World &world, AbstractPiglin &body,
                             LivingEntity &target);
  static void broadcastAngerTarget(World &world, AbstractPiglin &body,
                                   LivingEntity &target);
  static void dontKillAnyMoreHoglinsForAWhile(AbstractPiglin &body,
                                              Random &random);
  static std::vector<std::weak_ptr<Entity>>
  findNearbyAdultPiglins(const Brain &brain);
};

/// 猪灵蛮兵大脑调度与行为静态规则，对应原版 26.1 `PiglinBruteAi`。
struct PiglinBruteAi {
  static void initBrain(PiglinBrute &brute, Brain &brain);
  static void initMemories(PiglinBrute &body);
  static void updateActivity(PiglinBrute &body);
  static void wasHurtBy(World &world, PiglinBrute &body,
                        LivingEntity &attacker);
  static void setAngerTarget(PiglinBrute &body, LivingEntity &target);
};

} // namespace tuff
