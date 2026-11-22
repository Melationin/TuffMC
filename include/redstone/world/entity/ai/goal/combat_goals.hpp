#pragma once
/// @file combat_goals.hpp
/// @brief 26.1 战斗 AI 目标：`MeleeAttackGoal`、`SwellGoal`。
///
/// 源码对照：`net.minecraft.world.entity.ai.goal.{MeleeAttackGoal,SwellGoal}`。

#include "redstone/world/entity/ai/goal/goal.hpp"
#include "redstone/world/entity/ai/pathfinder/path.hpp"

#include <cstdint>
#include <memory>

namespace redstone {

class Creeper;
class LivingEntity;
class PathfinderMob;
class World;

/// 近战追击与攻击目标，对应原版 26.1 `MeleeAttackGoal`。
class MeleeAttackGoal : public Goal {
public:
  static constexpr int kAttackInterval = 20;
  static constexpr std::int64_t kCooldownBetweenCanUseChecks = 20;

  MeleeAttackGoal(PathfinderMob &mob, double speedModifier,
                  bool followingTargetEvenIfNotSeen);

  bool canUse(World &world) override;
  bool canContinueToUse(World &world) override;
  void start(World &world) override;
  void stop(World &world) override;
  bool requiresUpdateEveryTick() const override { return true; }
  void tick(World &world) override;

protected:
  virtual void checkAndPerformAttack(World &world, LivingEntity &target);
  void resetAttackCooldown() noexcept {
    ticksUntilNextAttack_ = adjustedTickDelay(kAttackInterval);
  }
  bool isTimeToAttack() const noexcept { return ticksUntilNextAttack_ <= 0; }
  bool canPerformAttack(World &world, const LivingEntity &target);
  int getTicksUntilNextAttack() const noexcept {
    return ticksUntilNextAttack_;
  }
  int getAttackInterval() const noexcept {
    return adjustedTickDelay(kAttackInterval);
  }

  PathfinderMob &mob_;
  double speedModifier_ = 1.0;
  bool followingTargetEvenIfNotSeen_ = false;
  std::unique_ptr<Path> path_;
  double pathedTargetX_ = 0.0;
  double pathedTargetY_ = 0.0;
  double pathedTargetZ_ = 0.0;
  int ticksUntilNextPathRecalculation_ = 0;
  int ticksUntilNextAttack_ = 0;
  std::int64_t lastCanUseCheck_ = -kCooldownBetweenCanUseChecks;
};

/// 苦力怕蓄力引爆目标，对应原版 26.1 `SwellGoal`。
class SwellGoal : public Goal {
public:
  explicit SwellGoal(Creeper &creeper);

  bool canUse(World &world) override;
  void start(World &world) override;
  void stop(World &world) override;
  bool requiresUpdateEveryTick() const override { return true; }
  void tick(World &world) override;

private:
  Creeper &creeper_;
  std::weak_ptr<LivingEntity> target_;
};

} // namespace redstone
