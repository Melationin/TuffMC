#pragma once
/// @file goal_selector.hpp
/// @brief 26.1 AI 目标选择器 `GoalSelector`：优先级抢占、标志位互斥与每刻调度。
///
/// 源码对照：`net.minecraft.world.entity.ai.goal.GoalSelector`。

#include "tuff/world/entity/ai/goal/goal.hpp"

#include <array>
#include <cstddef>
#include <deque>
#include <memory>
#include <variant>
#include <vector>

namespace tuff {

/// 生物目标调度器，对应原版 26.1 `net.minecraft.world.entity.ai.goal.GoalSelector`。
class GoalSelector {
public:
  static constexpr std::size_t kFlagCount = 4;

  GoalSelector();
  ~GoalSelector();
  GoalSelector(GoalSelector &&) noexcept;
  GoalSelector &operator=(GoalSelector &&) noexcept;

  void addGoal(int priority, std::unique_ptr<Goal> goal);

  void removeGoal(const Goal *goal);
  void removeGoal(const Goal *goal, World &world);

  template <class Predicate> void removeAllGoals(Predicate &&predicate) {
    // Evaluate the predicate while its captures are still alive.
    dispatch([&] {
      for (Goal *goal : goalsAfterPendingChanges()) {
        if (predicate(*goal))
          queueRemoval(goal, {nullptr, {}});
      }
    });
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
  struct WorldReference {
    World *world;
    std::weak_ptr<const bool> alive;
  };
  struct Removal {
    const Goal *goal; // Null means clear the selector.
    WorldReference world;
  };
  using GoalChange = std::variant<std::unique_ptr<WrappedGoal>, Removal>;

  template <class Callback>
  void dispatch(Callback &&callback, WorldReference world = {nullptr, {}}) {
    const WorldReference previousWorld = dispatchWorld_;
    if (world.world)
      dispatchWorld_ = world;
    ++dispatchDepth_;
    try {
      callback();
      if (dispatchDepth_ == 1)
        applyPendingChanges();
    } catch (...) {
      dispatchWorld_ = previousWorld;
      if (--dispatchDepth_ == 0)
        pendingChanges_.clear();
      throw;
    }
    --dispatchDepth_;
    dispatchWorld_ = previousWorld;
  }

  WorldReference removalWorld() const noexcept {
    return dispatchWorld_.world ? dispatchWorld_
                                : WorldReference{lastWorld_, lastWorldAlive_};
  }
  void queueRemoval(const Goal *goal, WorldReference world);
  void applyPendingChanges();
  std::vector<Goal *> goalsAfterPendingChanges() const;
  void tickGoals(World &world);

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
  std::deque<GoalChange> pendingChanges_;
  std::size_t dispatchDepth_ = 0;
  WorldReference dispatchWorld_{nullptr, {}};
  World *lastWorld_ = nullptr;
  std::weak_ptr<const bool> lastWorldAlive_;
  GoalFlags disabledFlags_ = 0;
};

} // namespace tuff
