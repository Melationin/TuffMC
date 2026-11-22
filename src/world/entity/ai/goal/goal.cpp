#include "redstone/world/entity/ai/goal/goal.hpp"

namespace redstone {

WrappedGoal::WrappedGoal(int priority, std::unique_ptr<Goal> goal)
    : goal_(std::move(goal)), priority_(priority) {}

bool WrappedGoal::canBeReplacedBy(const WrappedGoal &other) const {
  return isInterruptable() && other.getPriority() < getPriority();
}

bool WrappedGoal::canUse(World &world) {
  return goal_ && goal_->canUse(world);
}

bool WrappedGoal::canContinueToUse(World &world) {
  return goal_ && goal_->canContinueToUse(world);
}

bool WrappedGoal::isInterruptable() const {
  return !goal_ || goal_->isInterruptable();
}

void WrappedGoal::start(World &world) {
  if (!isRunning_ && goal_) {
    isRunning_ = true;
    goal_->start(world);
  }
}

void WrappedGoal::stop(World &world) {
  if (isRunning_ && goal_) {
    isRunning_ = false;
    goal_->stop(world);
  }
}

bool WrappedGoal::requiresUpdateEveryTick() const {
  return goal_ && goal_->requiresUpdateEveryTick();
}

void WrappedGoal::tick(World &world) {
  if (goal_)
    goal_->tick(world);
}

} // namespace redstone
