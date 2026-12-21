#pragma once

#include "tuff/simulation/block_event.hpp"
#include "tuff/world/fluid/fluid.hpp"

namespace tuff::sim {

// Re-read after the host observer has run. Queue entries contain identities,
// not snapshots. A source and a flowing variant must never dispatch each other.
template <class Level, class Tick>
bool dispatchBlockTick(Level &level, Pos pos, const Block *expected, Tick tick) {
  const auto state = level.getBlock(pos);
  if (state.blockOrNull() != expected || state.isAir())
    return false;
  tick(state);
  return true;
}

template <class Level, class Trace, class Tick>
bool dispatchFluidTick(Level &level, Pos pos, const Fluid *expected,
                       Trace trace, Tick tick) {
  if (!expected)
    return false;
  const auto state = level.getBlock(pos);
  const auto fluid = fluidStateOf(state);
  const bool match = fluid.is(*expected);
  trace(match);
  if (!match || expected->isEmpty() || fluid.isEmpty())
    return false;
  tick(state, fluid);
  return true;
}

template <class Level, class Trigger>
bool dispatchBlockEvent(Level &level, const BlockEvent &event, Trigger trigger) {
  const auto state = level.getBlock(event.pos);
  return state.blockOrNull() == event.block.block() && trigger(state);
}

} // namespace tuff::sim
