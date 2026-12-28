#pragma once

namespace tuff::carpet {
inline int pushLimit = 12;
inline int railPowerLimit = 9;
inline int quasiConnectivity = 1;
inline bool movableAmethyst = false;

// Carpet helpers/QuasiConnectivity.java. Hosts without build bounds decide
// for themselves whether a position can receive a signal.
template <class W, class Position>
inline bool hasQuasiSignal(W &world, Position pos) {
  for (int remaining = quasiConnectivity; remaining > 0; --remaining) {
    ++pos.y;
    if constexpr (requires { world.minY(); world.maxY(); }) {
      if (pos.y < world.minY() || pos.y >= world.maxY())
        break;
    }
    if (world.hasNeighborSignal(pos))
      return true;
  }
  return false;
}
} // namespace tuff::carpet
