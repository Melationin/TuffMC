#pragma once
#include "tuff/world/level/world.hpp"
namespace tuff {
bool clearFlightSegment(World &world, Vec3 from, Vec3 to);
BlockHitResult clipBlockOutline(World &world, Vec3 from, Vec3 to);
} // namespace tuff
