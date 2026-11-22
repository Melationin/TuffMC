#pragma once
/// @file monster.hpp
/// @brief 定义敌对怪物体系（`Monster`、`Zombie`、`Spider`、`Piglin`）。

namespace redstone {

/// 敌对怪物基类。
class Monster : public PathfinderMob {
public:
  explicit Monster(std::string_view typeId);
};

/// 僵尸家族（`zombie`、`drowned`、`husk`、`zombie_villager`、`zombified_piglin`），
/// 持有槽位 16 幼体同步字段、`IsBaby` 持久化与幼体鸡骑士生成逻辑。
class Zombie : public Monster {
public:
  explicit Zombie(std::string_view typeId);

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
};

/// 蜘蛛实体（`minecraft:spider`），覆写 `finalizeSpawn` 以支持 1% 概率生成骷髅骑士。
class Spider final : public Monster {
public:
  explicit Spider(std::string_view typeId = "minecraft:spider");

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
