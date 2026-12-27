#pragma once

#include <cmath>
#include <limits>

namespace tuff::pathfinding {
// Java narrowing after Mth.floor or PathFinder's float multiplier. Raw
// attribute values need not have passed through the effective-value clamp.
inline int narrowNodeBudget(double value) noexcept {
  if (std::isnan(value))
    return 0;
  if (value >= std::numeric_limits<int>::max())
    return std::numeric_limits<int>::max();
  if (value <= std::numeric_limits<int>::min())
    return std::numeric_limits<int>::min();
  return static_cast<int>(value);
}
} // namespace tuff::pathfinding
