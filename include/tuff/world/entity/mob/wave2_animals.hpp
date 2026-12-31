#pragma once
/// @file wave2_animals.hpp
/// @brief 26.1 补充动物实体：`Dolphin`、`Fox`、`Parrot`、`Goat`、`Armadillo`，
/// 对齐其 SynchedEntityData 槽位与 EntityEvent 广播语义。

#include "tuff/world/entity/mob/neutral_mob.hpp"
#include "tuff/world/entity/mob/tamable_and_pets.hpp"
#include "tuff/world/entity/mob/water_animal.hpp"

#include <cstdint>
#include <memory>
#include <optional>
#include <string_view>
#include <vector>

namespace tuff {

/// 海豚实体（`minecraft:dolphin`），对应原版 26.1 `Dolphin.java`。
class Dolphin final : public AgeableWaterCreature {
public:
  static constexpr std::uint8_t kDataGotFishId = 18;
  static constexpr std::uint8_t kDataMoistnessLevelId = 19;
  static constexpr int kTotalMoistnessLevel = 2400;

  bool canBreatheUnderwater() const override { return false; }
  int maxAirSupply() const override { return 4800; }
  explicit Dolphin(std::string_view typeId = "minecraft:dolphin");

  bool gotFish() const;
  void setGotFish(bool gotFish);
  int moistnessLevel() const;
  void setMoistnessLevel(int level);

  std::optional<Pos> treasurePos() const noexcept { return treasurePos_; }
  void setTreasurePos(std::optional<Pos> pos) noexcept { treasurePos_ = pos; }
  void triggerTreasureSearch(World &world);

  bool interact(World &world, ServerPlayer &player) override;
  void tick(World &world) override;
  std::shared_ptr<AgeableMob>
  getBreedOffspring(World &world, const AgeableMob &partner);
  void addAdditionalSaveData(nbt::Tag &compound) const override;
  void readAdditionalSaveData(const nbt::Tag &compound) override;

protected:
  int increaseAirSupply(int) const override { return maxAirSupply(); }
  void pickUpItem(World &world, ItemEntity &itemEntity) override;
  void handleAirSupply(World &, int) override {}
  void registerGoals() override;
  std::unique_ptr<PathNavigation> createNavigation() override;
  std::unique_ptr<MoveControl> createMoveControl() override;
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

  bool isSitting() const;
  void setSitting(bool sitting);
  bool isCrouching() const override;
  void setIsCrouching(bool crouching);
  bool isInterested() const;
  void setIsInterested(bool interested);
  bool isPouncing() const;
  void setIsPouncing(bool pouncing);
  bool isSleeping() const;
  void setSleeping(bool sleeping);
  bool isFaceplanted() const;
  void setFaceplanted(bool faceplanted);
  bool isDefending() const;
  void setDefending(bool defending);

  std::vector<EntityUuid> trustedUuids() const;
  void addTrustedUuid(const EntityUuid &uuid);
  bool trusts(const EntityUuid &uuid) const;
  void clearTrusted();

  void aiStep(World &world) override;
  bool isFood(const ItemStack &stack) const override;
  std::shared_ptr<AgeableMob>
  getBreedOffspring(World &world, const AgeableMob &partner);
  void addAdditionalSaveData(nbt::Tag &compound) const override;
  void readAdditionalSaveData(const nbt::Tag &compound) override;

protected:
  void registerGoals() override;
  bool isAllowedAdditionalSaveField(std::string_view name) const override;

private:
  bool getFoxFlag(std::uint8_t flag) const;
  void setFoxFlag(std::uint8_t flag, bool value);
  int ticksSinceEaten_ = 0;
};

/// 鹦鹉实体（`minecraft:parrot`），对应原版 26.1 `Parrot.java`。
class Parrot final : public TamableAnimal {
public:
  static constexpr std::uint8_t kDataVariantId = 20;

  explicit Parrot(std::string_view typeId = "minecraft:parrot");

  int variantId() const;
  void setVariantId(int variantId);

  void tick(World &world) override;
  bool canSitOnShoulder() const noexcept { return rideCooldownCounter_ > 100; }
  bool setEntityOnShoulder(World &world, ServerPlayer &player);

  bool isFlying() const noexcept { return !onGround; }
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

private:
  int rideCooldownCounter_ = 0;

protected:
  bool canFlyToOwner() const override { return true; }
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
  int ramCooldown() const noexcept { return ramCooldown_; }
  void setRamCooldown(int ticks) noexcept { ramCooldown_ = ticks; }
  int longJumpCooldown() const noexcept { return longJumpCooldown_; }
  void setLongJumpCooldown(int ticks) noexcept { longJumpCooldown_ = ticks; }

  void startRam(World &world);
  void endRam(World &world);
  bool dropHorn(World &world);
  bool ramTarget(World &world, LivingEntity &target);
  bool ramBlock(World &world, Pos blockPos);

