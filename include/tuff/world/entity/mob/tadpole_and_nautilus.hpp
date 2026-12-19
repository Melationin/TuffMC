#pragma once
#include "tuff/world/entity/mob/ageable_mob.hpp"
/// @file tadpole_and_nautilus.hpp
/// @brief 26.1 蝌蚪（`minecraft:tadpole`）与鹦鹉螺/僵尸鹦鹉螺（`AbstractNautilus`、`ZombieNautilus`）。

#include "tuff/world/entity/mob_base.hpp"
#include "tuff/world/entity/mob/water_animal.hpp"

#include <cstdint>
#include <string>
#include <string_view>

namespace tuff {

class ServerPlayer;

/// 26.1 蝌蚪实体（`minecraft:tadpole`），对应原版 `Tadpole.java` 与 `TadpoleAi.java`。
/// 支持：6 HP / 1.0 移速 / `kWater` / 0.4x0.3 尺寸；
/// 幼体成长计时（`Age` NBT `0..24000` + `AgeLocked` 槽位 17 金蒲公英锁龄）、粘液球加速剩余成长时间 10%、
/// 年龄达到 `24000` 刻自动转化为对应生物群系变种（`temperate`/`warm`/`cold`）的 `minecraft:frog`、水桶装取 `minecraft:tadpole_bucket`。
class Tadpole final : public WaterAnimal {
public:
  static constexpr std::uint8_t kDataAgeLockedId = 17;
  static constexpr int kTicksToBeFrog = 24000;

  explicit Tadpole(std::string_view typeId = "minecraft:tadpole");
  ~Tadpole() override = default;

  int tadpoleAge() const noexcept { return tadpoleAge_; }
  void setTadpoleAge(World *world, int newAge);
  void ageUp(World *world, int seconds);
  int ticksLeftUntilAdult() const noexcept {
    return tadpoleAge_ >= kTicksToBeFrog ? 0 : (kTicksToBeFrog - tadpoleAge_);
  }

  bool isAgeLocked() const;
  void setAgeLocked(bool locked);
  static std::string determineFrogVariantForBiome(std::string_view biomeId);

  bool isFood(const ItemStack &stack) const;
  bool interact(World &world, ServerPlayer &player) override;
  void aiStep(World &world) override;
  void tick(World &world) override;
  void travel(World &world, Vec3 input) override;

  void syncDataFields() override;
  bool shouldDropExperience() const override { return false; }
  void addAdditionalSaveData(nbt::Tag &compound) const override;
  void readAdditionalSaveData(const nbt::Tag &compound) override;

protected:
  void registerGoals() override;
  std::unique_ptr<PathNavigation> createNavigation() override;
  std::unique_ptr<MoveControl> createMoveControl() override;
  bool isAllowedAdditionalSaveField(std::string_view name) const override;

private:
  // Golden dandelions use the same cooldown for AgeableMob and Tadpole.
  static constexpr int kAgeLockCooldownTicks = 40;

  void growIntoFrog(World &world);

  int tadpoleAge_ = 0;
  int ageLockCooldown_ = 0;
};

/// 26.1 鹦鹉螺抽象基类（`AbstractNautilus`），对应原版 `AbstractNautilus.java`：
/// 驯服、鞍/体甲装备、水下/陆地冲刺跳跃冷却（`DASH` 槽位 18）、乘骑赋予玩家 `BreathOfTheNautilus`。
class AbstractNautilus : public AgeableWaterCreature {
public:
  static constexpr std::uint8_t kDataTameFlagsId = 18;
  static constexpr std::uint8_t kDataDashId = 19;
  static constexpr int kDashCooldownTicks = 40;
  static constexpr int kEffectDuration = 60;
  static constexpr int kEffectRefreshRate = 40;

  explicit AbstractNautilus(std::string_view typeId);
  ~AbstractNautilus() override = default;

  bool isTamed() const;
  void setTamed(bool tamed);
  bool isSaddled() const {
    return !getItemBySlot(EquipmentSlot::Saddle).empty();
  }
  bool isDashing() const;
  void setDashing(bool dashing);
  int dashCooldown() const noexcept { return dashCooldown_; }
  void executeRidersJump(float amount, const ServerPlayer &controller);

  bool canBeAffected(MobEffectId id) const override;
  bool canAddPassenger(const Entity &passenger) const override;
  std::shared_ptr<Entity> getControllingPassenger() const override;
  bool removeWhenFarAway(double distSqr) const override;
  bool requiresCustomPersistence() const override {
    return isTamed() || AgeableWaterCreature::requiresCustomPersistence();
  }
  bool interact(World &world, ServerPlayer &player) override;
  void tick(World &world) override;
  void travel(World &world, Vec3 input) override;

