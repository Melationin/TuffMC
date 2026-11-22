#pragma once
/// @file slime.hpp
/// @brief 定义史莱姆家族体系（`Slime`、`MagmaCube`）。

namespace redstone {

/// 史莱姆实体（`minecraft:slime`），持有槽位 16 尺寸同步字段、尺寸属性联动与 0-based `Size` NBT 持久化。
class Slime : public Mob {
public:
  explicit Slime(std::string_view typeId = "minecraft:slime");

  void setSize(int newSize, bool updateHealth) override;
  EntityDimensions getDimensions(Pose pose) const override;
  void syncDataFields() override;
  using Mob::finalizeSpawn;
  SpawnGroupData finalizeSpawn(Random &random, float specialMultiplier,
                               SpawnGroupData groupData,
                               EntitySpawnReason reason) override;
  void addAdditionalSaveData(nbt::Tag &compound) const override;
  void readAdditionalSaveData(const nbt::Tag &compound) override;
};

/// 岩浆怪实体（`minecraft:magma_cube`），覆写 `setSize` 以按 `size * 3.0` 同步护甲值。
class MagmaCube final : public Slime {
public:
  explicit MagmaCube(std::string_view typeId = "minecraft:magma_cube");

  void setSize(int newSize, bool updateHealth) override;
};

} // namespace redstone