  bool interact(World &world, ServerPlayer &player) override;
  void aiStep(World &world) override;
  bool isFood(const ItemStack &stack) const override;
  std::shared_ptr<AgeableMob>
  getBreedOffspring(World &world, const AgeableMob &partner);
  void addAdditionalSaveData(nbt::Tag &compound) const override;
  void readAdditionalSaveData(const nbt::Tag &compound) override;

protected:
  void registerGoals() override;
  bool isAllowedAdditionalSaveField(std::string_view name) const override;

private:
  bool isLoweringHead_ = false;
  int lowerHeadTick_ = 0;
  int ramCooldown_ = 600;
  int longJumpCooldown_ = 1200;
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
  static constexpr int kMinScuteDropTicks = 6000;
  static constexpr int kMaxScuteDropTicks = 12000;

  explicit Armadillo(std::string_view typeId = "minecraft:armadillo");

  ArmadilloState state() const;
  void switchToState(ArmadilloState state);
  bool isScared() const { return state() != ArmadilloState::Idle; }
  bool isScaredBy(const LivingEntity &other) const;
  void rollUp(World &world);
  void rollOut(World &world);
  bool brushOffScute(World &world, ServerPlayer *interactingPlayer,
                     ItemStack &tool);

  void setDangerDetected(bool danger) noexcept {
    dangerDetected_ = danger;
    scaredTicks_ = danger ? 80 : 0;
  }
  bool dangerDetected() const noexcept { return dangerDetected_; }
  int scaredTicks() const noexcept { return scaredTicks_; }
  void setScaredTicks(int ticks) noexcept { scaredTicks_ = ticks; }
  int scuteTime() const noexcept { return scuteTime_; }
  void setScuteTime(int ticks) noexcept { scuteTime_ = ticks; }
  void setNextPeekTimer(int ticks) noexcept { nextPeekTimer_ = ticks; }
  int nextPeekTimer() const noexcept { return nextPeekTimer_; }
  void triggerPeek(World &world);

  bool interact(World &world, ServerPlayer &player) override;
  bool hurtServer(World &world, const DamageSource &source,
                  float amount) override;
  void aiStep(World &world) override;
  bool isFood(const ItemStack &stack) const override;
  std::shared_ptr<AgeableMob>
  getBreedOffspring(World &world, const AgeableMob &partner);
  void addAdditionalSaveData(nbt::Tag &compound) const override;
  void readAdditionalSaveData(const nbt::Tag &compound) override;

protected:
  void registerGoals() override;
  bool isAllowedAdditionalSaveField(std::string_view name) const override;

private:
  bool dangerDetected_ = false;
  int scaredTicks_ = 0;
  int scuteTime_ = 9000;
  int nextPeekTimer_ = 0;
  std::int64_t inStateTicks_ = 0;
};

/// 熊猫实体（`minecraft:panda`），对应原版 26.1 `Panda.java`。
/// 槽位 18..23：`UnhappyCounter`、`SneezeCounter`、`MainGene`、`HiddenGene`、`Flags`、`EatCounter`；
/// 支持隐性/显性基因遗传（`Normal`..`Aggressive`）、虚弱/懒惰属性调整、坐卧翻滚打喷嚏与竹子繁殖/进食。
class Panda final : public Animal {
public:
  enum class Gene : std::uint8_t {
    Normal = 0,
    Lazy = 1,
    Worried = 2,
    Playful = 3,
    Brown = 4,
    Weak = 5,
    Aggressive = 6,
  };

  static constexpr std::uint8_t kDataUnhappyCounterId = 18;
  static constexpr std::uint8_t kDataSneezeCounterId = 19;
  static constexpr std::uint8_t kDataMainGeneId = 20;
  static constexpr std::uint8_t kDataHiddenGeneId = 21;
  static constexpr std::uint8_t kDataFlagsId = 22;
  static constexpr std::uint8_t kDataEatCounterId = 23;

  static constexpr std::uint8_t kFlagSneeze = 2;
  static constexpr std::uint8_t kFlagRoll = 4;
  static constexpr std::uint8_t kFlagSit = 8;
  static constexpr std::uint8_t kFlagOnBack = 16;

  explicit Panda(std::string_view typeId = "minecraft:panda");

  Gene mainGene() const;
  void setMainGene(Gene gene);
  Gene hiddenGene() const;
  void setHiddenGene(Gene gene);
  Gene variant() const;
  bool isLazy() const { return variant() == Gene::Lazy; }
  bool isWorried() const { return variant() == Gene::Worried; }
  bool isPlayful() const { return variant() == Gene::Playful; }
  bool isBrown() const { return variant() == Gene::Brown; }
  bool isWeak() const { return variant() == Gene::Weak; }
  bool isAggressivePanda() const { return variant() == Gene::Aggressive; }

