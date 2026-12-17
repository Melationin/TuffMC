#include "world/block/redstone/world_traits.hpp"
#include "tuff/simulation/redstone/consumers_core.hpp"

namespace tuff {

void doorNeighborChanged(World &world, Pos pos, const BlockState &state,
                         const BlockRef &source, bool movedByPiston) {
  redstone_sim::doorNeighborChangedT(world, pos, state, source, movedByPiston);
}

BlockState doorUpdateShape(World &world, Pos pos, const BlockState &state,
                           Direction direction, Pos neighborPos,
                           const BlockState &neighbor) {
  return redstone_sim::doorUpdateShapeT(world, pos, state, direction,
                                        neighborPos, neighbor);
}

void trapdoorNeighborChanged(World &world, Pos pos, const BlockState &state,
                             const BlockRef &source, bool movedByPiston) {
  redstone_sim::trapdoorNeighborChangedT(world, pos, state, source,
                                         movedByPiston);
}

void copperBulbOnPlace(World &world, Pos pos, const BlockState &state,
                       const BlockState &oldState, bool movedByPiston) {
  redstone_sim::copperBulbOnPlaceT(world, pos, state, oldState, movedByPiston);
}

void copperBulbNeighborChanged(World &world, Pos pos, const BlockState &state,
                               const BlockRef &source, bool movedByPiston) {
  redstone_sim::copperBulbNeighborChangedT(world, pos, state, source,
                                           movedByPiston);
}

} // namespace tuff
