#include "redstone/world/entity/mob.hpp"
#include "redstone/world/entity/ai/goal/common_goals.hpp"

#include <memory>

namespace redstone {

PathfinderMob::PathfinderMob(std::string_view typeId) : Mob(typeId) {}

bool PathfinderMob::isPanicking() const {
  if (!isAiInitialized())
    return false;
  for (const auto &wrapped : goalSelector().availableGoals()) {
    if (wrapped && wrapped->isRunning() &&
        dynamic_cast<const PanicGoal *>(wrapped->getGoal()) != nullptr) {
      return true;
    }
  }
  return false;
}

void PathfinderMob::registerGoals() {
  goalSelector().addGoal(0, std::make_unique<FloatGoal>(*this));
  goalSelector().addGoal(5,
                         std::make_unique<WaterAvoidingRandomStrollGoal>(*this, 1.0));
  goalSelector().addGoal(6, std::make_unique<LookAtPlayerGoal>(*this, 6.0f));
  goalSelector().addGoal(7, std::make_unique<RandomLookAroundGoal>(*this));
}

} // namespace redstone
