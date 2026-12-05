#pragma once
/// @file ranged_and_special_goals.hpp
/// @brief 26.1 远程攻击与特殊行为 AI 目标：`RangedAttackMob`、`RangedBowAttackGoal`、
/// `RangedAttackGoal`、`LeapAtTargetGoal`、`RestrictSunGoal`、`FleeSunGoal`、`AvoidEntityGoal`。
///
/// 源码对照：`net.minecraft.world.entity.monster.RangedAttackMob` 与
/// `net.minecraft.world.entity.ai.goal.*`。

#include "tuff/world/entity/ai/goal/goal.hpp"
#include "tuff/world/entity/ai/goal/target_goals.hpp"
#include "tuff/world/entity/ai/pathfinder/path.hpp"
#include "tuff/world/level/engine_types.hpp"

#include <functional>
#include <memory>

namespace tuff {

class Entity;
class LivingEntity;
class Mob;
class PathfinderMob;
class World;

/// 远程攻击能力接口，对应原版 26.1 `net.minecraft.world.entity.monster.RangedAttackMob`。
class RangedAttackMob {
public:
  virtual ~RangedAttackMob() = default;
  virtual void performRangedAttack(World &world, LivingEntity &target,
                                   float distanceFactor) = 0;
};

/// 持弓走位蓄力射击目标，对应原版 26.1 `RangedBowAttackGoal`。
class RangedBowAttackGoal : public Goal {
public:
  RangedBowAttackGoal(Mob &mob, RangedAttackMob &attacker, double speedModifier,
                      int attackIntervalMin, float attackRadius);

  void setMinAttackInterval(int interval) noexcept {
    attackIntervalMin_ = interval;
  }

  static float getPowerForTime(int ticks) noexcept;

  bool canUse(World &world) override;
  bool canContinueToUse(World &world) override;
  void start(World &world) override;
  void stop(World &world) override;
  bool requiresUpdateEveryTick() const override { return true; }
  void tick(World &world) override;

protected:
  virtual bool isHoldingBow() const;

private:
  void startUsingBow();
  void stopUsingBow();

  Mob &mob_;
  RangedAttackMob &attacker_;
  double speedModifier_ = 1.0;
  int attackIntervalMin_ = 20;
  float attackRadiusSqr_ = 225.0f;
  int attackTime_ = -1;
  int seeTime_ = 0;
  bool strafingClockwise_ = false;
  bool strafingBackwards_ = false;
  int strafingTime_ = -1;
  bool usingItem_ = false;
  int usingItemTicks_ = 0;
};

/// 通用远程冷却攻击目标，对应原版 26.1 `RangedAttackGoal`。
class RangedAttackGoal : public Goal {
public:
  RangedAttackGoal(Mob &mob, RangedAttackMob &attacker, double speedModifier,
                   int attackInterval, float attackRadius);
  RangedAttackGoal(Mob &mob, RangedAttackMob &attacker, double speedModifier,
                   int attackIntervalMin, int attackIntervalMax,
                   float attackRadius);

  bool canUse(World &world) override;
  bool canContinueToUse(World &world) override;
  void stop(World &world) override;
  bool requiresUpdateEveryTick() const override { return true; }
  void tick(World &world) override;

private:
  Mob &mob_;
  RangedAttackMob &attacker_;
  std::weak_ptr<LivingEntity> target_;
  int attackTime_ = -1;
  double speedModifier_ = 1.0;
  int seeTime_ = 0;
  int attackIntervalMin_ = 20;
  int attackIntervalMax_ = 20;
  float attackRadius_ = 15.0f;
  float attackRadiusSqr_ = 225.0f;
};

/// 扑击目标（蜘蛛/狼等），对应原版 26.1 `LeapAtTargetGoal`。
class LeapAtTargetGoal : public Goal {
public:
  LeapAtTargetGoal(Mob &mob, float yd);

  bool canUse(World &world) override;
  bool canContinueToUse(World &world) override;
  void start(World &world) override;
  void stop(World &world) override;

private:
  Mob &mob_;
  std::weak_ptr<LivingEntity> target_;
  float yd_ = 0.0f;
};

/// 白天寻路避开阳光目标（骷髅等），对应原版 26.1 `RestrictSunGoal`。
class RestrictSunGoal : public Goal {
public:
  explicit RestrictSunGoal(PathfinderMob &mob);

  bool canUse(World &world) override;
  void start(World &world) override;
  void stop(World &world) override;

private:
  PathfinderMob &mob_;
};

/// 着火时逃往阴凉处目标（亡灵怪物），对应原版 26.1 `FleeSunGoal`。
class FleeSunGoal : public Goal {
public:
  FleeSunGoal(PathfinderMob &mob, double speedModifier);

  bool canUse(World &world) override;
  bool canContinueToUse(World &world) override;
  void start(World &world) override;

protected:
  bool setWantedPos(World &world);
  std::optional<Vec3> getHidePos(World &world) const;

  PathfinderMob &mob_;
  double wantedX_ = 0.0;
  double wantedY_ = 0.0;
  double wantedZ_ = 0.0;
  double speedModifier_ = 1.0;
};

/// 躲避特定实体目标（苦力怕避猫、骷髅避狼、兔子避玩家等），对应原版 26.1 `AvoidEntityGoal`。
class AvoidEntityGoal : public Goal {
public:
  AvoidEntityGoal(PathfinderMob &mob,
                  std::function<bool(const LivingEntity &)> predicate,
                  float maxDist, double walkSpeedModifier,
                  double sprintSpeedModifier);
  // 按原版 `Class<T>` 类型分桶查询的重载：传入目标 `EntityTypeId` 列表后，
  // `canUse` 走 `World::forEachEntityOfTypes`（世界级与区段级 O(1) 位图剪枝）。
  AvoidEntityGoal(PathfinderMob &mob,
                  std::initializer_list<EntityTypeId> targetTypes,
                  float maxDist, double walkSpeedModifier,
                  double sprintSpeedModifier,
                  std::function<bool(const LivingEntity &)> extraPredicate = {});

  bool canUse(World &world) override;
  bool canContinueToUse(World &world) override;
  void start(World &world) override;
  void stop(World &world) override;
  void tick(World &world) override;

protected:
  PathfinderMob &mob_;
  std::function<bool(const LivingEntity &)> predicate_;
  std::vector<std::uint16_t> targetTypes_;
  float maxDist_ = 6.0f;
  double walkSpeedModifier_ = 1.0;
  double sprintSpeedModifier_ = 1.2;
  std::weak_ptr<LivingEntity> toAvoid_;
  std::unique_ptr<Path> path_;
  TargetingConditions avoidEntityTargeting_;
};

} // namespace tuff
