#pragma once
/// @file monster.hpp
/// @brief 定义敌对怪物体系（`Monster`、`Zombie`、`Spider`、`Piglin`）。

namespace redstone {

/// 敌对怪物基类。
// TODO: RangedBowAttackGoal (Skeleton/Bogged/Stray/Parched), CrossbowAttackGoal (Pillager),
// Witch potion AI, Blaze fireball AI, Enderman teleport/stare AI, Spider wall-climbing
class Monster : public PathfinderMob {
public:
  explicit Monster(std::string_view typeId);

  float getWalkTargetValue(World &world, Pos pos) const override;

protected:
  void registerGoals() override;
};

/// 僵尸家族（`zombie`、`drowned`、`husk`、`zombie_villager`、`zombified_piglin`），
/// 持有槽位 16 幼体同步字段、`IsBaby` 持久化与幼体鸡骑士生成逻辑。
class Zombie : public Monster {
public:
  explicit Zombie(std::string_view typeId);

  void aiStep(World &world) override;
  virtual bool isSunSensitive() const;
  void setAge(int newAge) override;
  EntityDimensions getDimensions(Pose pose) const override;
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
};

/// 溺尸（`minecraft:drowned`），对应 26.1 `Drowned.checkSpawnObstruction`：允许在液体内生成。
class Drowned final : public Zombie {
public:
  explicit Drowned(std::string_view typeId = "minecraft:drowned");

  bool checkSpawnObstruction(World &world) const override;
};

/// 苦力怕实体（`minecraft:creeper`），持有蓄力膨胀状态、闪电充能/打火石引燃槽位与自爆逻辑。
class Creeper final : public Monster {
public:
  static constexpr std::uint8_t kDataSwellDirId = 16;
  static constexpr std::uint8_t kDataIsPoweredId = 17;
  static constexpr std::uint8_t kDataIsIgnitedId = 18;

  explicit Creeper(std::string_view typeId = "minecraft:creeper");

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
};

/// 蜘蛛实体（`minecraft:spider`），支持攀墙导航、白天中立与 1% 骷髅骑士生成。
class Spider : public Monster {
public:
  static constexpr std::uint8_t kDataFlagsId = 16;

  explicit Spider(std::string_view typeId = "minecraft:spider");

  void tick(World &world) override;
  bool onClimbable(World &world) override;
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

/// 猪灵实体（`minecraft:piglin`），持有槽位 16 免疫尸化标记与槽位 17 幼体标记。
class Piglin final : public Monster {
public:
  explicit Piglin(std::string_view typeId = "minecraft:piglin");

  void setAge(int newAge) override;
  EntityDimensions getDimensions(Pose pose) const override;
  void syncDataFields() override;
  void addAdditionalSaveData(nbt::Tag &compound) const override;
  void readAdditionalSaveData(const nbt::Tag &compound) override;
};

} // namespace redstone
