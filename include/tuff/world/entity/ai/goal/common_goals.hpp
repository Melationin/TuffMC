#pragma once
/// @file common_goals.hpp
/// @brief 26.1 通用基础 AI 目标：`FloatGoal`、`PanicGoal`、`RandomStrollGoal`、`WaterAvoidingRandomStrollGoal`、`LookAtPlayerGoal`、`RandomLookAroundGoal`。
///
/// 源码对照：`net.minecraft.world.entity.ai.goal.*`。

#include "tuff/world/entity/ai/goal/goal.hpp"
#include "tuff/world/level/engine_types.hpp"

#include <memory>
#include <optional>

namespace tuff {

class LivingEntity;
class Mob;
class PathfinderMob;
class World;

/// 水中/熔岩漂浮跳跃目标，对应原版 26.1 `FloatGoal`。
class FloatGoal : public Goal {
public:
  explicit FloatGoal(Mob &mob);

  bool canUse(World &world) override;
  bool requiresUpdateEveryTick() const override { return true; }
  void tick(World &world) override;

protected:
  Mob &mob_;
};

/// 受击或着火逃逸目标，对应原版 26.1 `PanicGoal`。
class PanicGoal : public Goal {
public:
  static constexpr int kWaterCheckDistanceVertical = 1;

  PanicGoal(PathfinderMob &mob, double speedModifier);

  bool canUse(World &world) override;
  bool canContinueToUse(World &world) override;
  void start(World &world) override;
  void stop(World &world) override;

  bool isRunning() const noexcept { return isRunning_; }

protected:
  virtual bool shouldPanic() const;
  virtual bool findRandomPosition(World &world);
  std::optional<Pos> lookForWater(World &world, int xzDist) const;

  PathfinderMob &mob_;
  double speedModifier_ = 1.0;
  double posX_ = 0.0;
  double posY_ = 0.0;
  double posZ_ = 0.0;
  bool isRunning_ = false;
};

/// 随机漫步目标，对应原版 26.1 `RandomStrollGoal`。
class RandomStrollGoal : public Goal {
public:
  static constexpr int kDefaultInterval = 120;

  RandomStrollGoal(PathfinderMob &mob, double speedModifier,
                   int interval = kDefaultInterval,
                   bool checkNoActionTime = true);

  bool canUse(World &world) override;
  bool canContinueToUse(World &world) override;
  void start(World &world) override;
  void stop(World &world) override;

  void trigger() noexcept { forceTrigger_ = true; }
  void setInterval(int interval) noexcept { interval_ = interval; }

protected:
  virtual std::optional<Vec3> getPosition(World &world);

  PathfinderMob &mob_;
  double wantedX_ = 0.0;
  double wantedY_ = 0.0;
  double wantedZ_ = 0.0;
  double speedModifier_ = 1.0;
  int interval_ = kDefaultInterval;
  bool forceTrigger_ = false;
  bool checkNoActionTime_ = true;
};

/// 陆行避水漫步目标，对应原版 26.1 `WaterAvoidingRandomStrollGoal`。
class WaterAvoidingRandomStrollGoal : public RandomStrollGoal {
public:
  static constexpr float kDefaultProbability = 0.001f;

  WaterAvoidingRandomStrollGoal(PathfinderMob &mob, double speedModifier,
                                float probability = kDefaultProbability);

protected:
  std::optional<Vec3> getPosition(World &world) override;

  float probability_ = kDefaultProbability;
};

/// 注视附近玩家或生物目标，对应原版 26.1 `LookAtPlayerGoal`。
class LookAtPlayerGoal : public Goal {
public:
  static constexpr float kDefaultProbability = 0.02f;

  LookAtPlayerGoal(Mob &mob, float lookDistance,
                   float probability = kDefaultProbability,
                   bool onlyHorizontal = false, bool targetPlayersOnly = true,
                   bool (*matchesType)(const LivingEntity &) = nullptr);

  bool canUse(World &world) override;
  bool canContinueToUse(World &world) override;
  void start(World &world) override;
  void stop(World &world) override;
  void tick(World &world) override;

protected:
  Mob &mob_;
  std::weak_ptr<LivingEntity> lookAt_;
  float lookDistance_ = 8.0f;
  int lookTime_ = 0;
  float probability_ = kDefaultProbability;
  bool onlyHorizontal_ = false;
  bool targetPlayersOnly_ = true;
  bool (*matchesType_)(const LivingEntity &) = nullptr;
};

/// 随机环顾四周目标，对应原版 26.1 `RandomLookAroundGoal`。
class RandomLookAroundGoal : public Goal {
public:
  explicit RandomLookAroundGoal(Mob &mob);

  bool canUse(World &world) override;
  bool canContinueToUse(World &world) override;
  void start(World &world) override;
  bool requiresUpdateEveryTick() const override { return true; }
  void tick(World &world) override;

private:
  Mob &mob_;
  double relX_ = 0.0;
  double relZ_ = 0.0;
  int lookTime_ = 0;
};

} // namespace tuff
