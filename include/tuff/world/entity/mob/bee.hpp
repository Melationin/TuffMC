#pragma once
#include "tuff/world/entity/mob/ageable_mob.hpp"
/// @file bee.hpp
/// @brief 26.1 蜜蜂实体（`minecraft:bee`），对齐原版 `net.minecraft.world.entity.animal.bee.Bee`。

#include "tuff/world/entity/entity_base.hpp"
#include "tuff/world/entity/mob/neutral_mob.hpp"

#include <cstdint>
#include <memory>
#include <optional>
#include <string_view>

namespace tuff {

/// 蜜蜂实体（`minecraft:bee`），对应原版 26.1 `net.minecraft.world.entity.animal.bee.Bee`。
/// 实现飞行移动与 3D 寻路、授粉采蜜、作物催熟、归巢入巢、毒刺反击与毒刺后死亡倒计时、
/// 群蜂联防仇恨及完整 Anvil NBT 持久化。
class Bee final : public Animal {
public:
  // 26.1 `AgeableMob` 已占用槽位 16 (`DATA_BABY_ID`) 与 17 (`AGE_LOCKED`)；
  // `Bee` 同步数据对应原版 26.1 槽位 18 (`DATA_FLAGS_ID`) 与 19 (`DATA_ANGER_END_TIME`)。
  static constexpr std::uint8_t kDataFlagsId = 18;
  static constexpr std::uint8_t kDataAngerEndTimeId = 19;

  static constexpr std::int8_t kFlagRolling = 0x02;
  static constexpr std::int8_t kFlagHasStung = 0x04;
  static constexpr std::int8_t kFlagHasNectar = 0x08;

  static constexpr int kStingDeathCountdown = 1200;
  static constexpr int kTicksBeforeGoingToKnownFlower = 600;
  static constexpr int kTicksWithoutNectarBeforeGoingHome = 3600;
  static constexpr int kMaxCropsGrowable = 10;
  static constexpr int kPoisonSecondsNormal = 10;
  static constexpr int kPoisonSecondsHard = 18;
  static constexpr int kTooFarDistance = 48;
  static constexpr int kHiveCloseEnoughDistance = 2;
  static constexpr int kHiveSearchDistance = 20;
  static constexpr int kCooldownBeforeLocatingNewHive = 200;
  static constexpr int kCooldownBeforeLocatingNewFlower = 200;

  explicit Bee(std::string_view typeId = "minecraft:bee");

  bool canSerialize() const override { return true; }

  // --- 状态标志 ---
  bool hasNectar() const;
  void setHasNectar(bool value);
  bool hasStung() const;
  void setHasStung(bool value);
  bool isRolling() const;
  void setRolling(bool value);
  float getRollAmount(float partialTick = 1.0f) const noexcept;

  // --- 蜂巢 / 花朵 / 授粉状态 ---
  bool hasHive() const noexcept { return hivePos_.has_value(); }
  const std::optional<Pos> &hivePos() const noexcept { return hivePos_; }
  void setHivePos(std::optional<Pos> pos) noexcept { hivePos_ = pos; }

  bool hasSavedFlowerPos() const noexcept {
    return savedFlowerPos_.has_value();
  }
  const std::optional<Pos> &savedFlowerPos() const noexcept {
    return savedFlowerPos_;
  }
  void setSavedFlowerPos(std::optional<Pos> pos) noexcept {
    savedFlowerPos_ = pos;
  }

  int ticksWithoutNectarSinceExitingHive() const noexcept {
    return ticksWithoutNectarSinceExitingHive_;
  }
  void resetTicksWithoutNectarSinceExitingHive() noexcept {
    ticksWithoutNectarSinceExitingHive_ = 0;
  }

  int stayOutOfHiveCountdown() const noexcept {
    return stayOutOfHiveCountdown_;
  }
  void setStayOutOfHiveCountdown(int ticks) noexcept {
    stayOutOfHiveCountdown_ = ticks;
  }

  int numCropsGrownSincePollination() const noexcept {
    return numCropsGrownSincePollination_;
  }
  void incrementNumCropsGrownSincePollination() noexcept {
    ++numCropsGrownSincePollination_;
  }
  void resetNumCropsGrownSincePollination() noexcept {
    numCropsGrownSincePollination_ = 0;
  }
  void dropOffNectar();

  int timeSinceSting() const noexcept { return timeSinceSting_; }

  bool wantsToEnterHive(const World &world) const;
  bool isTooFarAway(Pos targetPos) const;
  bool isPollinating() const noexcept { return pollinating_; }
  void setPollinating(bool value) noexcept { pollinating_ = value; }
  void stopPollinating() noexcept { pollinating_ = false; }

