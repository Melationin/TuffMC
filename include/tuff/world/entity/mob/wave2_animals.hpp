#pragma once
/// @file wave2_animals.hpp
/// @brief 26.1 补充动物实体：`Dolphin`、`Fox`、`Parrot`、`Goat`、`Armadillo`，
/// 对齐其 SynchedEntityData 槽位与 EntityEvent 广播语义。

#include "tuff/world/entity/mob/tamable_and_pets.hpp"
#include "tuff/world/entity/mob/water_animal.hpp"

#include <cstdint>
#include <memory>
#include <optional>
#include <string_view>

namespace tuff {

/// 海豚实体（`minecraft:dolphin`），对应原版 26.1 `Dolphin.java`。
class Dolphin final : public AgeableWaterCreature {
public:
  static constexpr std::uint8_t kDataGotFishId = 18;
  static constexpr std::uint8_t kDataMoistnessLevelId = 19;
  static constexpr int kTotalMoistnessLevel = 2400;

  explicit Dolphin(std::string_view typeId = "minecraft:dolphin");

  bool gotFish() const;
  void setGotFish(bool gotFish);
  int moistnessLevel() const;
  void setMoistnessLevel(int level);

  std::optional<Pos> treasurePos() const noexcept { return treasurePos_; }
  void setTreasurePos(std::optional<Pos> pos) noexcept { treasurePos_ = pos; }
  void triggerTreasureSearch(World &world);

  std::shared_ptr<AgeableMob>
  getBreedOffspring(World &world, const AgeableMob &partner);
  void addAdditionalSaveData(nbt::Tag &compound) const override;
  void readAdditionalSaveData(const nbt::Tag &compound) override;

protected:
  void registerGoals() override;
  bool isAllowedAdditionalSaveField(std::string_view name) const override;

private:
  std::optional<Pos> treasurePos_;
};

/// 狐狸实体（`minecraft:fox`），对应原版 26.1 `Fox.java`。
class Fox final : public Animal {
public:
  static constexpr std::uint8_t kDataTypeId = 18;
  static constexpr std::uint8_t kDataFlagsId = 19;
  static constexpr std::uint8_t kDataTrustedId0 = 20;
  static constexpr std::uint8_t kDataTrustedId1 = 21;

  explicit Fox(std::string_view typeId = "minecraft:fox");

  int variantId() const;
  void setVariantId(int variantId);
  int ticksSinceEaten() const noexcept { return ticksSinceEaten_; }
  void setTicksSinceEaten(int ticks) noexcept { ticksSinceEaten_ = ticks; }

  void aiStep(World &world) override;
  bool isFood(const ItemStack &stack) const override;
  std::shared_ptr<AgeableMob>
  getBreedOffspring(World &world, const AgeableMob &partner) override;
  void addAdditionalSaveData(nbt::Tag &compound) const override;
  void readAdditionalSaveData(const nbt::Tag &compound) override;

protected:
  void registerGoals() override;
  bool isAllowedAdditionalSaveField(std::string_view name) const override;

private:
  int ticksSinceEaten_ = 0;
};

/// 鹦鹉实体（`minecraft:parrot`），对应原版 26.1 `Parrot.java`。
class Parrot final : public TamableAnimal {
public:
  static constexpr std::uint8_t kDataVariantId = 20;

  explicit Parrot(std::string_view typeId = "minecraft:parrot");

  int variantId() const;
  void setVariantId(int variantId);

  bool isBaby() const noexcept override { return false; }
  bool isFood(const ItemStack &stack) const override {
    (void)stack;
    return false;
  }
  bool interact(World &world, ServerPlayer &player) override;
  void aiStep(World &world) override;
  bool isFlapping() const override { return flyDist > nextFlap; }
  void onFlap(World &world) override {
    (void)world;
    nextFlap = static_cast<float>(flyDist) + flapSpeed / 2.0f;
  }
  bool hurtServer(World &world, const DamageSource &source,
                  float amount) override;
  void addAdditionalSaveData(nbt::Tag &compound) const override;
  void readAdditionalSaveData(const nbt::Tag &compound) override;

  float flapSpeed = 0.0f;

protected:
  void registerGoals() override;
  bool isAllowedAdditionalSaveField(std::string_view name) const override;
};

/// 山羊实体（`minecraft:goat`），对应原版 26.1 `Goat.java`。
class Goat final : public Animal {
public:
  static constexpr std::uint8_t kDataIsScreamingGoatId = 18;
  static constexpr std::uint8_t kDataHasLeftHornId = 19;
  static constexpr std::uint8_t kDataHasRightHornId = 20;

  explicit Goat(std::string_view typeId = "minecraft:goat");

  bool isScreamingGoat() const;
  void setScreamingGoat(bool screaming);
  bool hasLeftHorn() const;
  bool hasRightHorn() const;
  bool isLoweringHead() const noexcept { return isLoweringHead_; }
  int lowerHeadTick() const noexcept { return lowerHeadTick_; }

  void startRam(World &world);
  void endRam(World &world);

  void aiStep(World &world) override;
  bool isFood(const ItemStack &stack) const override;
  std::shared_ptr<AgeableMob>
  getBreedOffspring(World &world, const AgeableMob &partner) override;
  void addAdditionalSaveData(nbt::Tag &compound) const override;
  void readAdditionalSaveData(const nbt::Tag &compound) override;

protected:
  void registerGoals() override;
  bool isAllowedAdditionalSaveField(std::string_view name) const override;

private:
  bool isLoweringHead_ = false;
  int lowerHeadTick_ = 0;
};

/// 犰狳实体（`minecraft:armadillo`），对应原版 26.1 `Armadillo.java` 与 `ArmadilloAi.java`。
class Armadillo final : public Animal {
public:
  enum class ArmadilloState : int {
    Idle = 0,
    Rolling = 1,
    Scared = 2,
    Unrolling = 3,
  };

  static constexpr std::uint8_t kDataArmadilloStateId = 18;

  explicit Armadillo(std::string_view typeId = "minecraft:armadillo");

  ArmadilloState state() const;
  void switchToState(ArmadilloState state);
  void setDangerDetected(bool danger) noexcept { dangerDetected_ = danger; }
  bool dangerDetected() const noexcept { return dangerDetected_; }
  void setNextPeekTimer(int ticks) noexcept { nextPeekTimer_ = ticks; }
  int nextPeekTimer() const noexcept { return nextPeekTimer_; }
  void triggerPeek(World &world);

  void aiStep(World &world) override;
  bool isFood(const ItemStack &stack) const override;
  std::shared_ptr<AgeableMob>
  getBreedOffspring(World &world, const AgeableMob &partner) override;
  void addAdditionalSaveData(nbt::Tag &compound) const override;
  void readAdditionalSaveData(const nbt::Tag &compound) override;

protected:
  void registerGoals() override;
  bool isAllowedAdditionalSaveField(std::string_view name) const override;

private:
  bool dangerDetected_ = false;
  int nextPeekTimer_ = 0;
  std::int64_t inStateTicks_ = 0;
};

} // namespace tuff
