#pragma once
#include "tuff/world/entity/mob/pathfinder_mob.hpp"
/// @file golems.hpp
/// @brief 26.1 主世界傀儡生物：`AbstractGolem`、`IronGolem`、`SnowGolem` 与 `CopperGolem`。
///
/// 源码对照：`net.minecraft.world.entity.animal.golem.{AbstractGolem,IronGolem,SnowGolem,CopperGolem}`。

#include "tuff/world/entity/ai/goal/ranged_and_special_goals.hpp"
#include "tuff/world/entity/mob/neutral_mob.hpp"

#include <cstdint>
#include <optional>
#include <string_view>
#include <vector>

namespace tuff {

class Block;
struct DamageSource;
class Random;
class ServerPlayer;

/// 26.1 铜氧化阶段（对应 `WeatheringCopper.WeatherState`）。
enum class CopperWeatherState : int {
  Unaffected = 0,
  Exposed = 1,
  Weathered = 2,
  Oxidized = 3,
};

/// 26.1 铜傀儡交互动画/状态（对应 `CopperGolemState`）。
enum class CopperGolemState : int {
  Idle = 0,
  GettingItem = 1,
  GettingNoItem = 2,
  DroppingItem = 3,
  DroppingNoItem = 4,
};

std::string_view copperWeatherStateName(CopperWeatherState s) noexcept;
std::optional<CopperWeatherState>
parseCopperWeatherState(std::string_view s) noexcept;
CopperWeatherState nextCopperWeatherState(CopperWeatherState s) noexcept;
CopperWeatherState previousCopperWeatherState(CopperWeatherState s) noexcept;
std::string_view copperGolemStateName(CopperGolemState s) noexcept;
std::optional<CopperGolemState>
parseCopperGolemState(std::string_view s) noexcept;
float copperGolemDirectionToYRot(Direction d) noexcept;
Direction copperGolemHorizontalDirectionFromYRot(float yRot) noexcept;
const Block &
copperGolemStatueBlockForWeatherState(CopperWeatherState s) noexcept;
std::optional<CopperWeatherState>
weatherStateForCopperGolemStatueBlock(const Block &block) noexcept;
const Block &copperChestBlockForWeatherState(CopperWeatherState s) noexcept;
std::optional<CopperWeatherState>
copperWeatherStateFromCopperBlock(const Block &block) noexcept;

/// 傀儡抽象基类，对应原版 26.1 `AbstractGolem.java`。
class AbstractGolem : public PathfinderMob {
public:
  using PathfinderMob::PathfinderMob;

  int getAmbientSoundInterval() const noexcept { return 120; }
  bool removeWhenFarAway(double distSqr) const override {
    (void)distSqr;
    return false;
  }
};

/// 铁傀儡实体（`minecraft:iron_golem`），对应原版 26.1 `IronGolem.java`。
// TODO: Village defense goals (DefendVillageTargetGoal, MoveBackToVillageGoal,
// GolemRandomStrollInVillageGoal, OfferFlowerGoal) once Village/Gossip systems exist.
class IronGolem final : public PathfinderMob {
public:
  static constexpr std::uint8_t kDataFlagsId = 16;
  static constexpr std::int8_t kFlagPlayerCreated = 1;
  static constexpr float kIronIngotHealAmount = 25.0f;

  explicit IronGolem(std::string_view typeId = "minecraft:iron_golem");

  bool isPlayerCreated() const;
  void setPlayerCreated(bool value);
  int attackAnimationTick() const noexcept { return attackAnimationTick_; }
  int offerFlowerTick() const noexcept { return offerFlowerTick_; }

  NeutralMobState &angerState() noexcept { return anger_; }
  const NeutralMobState &angerState() const noexcept { return anger_; }

  bool removeWhenFarAway(double distSqr) const override {
    (void)distSqr;
    return false;
  }
  bool causeFallDamage(World &world, double distance, float damageMultiplier,
                       DamageKind kind) override;
  bool canBreatheUnderwater() const override { return true; }
  bool checkSpawnObstruction(World &world) const override;
  bool canAttack(World &world, const LivingEntity &target) const override;
  bool canAttack(const LivingEntity &target) const override;
  bool doHurtTarget(World &world, Entity &target) override;
  bool hurtServer(World &world, const DamageSource &source,
                  float amount) override;
  bool interact(World &world, ServerPlayer &player) override;
  void onAddedToWorld(World &world) override;
  void aiStep(World &world) override;
  void offerFlower(World &world, bool offer);

  void syncDataFields() override;
  void addAdditionalSaveData(nbt::Tag &compound) const override;
  void readAdditionalSaveData(const nbt::Tag &compound) override;

protected:
  void registerGoals() override;
  void doPush(Entity &other) override;
  bool isAllowedAdditionalSaveField(std::string_view name) const override;

private:
  enum class Crackiness { None, Low, Medium, High };

  Crackiness crackiness() const;

  NeutralMobState anger_;
  int attackAnimationTick_ = 0;
  int offerFlowerTick_ = 0;
};

/// 雪傀儡实体（`minecraft:snow_golem`），对应原版 26.1 `SnowGolem.java`。
class SnowGolem final : public PathfinderMob, public RangedAttackMob {
public:
  static constexpr std::uint8_t kDataPumpkinId = 16;
  static constexpr std::int8_t kFlagPumpkin = 16;

