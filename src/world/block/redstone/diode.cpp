#ifdef TUFF_PLUGIN_LOADER
#include <cmath>
#include "mods/plugin_loader/bridge/physics.hpp"
#endif
#include "world/block/redstone/world_traits.hpp"
#include "tuff/simulation/redstone/diode_core.hpp"

namespace tuff {

void redstone_sim::RedstoneWorldTraits<World>::refreshComparator(
    World &w, Pos p, const BlockState &state, int oldValue, int proposed) {
#ifdef TUFF_PLUGIN_LOADER
  // Comparator output lives in the block entity. Its powered bit must commit
  // with the output, even if the listener rejects ordinary block writes.
  plugin::PhysicsCommit commit(w);
  plugin::Action a(w, nullptr, TP_REDSTONE);
  if (a && oldValue != proposed) {
    a.pos = p;
    a.text = state.name();
    a.flags = oldValue;
    a.value = proposed;
    a.minValue = 0;
    a.maxValue = 15;
    a.mutableFields = TP_EDIT_VALUE;
    if (!a.allow())
      return;
    if (!(a.value >= 0 && a.value <= 15) || a.value != std::trunc(a.value) ||
        a.value == oldValue || w.getBlock(p) != state ||
        w.comparatorOutput(p) != oldValue) {
      a.finish(false);
      return;
    }
    const auto output = static_cast<int>(a.value);
    diode_detail::commitComparator(w, p, state, oldValue, output, output != proposed);
    a.finish(w.getBlock(p).is(Blocks::COMPARATOR) && w.comparatorOutput(p) == output);
    return;
  }
#endif
  diode_detail::commitComparator(w, p, state, oldValue, proposed, false);
}

bool diodeCanSurvive(World &world, Pos pos) {
  return redstone_sim::diodeCanSurviveT(world, pos);
}

BlockState repeaterPlacementState(const World &world, Pos pos,
                                  Direction playerHorizontal) {
  return redstone_sim::repeaterPlacementStateT(world, pos, playerHorizontal);
}

BlockState comparatorPlacementState(Direction playerHorizontal) {
  return redstone_sim::comparatorPlacementStateT(playerHorizontal);
}

void diodeSetPlacedBy(World &world, Pos pos, const BlockState &state) {
  redstone_sim::diodeSetPlacedByT(world, pos, state);
}

bool repeaterUse(World &world, Pos pos, const BlockState &state) {
  return redstone_sim::repeaterUseT(world, pos, state);
}

bool comparatorUse(World &world, Pos pos, const BlockState &state) {
  return redstone_sim::comparatorUseT(world, pos, state);
}

void repeaterOnPlace(World &world, Pos pos, const BlockState &state,
                     const BlockState &oldState, bool movedByPiston) {
  redstone_sim::repeaterOnPlaceT(world, pos, state, oldState, movedByPiston);
}

void repeaterAffectRemoval(World &world, Pos pos, const BlockState &state,
                           bool movedByPiston) {
  redstone_sim::repeaterAffectRemovalT(world, pos, state, movedByPiston);
}

void repeaterNeighborChanged(World &world, Pos pos, const BlockState &state,
                             const BlockRef &source, bool movedByPiston) {
  redstone_sim::repeaterNeighborChangedT(world, pos, state, source,
                                         movedByPiston);
}

BlockState repeaterUpdateShape(World &world, Pos pos, const BlockState &state,
                               Direction direction, Pos neighborPos,
                               const BlockState &neighbor) {
  return redstone_sim::repeaterUpdateShapeT(world, pos, state, direction,
                                            neighborPos, neighbor);
}

void repeaterTick(World &world, Pos pos, const BlockState &state, Random &) {
  redstone_sim::repeaterTickT(world, pos, state);
}

void comparatorOnPlace(World &world, Pos pos, const BlockState &state,
                       const BlockState &oldState, bool movedByPiston) {
  redstone_sim::comparatorOnPlaceT(world, pos, state, oldState, movedByPiston);
}

void comparatorAffectRemoval(World &world, Pos pos, const BlockState &state,
                             bool movedByPiston) {
  redstone_sim::comparatorAffectRemovalT(world, pos, state, movedByPiston);
}

void comparatorNeighborChanged(World &world, Pos pos, const BlockState &state,
                               const BlockRef &source, bool movedByPiston) {
  redstone_sim::comparatorNeighborChangedT(world, pos, state, source,
                                           movedByPiston);
}

BlockState comparatorUpdateShape(World &world, Pos pos, const BlockState &state,
                                 Direction direction, Pos neighborPos,
                                 const BlockState &neighborState) {
  return redstone_sim::comparatorUpdateShapeT(world, pos, state, direction,
                                              neighborPos, neighborState);
}

void comparatorTick(World &world, Pos pos, const BlockState &state,
                    Random &) {
  redstone_sim::comparatorTickT(world, pos, state);
}

} // namespace tuff
