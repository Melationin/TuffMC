#pragma once
#include "tuff/world/entity/mob/livestock.hpp"
/// @file equine.hpp
/// @brief 26.1 马科与骆驼坐骑实体：`AbstractHorse`、`AbstractChestedHorse`、`Mule`、`SkeletonHorse`、`CamelHusk`。

#include "tuff/world/entity/ai/goal/ranged_and_special_goals.hpp"
#include "tuff/world/entity/mob_base.hpp"

#include <array>
#include <cstdint>
#include <memory>
#include <optional>
#include <string_view>
#include <vector>

namespace tuff {

class ServerPlayer;

/// 26.1 马类坐骑抽象基类（`AbstractHorse`），对应原版 `AbstractHorse.java`：
/// 驯服标志（槽位 18）、性情值 `Temper`、主人 UUID `Owner`、鞍装备（`EquipmentSlot::Saddle`）与乘骑/跳跃。
class AbstractHorse : public Animal {
public:
  static constexpr std::uint8_t kDataHorseFlagsId = 18;
  static constexpr std::int8_t kFlagTame = 0x02;
  static constexpr std::int8_t kFlagBred = 0x08;
  static constexpr std::int8_t kFlagEating = 0x10;
  static constexpr std::int8_t kFlagStanding = 0x20;
  static constexpr std::int8_t kFlagOpenMouth = 0x40;

  explicit AbstractHorse(std::string_view typeId);
  ~AbstractHorse() override = default;

  virtual bool isTamed() const;
  void setTamed(bool value);
  bool isBred() const;
  void setBred(bool value);
  bool isEating() const;
  void setEating(bool value);
  bool isStanding() const;
  void setStanding(int ticks);
  void clearStanding();
  bool isSaddled() const {
    return !getItemBySlot(EquipmentSlot::Saddle).empty();
  }

  int temper() const noexcept { return temper_; }
  virtual int maxTemper() const noexcept { return 100; }
  bool canParent() const;
  void setTemper(int value) noexcept;
  std::optional<std::array<std::int32_t, 4>> ownerUuid() const noexcept {
    return ownerUuid_;
  }
  void setOwnerUuid(std::optional<std::array<std::int32_t, 4>> uuid) noexcept {
    ownerUuid_ = uuid;
  }
  bool tameWithName(ServerPlayer &player);

  bool isFood(const ItemStack &stack) const override;
  bool canMate(const Animal &partner) const override {
    (void)partner;
    return false;
  }
  bool canAddPassenger(const Entity &passenger) const override;
  std::shared_ptr<Entity> getControllingPassenger() const override;
  bool interact(World &world, ServerPlayer &player) override;
  void tick(World &world) override;

  void syncDataFields() override;
  void addAdditionalSaveData(nbt::Tag &compound) const override;
  void readAdditionalSaveData(const nbt::Tag &compound) override;

protected:
  void registerGoals() override;
  virtual void addBehaviourGoals();
  bool isAllowedAdditionalSaveField(std::string_view name) const override;
  bool getHorseFlag(std::int8_t bit) const;
  void setHorseFlag(std::int8_t bit, bool enabled);
  void doPlayerRide(ServerPlayer &player);
  bool feedHorse(World &world, ServerPlayer &player, const ItemStack &held);
  void inheritAttributes(World &world, const AgeableMob &partner,
                         AbstractHorse &baby) const;

  int temper_ = 0;
  int eatingCounter_ = 0;
  int standCounter_ = 0;
  std::optional<std::array<std::int32_t, 4>> ownerUuid_;
};

/// 26.1 驮箱马类抽象基类（`AbstractChestedHorse`），对应原版 `AbstractChestedHorse.java`：
/// 支持佩戴箱子（槽位 19 / `ChestedHorse` NBT）与 15 格货箱物品栏（`Items` NBT）。
class AbstractChestedHorse : public AbstractHorse {
public:
  static constexpr std::uint8_t kDataHasChestId = 19;
  static constexpr int kChestInventorySize = 15;

