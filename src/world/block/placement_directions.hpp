#pragma once
#include "tuff/world/block/block.hpp"

namespace tuff {
// Direction.orderedByNearest uses view yaw, unlike horizontal placement or signs.
std::array<Direction, 6> placementDirections(const BlockPlaceContext &ctx);
}
