#include "world/block/redstone/world_traits.hpp"
#include "tuff/simulation/redstone/wire_core.hpp"

namespace tuff {

BlockState redstoneWireConnectionState(const World &world, Pos pos,
                                       const BlockState &state) {
  return redstone_sim::redstoneWireConnectionStateT(world, pos, state);
}

BlockState redstoneWirePlacementState(const World &world, Pos pos) {
  return redstone_sim::redstoneWirePlacementStateT(world, pos);
}

bool redstoneWireCanSurvive(World &world, Pos pos) {
  return redstone_sim::redstoneWireCanSurviveT(world, pos);
}

bool redstoneWireUse(World &world, Pos pos, const BlockState &state) {
  return redstone_sim::redstoneWireUseT(world, pos, state);
}

void redstoneUpdateIndirectNeighbourShapes(World &world, Pos pos,
                                           const BlockState &state, int flags,
                                           int limit) {
  redstone_sim::redstoneUpdateIndirectNeighbourShapesT(world, pos, state, flags,
                                                       limit);
}

void redstoneWireOnPlace(World &world, Pos pos, const BlockState &state,
                         const BlockState &oldState, bool movedByPiston) {
  redstone_sim::redstoneWireOnPlaceT(world, pos, state, oldState,
                                     movedByPiston);
}

void redstoneWireAffectRemoval(World &world, Pos pos, const BlockState &state,
                               bool movedByPiston) {
  redstone_sim::redstoneWireAffectRemovalT(world, pos, state, movedByPiston);
}

void redstoneWireNeighborChanged(World &world, Pos pos, const BlockState &state,
                                 const BlockRef &source, bool movedByPiston) {
  redstone_sim::redstoneWireNeighborChangedT(world, pos, state, source,
                                             movedByPiston);
}

BlockState redstoneWireUpdateShape(World &world, Pos pos,
                                   const BlockState &state, Direction direction,
                                   Pos neighborPos,
                                   const BlockState &neighbor) {
  return redstone_sim::redstoneWireUpdateShapeT(world, pos, state, direction,
                                                neighborPos, neighbor);
}

} // namespace tuff
