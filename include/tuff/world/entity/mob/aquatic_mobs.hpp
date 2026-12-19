#pragma once
#include "tuff/world/entity/mob/water_animal.hpp"
/// @file aquatic_mobs.hpp
/// @brief 26.1 主世界波次 O-2 水生生物：`AbstractFish` 家族（`AbstractSchoolingFish`、
/// `Cod`、`Salmon`、`TropicalFish`、`Pufferfish`）、`Squid`、`GlowSquid` 与 `Guardian`。
///
/// 源码对照：`net.minecraft.world.entity.animal.fish.*`、
/// `net.minecraft.world.entity.animal.squid.*` 与
/// `net.minecraft.world.entity.monster.Guardian`。

#include <cstdint>
#include <memory>
#include <string_view>
#include <vector>

namespace tuff {

class RandomStrollGoal;
class ServerPlayer;

/// 鱼类抽象基类，对应原版 26.1 `net.minecraft.world.entity.animal.fish.AbstractFish`。
/// 负责桶装标记（槽位 16 / `FromBucket`）、水下 3D 游泳移动控制、离水扑腾与窒息机制。
class AbstractFish : public WaterAnimal {
public:
  static constexpr std::uint8_t kDataFromBucketId = 16;

  explicit AbstractFish(std::string_view typeId);

  bool fromBucket() const;
  void setFromBucket(bool fromBucket);

  bool requiresCustomPersistence() const override;
  bool removeWhenFarAway(double distSqr) const override;
  int getMaxSpawnClusterSize() const override { return 8; }
  virtual bool canRandomSwim() const { return true; }

  void aiStep(World &world) override;
  void travel(World &world, Vec3 input) override;
  bool interact(World &world, ServerPlayer &player) override;
  void syncDataFields() override;
  void addAdditionalSaveData(nbt::Tag &compound) const override;
  void readAdditionalSaveData(const nbt::Tag &compound) override;

protected:
  void registerGoals() override;
  std::unique_ptr<PathNavigation> createNavigation() override;
  std::unique_ptr<MoveControl> createMoveControl() override;
  bool isAllowedAdditionalSaveField(std::string_view name) const override;
};

/// 群游鱼类抽象基类，对应原版 26.1 `AbstractSchoolingFish.java`。
/// 维护鱼群领头与跟随者计数，在未跟随领头时可随机游动。
class AbstractSchoolingFish : public AbstractFish {
public:
  explicit AbstractSchoolingFish(std::string_view typeId);

  int getMaxSpawnClusterSize() const override { return getMaxSchoolSize(); }
  virtual int getMaxSchoolSize() const {
    return AbstractFish::getMaxSpawnClusterSize();
  }

  bool isFollower() const;
  std::shared_ptr<AbstractSchoolingFish>
  startFollowing(const std::shared_ptr<AbstractSchoolingFish> &leader);
  AbstractSchoolingFish &startFollowing(AbstractSchoolingFish &leader);
  void stopFollowing();
  bool hasFollowers() const noexcept { return schoolSize_ > 1; }
  int schoolSize() const noexcept { return schoolSize_; }
  bool canBeFollowed() const;
  bool inRangeOfLeader() const;
  void pathToLeader(World &world);
  void addFollowers(
      const std::vector<std::shared_ptr<AbstractSchoolingFish>> &candidates);

  void tick(World &world) override;
  using AbstractFish::finalizeSpawn;
  SpawnGroupData finalizeSpawn(Random &random, float specialMultiplier,
                               SpawnGroupData groupData,
                               EntitySpawnReason reason) override;

protected:
  void registerGoals() override;
  bool canRandomSwim() const override { return !isFollower(); }

private:
  void addFollower() noexcept { ++schoolSize_; }
  void removeFollower() noexcept {
    if (schoolSize_ > 1)
      --schoolSize_;
  }

  std::weak_ptr<AbstractSchoolingFish> leader_;
  int schoolSize_ = 1;
};

/// 鳕鱼实体（`minecraft:cod`），对应原版 26.1 `Cod.java`。
class Cod final : public AbstractSchoolingFish {
public:
  explicit Cod(std::string_view typeId = "minecraft:cod");
};

/// 鲑鱼实体（`minecraft:salmon`），对应原版 26.1 `Salmon.java`。
/// 支持大/中/小体型变种（槽位 17 / `"type"` NBT）与上限 5 的鱼群规模。
class Salmon final : public AbstractSchoolingFish {
public:
  static constexpr std::uint8_t kDataTypeId = 17;

