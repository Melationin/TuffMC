#include "redstone/world/entity/mob.hpp"

namespace redstone {

WaterAnimal::WaterAnimal(std::string_view typeId) : PathfinderMob(typeId) {}

AgeableWaterCreature::AgeableWaterCreature(std::string_view typeId)
    : AgeableMob(typeId) {}

} // namespace redstone
