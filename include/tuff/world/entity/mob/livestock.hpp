#pragma once
#include "tuff/world/entity/mob/ageable_mob.hpp"
/// @file livestock.hpp
/// @brief 26.1 家畜生物子类：`Pig`、`Cow`（含 `minecraft:mooshroom`）、`Sheep`。
///
/// 源码对照：`net.minecraft.world.entity.animal.{pig.Pig,cow.AbstractCow,cow.Cow,sheep.Sheep}`。

#include <cstdint>
#include <memory>
#include <string_view>

namespace tuff {

class EatBlockGoal;

/// 猪实体（`minecraft:pig`），对应原版 26.1 `Pig.java`。
// TODO: saddle equipment/steering boost (`ItemBasedSteering` / `DATA_BOOST_TIME`)
// and 26.1 `PigVariant` / `PigSoundVariant` entity data serializers.
class Pig final : public Animal {
public:
  explicit Pig(std::string_view typeId = "minecraft:pig");

  bool isFood(const ItemStack &stack) const override;
  std::shared_ptr<AgeableMob>
  getBreedOffspring(World &world, const AgeableMob &partner) override;

protected:
  void registerGoals() override;
};

/// 牛实体（`minecraft:cow`），对应原版 26.1 `AbstractCow.java` / `Cow.java`。
// TODO: 26.1 `CowVariant` / `CowSoundVariant` entity data serializers.
class Cow : public Animal {
public:
  explicit Cow(std::string_view typeId = "minecraft:cow");

  bool interact(World &world, ServerPlayer &player) override;
  bool isFood(const ItemStack &stack) const override;
  std::shared_ptr<AgeableMob>
  getBreedOffspring(World &world, const AgeableMob &partner) override;

protected:
  void registerGoals() override;
};

/// 哞菇实体（`minecraft:mooshroom`），对应原版 26.1 `MushroomCow.java`。
/// 继承 `Cow` 保留挤奶/喂食繁殖与基类兼容性，支持 `red`/`brown` 变种（`"Type"` NBT）及剪刀剪除蘑菇转化为牛。
class Mooshroom final : public Cow {
public:
  static constexpr std::uint8_t kDataTypeId = 18;
  enum class Variant : int { Red = 0, Brown = 1 };

  explicit Mooshroom(std::string_view typeId = "minecraft:mooshroom");

  Variant variant() const;
  void setVariant(Variant variant);
  std::string_view variantName() const;
  void setVariantName(std::string_view name);
  void toggleVariant();

  bool readyForShearing() const noexcept { return isAlive() && !isBaby(); }
  void shear(World &world, SoundSource source, const ItemStack &tool);

  bool interact(World &world, ServerPlayer &player) override;
  std::shared_ptr<AgeableMob>
  getBreedOffspring(World &world, const AgeableMob &partner) override;
  void syncDataFields() override;
  void addAdditionalSaveData(nbt::Tag &compound) const override;
  void readAdditionalSaveData(const nbt::Tag &compound) override;

protected:
  bool isAllowedAdditionalSaveField(std::string_view name) const override;

private:
  std::optional<nbt::Tag> stewEffects_;
};

/// 绵羊实体（`minecraft:sheep`），对应原版 26.1 `Sheep.java`。
class Sheep final : public Animal {
public:
  static constexpr std::uint8_t kDataWoolId = 18;

  explicit Sheep(std::string_view typeId = "minecraft:sheep");

  std::uint8_t color() const;
  void setColor(std::uint8_t colorId);
  bool isSheared() const;
  void setSheared(bool sheared);
  int eatAnimationTick() const noexcept { return eatAnimationTick_; }

  static std::uint8_t getRandomSheepColor(Random &random);
  static std::string_view woolItemNameForColor(std::uint8_t colorId);

  using Animal::finalizeSpawn;
  SpawnGroupData finalizeSpawn(World &world, SpawnGroupData groupData,
                               EntitySpawnReason reason) override;
  SpawnGroupData finalizeSpawn(Random &random, float specialMultiplier,
                               SpawnGroupData groupData,
                               EntitySpawnReason reason) override;
  void customServerAiStep(World &world) override;
  void ate(World &world) override;
  bool interact(World &world, ServerPlayer &player) override;
  bool isFood(const ItemStack &stack) const override;
  std::shared_ptr<AgeableMob>
  getBreedOffspring(World &world, const AgeableMob &partner) override;
  void addAdditionalSaveData(nbt::Tag &compound) const override;
  void readAdditionalSaveData(const nbt::Tag &compound) override;

protected:
  void registerGoals() override;
  bool isAllowedAdditionalSaveField(std::string_view name) const override;

private:
  EatBlockGoal *eatBlockGoal_ = nullptr;
  int eatAnimationTick_ = 0;
};

/// 鸡实体（`minecraft:chicken`），对应原版 26.1 `Chicken.java`。
/// 支持空中缓降（`deltaMovement.y *= 0.6`）、免疫摔落伤害、周期下蛋与种子繁殖。
class Chicken final : public Animal {
public:
  static constexpr std::uint8_t kDataVariantId = 18;
  enum class Variant : int { Cold = 0, Temperate = 1, Warm = 2 };

  explicit Chicken(std::string_view typeId = "minecraft:chicken");

  Variant variant() const;
  void setVariant(Variant variant);
  void aiStep(World &world) override;
  bool isFlapping() const override { return flyDist > nextFlap; }
  void onFlap(World &world) override {
    (void)world;
    nextFlap = static_cast<float>(flyDist) + flapSpeed / 2.0f;
  }
  bool causeFallDamage(World &world, double distance, float damageMultiplier,
                       DamageKind kind) override {
    (void)world;
    (void)distance;
    (void)damageMultiplier;
    (void)kind;
    return false;
  }
  bool removeWhenFarAway(double distSqr) const override {
    (void)distSqr;
    return isChickenJockey_;
  }
  int getBaseExperienceReward(World &world) const override;
  bool isFood(const ItemStack &stack) const override;
  std::shared_ptr<AgeableMob>
  getBreedOffspring(World &world, const AgeableMob &partner) override;
  using Animal::finalizeSpawn;
  SpawnGroupData finalizeSpawn(World &world, SpawnGroupData groupData,
                               EntitySpawnReason reason) override;
  void syncDataFields() override;
  void addAdditionalSaveData(nbt::Tag &compound) const override;
  void readAdditionalSaveData(const nbt::Tag &compound) override;

  int eggTime() const noexcept { return eggTime_; }
  void setEggTime(int ticks) noexcept { eggTime_ = ticks; }
  bool isChickenJockey() const noexcept { return isChickenJockey_; }
  void setChickenJockey(bool value) noexcept { isChickenJockey_ = value; }

  float flapSpeed = 0.0f;

protected:
  void registerGoals() override;
  bool isAllowedAdditionalSaveField(std::string_view name) const override;

private:
  int eggTime_;
  bool isChickenJockey_ = false;
};

} // namespace tuff