  explicit AbstractChestedHorse(std::string_view typeId);
  ~AbstractChestedHorse() override = default;

  bool hasChest() const;
  void setChest(bool chest);
  std::vector<ItemStack> &chestInventory() noexcept { return inventory_; }
  const std::vector<ItemStack> &chestInventory() const noexcept {
    return inventory_;
  }

  bool interact(World &world, ServerPlayer &player) override;
  void die(World &world, const DamageSource &source) override;

  void syncDataFields() override;
  void addAdditionalSaveData(nbt::Tag &compound) const override;
  void readAdditionalSaveData(const nbt::Tag &compound) override;

protected:
  virtual int chestInventorySize() const { return kChestInventorySize; }
  bool isAllowedAdditionalSaveField(std::string_view name) const override;

  std::vector<ItemStack> inventory_;
};

/// 26.1 骡实体（`minecraft:mule`），对应原版 `Mule.java`。
/// 53 HP / 0.175 移速 / 不可同类繁殖 / 支持驯服、乘骑与 15 格箱子背包。
class Mule final : public AbstractChestedHorse {
public:
  explicit Mule(std::string_view typeId = "minecraft:mule");
  ~Mule() override = default;

  bool canMate(const Animal &partner) const override {
    (void)partner;
    return false;
  }
  std::shared_ptr<AgeableMob>
  getBreedOffspring(World &world, const AgeableMob &partner) override;
};

/// 26.1 骷髅马实体（`minecraft:skeleton_horse`），对应原版 `SkeletonHorse.java` 与 `SkeletonTrapGoal.java`。
/// 15 HP / 0.2 移速 / 亡灵治疗倒置 / 水下呼吸可乘骑 / 陷阱状态（`SkeletonTrap`、`SkeletonTrapTime` NBT）：
/// 未触发陷阱于 18000 刻自然消失；玩家靠近 10 格内触发视觉闪电并召唤 4 组骷髅骑手。
class SkeletonHorse final : public AbstractHorse {
public:
  static constexpr int kTrapMaxLifeTicks = 18000;
  static constexpr double kTrapTriggerRadius = 10.0;

  explicit SkeletonHorse(std::string_view typeId = "minecraft:skeleton_horse");
  ~SkeletonHorse() override = default;

  bool isInvertedHealAndHarm() const override { return true; }
  bool canBreatheUnderwater() const override { return true; }

  bool isTrap() const noexcept { return isTrap_; }
  void setTrap(bool trap) noexcept { isTrap_ = trap; }
  int trapTime() const noexcept { return trapTime_; }
  void setTrapTime(int ticks) noexcept { trapTime_ = ticks; }

  bool interact(World &world, ServerPlayer &player) override;
  void aiStep(World &world) override;
  void customServerAiStep(World &world) override;
  std::shared_ptr<AgeableMob>
  getBreedOffspring(World &world, const AgeableMob &partner) override;

  void addAdditionalSaveData(nbt::Tag &compound) const override;
  void readAdditionalSaveData(const nbt::Tag &compound) override;

protected:
  void addBehaviourGoals() override {}
  bool isAllowedAdditionalSaveField(std::string_view name) const override;

private:
  void triggerSkeletonTrap(World &world);

  bool isTrap_ = false;
  int trapTime_ = 0;
};

/// 26.1 尸壳骆驼实体（`minecraft:camel_husk`），对应原版 `CamelHusk.java` 与 `Camel.java`。
/// 32 HP / 0.09 移速 / 2 名乘客（`isMobControlled()` 当首乘为 `Mob` 时禁用拴绳）/ 不可繁殖与永不幼体 /
/// 坐卧姿态（`LAST_POSE_CHANGE_TICK` 槽位 20、`LastPoseTick` NBT）与冲刺跳跃（`DASH` 槽位 19、`chargeSpeedModifier() == 4.0f`）。
class CamelHusk final : public AbstractHorse {
public:
  static constexpr std::uint8_t kDataDashId = 19;
  static constexpr std::uint8_t kDataLastPoseChangeTickId = 20;
  static constexpr int kDashCooldownTicks = 55;
  static constexpr float kChargeSpeedModifier = 4.0f;

