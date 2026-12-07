#pragma once
/// @file end_crystal.hpp
/// @brief 定义末影水晶实体 `EndCrystal`（`minecraft:end_crystal`）。

namespace tuff {

/// 末影水晶实体（`minecraft:end_crystal`），受非无敌伤害或爆炸影响时会引爆自身并通知末影龙战。
class EndCrystal final : public Entity {
public:
  static constexpr std::uint8_t kDataBeamTargetId = 8;
  static constexpr std::uint8_t kDataShowBottomId = 9;

  EndCrystal(World &world, Vec3 pos);
  void tick(World &world) override;
  MovementEmission getMovementEmission() const override {
    return MovementEmission::None;
  }
  bool isPickable() const override { return true; }
  bool hurt(World &world, DamageKind kind, float damage) override;
  bool hurtServer(World &world, const DamageSource &source,
                  float damage) override;
  void kill(World &world) override;
  void syncDataFields() override;
  void addAdditionalSaveData(nbt::Tag &compound) const override;
  void readAdditionalSaveData(const nbt::Tag &compound) override;

  void setBeamTarget(std::optional<Pos> target);
  const std::optional<Pos> &getBeamTarget() const noexcept { return beamTarget; }
  void setShowBottom(bool value);
  bool showsBottom() const noexcept { return showBottom; }

  std::optional<Pos> beamTarget;
  bool showBottom = true;
  int time = 0;

private:
  void onDestroyedBy(World &world, const DamageSource &source);
  bool destructionNotified_ = false;
};

} // namespace tuff