  explicit Salmon(std::string_view typeId = "minecraft:salmon");

  int getMaxSchoolSize() const override { return 5; }
  int variantId() const;
  void setVariantId(int id);
  float getSalmonScale() const;

  EntityDimensions getDimensions(Pose pose) const override;
  void syncDataFields() override;
  using AbstractSchoolingFish::finalizeSpawn;
  SpawnGroupData finalizeSpawn(Random &random, float specialMultiplier,
                               SpawnGroupData groupData,
                               EntitySpawnReason reason) override;
  void addAdditionalSaveData(nbt::Tag &compound) const override;
  void readAdditionalSaveData(const nbt::Tag &compound) override;

protected:
  void onSyncedDataUpdated(std::uint8_t id) override;
  bool isAllowedAdditionalSaveField(std::string_view name) const override;
};

/// 热带鱼实体（`minecraft:tropical_fish`），对应原版 26.1 `TropicalFish.java`。
/// 持打包花纹与双色变种（槽位 17 / `"Variant"` NBT）。
class TropicalFish final : public AbstractSchoolingFish {
public:
  static constexpr std::uint8_t kDataVariantId = 17;

  explicit TropicalFish(std::string_view typeId = "minecraft:tropical_fish");

  int getPackedVariant() const;
  void setPackedVariant(int packedVariant);
  bool isMaxGroupSizeReached(int groupSize) const override {
    (void)groupSize;
    return !isSchool_;
  }

  void syncDataFields() override;
  using AbstractSchoolingFish::finalizeSpawn;
  SpawnGroupData finalizeSpawn(Random &random, float specialMultiplier,
                               SpawnGroupData groupData,
                               EntitySpawnReason reason) override;
  void addAdditionalSaveData(nbt::Tag &compound) const override;
  void readAdditionalSaveData(const nbt::Tag &compound) override;

protected:
  bool isAllowedAdditionalSaveField(std::string_view name) const override;

private:
  bool isSchool_ = true;
};

/// 河豚实体（`minecraft:pufferfish`），对应原版 26.1 `Pufferfish.java`。
/// 支持三段膨胀状态（槽位 17 / `"PuffState"`）、尺寸缩放及触碰中毒反伤。
class Pufferfish final : public AbstractFish {
public:
  static constexpr std::uint8_t kDataPuffStateId = 17;
  static constexpr int kStateSmall = 0;
  static constexpr int kStateMid = 1;
  static constexpr int kStateFull = 2;

  explicit Pufferfish(std::string_view typeId = "minecraft:pufferfish");

  int getPuffState() const;
  void setPuffState(int state);
  int inflateCounter() const noexcept { return inflateCounter_; }
  void setInflateCounter(int value) noexcept { inflateCounter_ = value; }
  int deflateTimer() const noexcept { return deflateTimer_; }
  void setDeflateTimer(int value) noexcept { deflateTimer_ = value; }

  void tick(World &world) override;
  void aiStep(World &world) override;
  void playerTouch(World &world, ServerPlayer &player) override;
  EntityDimensions getDimensions(Pose pose) const override;
  void syncDataFields() override;
  void addAdditionalSaveData(nbt::Tag &compound) const override;
  void readAdditionalSaveData(const nbt::Tag &compound) override;

protected:
  void registerGoals() override;
  void onSyncedDataUpdated(std::uint8_t id) override;
  bool isAllowedAdditionalSaveField(std::string_view name) const override;

private:
  static float getScale(int state) noexcept;
  void touch(World &world, LivingEntity &target);

  int inflateCounter_ = 0;
  int deflateTimer_ = 0;
};

/// 鱿鱼实体（`minecraft:squid`），对应原版 26.1 `Squid.java`。
/// 基于触手周期与 3D 推进向量游动，受击后朝反方向逃逸并维持离水窒息逻辑。
class Squid : public AgeableWaterCreature {
public:
  explicit Squid(std::string_view typeId = "minecraft:squid");

