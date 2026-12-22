#pragma once

#include "tuff/simulation/blocks/aquatic_core.hpp"

namespace tuff::aquatic_sim {

// Use one binding for both callback layouts. An optional random argument is
// accepted by the full registry but unused by scheduled liquid block ticks.
template <class Level, class... TickArgs>
bool bindLiquidCallbacks(const Block &block,
                         BlockUpdateCallbacks<Level, TickArgs...> &entry) {
  if (&block == &Blocks::WATER) {
    entry.onPlace = &waterOnPlaceWithBubbleT<Level>;
    entry.neighborChanged = &waterNeighborChangedWithBubbleT<Level>;
    entry.updateShape = &waterUpdateShapeWithBubbleT<Level>;
    entry.tick = [](Level &level, Pos p, const BlockState &state, TickArgs...) {
      waterTickWithBubbleT(level, p, state);
    };
  } else if (&block == &Blocks::BUBBLE_COLUMN) {
    entry.updateShape = &bubbleColumnUpdateShapeT<Level>;
    entry.tick = [](Level &level, Pos p, const BlockState &state, TickArgs...) {
      bubbleColumnTickT(level, p, state);
    };
  } else if (block.isLiquid()) {
    entry.onPlace = &liquidOnPlaceHookT<Level>;
    entry.neighborChanged = &liquidNeighborChangedHookT<Level>;
    entry.updateShape = &liquidUpdateShapeHookT<Level>;
  } else {
    return false;
  }
  return true;
}

} // namespace tuff::aquatic_sim
