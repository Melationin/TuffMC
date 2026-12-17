#include "world/block/redstone/world_traits.hpp"
#include "tuff/simulation/redstone/torch_core.hpp"

namespace tuff {

bool redstoneTorchCanSurvive(World &world, Pos pos) {
  return redstone_sim::redstoneTorchCanSurviveT(world, pos);
}

bool redstoneWallTorchCanSurvive(World &world, Pos pos, Direction facing) {
  return redstone_sim::redstoneWallTorchCanSurviveT(world, pos, facing);
}

void redstoneTorchOnPlace(World &world, Pos pos, const BlockState &state,
                          const BlockState &oldState, bool movedByPiston) {
  redstone_sim::redstoneTorchOnPlaceT(world, pos, state, oldState,
                                      movedByPiston);
}

void redstoneTorchAffectRemoval(World &world, Pos pos, const BlockState &state,
                                bool movedByPiston) {
  redstone_sim::redstoneTorchAffectRemovalT(world, pos, state, movedByPiston);
}

void redstoneTorchNeighborChanged(World &world, Pos pos,
                                  const BlockState &state,
                                  const BlockRef &source, bool movedByPiston) {
  redstone_sim::redstoneTorchNeighborChangedT(world, pos, state, source,
                                              movedByPiston);
}

BlockState redstoneTorchUpdateShape(World &world, Pos pos,
                                    const BlockState &state,
                                    Direction direction, Pos neighborPos,
                                    const BlockState &neighbor) {
  return redstone_sim::redstoneTorchUpdateShapeT(world, pos, state, direction,
                                                 neighborPos, neighbor);
}

BlockState redstoneWallTorchUpdateShape(World &world, Pos pos,
                                        const BlockState &state,
                                        Direction direction, Pos neighborPos,
                                        const BlockState &neighbor) {
  return redstone_sim::redstoneWallTorchUpdateShapeT(
      world, pos, state, direction, neighborPos, neighbor);
}

void redstoneTorchTick(World &world, Pos pos, const BlockState &state,
                       Random &) {
  redstone_sim::redstoneTorchTickT(world, pos, state);
}

} // namespace tuff
