#pragma once
/// @file goal_selector.hpp
/// @brief 26.1 AI 目标选择器 `GoalSelector`：优先级抢占、标志位互斥与每刻调度。
///
/// 源码对照：`net.minecraft.world.entity.ai.goal.GoalSelector`。

#include "redstone/world/entity/ai/goal/goal.hpp"

#include <algorithm>
#include <array>
#include <cstddef>
#include <memory>
#include <vector>

namespace redstone {

/// 生物目标调度器，对应原版 26.1 `net.minecraft.world.entity.ai.goal.GoalSelector`。
class GoalSelector {
public:
  static constexpr std::size_t kFlagCount = 4;

  GoalSelector() = default;

  void addGoal(int priority, std::unique_ptr<Goal> goal);

  void removeGoal(const Goal *goal);
  void removeGoal(const Goal *goal, World &world);

  template <class Predicate> void removeAllGoals(Predicate &&predicate) {
    auto it = std::remove_if(
        availableGoals_.begin(), availableGoals_.end(),
        [&](const std::unique_ptr<WrappedGoal> &wrapped) {
          if (wrapped && predicate(*wrapped->getGoal())) {
            releaseLockedFlagsFor(wrapped.get());
            return true;
          }
          return false;
        });
    availableGoals_.erase(it, availableGoals_.end());
  }

  void clear();
  void clear(World &world);

  void disableControlFlag(Goal::Flag flag) noexcept;
  void enableControlFlag(Goal::Flag flag) noexcept;
  void setControlFlag(Goal::Flag flag, bool enabled) noexcept;
  GoalFlags disabledFlags() const noexcept { return disabledFlags_; }

  void tick(World &world);
  void tickRunningGoals(World &world, bool tickAll);

  const std::vector<std::unique_ptr<WrappedGoal>> &
  availableGoals() const noexcept {
    return availableGoals_;
  }

  std::size_t runningGoalCount() const noexcept;
  bool hasRunningGoalWithFlag(Goal::Flag flag) const noexcept;

private:
  static constexpr std::array<Goal::Flag, kFlagCount> kAllFlags{
      Goal::Flag::Move, Goal::Flag::Look, Goal::Flag::Jump, Goal::Flag::Target};

  static bool goalContainsAnyFlags(const WrappedGoal &goal,
                                   GoalFlags disabledFlags) noexcept;
  static bool
  goalCanBeReplacedForAllFlags(const WrappedGoal &goal,
                               const std::array<WrappedGoal *, kFlagCount> &lockedFlags);
  void releaseLockedFlagsFor(const WrappedGoal *target) noexcept;

  std::array<WrappedGoal *, kFlagCount> lockedFlags_{};
  std::vector<std::unique_ptr<WrappedGoal>> availableGoals_;
  GoalFlags disabledFlags_ = 0;
};

} // namespace redstone
