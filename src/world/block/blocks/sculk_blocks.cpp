#include "world/block/blocks/block_families_internal.hpp"
#include "tuff/world/block/entity/sculk_entities.hpp"
#include "tuff/world/block/property.hpp"
#include "tuff/world/fluid/fluid.hpp"
#include "tuff/world/item/item.hpp"

namespace tuff::detail {
namespace {

bool sculkSensorIsActive(const BlockState &state) noexcept {
  return state.getView("sculk_sensor_phase", "inactive") == "active";
}

bool sculkSensorIsCooldown(const BlockState &state) noexcept {
  return state.getView("sculk_sensor_phase", "inactive") == "cooldown";
}

int sculkSensorPowerOf(const BlockState &state) noexcept {
  return static_cast<int>(propertyValue(state, PropertyKind::Power));
}

void updateSculkSensorNeighbors(World &world, Pos pos, const BlockState &state) {
  world.updateNeighborsAt(pos, state.block());
  world.updateNeighborsAt(pos.relative(Direction::Down), state.block());
}

void sculkSensorDeactivate(World &world, Pos pos, const BlockState &state) {
  world.setBlock(pos,
                 state.with("sculk_sensor_phase", "cooldown").with("power", "0"),
                 3);
  world.scheduleTick(pos, state.block(), 10);
  updateSculkSensorNeighbors(world, pos, state);
}

void sculkSensorOnPlace(World &world, Pos pos, const BlockState &state,
                        const BlockState &oldState, bool) {
  if (!state.is(oldState.block()) && sculkSensorPowerOf(state) > 0 &&
      !world.hasScheduledTick(pos, state.block())) {
    world.setBlock(pos, state.with("power", "0"), 18);
  }
}

float sculkSensorClickStopPitch(Pos pos, std::int64_t gameTime) noexcept {
  std::uint64_t x = static_cast<std::uint64_t>(static_cast<std::uint32_t>(pos.x)) |
                    (static_cast<std::uint64_t>(static_cast<std::uint32_t>(pos.y)) << 21) |
                    (static_cast<std::uint64_t>(static_cast<std::uint32_t>(pos.z)) << 42);
  x ^= static_cast<std::uint64_t>(gameTime) * 0x9E3779B97F4A7C15ULL;
  x = (x ^ (x >> 30)) * 0xBF58476D1CE4E5B9ULL;
  x = (x ^ (x >> 27)) * 0x94D049BB133111EBULL;
  x ^= (x >> 31);
  const float unit =
      static_cast<float>((x >> 40) & 0xFFFFFFu) / static_cast<float>(1u << 24);
  return 0.8f + unit * 0.2f;
}

void sculkSensorTick(World &world, Pos pos, const BlockState &state, Random &) {
  if (sculkSensorIsActive(state)) {
    sculkSensorDeactivate(world, pos, state);
  } else if (sculkSensorIsCooldown(state)) {
    world.setBlock(pos, state.with("sculk_sensor_phase", "inactive"), 3);
    if (state.getView("waterlogged", "false") != "true") {
      world.playSound("minecraft:block.sculk_sensor.clicking_stop",
                      SoundSource::Blocks, pos, 1.0f,
                      sculkSensorClickStopPitch(pos, world.gameTime()));
    }
  }
}

void sculkSensorAffectNeighborsAfterRemoval(World &world, Pos pos,
                                            const BlockState &state, bool) {
  if (sculkSensorIsActive(state))
    updateSculkSensorNeighbors(world, pos, state);
}

void sculkShriekerTick(World &world, Pos pos, const BlockState &state,
                       Random &) {
  if (state.getView("shrieking", "false") == "true") {
    world.setBlock(pos, state.with("shrieking", "false"), 3);
    if (auto be = world.getBlockEntity<SculkShriekerBlockEntity>(pos))
      be->tryRespond(world);
  }
}

void sculkCatalystTick(World &world, Pos pos, const BlockState &state,
                       Random &) {
  if (state.getView("bloom", "false") == "true")
    world.setBlock(pos, state.with("bloom", "false"), 3);
}

std::string_view veinFaceProp(Direction dir) noexcept {
  switch (dir) {
  case Direction::Down:
    return "down";
  case Direction::Up:
    return "up";
  case Direction::North:
    return "north";
  case Direction::South:
    return "south";
  case Direction::West:
    return "west";
  case Direction::East:
    return "east";
  }
  return "down";
}

bool sculkVeinHasAnyFace(const BlockState &state) noexcept {
  for (Direction dir : kAllDirections) {
    if (sculkVeinHasFace(state, dir))
      return true;
  }
  return false;
}

bool sculkVeinHasAnyVacantFace(const BlockState &state) noexcept {
  for (Direction dir : kAllDirections) {
    if (!sculkVeinHasFace(state, dir))
      return true;
  }
  return false;
}

bool sculkVeinCanSurvive(World &world, Pos pos, const BlockState &state) {
  bool hasFace = false;
  for (Direction dir : kAllDirections) {
    if (sculkVeinHasFace(state, dir)) {
      if (!sculkVeinCanAttachTo(world, pos, dir))
        return false;
      hasFace = true;
    }
  }
  return hasFace;
}

BlockState sculkVeinUpdateShape(World &world, Pos pos, const BlockState &state,
                                Direction dirToNeighbour, Pos,
                                const BlockState &) {
  if (waterloggedOf(state))
    world.scheduleFluidTick(pos, FluidRef(Fluids::water()),
                            Fluids::water().tickDelay());
  if (!sculkVeinHasAnyFace(state))
    return Blocks::AIR.defaultState();
  if (sculkVeinHasFace(state, dirToNeighbour) &&
      !sculkVeinCanAttachTo(world, pos, dirToNeighbour)) {
    const BlockState removed = state.with(veinFaceProp(dirToNeighbour), "false");
    return sculkVeinHasAnyFace(removed) ? removed : Blocks::AIR.defaultState();
  }
  return state;
}

bool sculkVeinCanBeReplaced(const BlockState &state,
                            const BlockPlaceContext &ctx) {
  if (!ctx.heldItem || ctx.heldItem->id() != "minecraft:sculk_vein")
    return true;
  return sculkVeinHasAnyVacantFace(state);
}

std::optional<BlockState>
sculkVeinGetStateForPlacement(World &world, const Block &,
                              const BlockPlaceContext &ctx) {
  const BlockState oldState = world.getBlock(ctx.targetPos);
  // Matches MultifaceBlock.getStateForPlacement (MultifaceBlock.java:184-192)
  // + BlockPlaceContext.getNearestLookingDirections (BlockPlaceContext.java:69-88).
  for (Direction dir : orderedPlacementDirections(ctx)) {
    if (oldState.is(Blocks::SCULK_VEIN) && sculkVeinHasFace(oldState, dir))
      continue;
    if (!sculkVeinCanAttachTo(world, ctx.targetPos, dir))
      continue;
    BlockState base = oldState.is(Blocks::SCULK_VEIN)
                          ? oldState
                          : applyStandardWaterlogging(
                                world, ctx.targetPos,
                                Blocks::SCULK_VEIN.defaultState());
    return base.with(veinFaceProp(dir), "true");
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

int calibratedSculkSensorSignal(const World &, Pos, const BlockState &state,
                                Direction dir) {
  return dir != directionOf(state) ? sculkSensorPowerOf(state) : 0;
}

int calibratedSculkSensorDirectSignal(const World &world, Pos pos,
                                      const BlockState &state, Direction dir) {
  return dir == Direction::Up
             ? calibratedSculkSensorSignal(world, pos, state, dir)
             : 0;
}

int sculkSensorAnalogOutputLookup(World &world, Pos pos,
                                  const BlockState &state, Direction) {
  if (!sculkSensorIsActive(state))
    return 0;
  const auto be = world.getBlockEntity<SculkSensorBlockEntity>(pos);
  return be ? be->lastVibrationFrequency : 0;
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
    s.isSignalSource = [](const World &, const BlockState &) { return true; };
    s.getSignal = [](const World &, Pos, const BlockState &st, Direction) {
      return sculkSensorPowerOf(st);
    };
    s.getDirectSignal = [](const World &, Pos, const BlockState &st,
                           Direction d) {
      return d == Direction::Up ? sculkSensorPowerOf(st) : 0;
    };
    s.getAnalogOutputSignal = &sculkSensorAnalogOutputLookup;
  } else if (&block == &Blocks::CALIBRATED_SCULK_SENSOR) {
    s.isSignalSource = [](const World &, const BlockState &) { return true; };
    s.getSignal = &calibratedSculkSensorSignal;
    s.getDirectSignal = &calibratedSculkSensorDirectSignal;
    s.getAnalogOutputSignal = &sculkSensorAnalogOutputLookup;
  }
}

} // namespace tuff::detail