  const Vec3 &movementVector() const noexcept { return movementVector_; }
  void setMovementVector(const Vec3 &vec) noexcept { movementVector_ = vec; }
  bool hasMovementVector() const noexcept {
    return movementVector_.lengthSqr() > 1.0e-5;
  }

  MovementEmission getMovementEmission() const override {
    return MovementEmission::Events;
  }
  void aiStep(World &world) override;
  void travel(World &world, Vec3 input) override;
  bool hurtServer(World &world, const DamageSource &source,
                  float amount) override;
  EntityDimensions getDimensions(Pose pose) const override;
  void syncDataFields() override;
  virtual std::shared_ptr<AgeableMob>
  getBreedOffspring(World &world, const AgeableMob &partner);

  float xBodyRot = 0.0f;
  float xBodyRotO = 0.0f;
  float zBodyRot = 0.0f;
  float zBodyRotO = 0.0f;
  float tentacleMovement = 0.0f;
  float oldTentacleMovement = 0.0f;
  float tentacleAngle = 0.0f;
  float oldTentacleAngle = 0.0f;

protected:
  void registerGoals() override;
  virtual void spawnInk(World &world);

private:
  float tentacleSpeed_ = 0.1f;
  float rotateSpeed_ = 0.0f;
  Vec3 movementVector_{};
};

/// 发光鱿鱼实体（`minecraft:glow_squid`），对应原版 26.1 `GlowSquid.java`。
/// 在 `Squid`（`AgeableWaterCreature`，槽位 16/17）基础上记录受击熄光计时器（槽位 18 / `DarkTicksRemaining`）。
class GlowSquid final : public Squid {
public:
  static constexpr std::uint8_t kDataDarkTicksRemainingId = 18;

  explicit GlowSquid(std::string_view typeId = "minecraft:glow_squid");

  int getDarkTicksRemaining() const;
  void setDarkTicks(int ticks);

  void aiStep(World &world) override;
  bool hurtServer(World &world, const DamageSource &source,
                  float amount) override;
  std::shared_ptr<AgeableMob>
  getBreedOffspring(World &world, const AgeableMob &partner) override;
  void syncDataFields() override;
  void addAdditionalSaveData(nbt::Tag &compound) const override;
  void readAdditionalSaveData(const nbt::Tag &compound) override;

protected:
  bool isAllowedAdditionalSaveField(std::string_view name) const override;
};

/// 守卫者实体（`minecraft:guardian`），对应原版 26.1 `Guardian.java`。
/// 支持激光蓄力攻击、静止竖刺反伤、水中游动控制器与玩家/鱿鱼/美西螈索敌。
class Guardian : public WaterAnimal {
public:
  static constexpr std::uint8_t kDataIdMoving = 16;
  static constexpr std::uint8_t kDataIdAttackTarget = 17;
  static constexpr int kAttackTime = 80;

  explicit Guardian(std::string_view typeId = "minecraft:guardian");

  bool isMoving() const;
  void setMoving(bool value);
  virtual int getAttackDuration() const { return kAttackTime; }
  void setActiveAttackTarget(int entityId);
  bool hasActiveAttackTarget() const;
  int activeAttackTargetId() const;
  std::shared_ptr<LivingEntity> getActiveAttackTarget() const;
  int clientSideAttackTime() const noexcept { return clientSideAttackTime_; }

  int getMaxHeadXRot() const override { return 180; }
  float getWalkTargetValue(World &world, Pos pos) const override;
  MovementEmission getMovementEmission() const override {
    return MovementEmission::Events;
  }
  void aiStep(World &world) override;
  void travel(World &world, Vec3 input) override;
  bool hurtServer(World &world, const DamageSource &source,
                  float amount) override;
  bool shouldDropExperience() const override { return true; }
  int getBaseExperienceReward(World &world) const override {
    return Mob::getBaseExperienceReward(world);
  }
  void syncDataFields() override;

protected:
  void registerGoals() override;
  std::unique_ptr<PathNavigation> createNavigation() override;
  std::unique_ptr<MoveControl> createMoveControl() override;
  void onSyncedDataUpdated(std::uint8_t id) override;
  RandomStrollGoal *randomStrollGoal() const noexcept {
    return randomStrollGoal_;
  }

private:
  RandomStrollGoal *randomStrollGoal_ = nullptr;
  int clientSideAttackTime_ = 0;
};

/// 远古守卫者实体（`minecraft:elder_guardian`），对应原版 26.1 `ElderGuardian.java`。
/// 继承 `Guardian` 游泳与激光攻击体系（蓄力缩短至 60 刻），并每 1200 刻对 50 格内
/// 生存/冒险玩家施加挖掘疲劳 III（6000 刻）。
class ElderGuardian final : public Guardian {
public:
  static constexpr int kAttackTime = 60;
  static constexpr int kEffectInterval = 1200;
  static constexpr double kEffectRadius = 50.0;
  static constexpr int kEffectDuration = 6000;
  static constexpr int kEffectAmplifier = 2;
  static constexpr int kEffectDisplayLimit = 1200;