  int unhappyCounter() const;
  void setUnhappyCounter(int value);
  int sneezeCounter() const;
  void setSneezeCounter(int value);
  int eatCounter() const;
  void setEatCounter(int value);
  bool isSneezing() const;
  void sneeze(bool value);
  bool isRolling() const;
  void roll(bool value);
  bool isSitting() const;
  void sit(bool value);
  bool isOnBack() const;
  void setOnBack(bool value);

  void applyGeneAttributes();
  bool canBeLeashed() const noexcept { return false; }

  void tick(World &world) override;
  void aiStep(World &world) override;
  bool isFood(const ItemStack &stack) const override;
  std::shared_ptr<AgeableMob>
  getBreedOffspring(World &world, const AgeableMob &partner);

  using Animal::finalizeSpawn;
  SpawnGroupData finalizeSpawn(World &world, SpawnGroupData groupData,
                               EntitySpawnReason reason) override;

  void addAdditionalSaveData(nbt::Tag &compound) const override;
  void readAdditionalSaveData(const nbt::Tag &compound) override;

protected:
  void registerGoals() override;
  bool isAllowedAdditionalSaveField(std::string_view name) const override;

private:
  bool getPandaFlag(std::uint8_t flag) const;
  void setPandaFlag(std::uint8_t flag, bool value);
  int rollCounter_ = 0;
};

/// 北极熊实体（`minecraft:polar_bear`），对应原版 26.1 `PolarBear.java`。
/// 槽位 18 `DATA_STANDING_ID` + 中立持久仇恨状态（`AngerTime`/`AngryAt`）+ 不可喂食繁殖。
class PolarBear final : public Animal {
public:
  static constexpr std::uint8_t kDataStandingId = 18;

  explicit PolarBear(std::string_view typeId = "minecraft:polar_bear");

  bool isStanding() const;
  void setStanding(bool standing);
  bool isAngry() const noexcept { return anger_.isAngry(); }
  void startPersistentAngerTimer(World &world);
  NeutralMobState &angerState() noexcept { return anger_; }
  const NeutralMobState &angerState() const noexcept { return anger_; }

  bool isFood(const ItemStack &stack) const override {
    (void)stack;
    return false;
  }
  std::shared_ptr<AgeableMob>
  getBreedOffspring(World &world, const AgeableMob &partner);
  bool hurtServer(World &world, const DamageSource &source,
                  float amount) override;
  void onAddedToWorld(World &world) override;
  void aiStep(World &world) override;

  void addAdditionalSaveData(nbt::Tag &compound) const override;
  void readAdditionalSaveData(const nbt::Tag &compound) override;

protected:
  void registerGoals() override;
  bool isAllowedAdditionalSaveField(std::string_view name) const override;

private:
  NeutralMobState anger_;
};

/// 海龟实体（`minecraft:turtle`），对应原版 26.1 `Turtle.java`。
/// 槽位 18 `HAS_EGG`、槽位 19 `LAYING_EGG`、`home_pos`/`has_egg` NBT、
/// 海草繁殖产卵（沙地放置 `minecraft:turtle_egg`）、成年掉落鳞甲（`turtle_scute`）。
class Turtle final : public Animal {
public:
  static constexpr std::uint8_t kDataHasEggId = 18;
  static constexpr std::uint8_t kDataLayingEggId = 19;

  explicit Turtle(std::string_view typeId = "minecraft:turtle");

  Pos homePos() const noexcept { return homePos_; }
  void setHomePos(Pos pos) noexcept { homePos_ = pos; }
  bool hasEgg() const;
  void setHasEgg(bool hasEgg);
  bool isLayingEgg() const;
  void setLayingEgg(bool layingEgg);
  int layEggCounter() const noexcept { return layEggCounter_; }

  bool isPushedByFluid() const { return false; }
  bool canBeLeashed() const noexcept { return false; }
  bool isFood(const ItemStack &stack) const override;
  bool canFallInLove() const noexcept override {
    return !hasEgg() && Animal::canFallInLove();
  }
  void spawnChildFromBreeding(World &world, Animal &partner) override;
  std::shared_ptr<AgeableMob>
  getBreedOffspring(World &world, const AgeableMob &partner);

  using Animal::finalizeSpawn;
  SpawnGroupData finalizeSpawn(World &world, SpawnGroupData groupData,
                               EntitySpawnReason reason) override;

  void aiStep(World &world) override;
  void addAdditionalSaveData(nbt::Tag &compound) const override;
  void readAdditionalSaveData(const nbt::Tag &compound) override;

protected:
  void registerGoals() override;
  bool isAllowedAdditionalSaveField(std::string_view name) const override;

private:
  void tickEggLaying(World &world);

  Pos homePos_{0, 0, 0};
  int nextBeachSearchTick_ = 0;
  int layEggCounter_ = 0;
  bool wasBaby_ = false;
  bool dropScutePending_ = false;
};

} // namespace tuff