  explicit SnowGolem(std::string_view typeId = "minecraft:snow_golem");

  bool hasPumpkin() const;
  void setPumpkin(bool pumpkin);

  bool removeWhenFarAway(double distSqr) const override {
    (void)distSqr;
    return false;
  }
  bool isSensitiveToWater() const override { return true; }
  void aiStep(World &world) override;
  bool interact(World &world, ServerPlayer &player) override;
  void performRangedAttack(World &world, LivingEntity &target,
                           float distanceFactor) override;

  void syncDataFields() override;
  void addAdditionalSaveData(nbt::Tag &compound) const override;
  void readAdditionalSaveData(const nbt::Tag &compound) override;

protected:
  void registerGoals() override;
  bool isAllowedAdditionalSaveField(std::string_view name) const override;
};

/// 铜傀儡实体（`minecraft:copper_golem`），对应原版 26.1 `CopperGolem.java` 与 `CopperGolemAi.java`。
class CopperGolem final : public AbstractGolem {
public:
  static constexpr std::uint8_t kDataWeatherStateId = 16;
  static constexpr std::uint8_t kDataCopperGolemStateId = 17;
  static constexpr EquipmentSlot kEquipmentSlotAntenna = EquipmentSlot::Saddle;
  static constexpr std::int64_t kUnsetWeatheringTick = -1;
  static constexpr std::int64_t kWaxedWeatheringTick = -2;
  static constexpr int kWeatheringTickFrom = 504000;
  static constexpr int kWeatheringTickTo = 552000;

  explicit CopperGolem(std::string_view typeId = "minecraft:copper_golem");

  CopperWeatherState weatherState() const;
  void setWeatherState(CopperWeatherState state);

  CopperGolemState state() const;
  void setState(CopperGolemState state);

  std::int64_t nextWeatheringTick() const noexcept {
    return nextWeatheringTick_;
  }
  void setNextWeatheringTick(std::int64_t tick) noexcept {
    nextWeatheringTick_ = tick;
  }
  bool isWaxed() const noexcept {
    return nextWeatheringTick_ == kWaxedWeatheringTick;
  }

  void setOpenedChestPos(std::optional<Pos> pos) noexcept {
    openedChestPos_ = pos;
  }
  const std::optional<Pos> &openedChestPos() const noexcept {
    return openedChestPos_;
  }
  bool readyForShearing() const;

  void spawn(World &world, CopperWeatherState weatherState);
  void playSpawnSound(World &world);
  void updateWeathering(World &world, Random &random, std::int64_t gameTime);
  bool turnToStatue(World &world);

  using AbstractGolem::finalizeSpawn;
  SpawnGroupData finalizeSpawn(World &world, SpawnGroupData groupData,
                               EntitySpawnReason reason) override;
  void tick(World &world) override;
  void customServerAiStep(World &world) override;
  bool interact(World &world, ServerPlayer &player) override;
  bool hurtServer(World &world, const DamageSource &source,
                  float amount) override;
  void onRemovedFromWorld(World &world) override;

  void syncDataFields() override;
  void addAdditionalSaveData(nbt::Tag &compound) const override;
  void readAdditionalSaveData(const nbt::Tag &compound) override;

protected:
  void registerGoals() override;
  void actuallyHurt(World &world, const DamageSource &source,
                    float amount) override;
  bool isAllowedAdditionalSaveField(std::string_view name) const override;

private:
  enum class TransportPhase { Travelling, Queuing, Interacting };
  enum class ContainerInteractionKind {
    None,
    PickupItem,
    PickupNoItem,
    PlaceItem,
    PlaceNoItem,
  };
  struct ContainerMemoryEntry {
    Pos pos{};
    std::int64_t expireAtGameTime = 0;
  };

  void dropPreservedEquipment(World &world);
  void closeOpenedChest(World &world);
  void applyLightningDeoxidation(const DamageSource &source);
  void tickTransportBehavior(World &world);
  void stopTransportTarget(World &world, bool markVisited);
  void clearTransportMemories() noexcept;
  void pruneExpiredTransportMemories(std::int64_t gameTime) noexcept;
  bool isContainerRemembered(Pos pos, std::int64_t gameTime) const noexcept;
  void rememberContainer(std::vector<ContainerMemoryEntry> &list,
                         std::size_t maxEntries, World &world, Pos pos,
                         const BlockState &state);

  std::optional<Pos> openedChestPos_;
  std::optional<EntityUuid> lastLightningBoltUuid_;
  std::int64_t nextWeatheringTick_ = kUnsetWeatheringTick;
  int transportCooldownTicks_ = -1;
  TransportPhase transportPhase_ = TransportPhase::Travelling;
  ContainerInteractionKind interactionKind_ = ContainerInteractionKind::None;
  int ticksSinceReachingTarget_ = 0;
  int queuingTicks_ = 0;
  std::optional<Pos> transportTargetPos_;
  int idleStrollCooldown_ = 0;
  std::vector<ContainerMemoryEntry> visitedContainers_;
  std::vector<ContainerMemoryEntry> unreachableContainers_;
};

} // namespace tuff
