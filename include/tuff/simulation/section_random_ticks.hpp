#pragma once

#include "tuff/core/pos.hpp"

#include <cstdint>

namespace tuff::sim {

inline int nextRandomBlockIndex(std::uint32_t &state) noexcept {
  // Level.getBlockRandomPos LCG packed directly into YZX cell index [0..4095].
  state = state * 3u + 1013904223u;
  const std::uint32_t r = state >> 2;
  return static_cast<int>((r & 15u) | ((r >> 8) & 0xf00u) |
                          ((r >> 4) & 0xf0u));
}

// Caller-owned position stream, independent of block behaviour RNG. Bounded
// hosts have no chunk tickets: sample each intersecting section exactly once
// per pass. A clipped probe consumes a draw without biasing the remaining cells.
struct SectionRandomTicks {
  int speed = 3;
  std::uint32_t state = 0;

  template <class Grid, class Handler>
  void sample(Grid &grid, Handler &handler) {
    const int probes = speed;
    if (probes <= 0)
      return;
    const int lastX = grid.originX() + static_cast<int>(grid.sizeX()) - 1;
    const int lastZ = grid.originZ() + static_cast<int>(grid.sizeZ()) - 1;
    for (int x = grid.originX() >> 4; x <= (lastX >> 4); ++x) {
      for (int z = grid.originZ() >> 4; z <= (lastZ >> 4); ++z) {
        for (int y = grid.minY() >> 4; y <= ((grid.maxY() - 1) >> 4); ++y) {
          for (int i = 0; i < probes; ++i) {
            const int index = nextRandomBlockIndex(state);
            const Pos pos{x * 16 + (index & 15), y * 16 + (index >> 8),
                          z * 16 + ((index >> 4) & 15)};
            if (!grid.inBounds(pos))
              continue;
            const auto block = grid.getBlock(pos);
            if (!block.isAir())
              handler(grid, pos, block);
          }
        }
      }
    }
  }
};

} // namespace tuff::sim
