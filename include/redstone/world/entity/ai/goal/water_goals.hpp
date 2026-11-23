#pragma once
/// @file water_goals.hpp
/// @brief 26.1 水生生物 AI 目标：`RandomSwimmingGoal`、`TryFindWaterGoal`、`BreathAirGoal`。
///
/// 源码对照：`net.minecraft.world.entity.ai.goal.{RandomSwimmingGoal,TryFindWaterGoal,BreathAirGoal}`。

#include "redstone/world/entity/ai/goal/common_goals.hpp"

#include <optional>

namespace redstone {

/// 水中随机游动目标，对应原版 26.1 `RandomSwimmingGoal`。
class RandomSwimmingGoal : public RandomStrollGoal {
public:
  RandomSwimmingGoal(PathfinderMob &mob, double speedModifier,
                     int interval = kDefaultInterval);

protected:
  std::optional<Vec3> getPosition(World &world) override;
};

/// 离水搁浅生物寻水返回目标，对应原版 26.1 `TryFindWaterGoal`。
class TryFindWaterGoal : public Goal {
public:
  explicit TryFindWaterGoal(PathfinderMob &mob);

  bool canUse(World &world) override;
  void start(World &world) override;

protected:
  PathfinderMob &mob_;
};

/// 需呼吸空气的水生生物（海豚等）上浮换气目标，对应原版 26.1 `BreathAirGoal`。
class BreathAirGoal : public Goal {
public:
  static constexpr int kBreathAirThreshold = 140;

  explicit BreathAirGoal(PathfinderMob &mob);

  bool canUse(World &world) override;
  bool canContinueToUse(World &world) override;
  bool isInterruptable() const override { return false; }
  void start(World &world) override;
  void tick(World &world) override;

protected:
  void findAirPosition(World &world);
  static bool givesAir(const World &world, Pos pos);

  PathfinderMob &mob_;
};

} // namespace redstone
