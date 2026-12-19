#include "tuff/world/entity/ai/goal/goal_selector.hpp"
#include "tuff/world/level/world.hpp"

#include <algorithm>
#include <utility>

namespace tuff {

GoalSelector::GoalSelector() = default;
GoalSelector::~GoalSelector() = default;
GoalSelector::GoalSelector(GoalSelector &&) noexcept = default;
GoalSelector &GoalSelector::operator=(GoalSelector &&) noexcept = default;

void GoalSelector::addGoal(int priority, std::unique_ptr<Goal> goal) {
  if (!goal)
    return;
  for (const auto &existing : availableGoals_) {
    if (existing && existing->getGoal() == goal.get())
      return;
  }
  auto wrapped = std::make_unique<WrappedGoal>(priority, std::move(goal));
  if (dispatchDepth_ != 0)
    pendingChanges_.emplace_back(std::move(wrapped));
  else
    availableGoals_.push_back(std::move(wrapped));
}

void GoalSelector::removeGoal(const Goal *goal) {
  if (goal)
    queueRemoval(goal, removalWorld());
}

void GoalSelector::removeGoal(const Goal *goal, World &world) {
  if (goal)
    queueRemoval(goal, {&world, world.aliveToken()});
}

void GoalSelector::clear() { queueRemoval(nullptr, removalWorld()); }

void GoalSelector::clear(World &world) {
  queueRemoval(nullptr, {&world, world.aliveToken()});
}

void GoalSelector::queueRemoval(const Goal *goal, WorldReference world) {
  pendingChanges_.emplace_back(Removal{goal, std::move(world)});
  if (dispatchDepth_ == 0)
    dispatch([] {});
}

void GoalSelector::applyPendingChanges() {
  // Keep removed goals alive until queued pointer comparisons have finished.
  std::vector<std::unique_ptr<WrappedGoal>> removedGoals;
  while (!pendingChanges_.empty()) {
    auto change = std::move(pendingChanges_.front());
    pendingChanges_.pop_front();
    if (auto *addition = std::get_if<std::unique_ptr<WrappedGoal>>(&change)) {
      availableGoals_.push_back(std::move(*addition));
    } else {
      const auto &[target, world] = std::get<Removal>(change);
      for (auto it = availableGoals_.begin(); it != availableGoals_.end();) {
        if (target && (*it)->getGoal() != target) {
          ++it;
          continue;
        }
        removedGoals.push_back(std::move(*it));
        WrappedGoal &removed = *removedGoals.back();
        it = availableGoals_.erase(it);
        releaseLockedFlagsFor(&removed);
        if (removed.isRunning() && !world.alive.expired())
          dispatch([&] { removed.stop(*world.world); }, world);
      }
    }
    if (pendingChanges_.empty())
      removedGoals.clear();
  }
}

std::vector<Goal *> GoalSelector::goalsAfterPendingChanges() const {
  std::vector<Goal *> goals;
  goals.reserve(availableGoals_.size());
  for (const auto &wrapped : availableGoals_)
    goals.push_back(wrapped->getGoal());
  for (const auto &change : pendingChanges_) {
    if (const auto *addition =
            std::get_if<std::unique_ptr<WrappedGoal>>(&change)) {
      goals.push_back((*addition)->getGoal());
    } else if (const auto *target = std::get<Removal>(change).goal) {
      std::erase(goals, target);
    } else {
      goals.clear();
    }
  }
  return goals;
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
  const WorldReference currentWorld{&world, world.aliveToken()};
  if (dispatchDepth_ == 0) {
    lastWorld_ = currentWorld.world;
    lastWorldAlive_ = currentWorld.alive;
  }
  dispatch([&] { tickGoals(world); }, currentWorld);
}

void GoalSelector::tickGoals(World &world) {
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
  const WorldReference currentWorld{&world, world.aliveToken()};
  if (dispatchDepth_ == 0) {
    lastWorld_ = currentWorld.world;
    lastWorldAlive_ = currentWorld.alive;
  }
  dispatch(
      [&] {
        for (const auto &goal : availableGoals_) {
          if (goal->isRunning() && (tickAll || goal->requiresUpdateEveryTick()))
            goal->tick(world);
        }
      },
      currentWorld);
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

} // namespace tuff
