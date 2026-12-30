#pragma once

#include <optional>
#include <tuff/world/block/block.hpp>

namespace tuff::servux {
std::optional<BlockState> applyPlacement(World &, const BlockPlaceContext &,
                                         BlockState, double);
} // namespace tuff::servux