  int remainingCooldownBeforeLocatingNewHive() const noexcept {
    return remainingCooldownBeforeLocatingNewHive_;
  }
  void setRemainingCooldownBeforeLocatingNewHive(int ticks) noexcept {
    remainingCooldownBeforeLocatingNewHive_ = ticks;
  }
  int remainingCooldownBeforeLocatingNewFlower() const noexcept {
    return remainingCooldownBeforeLocatingNewFlower_;
  }
  void setRemainingCooldownBeforeLocatingNewFlower(int ticks) noexcept {
    remainingCooldownBeforeLocatingNewFlower_ = ticks;
  }

  // --- 仇恨状态 (NeutralMob) ---
  bool isAngry() const noexcept { return anger_.isAngry(); }
  int remainingPersistentAngerTime() const noexcept {
    return anger_.remainingTime();
  }
  void setRemainingPersistentAngerTime(int ticks) noexcept;
  void startPersistentAngerTimer(World &world);
  void setPersistentAngerTarget(const LivingEntity *target);
  void stopBeingAngry();
  bool isAngryAt(const LivingEntity &entity, const World &world) const;
  NeutralMobState &angerState() noexcept { return anger_; }
  const NeutralMobState &angerState() const noexcept { return anger_; }

  // --- 飞行物理 ---
  bool isFlying() const noexcept { return !onGround; }
  bool isFlapping() const override { return isFlying() && tickCount % 2 == 0; }
  bool causeFallDamage(World &world, double distance, float damageMultiplier,
                       DamageKind kind) override {
    (void)world;
    (void)distance;
    (void)damageMultiplier;
    (void)kind;
    return false;
  }
  void checkFallDamage(World &world, double ya, bool onGroundNow) override {
    (void)world;
    (void)ya;
    (void)onGroundNow;
  }
  float getWalkTargetValue(World &world, Pos pos) const override;
  void travel(World &world, Vec3 input) override;

  // --- 生命周期与交互 ---
  void tick(World &world) override;
  void onAddedToWorld(World &world) override;
  void aiStep(World &world) override;
  void customServerAiStep(World &world) override;
  bool hurtServer(World &world, const DamageSource &source,
                  float amount) override;
  bool doHurtTarget(World &world, Entity &target) override;
  bool interact(World &world, ServerPlayer &player) override;
  bool isFood(const ItemStack &stack) const override;
  std::shared_ptr<AgeableMob>
  getBreedOffspring(World &world, const AgeableMob &partner) override;

  void syncDataFields() override;
  void addAdditionalSaveData(nbt::Tag &compound) const override;
  void readAdditionalSaveData(const nbt::Tag &compound) override;

  // --- 辅助判定与入巢 ---
  static bool attractsBees(const World &world, Pos pos);
  bool isHiveValid(const World &world) const;
  bool isHiveNearFire(const World &world) const;
  bool doesHiveHaveSpace(const World &world, Pos pos) const;
  void dropHive() noexcept;
  void dropFlower(World &world) noexcept;
  bool enterHive(World &world);
  void pathfindRandomlyTowards(World &world, Pos targetPos);
  bool closerThan(Pos targetPos, int distance) const noexcept;
  bool closerToCenterThan(Pos targetPos, double distance) const noexcept;

protected:
  void registerGoals() override;
  std::unique_ptr<PathNavigation> createNavigation() override;
  std::unique_ptr<MoveControl> createMoveControl() override;
  std::unique_ptr<LookControl> createLookControl() override;
  bool isAllowedAdditionalSaveField(std::string_view name) const override;

private:
  void setFlag(std::int8_t flag, bool value);
  bool getFlag(std::int8_t flag) const;
  void syncAngerEndTime(const World *world);
  void updateRollAmount();

  NeutralMobState anger_;
  std::optional<Pos> hivePos_;
  std::optional<Pos> savedFlowerPos_;
  int ticksWithoutNectarSinceExitingHive_ = 0;
  int stayOutOfHiveCountdown_ = 0;
  int numCropsGrownSincePollination_ = 0;
  int timeSinceSting_ = 0;
  int underWaterTicks_ = 0;
  int remainingCooldownBeforeLocatingNewHive_ = 0;
  int remainingCooldownBeforeLocatingNewFlower_ = 0;
  float rollAmount_ = 0.0f;
  float rollAmountO_ = 0.0f;
  bool pollinating_ = false;
  int goToHiveTravellingTicks_ = 0;
  int goToKnownFlowerTravellingTicks_ = 0;
  std::vector<Pos> blacklistedHives_;
  friend class BeeGoToHiveGoal;
  friend class BeeGoToKnownFlowerGoal;
};

} // namespace tuff