  explicit CamelHusk(std::string_view typeId = "minecraft:camel_husk");
  ~CamelHusk() override = default;

  bool isInvertedHealAndHarm() const override { return true; }
  bool isBaby() const noexcept override { return false; }
  bool canFallInLove() const noexcept override { return false; }
  bool canMate(const Animal &partner) const override {
    (void)partner;
    return false;
  }
  std::shared_ptr<AgeableMob>
  getBreedOffspring(World &world, const AgeableMob &partner) override {
    (void)world;
    (void)partner;
    return nullptr;
  }
  bool removeWhenFarAway(double distSqr) const override {
    (void)distSqr;
    return true;
  }
  bool isMobControlled() const;
  bool canBeLeashed() const noexcept { return !isMobControlled(); }
  float chargeSpeedModifier() const noexcept { return kChargeSpeedModifier; }

  bool isDashing() const;
  void setDashing(bool dashing);
  int dashCooldown() const noexcept { return dashCooldown_; }
  std::int64_t lastPoseChangeTick() const;
  void setLastPoseChangeTick(std::int64_t tick);
  bool isCamelSitting() const { return lastPoseChangeTick() < 0; }
  void sitDown(World &world);
  void standUp(World &world);
  void standUpInstantly(World &world);
  void executeDashJump(float amount);

  bool canAddPassenger(const Entity &passenger) const override;
  bool isFood(const ItemStack &stack) const override;
  bool interact(World &world, ServerPlayer &player) override;
  void actuallyHurt(World &world, const DamageSource &source,
                    float damage) override;
  void tick(World &world) override;

  void syncDataFields() override;
  void addAdditionalSaveData(nbt::Tag &compound) const override;
  void readAdditionalSaveData(const nbt::Tag &compound) override;

protected:
  bool isAllowedAdditionalSaveField(std::string_view name) const override;

private:
  int dashCooldown_ = 0;
};

/// 26.1 马实体（`minecraft:horse`），对应原版 `Horse.java`。
/// 槽位 19 `DATA_ID_TYPE_VARIANT` 编码毛色（低 8 位）与花纹（高 8 位），`Variant` NBT 持久化；
/// 支持与 `Horse` 繁殖及与 `Donkey` 杂交产生 `Mule`。
class Horse final : public AbstractHorse {
public:
  enum class Variant : int {
    White = 0,
    Creamy = 1,
    Chestnut = 2,
    Brown = 3,
    Black = 4,
    Gray = 5,
    DarkBrown = 6,
  };
  enum class Markings : int {
    None = 0,
    White = 1,
    WhiteField = 2,
    WhiteDots = 3,
    BlackDots = 4,
  };

  static constexpr std::uint8_t kDataTypeVariantId = 19;

  explicit Horse(std::string_view typeId = "minecraft:horse");
  ~Horse() override = default;

  int typeVariant() const;
  void setTypeVariant(int value);
  Variant variant() const {
    return static_cast<Variant>((typeVariant() & 0xFF) % 7);
  }
  Markings markings() const {
    return static_cast<Markings>(((typeVariant() >> 8) & 0xFF) % 5);
  }
  void setVariantAndMarkings(Variant v, Markings m) {
    setTypeVariant((static_cast<int>(v) & 0xFF) |
                   ((static_cast<int>(m) & 0xFF) << 8));
  }

  bool canMate(const Animal &partner) const override;
  std::shared_ptr<AgeableMob>
  getBreedOffspring(World &world, const AgeableMob &partner) override;

