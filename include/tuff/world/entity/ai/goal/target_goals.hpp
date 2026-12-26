#pragma once
/// @file target_goals.hpp
/// @brief 26.1 仇恨与索敌 AI 目标：`TargetingConditions`、`TargetGoal`、`HurtByTargetGoal`、`NearestAttackableTargetGoal`。
///
/// 源码对照：`net.minecraft.world.entity.ai.targeting.TargetingConditions` 与
/// `net.minecraft.world.entity.ai.goal.target.*`。

#include "tuff/world/entity/ai/goal/goal.hpp"
#include "tuff/world/level/engine_types.hpp"

#include <cstdint>
#include <functional>
#include <memory>

namespace tuff {

class LivingEntity;
class Mob;
class PathfinderMob;
class World;

/// 目标过滤条件，对应原版 26.1 `TargetingConditions`。
struct TargetingConditions {
  using Selector = std::function<bool(const LivingEntity &, World &)>;

  static constexpr double kMinVisibilityDistanceForInvisibleTarget = 2.0;

  bool isCombat = true;
  double range = -1.0;
  bool checkLineOfSight = true;
  bool testInvisible = true;
  Selector selector;

  static TargetingConditions forCombat() noexcept {
    return TargetingConditions{true, -1.0, true, true, {}};
  }
  static TargetingConditions forNonCombat() noexcept {
    return TargetingConditions{false, -1.0, true, true, {}};
  }

  TargetingConditions &setRange(double value) noexcept {
    range = value;
    return *this;
  }
  TargetingConditions &ignoreLineOfSight() noexcept {
    checkLineOfSight = false;
    return *this;
  }
  TargetingConditions &ignoreInvisibilityTesting() noexcept {
    testInvisible = false;
    return *this;
  }
  TargetingConditions &setSelector(Selector fn) {
    selector = std::move(fn);
    return *this;
  }

  bool test(World &world, Mob *targeter, const LivingEntity &target) const;
};

/// 仇恨目标选择基类，对应原版 26.1 `TargetGoal`。
class TargetGoal : public Goal {
public:
  TargetGoal(Mob &mob, bool mustSee, bool mustReach = false);

  bool canContinueToUse(World &world) override;
  void start(World &world) override;
  void stop(World &world) override;

  TargetGoal &setUnseenMemoryTicks(int ticks) noexcept {
    unseenMemoryTicks_ = ticks;
    return *this;
  }

protected:
  double getFollowDistance() const;
  bool canAttack(World &world, const LivingEntity *target,
                 const TargetingConditions &conditions);

  Mob &mob_;
  bool mustSee_ = false;
  bool mustReach_ = false;
  int reachCache_ = 0;
  int reachCacheTime_ = 0;
  int unseenTicks_ = 0;
  std::weak_ptr<LivingEntity> targetMob_;
  int unseenMemoryTicks_ = 60;

private:
  static constexpr int kEmptyReachCache = 0;
  static constexpr int kCanReachCache = 1;
  static constexpr int kCantReachCache = 2;

  bool canReach(World &world, const LivingEntity &target);
};

/// 受击反击目标，对应原版 26.1 `HurtByTargetGoal`。
class HurtByTargetGoal : public TargetGoal {
public:
  explicit HurtByTargetGoal(PathfinderMob &mob, bool alertOthers = false);

  bool canUse(World &world) override;
  void start(World &world) override;

private:
  bool alertOthers_;
  int timestamp_ = -1;
};

/// 最近可攻击目标扫描，对应原版 26.1 `NearestAttackableTargetGoal`。
class NearestAttackableTargetGoal : public TargetGoal {
public:
  enum class TargetClass : std::uint8_t {
    Player = 0,
    Living,
  };

  static constexpr int kDefaultRandomInterval = 10;

  NearestAttackableTargetGoal(Mob &mob, TargetClass targetClass, bool mustSee,
                              bool mustReach = false);
  NearestAttackableTargetGoal(Mob &mob, TargetClass targetClass,
                              int randomInterval, bool mustSee, bool mustReach,
                              TargetingConditions::Selector selector = {});

  bool canUse(World &world) override;
  void start(World &world) override;

protected:
  void findTarget(World &world);
  virtual Aabb getTargetSearchArea(double followDistance) const;

  TargetClass targetClass_ = TargetClass::Player;
  int randomInterval_ = 0;
  std::weak_ptr<LivingEntity> target_;
  TargetingConditions targetConditions_;
};

} // namespace tuff
