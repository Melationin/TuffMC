#pragma once
#include "tuff/world/entity/mob/pathfinder_mob.hpp"
/// @file monster.hpp
/// @brief 定义敌对怪物体系（`Monster`、`Zombie`、`Spider`）。

#include "tuff/world/entity/ai/goal/ranged_and_special_goals.hpp"

namespace tuff {

namespace mob_conversion {
bool piglinsZombifyAt(const World &world, Pos pos);
void copyCommonState(const Mob &from, Mob &to, bool preserveCanPickUpLoot);
void copyTeam(World &world, const Mob &from, const Mob &to);
void removeTeamMembership(World &world, const Mob &mob);
std::shared_ptr<Mob> replace(World &world, Mob &from, std::string_view type,
                             bool preserveCanPickUpLoot);
} // namespace mob_conversion

/// 敌对怪物基类。
// TODO: RangedBowAttackGoal (Skeleton/Bogged/Stray/Parched), CrossbowAttackGoal (Pillager),
// Witch potion AI, Blaze fireball AI, Enderman teleport/stare AI, Spider wall-climbing
class Monster : public PathfinderMob {
public:
  explicit Monster(std::string_view typeId);

  float getWalkTargetValue(World &world, Pos pos) const override;
  bool shouldDropLoot(const World &world) const override;
  bool shouldDropExperience() const override { return true; }

protected:
  void registerGoals() override;
  void registerCommonMonsterGoals();
  bool isInvulnerableToDamage(const DamageSource &source) const;
  static bool areOnSameScoreboardTeam(const World &world, const Entity &a,
                                      const Entity &b);
};

/// 僵尸家族（`zombie`、`drowned`、`husk`、`zombie_villager`、`zombified_piglin`），
/// 持有槽位 16 幼体同步字段、`IsBaby` 持久化与幼体鸡骑士生成逻辑。
class Zombie : public Monster {
public:
  static constexpr std::uint8_t kDataDrownedConversionId = 18;

  explicit Zombie(std::string_view typeId);
  bool canBreakDoors() const noexcept { return canBreakDoors_; }
  void setCanBreakDoors(bool enabled);

  void tick(World &world) override;
  void aiStep(World &world) override;
  bool isInvertedHealAndHarm() const override { return true; }
  bool hurtServer(World &world, const DamageSource &source, float amount) override;
  virtual bool isSunSensitive() const;
  void setAge(int newAge) override;
  EntityDimensions getDimensions(Pose pose) const override;
  int getBaseExperienceReward(World &world) const override;
  void syncDataFields() override;
  using Monster::finalizeSpawn;
  SpawnGroupData finalizeSpawn(World &world, SpawnGroupData groupData,
                               EntitySpawnReason reason) override;
  SpawnGroupData finalizeSpawn(Random &random, float specialMultiplier,
                               SpawnGroupData groupData,
                               EntitySpawnReason reason) override;
  void addAdditionalSaveData(nbt::Tag &compound) const override;
  void readAdditionalSaveData(const nbt::Tag &compound) override;

protected:
  void registerGoals() override;
  bool isAllowedAdditionalSaveField(std::string_view name) const override;

private:
  bool convertsInWater() const;
  bool canBreakDoors_ = false;
  int inWaterTime_ = 0;
  int drownedConversionTime_ = -1;
};

/// 溺尸（`minecraft:drowned`），对应 26.1 `Drowned.java`。
/// 支持水陆双栖导航/游泳追击、持三叉戟远程投掷（`RangedAttackMob`）、与水下无阻挡生成。
class Drowned final : public Zombie, public RangedAttackMob {
public:
  explicit Drowned(std::string_view typeId = "minecraft:drowned");

  bool checkSpawnObstruction(World &world) const override;
  bool isPushedByFluid() const override { return !isSwimming(); }
  bool okTarget(const World &world, const LivingEntity *target) const;
  bool wantsToSwim() const;
  bool isSearchingForLand() const noexcept { return searchingForLand_; }
  void setSearchingForLand(bool value) noexcept { searchingForLand_ = value; }
  void updateSwimming();
  void aiStep(World &world) override;
  void travel(World &world, Vec3 input) override;
  void performRangedAttack(World &world, LivingEntity &target,
                           float distanceFactor) override;

  using Zombie::finalizeSpawn;
  SpawnGroupData finalizeSpawn(Random &random, float specialMultiplier,
                               SpawnGroupData groupData,
                               EntitySpawnReason reason) override;
  SpawnGroupData finalizeSpawn(World &world, SpawnGroupData groupData,
                               EntitySpawnReason reason) override;

protected:
  void registerGoals() override;
  std::unique_ptr<PathNavigation> createNavigation() override;
  std::unique_ptr<MoveControl> createMoveControl() override;

private:
  bool searchingForLand_ = false;
};

/// 苦力怕实体（`minecraft:creeper`），持有蓄力膨胀状态、闪电充能/打火石引燃槽位与自爆逻辑。
class Creeper final : public Monster {
public:
  static constexpr std::uint8_t kDataSwellDirId = 16;
  static constexpr std::uint8_t kDataIsPoweredId = 17;
  static constexpr std::uint8_t kDataIsIgnitedId = 18;

