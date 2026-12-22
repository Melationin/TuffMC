#include "tuff/simulation/blocks/rail_callbacks.hpp"
#include "world/block/blocks/block_families_internal.hpp"
#include "tuff/world/entity/vehicle/minecart.hpp"
#include "tuff/world/block/rail.hpp"
#include "tuff/core/shapes.hpp"
#include "tuff/world/block/redstone.hpp"
#include "tuff/world/entity/entity_base.hpp"

namespace tuff {

template <> struct rail_core::RailWorldTraits<World> {
  static bool isSignalSource(const World &w, const BlockState &state) {
    return isRedstoneSignalSource(w, state);
  }
  static bool faceSturdyRigidUp(World &w, Pos pos, const BlockState &state) {
    return faceSturdy(w, pos, state, Direction::Up, SupportType::Rigid);
  }
  static void dropBlockLoot(World &w, Pos pos, const BlockState &state) {
    w.dropBlockLoot(pos, state);
  }
  static void updateNeighbourForOutputSignal(World &w, Pos pos,
                                             const Block &block) {
    w.updateNeighbourForOutputSignal(pos, block);
  }
  static bool isMinecart(const Entity *entity) {
    return dynamic_cast<const Minecart *>(entity) != nullptr;
  }
};

void detail::bindRailBehaviours(BlockBehaviours &b) {
  rail_core::bindRailUpdates(b);
}

bool railCanSurvive(World &world, Pos pos, const BlockState &state) {
  return rail_core::railCanSurviveT(world, pos, state);
}

void railOnPlace(World &world, Pos pos, const BlockState &state,
                 const BlockState &oldState, bool movedByPiston) {
  rail_core::railOnPlaceT(world, pos, state, oldState, movedByPiston);
}

void railNeighborChanged(World &world, Pos pos, const BlockState &state,
                         const BlockRef &sourceBlock, bool movedByPiston) {
  rail_core::railNeighborChangedT(world, pos, state, sourceBlock,
                                  movedByPiston);
}

void railAffectNeighborsAfterRemoval(World &world, Pos pos,
                                     const BlockState &state,
                                     bool movedByPiston) {
  rail_core::railAffectNeighborsAfterRemovalT(world, pos, state, movedByPiston);
}

void railScheduledTick(World &world, Pos pos, const BlockState &state,
                       Random &) {
  rail_core::railScheduledTickT(world, pos, state);
}

BlockState railPlacementState(World &world, Pos pos,
                              Direction horizontalFacing) {
  auto state = defaultState("rail");
  bool eastWest = horizontalFacing == Direction::East ||
                  horizontalFacing == Direction::West;
  state = state.with(PropertyKind::Shape,
                     static_cast<std::uint8_t>(eastWest ? RailShape::EastWest
                                                        : RailShape::NorthSouth));
  (void)world;
  (void)pos;
  return state;
}

void railEntityInside(World &world, Pos pos, const BlockState &state,
                      Entity &entity) {
  rail_core::railEntityInsideT(world, pos, state, entity);
}

} // namespace tuff
