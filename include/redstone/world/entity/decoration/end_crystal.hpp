#pragma once
/// @file end_crystal.hpp
/// @brief 定义末影水晶实体 `EndCrystal`（`minecraft:end_crystal`）。

namespace redstone {

/// 末影水晶实体（`minecraft:end_crystal`），受非无敌伤害或爆炸影响时会引爆自身。
class EndCrystal final : public Entity {
public:
  static constexpr std::uint8_t kDataBeamTargetId = 8;
  static constexpr std::uint8_t kDataShowBottomId = 9;

  EndCrystal(World &world, Vec3 pos);
  void tick(World &world) override;
  bool isPickable() const override { return true; }
  bool hurt(World &world, DamageKind kind, float damage) override;
  void syncDataFields() override;
  void addAdditionalSaveData(nbt::Tag &compound) const override;
  void readAdditionalSaveData(const nbt::Tag &compound) override;

  std::optional<Pos> beamTarget;
  bool showBottom = true;
  int time = 0;
};

} // namespace redstone
