#pragma once
// 独立告示牌 / 悬挂告示牌、铜傀儡雕像与避雷针模拟模板核心
//（零 World / Entity / Fluid / tuff_core 依赖）。
#include "tuff/simulation/blocks/common.hpp"

namespace tuff::building_sim {

inline bool isBlockSolidForSign(const BlockState &state) {
  return blocksMotion(state) || state.block().metadata().forceSolid;
}

template <class W>
inline void scheduleWaterloggedFluidTickT(W &world, Pos pos,
                                          const BlockState &state) {
  if (waterloggedOf(state)) {
    BuildingWorldTraits<W>::scheduleWaterTick(world, pos);
  }
}

// ---- StandingSignBlock & WallSignBlock ----
template <class W>
inline bool standingSignCanSurviveT(W &world, Pos pos, const BlockState &) {
  return isBlockSolidForSign(world.getBlock(pos.relative(Direction::Down)));
}

template <class W>
inline BlockState standingSignUpdateShapeT(W &world, Pos pos,
                                           const BlockState &state,
                                           Direction direction, Pos,
                                           const BlockState &) {
  scheduleWaterloggedFluidTickT(world, pos, state);
  return (direction == Direction::Down &&
          !standingSignCanSurviveT(world, pos, state))
             ? airState()
             : state;
}

template <class W>
inline bool wallSignCanSurviveT(W &world, Pos pos, const BlockState &state) {
  const Direction facing = dirOf(state, Direction::North);
  return isBlockSolidForSign(world.getBlock(pos.relative(opposite(facing))));
}

template <class W>
inline BlockState wallSignUpdateShapeT(W &world, Pos pos,
                                       const BlockState &state,
                                       Direction direction, Pos,
                                       const BlockState &) {
  scheduleWaterloggedFluidTickT(world, pos, state);
  return (opposite(direction) == dirOf(state, Direction::North) &&
          !wallSignCanSurviveT(world, pos, state))
             ? airState()
             : state;
}

// ---- CeilingHangingSignBlock & WallHangingSignBlock ----
template <class W>
inline bool ceilingHangingSignCanSurviveT(W &world, Pos pos,
                                          const BlockState &) {
  const Pos abovePos = pos.relative(Direction::Up);
  const BlockState aboveState = world.getBlock(abovePos);
  if (BuildingWorldTraits<W>::hasBlockTag(world, aboveState,
                                          "minecraft:all_hanging_signs")) {
    return true;
  }
  if (aboveState.block().isLeaves())
    return false;
  return BuildingWorldTraits<W>::faceSturdy(world, abovePos, aboveState,
                                            Direction::Down,
                                            SupportType::Center);
}

template <class W>
inline BlockState ceilingHangingSignUpdateShapeT(W &world, Pos pos,
                                                 const BlockState &state,
                                                 Direction direction, Pos,
                                                 const BlockState &) {
  scheduleWaterloggedFluidTickT(world, pos, state);
  return (direction == Direction::Up &&
          !ceilingHangingSignCanSurviveT(world, pos, state))
             ? airState()
             : state;
}

template <class W>
inline bool wallHangingSignCanAttachToT(W &world, Pos attachPos,
                                          Direction attachFace,
                                          Direction selfFacing) {
  const BlockState attachState = world.getBlock(attachPos);
  if (BuildingWorldTraits<W>::hasBlockTag(world, attachState,
                                          "minecraft:wall_hanging_signs")) {
    return axisOfDir(dirOf(attachState, Direction::North)) ==
           axisOfDir(selfFacing);
  }
  if (attachState.block().isLeaves())
    return false;
  return BuildingWorldTraits<W>::faceSturdy(world, attachPos, attachState,
                                            attachFace, SupportType::Full);
}

template <class W>
inline bool wallHangingSignCanPlaceT(W &world, Pos pos,
                                     const BlockState &state) {
  const Direction facing = dirOf(state, Direction::North);
  const Direction cw = clockwise(facing);
  const Direction ccw = counterClockwise(facing);
  return wallHangingSignCanAttachToT(world, pos.relative(cw), ccw, facing) ||
         wallHangingSignCanAttachToT(world, pos.relative(ccw), cw, facing);
}

template <class W>
inline BlockState wallHangingSignUpdateShapeT(W &world, Pos pos,
                                              const BlockState &state,
                                              Direction direction, Pos,
                                              const BlockState &) {
  scheduleWaterloggedFluidTickT(world, pos, state);
  const Direction cw = clockwise(dirOf(state, Direction::North));
  if (axisOfDir(direction) == axisOfDir(cw) &&
      !BuildingWorldTraits<W>::canSurvive(world, pos, state)) {
    return airState();
  }
  return state;
}

// ---- CopperGolemStatueBlock ----
template <class W>
inline BlockState copperGolemStatueUpdateShapeT(W &world, Pos pos,
                                                const BlockState &state,
                                                Direction, Pos,
                                                const BlockState &) {
  scheduleWaterloggedFluidTickT(world, pos, state);
  return state;
}

// ---- LightningRodBlock ----
template <class W>
inline void lightningRodOnPlaceT(W &world, Pos pos, const BlockState &state,
                                 const BlockState &oldState, bool) {
  if (!state.sameBlock(oldState) && poweredOf(state) &&
      !world.hasScheduledTick(pos, state.block())) {
    world.scheduleTick(pos, state.block(), 8);
  }
}

template <class W>
inline void lightningRodAffectRemovalT(W &world, Pos pos,
                                       const BlockState &state, bool) {
  if (poweredOf(state)) {
    const Direction front = opposite(dirOf(state, Direction::Up));
    world.updateNeighborsAt(pos.relative(front), state.block());
  }
}

template <class W>
inline BlockState lightningRodUpdateShapeT(W &world, Pos pos,
                                           const BlockState &state, Direction,
                                           Pos, const BlockState &) {
  scheduleWaterloggedFluidTickT(world, pos, state);
  return state;
}

} // namespace tuff::building_sim
