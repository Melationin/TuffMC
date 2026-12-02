#include "tuff/world/entity/mob.hpp"

namespace tuff {

WaterAnimal::WaterAnimal(std::string_view typeId) : PathfinderMob(typeId) {}

bool WaterAnimal::checkSpawnObstruction(World &world) const {
  return isSpawnUnobstructed(world);
}

int WaterAnimal::getBaseExperienceReward(World &world) const {
  return 1 + world.random.nextInt(3);
}

AgeableWaterCreature::AgeableWaterCreature(std::string_view typeId)
    : AgeableMob(typeId) {}

bool AgeableWaterCreature::checkSpawnObstruction(World &world) const {
  return isSpawnUnobstructed(world);
}

int AgeableWaterCreature::getBaseExperienceReward(World &world) const {
  return 1 + world.random.nextInt(3);
}

} // namespace tuff
