#pragma once
/// @file wither.hpp
/// @brief 26.1 凋灵 Boss 实体（`minecraft:wither`），对应原版 `net.minecraft.world.entity.boss.wither.WitherBoss`。

#include "tuff/world/entity/ai/goal/ranged_and_special_goals.hpp"
#include "tuff/world/entity/mob/monster.hpp"

#include <array>
#include <cstdint>
#include <memory>
#include <string_view>

namespace tuff {

/// 凋灵 Boss（`minecraft:wither`），对应原版 26.1 `WitherBoss.java`。
/// 支持 220 刻出生无敌充能与半径 7.0 爆炸、三头独立索敌与蓝/黑凋灵之首发射、
/// 半血凋灵护甲免疫箭矢与风弹、受击后延迟破拆 3x4x3 方块、亡灵免疫规则与下界之星掉落。
class WitherBoss final : public Monster, public RangedAttackMob {
public:
  static constexpr std::uint8_t kDataTargetAId = 16;
  static constexpr std::uint8_t kDataTargetBId = 17;
  static constexpr std::uint8_t kDataTargetCId = 18;
  static constexpr std::uint8_t kDataIdInv = 19;
  static constexpr int kInvulnerableTicks = 220;

  explicit WitherBoss(std::string_view typeId = "minecraft:wither");

  int getInvulnerableTicks() const;
  void setInvulnerableTicks(int ticks);
  int getAlternativeTarget(int headIndex) const;
  void setAlternativeTarget(int headIndex, int entityId);
  bool isPowered() const { return health() <= maxHealth() / 2.0f; }
  void makeInvulnerable();

  int destroyBlocksTick() const noexcept { return destroyBlocksTick_; }
  const std::array<float, 2> &getHeadYRots() const noexcept {
    return yRotHeads_;
  }
  const std::array<float, 2> &getHeadXRots() const noexcept {
    return xRotHeads_;
  }

  static bool canDestroy(const World &world, const BlockState &state);
  static bool isWitherFriend(std::string_view typeName) noexcept;

  bool isInvertedHealAndHarm() const override { return true; }
  bool addEffect(MobEffectInstance instance, Entity *source = nullptr) override;
  bool canBeAffected(MobEffectId id) const override;
  bool canRide(const Entity &vehicle) const override {
    (void)vehicle;
    return false;
  }
  bool canUsePortal(bool allowVehicles = false) const override {
    (void)allowVehicles;
    return false;
  }
  bool shouldBlockExplode(const World &world, Pos pos, const BlockState &state,
                          float power) const override;
  int getExperienceReward(World &world) const override {
    (void)world;
    return 50;
  }

  void aiStep(World &world) override;
  void customServerAiStep(World &world) override;
  void performRangedAttack(World &world, LivingEntity &target,
                           float distanceFactor) override;
  void performRangedAttack(World &world, int head, double tx, double ty,
                           double tz, bool dangerous);
  void performRangedAttack(World &world, int head, const LivingEntity &target);
  bool hurtServer(World &world, const DamageSource &source,
                  float damage) override;
  void checkDespawn(World &world) override;
  void syncDataFields() override;
  void addAdditionalSaveData(nbt::Tag &compound) const override;
  void readAdditionalSaveData(const nbt::Tag &compound) override;

protected:
  void registerGoals() override;
  std::unique_ptr<PathNavigation> createNavigation() override;
  std::unique_ptr<MoveControl> createMoveControl() override;
  void dropCustomDeathLoot(World &world, const DamageSource &source,
                           bool killedByPlayer) override;
  bool isAllowedAdditionalSaveField(std::string_view name) const override;

private:
  double getHeadX(int index) const;
  double getHeadY(int index) const;
  double getHeadZ(int index) const;
  static float rotlerp(float a, float b, float max) noexcept;

  std::array<float, 2> xRotHeads_{};
  std::array<float, 2> yRotHeads_{};
  std::array<float, 2> xRotOHeads_{};
  std::array<float, 2> yRotOHeads_{};
  std::array<int, 2> nextHeadUpdate_{};
  std::array<int, 2> idleHeadUpdates_{};
  int destroyBlocksTick_ = 0;
};

} // namespace tuff