  explicit Creeper(std::string_view typeId = "minecraft:creeper");
  void onKilledEntity(World &world, LivingEntity &victim,
                      const DamageSource &source);

  void tick(World &world) override;
  int getMaxFallDistance() const override;
  bool causeFallDamage(World &world, double distance, float damageMultiplier,
                       DamageKind kind) override;
  void setTarget(std::shared_ptr<LivingEntity> target) override;
  bool doHurtTarget(World &world, Entity &target) override;
  void syncDataFields() override;
  void addAdditionalSaveData(nbt::Tag &compound) const override;
  void readAdditionalSaveData(const nbt::Tag &compound) override;

  int getSwellDir() const { return entityData_.get<int>(kDataSwellDirId); }
  void setSwellDir(int dir) { entityData_.set(kDataSwellDirId, dir); }
  bool isPowered() const { return entityData_.get<bool>(kDataIsPoweredId); }
  void setPowered(bool value) { entityData_.set(kDataIsPoweredId, value); }
  bool isIgnited() const { return entityData_.get<bool>(kDataIsIgnitedId); }
  void ignite() { entityData_.set(kDataIsIgnitedId, true); }

  int swell() const noexcept { return swell_; }
  int oldSwell() const noexcept { return oldSwell_; }
  int maxSwell() const noexcept { return maxSwell_; }
  void setMaxSwell(int value) noexcept { maxSwell_ = value; }
  int explosionRadius() const noexcept { return explosionRadius_; }
  void setExplosionRadius(int value) noexcept { explosionRadius_ = value; }

protected:
  void registerGoals() override;
  bool isAllowedAdditionalSaveField(std::string_view name) const override;

private:
  void explodeCreeper(World &world);

  int oldSwell_ = 0;
  int swell_ = 0;
  int maxSwell_ = 30;
  int explosionRadius_ = 3;
  bool droppedSkulls_ = false;
};

/// 蜘蛛实体（`minecraft:spider`），支持攀墙导航、白天中立与 1% 骷髅骑士生成。
class Spider : public Monster {
public:
  static constexpr std::uint8_t kDataFlagsId = 16;

  explicit Spider(std::string_view typeId = "minecraft:spider");

  void tick(World &world) override;
  bool onClimbable(World &world) override;
  bool hasDynamicPushability() const noexcept override { return true; }
  bool canClimbWithoutClimbableBlocks() const noexcept override { return true; }
  bool canBeAffected(MobEffectId id) const override;
  void syncDataFields() override;
  bool isClimbing() const;
  void setClimbing(bool value);

  using Monster::finalizeSpawn;
  SpawnGroupData finalizeSpawn(World &world, SpawnGroupData groupData,
                               EntitySpawnReason reason) override;

protected:
  void registerGoals() override;
  std::unique_ptr<PathNavigation> createNavigation() override;
};

/// 洞穴蜘蛛实体（`minecraft:cave_spider`），攻击附加中毒效果且不生成骷髅骑士。
class CaveSpider final : public Spider {
public:
  explicit CaveSpider(std::string_view typeId = "minecraft:cave_spider");

  bool doHurtTarget(World &world, Entity &target) override;
  using Monster::finalizeSpawn;
  SpawnGroupData finalizeSpawn(World &world, SpawnGroupData groupData,
                               EntitySpawnReason reason) override;
};

/// 蠹虫实体（`minecraft:silverfish`），对应原版 26.1 `Silverfish.java`。
/// 支持：8 HP / 0.25 移速 / 1.0 攻击 / 免疫 `Infested` 效果、受击唤醒附近虫蚀方块生成友军、
/// 空闲时钻入石头/深板岩等宿主方块转化为虫蚀方块。
class Silverfish final : public Monster {
public:
  explicit Silverfish(std::string_view typeId = "minecraft:silverfish");

  float getWalkTargetValue(World &world, Pos pos) const override;
  MovementEmission getMovementEmission() const override {
    return MovementEmission::Events;
  }
  void tick(World &world) override;
  bool hurtServer(World &world, const DamageSource &source,
                  float damage) override;
  void notifyHurtForFriends();

  static std::optional<BlockState> infestedStateByHost(const BlockState &host);
  static std::optional<BlockState>
  hostStateByInfested(const BlockState &infested);
  static bool isCompatibleHostBlock(const BlockState &state);
  static bool isInfestedBlock(const BlockState &state);

protected:
  void registerGoals() override;

private:
  int lookForFriends_ = 0;
  friend class SilverfishWakeUpFriendsGoal;
};

/// 巨人实体（`minecraft:giant`），对应原版 26.1 `Giant.java`。
/// 100 HP / 0.5 移速 / 50.0 攻击力 / 3.6x12.0 碰撞箱的亡灵怪物。
class Giant final : public Monster {
public:
  explicit Giant(std::string_view typeId = "minecraft:giant");

  bool isInvertedHealAndHarm() const override { return true; }
  float getWalkTargetValue(World &world, Pos pos) const override;
};

} // namespace tuff
