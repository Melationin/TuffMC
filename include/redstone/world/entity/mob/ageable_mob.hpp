#pragma once
/// @file ageable_mob.hpp
/// @brief 定义可成长生物体系（`AgeableMob`、`Animal`、`CatOcelot`）。

namespace redstone {

/// 支持年龄与幼体形态的生物基类，持有槽位 16 幼体同步字段与 `Age` NBT 持久化。
class AgeableMob : public PathfinderMob {
public:
  explicit AgeableMob(std::string_view typeId);

  void setAge(int newAge) override;
  EntityDimensions getDimensions(Pose pose) const override;
  void syncDataFields() override;
  using PathfinderMob::finalizeSpawn;
  SpawnGroupData finalizeSpawn(Random &random, float specialMultiplier,
                               SpawnGroupData groupData,
                               EntitySpawnReason reason) override;
  void addAdditionalSaveData(nbt::Tag &compound) const override;
  void readAdditionalSaveData(const nbt::Tag &compound) override;
};

/// 被动动物基类（`Creature` 分类），默认不因距离过远而自然清除。
class Animal : public AgeableMob {
public:
  explicit Animal(std::string_view typeId);

  bool removeWhenFarAway(double distSqr) const override;
};

/// 猫与豹猫子类（`minecraft:cat` / `minecraft:ocelot`），未驯服且存活超过 2400 刻后可按距离清除。
class CatOcelot final : public Animal {
public:
  explicit CatOcelot(std::string_view typeId);

  bool removeWhenFarAway(double distSqr) const override;
};

} // namespace redstone
