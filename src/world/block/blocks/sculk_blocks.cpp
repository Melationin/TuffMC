#include "world/block/blocks/block_families_internal.hpp"
#include "world/block/blocks/mechanism_world_traits.hpp"
#include "tuff/simulation/blocks/sculk_core.hpp"
#include "tuff/world/block/entity/sculk_entities.hpp"
#include "tuff/world/block/property.hpp"
#include "tuff/world/fluid/fluid.hpp"
#include "tuff/world/item/item.hpp"

namespace tuff::detail {
namespace {

void sculkSensorOnPlace(World &world, Pos pos, const BlockState &state,
                        const BlockState &oldState, bool movedByPiston) {
  sculk_sim::sculkSensorOnPlaceT(world, pos, state, oldState, movedByPiston);
}

void sculkSensorTick(World &world, Pos pos, const BlockState &state, Random &) {
  sculk_sim::sculkSensorTickT(world, pos, state);
}

void sculkSensorAffectNeighborsAfterRemoval(World &world, Pos pos,
                                            const BlockState &state,
                                            bool movedByPiston) {
  sculk_sim::sculkSensorAffectRemovalT(world, pos, state, movedByPiston);
}

void sculkShriekerTick(World &world, Pos pos, const BlockState &state,
                       Random &) {
  sculk_sim::sculkShriekerTickT(world, pos, state);
}

void sculkCatalystTick(World &world, Pos pos, const BlockState &state,
                       Random &) {
  sculk_sim::sculkCatalystTickT(world, pos, state);
}

bool sculkVeinCanSurvive(World &world, Pos pos, const BlockState &state) {
  return sculk_sim::sculkVeinCanSurviveT(world, pos, state);
}

BlockState sculkVeinUpdateShape(World &world, Pos pos, const BlockState &state,
                                Direction dirToNeighbour, Pos neighborPos,
                                const BlockState &neighbor) {
  return sculk_sim::sculkVeinUpdateShapeT(world, pos, state, dirToNeighbour,
                                           neighborPos, neighbor);
}

bool sculkVeinCanBeReplaced(const BlockState &state,
                            const BlockPlaceContext &ctx) {
  if (!ctx.heldItem || ctx.heldItem->id() != "minecraft:sculk_vein")
    return true;
  return sculk_sim::sculkVeinHasAnyVacantFace(state);
}

std::optional<BlockState>
sculkVeinGetStateForPlacement(World &world, const Block &,
                              const BlockPlaceContext &ctx) {
  const BlockState oldState = world.getBlock(ctx.targetPos);
  // Matches MultifaceBlock.getStateForPlacement (MultifaceBlock.java:184-192)
  // + BlockPlaceContext.getNearestLookingDirections (BlockPlaceContext.java:69-88).
  for (Direction dir : orderedPlacementDirections(ctx)) {
    if (oldState.is(Blocks::SCULK_VEIN) &&
        sculk_sim::sculkVeinHasFace(oldState, dir)) {
      continue;
    }
    if (!sculk_sim::sculkVeinCanAttachToT(world, ctx.targetPos, dir))
      continue;
    BlockState base = oldState.is(Blocks::SCULK_VEIN)
                          ? oldState
                          : applyStandardWaterlogging(
                                world, ctx.targetPos,
                                Blocks::SCULK_VEIN.defaultState());
    return base.with(sculk_sim::sculkVeinFaceProp(dir), "true");
  }
  return std::nullopt;
}

std::optional<BlockState>
calibratedSculkSensorGetStateForPlacement(World &world, const Block &block,
                                          const BlockPlaceContext &ctx) {
  return applyStandardWaterlogging(
      world, ctx.targetPos,
      block.defaultState().with("facing", directionName(ctx.horizontalFacing)));
}

int calibratedSculkSensorSignal(const World &world, Pos pos,
                                const BlockState &state, Direction dir) {
  return sculk_sim::calibratedSculkSensorGetSignalT(world, pos, state, dir);
}

int calibratedSculkSensorDirectSignal(const World &world, Pos pos,
                                      const BlockState &state, Direction dir) {
  return sculk_sim::calibratedSculkSensorGetDirectSignalT(world, pos, state,
                                                          dir);
}

int sculkSensorAnalogOutputLookup(World &world, Pos pos,
                                  const BlockState &state, Direction dir) {
  return sculk_sim::sculkSensorGetAnalogOutputSignalT(world, pos, state, dir);
}

} // namespace

void bindSculkBlockBehaviours(Block &block, BlockBehaviours &b) {
  if (&block == &Blocks::SCULK_SENSOR ||
      &block == &Blocks::CALIBRATED_SCULK_SENSOR) {
    b.onPlace = &sculkSensorOnPlace;
    b.tick = &sculkSensorTick;
    b.affectNeighborsAfterRemoval = &sculkSensorAffectNeighborsAfterRemoval;
  } else if (&block == &Blocks::SCULK_SHRIEKER) {
    b.tick = &sculkShriekerTick;
  } else if (&block == &Blocks::SCULK_CATALYST) {
    b.tick = &sculkCatalystTick;
  } else if (&block == &Blocks::SCULK_VEIN) {
    b.updateShape = &sculkVeinUpdateShape;
  }
}

void bindSculkEntityBehaviours(Block &block, BlockEntityBehaviours &e) {
  if (&block == &Blocks::SCULK_SENSOR ||
      &block == &Blocks::CALIBRATED_SCULK_SENSOR) {
    e.stepOn = &sculkSensorStepOn;
  } else if (&block == &Blocks::SCULK_SHRIEKER) {
    e.stepOn = &sculkShriekerStepOn;
  }
}

void bindSculkInteractionBehaviours(Block &block,
                                    BlockInteractionBehaviours &i) {
  if (&block == &Blocks::CALIBRATED_SCULK_SENSOR) {
    i.getStateForPlacement = &calibratedSculkSensorGetStateForPlacement;
  } else if (&block == &Blocks::SCULK_VEIN) {
    i.canSurvive = &sculkVeinCanSurvive;
    i.canBeReplaced = &sculkVeinCanBeReplaced;
    i.getStateForPlacement = &sculkVeinGetStateForPlacement;
  }
}

void bindSculkRedstoneBehaviours(Block &block, BlockSignalBehaviours &s) {
  if (&block == &Blocks::SCULK_SENSOR) {
    s.isSignalSource = &sculk_sim::sculkSensorIsSignalSourceT<World>;
    s.getSignal = &sculk_sim::sculkSensorGetSignalT<World>;
    s.getDirectSignal = &sculk_sim::sculkSensorGetDirectSignalT<World>;
    s.getAnalogOutputSignal = &sculkSensorAnalogOutputLookup;
  } else if (&block == &Blocks::CALIBRATED_SCULK_SENSOR) {
    s.isSignalSource = &sculk_sim::sculkSensorIsSignalSourceT<World>;
    s.getSignal = &calibratedSculkSensorSignal;
    s.getDirectSignal = &calibratedSculkSensorDirectSignal;
    s.getAnalogOutputSignal = &sculkSensorAnalogOutputLookup;
  }
}

} // namespace tuff::detail