  using AbstractHorse::finalizeSpawn;
  SpawnGroupData finalizeSpawn(World &world, SpawnGroupData groupData,
                               EntitySpawnReason reason) override;

  void syncDataFields() override;
  void addAdditionalSaveData(nbt::Tag &compound) const override;
  void readAdditionalSaveData(const nbt::Tag &compound) override;

protected:
  bool isAllowedAdditionalSaveField(std::string_view name) const override;
};

/// 26.1 驴实体（`minecraft:donkey`），对应原版 `Donkey.java`。
/// 可驮箱，支持与 `Donkey` 繁殖 `Donkey` 或与 `Horse` 杂交产生 `Mule`。
class Donkey final : public AbstractChestedHorse {
public:
  explicit Donkey(std::string_view typeId = "minecraft:donkey");
  ~Donkey() override = default;

  bool canMate(const Animal &partner) const override;
  std::shared_ptr<AgeableMob>
  getBreedOffspring(World &world, const AgeableMob &partner) override;
};

/// 26.1 骆驼实体（`minecraft:camel`），对应原版 `Camel.java`。
/// 2 名乘客、坐卧姿态（`LAST_POSE_CHANGE_TICK` / `LastPoseTick`）、冲刺跳跃（`DASH`）与繁殖。
class Camel final : public AbstractHorse {
public:
  static constexpr std::uint8_t kDataDashId = 19;
  static constexpr std::uint8_t kDataLastPoseChangeTickId = 20;
  static constexpr int kDashCooldownTicks = 55;
  static constexpr float kChargeSpeedModifier = 4.0f;

  explicit Camel(std::string_view typeId = "minecraft:camel");
  ~Camel() override = default;

  float chargeSpeedModifier() const noexcept { return kChargeSpeedModifier; }
  bool isDashing() const;
  void setDashing(bool dashing);
  int dashCooldown() const noexcept { return dashCooldown_; }
  std::int64_t lastPoseChangeTick() const;
  void setLastPoseChangeTick(std::int64_t tick);
  bool isCamelSitting() const { return lastPoseChangeTick() < 0; }
  void sitDown(World &world);
  void standUp(World &world);
  void standUpInstantly(World &world);
  void executeDashJump(float amount);

  bool canAddPassenger(const Entity &passenger) const override;
  bool isTamed() const override { return true; }
  bool isFood(const ItemStack &stack) const override;
  bool canMate(const Animal &partner) const override;
  std::shared_ptr<AgeableMob>
  getBreedOffspring(World &world, const AgeableMob &partner) override;
  bool interact(World &world, ServerPlayer &player) override;
  void actuallyHurt(World &world, const DamageSource &source,
                    float damage) override;
  void tick(World &world) override;

  void syncDataFields() override;
  void addAdditionalSaveData(nbt::Tag &compound) const override;
  void readAdditionalSaveData(const nbt::Tag &compound) override;

protected:
  bool isAllowedAdditionalSaveField(std::string_view name) const override;

private:
  bool handleEating(World &world, ServerPlayer &player);
  int dashCooldown_ = 0;
};

/// 26.1 羊驼实体（`minecraft:llama`），对应原版 `Llama.java`。
/// 支持槽位 20 `Strength`（1..5）与槽位 21 `Variant`（0..3）、吐口水远程攻击与商队链表。
class Llama : public AbstractChestedHorse, public RangedAttackMob {
public:
  enum class Variant : int {
    Creamy = 0,
    White = 1,
    Brown = 2,
    Gray = 3,
  };

  static constexpr std::uint8_t kDataStrengthId = 20;
  static constexpr std::uint8_t kDataVariantId = 21;
  static constexpr int kMaxStrength = 5;

  explicit Llama(std::string_view typeId = "minecraft:llama");
  ~Llama() override = default;

  virtual bool isTraderLlama() const { return false; }
  int strength() const;
  void setStrength(int strength);
  Variant variant() const;
  void setVariant(Variant variant);
  bool didSpit() const noexcept { return didSpit_; }

