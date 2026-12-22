#pragma once

#include "tuff/core/pos.hpp"
#include "tuff/world/block/block.hpp"

namespace tuff::redstone_sim {

// Select the formula at registration time. A zero output (empty cauldron)
// must still have a non-null callback for comparator discovery.
template <class W>
bool bindStateOutput(const Block &block, BlockSignalCallbacks<W> &signals) {
  auto &output = signals.getAnalogOutputSignal;
  if (&block == &Blocks::COMPOSTER) {
    output = [](W &, Pos, const BlockState &s, Direction) {
      return static_cast<int>(propertyValue(s, PropertyKind::Level, 0));
    };
  } else if (&block == &Blocks::WATER_CAULDRON ||
             &block == &Blocks::POWDER_SNOW_CAULDRON) {
    output = [](W &, Pos, const BlockState &s, Direction) {
      return static_cast<int>(propertyValue(s, PropertyKind::Level, 1));
    };
  } else if (&block == &Blocks::CAULDRON) {
    output = [](W &, Pos, const BlockState &, Direction) { return 0; };
  } else if (&block == &Blocks::LAVA_CAULDRON) {
    output = [](W &, Pos, const BlockState &, Direction) { return 3; };
  } else if (&block == &Blocks::CAKE) {
    output = [](W &, Pos, const BlockState &s, Direction) {
      return (7 - static_cast<int>(propertyValue(s, PropertyKind::Bites))) * 2;
    };
  } else if (&block == &Blocks::RESPAWN_ANCHOR) {
    output = [](W &, Pos, const BlockState &s, Direction) {
      const int charges = propertyValue(s, PropertyKind::Charges);
      return charges == 0 ? 0 : charges * 4 - 1;
    };
  } else if (&block == &Blocks::BEEHIVE || &block == &Blocks::BEE_NEST) {
    output = [](W &, Pos, const BlockState &s, Direction) {
      return static_cast<int>(propertyValue(s, PropertyKind::HoneyLevel));
    };
  } else if (&block == &Blocks::END_PORTAL_FRAME) {
    output = [](W &, Pos, const BlockState &s, Direction) {
      return propertyValue(s, PropertyKind::Eye) != 0 ? 15 : 0;
    };
  } else if (block.isCopperBulb()) {
    output = [](W &, Pos, const BlockState &s, Direction) { return litOf(s) ? 15 : 0; };
  } else if (block.isCandleCake()) {
    output = [](W &, Pos, const BlockState &, Direction) { return 14; };
  } else {
    return false;
  }
  return true;
}

} // namespace tuff::redstone_sim
