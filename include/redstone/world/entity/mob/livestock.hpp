#pragma once
/// @file livestock.hpp
/// @brief 26.1 家畜生物子类：`Pig`、`Cow`（含 `minecraft:mooshroom`）、`Sheep`。
///
/// 源码对照：`net.minecraft.world.entity.animal.{pig.Pig,cow.AbstractCow,cow.Cow,sheep.Sheep}`。

#include <cstdint>
#include <memory>
#include <string_view>

namespace redstone {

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

/// 牛实体（覆盖 `minecraft:cow` 与 `minecraft:mooshroom`），对应原版 26.1 `AbstractCow.java` / `Cow.java`。
// TODO: milking with `minecraft:bucket` -> `milk_bucket`, MushroomCow stew/shearing,
// and 26.1 `CowVariant` / `CowSoundVariant` entity data serializers.
class Cow : public Animal {
public:
  explicit Cow(std::string_view typeId = "minecraft:cow");

  bool isFood(const ItemStack &stack) const override;
  std::shared_ptr<AgeableMob>
  getBreedOffspring(World &world, const AgeableMob &partner) override;

protected:
  void registerGoals() override;
};

/// 绵羊实体（`minecraft:sheep`），对应原版 26.1 `Sheep.java`。
class Sheep final : public Animal {
public:
  static constexpr std::uint8_t kDataWoolId = 17;

  explicit Sheep(std::string_view typeId = "minecraft:sheep");

  std::uint8_t color() const;
  void setColor(std::uint8_t colorId);
  bool isSheared() const;
  void setSheared(bool sheared);
  int eatAnimationTick() const noexcept { return eatAnimationTick_; }

  static std::uint8_t getRandomSheepColor(Random &random);
  static std::string_view woolItemNameForColor(std::uint8_t colorId);

  using Animal::finalizeSpawn;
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

} // namespace redstone