  explicit ElderGuardian(std::string_view typeId = "minecraft:elder_guardian");

  int getAttackDuration() const override { return kAttackTime; }
  void customServerAiStep(World &world) override;

protected:
  void registerGoals() override;
};

/// 美西螈实体（`minecraft:axolotl`），对应原版 26.1 `Axolotl.java`。
/// 槽位 18 `Variant`（0..4）、槽位 19 `PlayingDead`、槽位 20 `FromBucket`，
/// 6000 刻空气槽（离水干燥受伤）、装死隐匿（`canBeSeenAsEnemy`）、热带鱼桶繁殖与水桶拾取。
class Axolotl final : public Animal {
public:
  enum class Variant : int {
    Lucy = 0,
    Wild = 1,
    Gold = 2,
    Cyan = 3,
    Blue = 4,
  };

  static constexpr std::uint8_t kDataVariantId = 18;
  static constexpr std::uint8_t kDataPlayingDeadId = 19;
  static constexpr std::uint8_t kDataFromBucketId = 20;
  static constexpr int kTotalAirSupply = 6000;
  static constexpr int kTotalPlayDeadTime = 200;

  explicit Axolotl(std::string_view typeId = "minecraft:axolotl");

  Variant variant() const;
  void setVariant(Variant variant);
  bool isPlayingDead() const;
  void setPlayingDead(bool playingDead);
  int playDeadTicks() const noexcept { return playDeadTicks_; }
  void setPlayDeadTicks(int ticks) noexcept { playDeadTicks_ = ticks; }
  bool fromBucket() const;
  void setFromBucket(bool fromBucket);

  int maxAirSupply() const override { return kTotalAirSupply; }
  bool canBreatheUnderwater() const override { return true; }
  bool isPushedByFluid() const override { return false; }
  bool canBeSeenAsEnemy() const override {
    return !isPlayingDead() && Animal::canBeSeenAsEnemy();
  }
  bool requiresCustomPersistence() const override {
    return Animal::requiresCustomPersistence() || fromBucket();
  }
  bool removeWhenFarAway(double distSqr) const override {
    (void)distSqr;
    return !fromBucket() && !customName().has_value();
  }

  bool checkSpawnObstruction(World &world) const;
  bool isFood(const ItemStack &stack) const override;
  std::shared_ptr<AgeableMob>
  getBreedOffspring(World &world, const AgeableMob &partner) override;
  bool interact(World &world, ServerPlayer &player) override;
  bool hurtServer(World &world, const DamageSource &source,
                  float damage) override;
  void tick(World &world) override;
  void aiStep(World &world) override;
  void travel(World &world, Vec3 input) override;
  void serverAiStep(World &world) override;
  bool doHurtTarget(World &world, Entity &target) override;

  using Animal::finalizeSpawn;
  SpawnGroupData finalizeSpawn(World &world, SpawnGroupData groupData,
                               EntitySpawnReason reason) override;

  void syncDataFields() override;
  void addAdditionalSaveData(nbt::Tag &compound) const override;
  void readAdditionalSaveData(const nbt::Tag &compound) override;

protected:
  void usePlayerItem(World &world, ServerPlayer &player,
                     const ItemStack &held) override;
  void registerGoals() override;
  std::unique_ptr<MoveControl> createMoveControl() override;
  bool isAllowedAdditionalSaveField(std::string_view name) const override;

private:
  int playDeadTicks_ = 0;
};

} // namespace tuff
