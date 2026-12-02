#pragma once
/// @file tadpole_and_nautilus.hpp
/// @brief 26.1 蝌蚪（`minecraft:tadpole`）与鹦鹉螺/僵尸鹦鹉螺（`AbstractNautilus`、`ZombieNautilus`）。

#include "tuff/world/entity/mob.hpp"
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
  void growIntoFrog(World &world);

  int tadpoleAge_ = 0;
  int ageLockParticleTimer_ = 0;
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

} // namespace tuff
