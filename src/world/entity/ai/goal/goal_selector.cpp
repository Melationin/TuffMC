#include "redstone/world/entity/ai/goal/goal_selector.hpp"

namespace redstone {

void GoalSelector::addGoal(int priority, std::unique_ptr<Goal> goal) {
  if (!goal)
    return;
  for (const auto &existing : availableGoals_) {
    if (existing && existing->getGoal() == goal.get())
      return;
  }
  availableGoals_.push_back(
      std::make_unique<WrappedGoal>(priority, std::move(goal)));
}

void GoalSelector::removeGoal(const Goal *goal) {
  if (!goal)
    return;
  auto it = std::remove_if(
      availableGoals_.begin(), availableGoals_.end(),
      [&](const std::unique_ptr<WrappedGoal> &wrapped) {
        if (wrapped && wrapped->getGoal() == goal) {
          releaseLockedFlagsFor(wrapped.get());
          return true;
        }
        return false;
      });
  availableGoals_.erase(it, availableGoals_.end());
}

void GoalSelector::removeGoal(const Goal *goal, World &world) {
  if (!goal)
    return;
  for (const auto &wrapped : availableGoals_) {
    if (wrapped && wrapped->getGoal() == goal && wrapped->isRunning())
      wrapped->stop(world);
  }
  removeGoal(goal);
}

void GoalSelector::clear() {
  lockedFlags_.fill(nullptr);
  availableGoals_.clear();
}

void GoalSelector::clear(World &world) {
  for (const auto &wrapped : availableGoals_) {
    if (wrapped && wrapped->isRunning())
      wrapped->stop(world);
  }
  clear();
}

void GoalSelector::disableControlFlag(Goal::Flag flag) noexcept {
  disabledFlags_ |= flag;
}

void GoalSelector::enableControlFlag(Goal::Flag flag) noexcept {
  disabledFlags_ &= ~flag;
}

void GoalSelector::setControlFlag(Goal::Flag flag, bool enabled) noexcept {
  if (enabled) {
    enableControlFlag(flag);
  } else {
    disableControlFlag(flag);
  }
}

bool GoalSelector::goalContainsAnyFlags(const WrappedGoal &goal,
                                        GoalFlags disabledFlags) noexcept {
  return (goal.getFlags() & disabledFlags) != 0;
}

bool GoalSelector::goalCanBeReplacedForAllFlags(
    const WrappedGoal &goal,
    const std::array<WrappedGoal *, kFlagCount> &lockedFlags) {
  const GoalFlags flags = goal.getFlags();
  for (std::size_t i = 0; i < kFlagCount; ++i) {
    if (hasGoalFlag(flags, kAllFlags[i]) && lockedFlags[i] != nullptr &&
        !lockedFlags[i]->canBeReplacedBy(goal)) {
      return false;
    }
  }
  return true;
}

void GoalSelector::releaseLockedFlagsFor(const WrappedGoal *target) noexcept {
  for (WrappedGoal *&holder : lockedFlags_) {
    if (holder == target)
      holder = nullptr;
  }
}

void GoalSelector::tick(World &world) {
  // 阶段 1（goalCleanup）：停止被禁用或不再满足继续条件的目标，并释放失效锁。
  for (const auto &goal : availableGoals_) {
    if (goal->isRunning() &&
        (goalContainsAnyFlags(*goal, disabledFlags_) ||
         !goal->canContinueToUse(world))) {
      goal->stop(world);
    }
  }

  for (WrappedGoal *&holder : lockedFlags_) {
    if (holder != nullptr && !holder->isRunning())
      holder = nullptr;
  }

  // 阶段 2（goalUpdate）：尝试启动可抢占全部所需标志位且 canUse 为真的新目标。
  for (const auto &goal : availableGoals_) {
    if (!goal->isRunning() &&
        !goalContainsAnyFlags(*goal, disabledFlags_) &&
        goalCanBeReplacedForAllFlags(*goal, lockedFlags_) &&
        goal->canUse(world)) {
      const GoalFlags flags = goal->getFlags();
      for (std::size_t i = 0; i < kFlagCount; ++i) {
        if (hasGoalFlag(flags, kAllFlags[i])) {
          if (lockedFlags_[i] != nullptr)
            lockedFlags_[i]->stop(world);
          lockedFlags_[i] = goal.get();
        }
      }
      goal->start(world);
    }
  }

  // 阶段 3（goalTick）：推进全部运行中的目标。
  tickRunningGoals(world, true);
}

void GoalSelector::tickRunningGoals(World &world, bool tickAll) {
  for (const auto &goal : availableGoals_) {
    if (goal->isRunning() && (tickAll || goal->requiresUpdateEveryTick()))
      goal->tick(world);
  }
}

std::size_t GoalSelector::runningGoalCount() const noexcept {
  std::size_t count = 0;
  for (const auto &goal : availableGoals_) {
    if (goal->isRunning())
      ++count;
  }
  return count;
}

bool GoalSelector::hasRunningGoalWithFlag(Goal::Flag flag) const noexcept {
  for (const auto &goal : availableGoals_) {
    if (goal->isRunning() && hasGoalFlag(goal->getFlags(), flag))
      return true;
  }
  return false;
}

} // namespace redstone
