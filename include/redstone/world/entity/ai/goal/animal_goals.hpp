#pragma once
/// @file animal_goals.hpp
/// @brief 26.1 动物繁殖、食物引诱、幼体跟随与吃草 AI 目标：
/// `BreedGoal`、`TemptGoal`、`FollowParentGoal`、`EatBlockGoal`。
///
/// 源码对照：`net.minecraft.world.entity.ai.goal.{BreedGoal,TemptGoal,FollowParentGoal,EatBlockGoal}`。

#include "redstone/world/entity/ai/goal/goal.hpp"
#include "redstone/world/entity/ai/goal/target_goals.hpp"
#include "redstone/world/level/engine_types.hpp"

#include <functional>
#include <memory>

namespace redstone {

class Animal;
struct ItemStack;
class Mob;
class PathfinderMob;
class ServerPlayer;
class World;

/// 动物交配繁殖目标，对应原版 26.1 `BreedGoal`。
class BreedGoal : public Goal {
public:
  BreedGoal(Animal &animal, double speedModifier);

  bool canUse(World &world) override;
  bool canContinueToUse(World &world) override;
  void stop(World &world) override;
  void tick(World &world) override;

protected:
  virtual void breed(World &world, Animal &partner);

  Animal &animal_;
  std::weak_ptr<Animal> partner_;
  int loveTime_ = 0;
  double speedModifier_ = 1.0;

private:
  std::shared_ptr<Animal> getFreePartner(World &world) const;
};

/// 手持特定食物/物品引诱生物跟随目标，对应原版 26.1 `TemptGoal`。
class TemptGoal : public Goal {
public:
  static constexpr double kDefaultStopDistance = 2.5;
  static constexpr double kTemptRange = 10.0;

  TemptGoal(PathfinderMob &mob, double speedModifier,
            std::function<bool(const ItemStack &)> items,
            bool canScare = false, double stopDistance = kDefaultStopDistance);

  bool canUse(World &world) override;
  bool canContinueToUse(World &world) override;
  void start(World &world) override;
  void stop(World &world) override;
  void tick(World &world) override;

  bool isRunning() const noexcept { return isRunning_; }

protected:
  virtual bool canScare() const noexcept { return canScare_; }
  bool shouldFollow(const LivingEntity &entity) const;

  PathfinderMob &mob_;
  double speedModifier_ = 1.0;
  std::function<bool(const ItemStack &)> items_;
  bool canScare_ = false;
  double stopDistance_ = kDefaultStopDistance;
  TargetingConditions targetingConditions_;
  std::weak_ptr<ServerPlayer> player_;
  double px_ = 0.0;
  double py_ = 0.0;
  double pz_ = 0.0;
  double pRotX_ = 0.0;
  double pRotY_ = 0.0;
  int calmDown_ = 0;
  bool isRunning_ = false;
};

/// 幼年动物跟随同种成年个体目标，对应原版 26.1 `FollowParentGoal`。
class FollowParentGoal : public Goal {
public:
  static constexpr int kHorizontalScanRange = 8;
  static constexpr int kVerticalScanRange = 4;
  static constexpr int kDontFollowIfCloserThan = 3;

  FollowParentGoal(Animal &animal, double speedModifier);

  bool canUse(World &world) override;
  bool canContinueToUse(World &world) override;
  void start(World &world) override;
  void stop(World &world) override;
  void tick(World &world) override;

private:
  Animal &animal_;
  std::weak_ptr<Animal> parent_;
  double speedModifier_ = 1.0;
  int timeToRecalcPath_ = 0;
};

/// 绵羊吃矮草与草方块目标，对应原版 26.1 `EatBlockGoal`。
class EatBlockGoal : public Goal {
public:
  static constexpr int kEatAnimationTicks = 40;

  explicit EatBlockGoal(Mob &mob);

  bool canUse(World &world) override;
  void start(World &world) override;
  void stop(World &world) override;
  bool canContinueToUse(World &world) override;
  void tick(World &world) override;

  int getEatAnimationTick() const noexcept { return eatAnimationTick_; }

private:
  static bool isEdible(const World &world, const BlockState &state);

  Mob &mob_;
  int eatAnimationTick_ = 0;
};

} // namespace redstone
