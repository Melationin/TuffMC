#pragma once

#include "tuff/core/pos.hpp"
#include "tuff/world/block/block.hpp"

namespace tuff::sim {

// Bind a callback record to its host for one call. Records can be embedded in
// the full registry or supplied by a sparse host. Resolution and unsupported
// block policy stay with the caller. No virtual calls or persistent handles.
template <class Entry, class Level> struct BlockDispatch {
  const Entry &entry;
  Level &level;

  void onPlace(Pos p, const BlockState &s, const BlockState &old, bool moved) const {
    if (entry.onPlace)
      entry.onPlace(level, p, s, old, moved);
  }
  void affectNeighborsAfterRemoval(Pos p, const BlockState &s, bool moved) const {
    if (entry.affectNeighborsAfterRemoval)
      entry.affectNeighborsAfterRemoval(level, p, s, moved);
  }
  void neighborChanged(Pos p, const BlockState &s, const BlockRef &source,
                       bool moved) const {
    if (entry.neighborChanged)
      entry.neighborChanged(level, p, s, source, moved);
  }
  BlockState updateShape(Pos p, const BlockState &s, Direction d, Pos neighbor,
                         const BlockState &captured) const {
    return entry.updateShape ? entry.updateShape(level, p, s, d, neighbor, captured)
                             : s;
  }
  void updateIndirectNeighbourShapes(Pos p, const BlockState &s, int flags,
                                     int limit) const {
    if (entry.updateIndirectNeighbourShapes)
      entry.updateIndirectNeighbourShapes(level, p, s, flags, limit);
  }
  template <class... Args>
  void tick(Pos p, const BlockState &s, Args &...args) const {
    if (entry.tick)
      entry.tick(level, p, s, args...);
  }
  bool triggerEvent(Pos p, const BlockState &s, int type, int data) const {
    return entry.triggerEvent && entry.triggerEvent(level, p, s, type, data);
  }
  bool isSignalSource(const BlockState &s) const {
    return entry.isSignalSource && entry.isSignalSource(level, s);
  }
  int getSignal(Pos p, const BlockState &s, Direction d) const {
    return entry.getSignal ? entry.getSignal(level, p, s, d) : 0;
  }
  int getDirectSignal(Pos p, const BlockState &s, Direction d) const {
    return entry.getDirectSignal ? entry.getDirectSignal(level, p, s, d) : 0;
  }
  int getAnalogOutputSignal(Pos p, const BlockState &s, Direction d) const {
    return entry.getAnalogOutputSignal ? entry.getAnalogOutputSignal(level, p, s, d)
                                       : 0;
  }
};

} // namespace tuff::sim