  void syncDataFields() override;
  void addAdditionalSaveData(nbt::Tag &compound) const override;
  void readAdditionalSaveData(const nbt::Tag &compound) override;

protected:
  void registerGoals() override;
  std::unique_ptr<PathNavigation> createNavigation() override;
  std::unique_ptr<MoveControl> createMoveControl() override;
  bool isAllowedAdditionalSaveField(std::string_view name) const override;

private:
  int dashCooldown_ = 0;
};

/// 26.1 活体鹦鹉螺实体（`minecraft:nautilus`），对应原版 `Nautilus.java`。
/// 继承 `AbstractNautilus`：300 刻空气槽（离水干燥受伤）与驯服状态遗传繁殖。
class Nautilus final : public AbstractNautilus {
public:
  static constexpr int kNautilusAirSupply = 300;

  explicit Nautilus(std::string_view typeId = "minecraft:nautilus");
  ~Nautilus() override = default;

  int maxAirSupply() const override { return kNautilusAirSupply; }
  std::shared_ptr<AgeableMob>
  getBreedOffspring(World &world, const AgeableMob &partner);

protected:
  void handleAirSupply(World &world, int preTickAirSupply) override;
};

/// 26.1 僵尸鹦鹉螺实体（`minecraft:zombie_nautilus`），对应原版 `ZombieNautilus.java`。
/// 15 HP / 1.1 移速 / 水下呼吸 / 亡灵治疗倒置（`isInvertedHealAndHarm()`）/ 体甲防晒（`EquipmentSlot::Body`）/
/// 永不幼体（`isBaby() == false`）/ 变种序列化（`variant` NBT，默认 `minecraft:temperate`）。
class ZombieNautilus final : public AbstractNautilus {
public:
  static constexpr std::uint8_t kDataVariantId = 20;

  explicit ZombieNautilus(std::string_view typeId = "minecraft:zombie_nautilus");
  ~ZombieNautilus() override = default;

  bool isInvertedHealAndHarm() const override { return true; }
  bool isBaby() const noexcept override { return false; }

  const std::string &variant() const noexcept { return variant_; }
  void setVariant(std::string variant);

  void aiStep(World &world) override;
  using AgeableWaterCreature::finalizeSpawn;
  SpawnGroupData finalizeSpawn(Random &random, float specialMultiplier,
                               SpawnGroupData groupData,
                               EntitySpawnReason reason) override;
  void addAdditionalSaveData(nbt::Tag &compound) const override;
  void readAdditionalSaveData(const nbt::Tag &compound) override;

protected:
  bool isAllowedAdditionalSaveField(std::string_view name) const override;

private:
  std::string variant_ = "minecraft:temperate";
};

/// 26.1 青蛙实体（`minecraft:frog`），对应原版 `Frog.java`。
/// 持 `FrogVariant` 同步元数据（槽位 18：`0=cold, 1=temperate, 2=warm`）与 `"variant"` NBT，
/// 支持摔落减伤（5 格）、粘液球食物与蝌蚪成长变种继承。
class Frog final : public Animal {
public:
  static constexpr std::uint8_t kDataVariantId = 18;
  static constexpr std::uint8_t kDataTongueTargetId = 19;
  static constexpr int kVariantCold = 0;
  static constexpr int kVariantTemperate = 1;
  static constexpr int kVariantWarm = 2;

  explicit Frog(std::string_view typeId = "minecraft:frog");
  ~Frog() override = default;

  int variantId() const;
  void setVariantId(int id);
  std::string_view variantName() const noexcept;
  void setVariant(std::string_view variant);

  static int variantIdFromName(std::string_view variant) noexcept;
  static std::string_view variantNameFromId(int id) noexcept;
  static bool canEat(const LivingEntity &target) noexcept;

  std::optional<std::uint32_t> tongueTargetId() const;
  void setTongueTarget(const Entity *target);
  void eraseTongueTarget();
  bool eatEntity(World &world, LivingEntity &target);

  bool isBaby() const noexcept override { return false; }
  void setBaby(bool) override {}
  bool isFood(const ItemStack &stack) const override;
  bool isPregnant() const noexcept { return pregnant_; }
  bool canFallInLove() const noexcept override {
    return !isPregnant() && Animal::canFallInLove();
  }
  void spawnChildFromBreeding(World &world, Animal &partner) override;
  void aiStep(World &world) override;
  bool causeFallDamage(World &world, double distance, float damageMultiplier,
                       DamageKind kind) override;
  std::shared_ptr<AgeableMob>
  getBreedOffspring(World &world, const AgeableMob &partner);
  using Animal::finalizeSpawn;
  SpawnGroupData finalizeSpawn(World &world, SpawnGroupData groupData,
                               EntitySpawnReason reason) override;
  void syncDataFields() override;
  void addAdditionalSaveData(nbt::Tag &compound) const override;
  void readAdditionalSaveData(const nbt::Tag &compound) override;

protected:
  void registerGoals() override;
  bool isAllowedAdditionalSaveField(std::string_view name) const override;

private:
  void tryLaySpawn(World &world);
  bool pregnant_ = false;
  int nextShoreSearchTick_ = 0;
  int variantId_ = kVariantTemperate;
  int tongueTimer_ = 0;
  int eatCooldown_ = 0;
  std::weak_ptr<LivingEntity> tongueTarget_;
};

} // namespace tuff
