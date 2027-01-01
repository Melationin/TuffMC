#pragma once
/// @file experience_orb.hpp
/// @brief 定义经验球实体 `ExperienceOrb`（`minecraft:experience_orb`）。

namespace tuff {

/// 经验球实体（`minecraft:experience_orb`），支持附近玩家吸附追踪与同价值经验球合并（通过 `count` 累加）。
class ExperienceOrb final : public Entity {
public:
  static constexpr std::uint8_t kDataValueId = 8;

  // EntityType construction (summon/load) skips award motion and unsticking.
  explicit ExperienceOrb(Vec3 pos);
  ExperienceOrb(World &world, Vec3 pos, int xpValue);
  ExperienceOrb(World &world, Vec3 pos, Vec3 roughDirection, int xpValue);
  static int getExperienceValue(int maxValue) noexcept;
  static void award(World &world, Vec3 pos, int amount);
  static void awardWithDirection(World &world, Vec3 pos, Vec3 roughDirection,
                                 int amount);
  bool canSerialize() const override { return true; }
  void tick(World &world) override;
  MovementEmission getMovementEmission() const override {
    return MovementEmission::None;
  }
  double getBlockPosBelowOffset() const override { return 0.999999; }
  Pos getBlockPosBelowThatAffectsMyMovement(World &world) const override {
    return getOnPos(world, 0.999999f);
  }
  void doWaterSplashEffect(World &) override {}
  bool hurt(World &world, DamageKind kind, float damage) override;
  bool hurtServer(World &world, const DamageSource &source, float damage) override;
  void playerTouch(World &world, ServerPlayer &player) override;
  void syncDataFields() override;
  void addAdditionalSaveData(nbt::Tag &compound) const override;
  void readAdditionalSaveData(const nbt::Tag &compound) override;

  int age = 0;
  int health = 5;
  int xpValue = 0;
  int count = 1;

private:
  void scanForMerges(World &world);
  void followNearbyPlayer(World &world);
  void mergeOrb(ExperienceOrb &other);

  std::weak_ptr<ServerPlayer> followingPlayer_;
};

} // namespace tuff
