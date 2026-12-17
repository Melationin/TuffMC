#include "world/block/redstone/world_traits.hpp"
#include "tuff/simulation/redstone/controls_core.hpp"

namespace tuff {

bool leverCanAttach(World &world, Pos pos, const BlockState &state) {
  return redstone_sim::leverCanAttachT(world, pos, state);
}

bool leverUse(World &world, Pos pos, const BlockState &state, Entity *source) {
  return redstone_sim::leverUseT(world, pos, state, source);
}

bool buttonUse(World &world, Pos pos, const BlockState &state, Entity *source) {
  return redstone_sim::buttonUseT(world, pos, state, source);
}

bool pressurePlateCanSurvive(World &world, Pos pos) {
  return redstone_sim::pressurePlateCanSurviveT(world, pos);
}

void targetHit(World &world, Pos pos, const BlockState &state, int power,
               int duration) {
  redstone_sim::targetHitT(world, pos, state, power, duration);
}

void leverAffectRemoval(World &world, Pos pos, const BlockState &state,
                        bool movedByPiston) {
  redstone_sim::leverAffectRemovalT(world, pos, state, movedByPiston);
}

BlockState leverUpdateShape(World &world, Pos pos, const BlockState &state,
                            Direction direction, Pos neighborPos,
                            const BlockState &neighbor) {
  return redstone_sim::leverUpdateShapeT(world, pos, state, direction,
                                         neighborPos, neighbor);
}

void buttonAffectRemoval(World &world, Pos pos, const BlockState &state,
                         bool movedByPiston) {
  redstone_sim::buttonAffectRemovalT(world, pos, state, movedByPiston);
}

BlockState buttonUpdateShape(World &world, Pos pos, const BlockState &state,
                             Direction direction, Pos neighborPos,
                             const BlockState &neighbor) {
  return redstone_sim::buttonUpdateShapeT(world, pos, state, direction,
                                          neighborPos, neighbor);
}

void buttonTick(World &world, Pos pos, const BlockState &state, Random &) {
  redstone_sim::buttonTickT(world, pos, state);
}

void buttonEntityInside(World &world, Pos pos, const BlockState &state,
                        Entity &entity) {
  redstone_sim::buttonEntityInsideT(world, pos, state, entity);
}

void targetOnPlace(World &world, Pos pos, const BlockState &state,
                   const BlockState &oldState, bool movedByPiston) {
  redstone_sim::targetOnPlaceT(world, pos, state, oldState, movedByPiston);
}

void targetTick(World &world, Pos pos, const BlockState &state, Random &) {
  redstone_sim::targetTickT(world, pos, state);
}

void pressurePlateAffectRemoval(World &world, Pos pos, const BlockState &state,
                                bool movedByPiston) {
  redstone_sim::pressurePlateAffectRemovalT(world, pos, state, movedByPiston);
}

BlockState pressurePlateUpdateShape(World &world, Pos pos,
                                    const BlockState &state,
                                    Direction direction, Pos neighborPos,
                                    const BlockState &neighbor) {
  return redstone_sim::pressurePlateUpdateShapeT(world, pos, state, direction,
                                                 neighborPos, neighbor);
}

void pressurePlateTick(World &world, Pos pos, const BlockState &state,
                       Random &) {
  redstone_sim::pressurePlateTickT(world, pos, state);
}

void pressurePlateEntityInside(World &world, Pos pos, const BlockState &state,
                               Entity &entity) {
  redstone_sim::pressurePlateEntityInsideT(world, pos, state, entity);
}

BlockState tripWirePlacementState(const World &world, Pos pos) {
  return redstone_sim::tripWirePlacementStateT(world, pos);
}

void tripWireOnPlace(World &world, Pos pos, const BlockState &state,
                     const BlockState &oldState, bool movedByPiston) {
  redstone_sim::tripWireOnPlaceT(world, pos, state, oldState, movedByPiston);
}

void tripWireAffectRemoval(World &world, Pos pos, const BlockState &state,
                           bool movedByPiston) {
  redstone_sim::tripWireAffectRemovalT(world, pos, state, movedByPiston);
}

BlockState tripWireUpdateShape(World &world, Pos pos, const BlockState &state,
                               Direction direction, Pos neighborPos,
                               const BlockState &neighbor) {
  return redstone_sim::tripWireUpdateShapeT(world, pos, state, direction,
                                            neighborPos, neighbor);
}

void tripWireEntityInside(World &world, Pos pos, const BlockState &state,
                          Entity &entity) {
  redstone_sim::tripWireEntityInsideT(world, pos, state, entity);
}

void tripWireTick(World &world, Pos pos, const BlockState &state, Random &) {
  redstone_sim::tripWireTickT(world, pos, state);
}

void redstoneOreStepOn(World &world, Pos pos, const BlockState &state,
                       Entity &entity) {
  redstone_sim::redstoneOreStepOnT(world, pos, state, entity);
}

void redstoneOreTick(World &world, Pos pos, const BlockState &state,
                     Random &) {
  redstone_sim::redstoneOreTickT(world, pos, state);
}

} // namespace tuff
