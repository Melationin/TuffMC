#pragma once
#include "tuff/world/level/engine_types.hpp"
#include "tuff/world/levelgen/value_providers.hpp"
#include <cmath>

namespace tuff::raid_detail {
// Two independent draws even at radius zero. The final two seconds
// can have a negative radius, where floor and truncation differ.
inline Pos candidate(Pos center, float angle, float howFar, Random &random) {
  const int scale = static_cast<int>(std::floor(howFar));
  const int x = static_cast<int>(std::floor(
      worldgen::worldgen_math::minecraftCos(angle) * 32.0f * howFar));
  const int z = static_cast<int>(std::floor(
      worldgen::worldgen_math::minecraftSin(angle) * 32.0f * howFar));
  return {center.x + x + random.nextInt(3) * scale, center.y,
          center.z + z + random.nextInt(3) * scale};
}
} // namespace tuff::raid_detail
