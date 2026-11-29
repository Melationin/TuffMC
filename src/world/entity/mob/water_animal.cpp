#include "tuff/world/entity/mob.hpp"

namespace tuff {

WaterAnimal::WaterAnimal(std::string_view typeId) : PathfinderMob(typeId) {}

bool WaterAnimal::checkSpawnObstruction(World &world) const {
  return isSpawnUnobstructed(world);
}

AgeableWaterCreature::AgeableWaterCreature(std::string_view typeId)
    : AgeableMob(typeId) {}

bool AgeableWaterCreature::checkSpawnObstruction(World &world) const {
  return isSpawnUnobstructed(world);
}

} // namespace tuff