  void joinCaravan(const std::shared_ptr<Llama> &head);
  void leaveCaravan();
  bool hasCaravanTail() const noexcept { return !caravanTail_.expired(); }
  bool inCaravan() const noexcept { return !caravanHead_.expired(); }
  std::shared_ptr<Llama> caravanHead() const { return caravanHead_.lock(); }

  void performRangedAttack(World &world, LivingEntity &target,
                           float distanceFactor) override;
  bool isFood(const ItemStack &stack) const override;
  int maxTemper() const noexcept override { return 30; }
  bool canMate(const Animal &partner) const override;
  std::shared_ptr<AgeableMob>
  getBreedOffspring(World &world, const AgeableMob &partner) override;

  using AbstractChestedHorse::finalizeSpawn;
  SpawnGroupData finalizeSpawn(World &world, SpawnGroupData groupData,
                               EntitySpawnReason reason) override;

  void syncDataFields() override;
  void addAdditionalSaveData(nbt::Tag &compound) const override;
  void readAdditionalSaveData(const nbt::Tag &compound) override;

protected:
  void registerGoals() override;
  int chestInventorySize() const override;
  virtual std::shared_ptr<Llama> makeNewLlama();
  bool isAllowedAdditionalSaveField(std::string_view name) const override;

  bool didSpit_ = false;
  std::weak_ptr<Llama> caravanHead_;
  std::weak_ptr<Llama> caravanTail_;
};

/// 26.1 行商羊驼实体（`minecraft:trader_llama`），对应原版 `TraderLlama.java`。
/// 继承 `Llama`，额外持久化 `DespawnDelay`（默认 47999）并在无人乘骑/未驯服时计时消失。
class TraderLlama final : public Llama {
public:
  static constexpr int kDefaultDespawnDelay = 47999;

  explicit TraderLlama(std::string_view typeId = "minecraft:trader_llama");
  ~TraderLlama() override = default;

  bool isTraderLlama() const override { return true; }
  int traderDespawnDelay() const noexcept { return despawnDelay_; }
  void setTraderDespawnDelay(int delay) noexcept { despawnDelay_ = delay; }

  void aiStep(World &world) override;
  void addAdditionalSaveData(nbt::Tag &compound) const override;
  void readAdditionalSaveData(const nbt::Tag &compound) override;

protected:
  std::shared_ptr<Llama> makeNewLlama() override;
  bool isAllowedAdditionalSaveField(std::string_view name) const override;

private:
  int despawnDelay_ = kDefaultDespawnDelay;
};

/// 26.1 僵尸马实体（`minecraft:zombie_horse`），对应原版 `ZombieHorse.java`。
/// 亡灵倒置药水、自然生成附带持铁矛僵尸骑手、`minecraft:zombie_horse_food` 喂食与驯服。
class ZombieHorse final : public AbstractHorse {
public:
  explicit ZombieHorse(std::string_view typeId = "minecraft:zombie_horse");
  ~ZombieHorse() override = default;

  bool isInvertedHealAndHarm() const override { return true; }
  bool canFallInLove() const noexcept override { return false; }
  bool canMate(const Animal &partner) const override {
    (void)partner;
    return false;
  }
  std::shared_ptr<AgeableMob>
  getBreedOffspring(World &world, const AgeableMob &partner) override {
    (void)world;
    (void)partner;
    return nullptr;
  }
  bool removeWhenFarAway(double distSqr) const override {
    (void)distSqr;
    return true;
  }
  bool isMobControlled() const;
  bool isFood(const ItemStack &stack) const override;
  bool interact(World &world, ServerPlayer &player) override;

  using AbstractHorse::finalizeSpawn;
  SpawnGroupData finalizeSpawn(World &world, SpawnGroupData groupData,
                               EntitySpawnReason reason) override;
};

} // namespace tuff
