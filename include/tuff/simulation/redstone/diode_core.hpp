#pragma once
// 独立红石二极管（RepeaterBlock / ComparatorBlock / DiodeBlock）模板核心。
#include "tuff/simulation/redstone/common.hpp"

#include <algorithm>

namespace tuff::redstone_sim {

namespace diode_detail {

inline int delayOf(const BlockState &state) {
  return static_cast<int>(propertyValue(state, PropertyKind::Delay, 1));
}

inline bool comparatorSubtractOf(const BlockState &state) {
  return propertyValue(state, PropertyKind::Mode) == 1;
}

template <class W>
inline void diodeUpdateNeighborsInFront(W &world, Pos pos,
                                        const BlockState &state) {
  const Direction dir = redstone_sim::directionOf(state);
  const Pos frontPos = pos.relative(opposite(dir));
  world.neighborChanged(frontPos, state.block());
  world.updateNeighborsAtExceptFromFacing(frontPos, state.block(), dir);
}

template <class W>
inline bool diodeShouldPrioritize(const W &world, Pos pos,
                                  const BlockState &state) {
  const Direction frontDir = opposite(redstone_sim::directionOf(state));
  const BlockState frontState = world.getBlock(pos.relative(frontDir));
  return redstone_sim::isDiodeBlock(frontState) &&
         redstone_sim::directionOf(frontState) != frontDir;
}

template <class W>
inline int diodeGetInputSignal(const W &world, Pos pos,
                               const BlockState &state) {
  const Direction dir = redstone_sim::directionOf(state);
  const Pos targetPos = pos.relative(dir);
  const int input = world.getSignal(targetPos, dir);
  if (input >= 15)
    return input;
  const BlockState targetState = world.getBlock(targetPos);
  return std::max(input, targetState.is(Blocks::REDSTONE_WIRE)
                             ? wirePowerOf(targetState)
                             : 0);
}

template <class W>
inline int diodeGetAlternateSignal(const W &world, Pos pos,
                                   const BlockState &state, bool diodesOnly) {
  const Direction dir = redstone_sim::directionOf(state);
  const Direction cw = clockWise(dir);
  const Direction ccw = counterClockWise(dir);
  return std::max(
      world.getControlInputSignal(pos.relative(cw), cw, diodesOnly),
      world.getControlInputSignal(pos.relative(ccw), ccw, diodesOnly));
}

template <class W>
inline bool repeaterIsLocked(const W &world, Pos pos, const BlockState &state) {
  return diodeGetAlternateSignal(world, pos, state, true) > 0;
}

template <class W>
inline int comparatorGetInputSignal(W &world, Pos pos,
                                    const BlockState &state) {
  int result = diodeGetInputSignal(world, pos, state);
  const Direction dir = redstone_sim::directionOf(state);
  Pos targetPos = pos.relative(dir);
  BlockState targetState = world.getBlock(targetPos);
  if (RedstoneWorldTraits<W>::hasAnalogOutputSignal(world, targetState)) {
    result = RedstoneWorldTraits<W>::getAnalogOutputSignal(
        world, targetPos, targetState, opposite(dir));
  } else if (result < 15 && isRedstoneConductor(targetState)) {
    targetPos = targetPos.relative(dir);
    targetState = world.getBlock(targetPos);
    const int frameSignal =
        RedstoneWorldTraits<W>::itemFrameAnalogOutput(world, targetPos, dir);
    const int blockSignal =
        RedstoneWorldTraits<W>::hasAnalogOutputSignal(world, targetState)
            ? RedstoneWorldTraits<W>::getAnalogOutputSignal(
                  world, targetPos, targetState, opposite(dir))
            : -1;
    const int combined = std::max(frameSignal, blockSignal);
    if (combined >= 0)
      result = combined;
  }
  return result;
}

template <class W>
inline int comparatorCalculateOutput(W &world, Pos pos,
                                     const BlockState &state) {
  const int input = comparatorGetInputSignal(world, pos, state);
  if (input == 0)
    return 0;
  const int side = diodeGetAlternateSignal(world, pos, state, false);
  if (side > input)
    return 0;
  return comparatorSubtractOf(state) ? input - side : input;
}

template <class W>
inline bool comparatorShouldTurnOn(W &world, Pos pos, const BlockState &state) {
  const int input = comparatorGetInputSignal(world, pos, state);
  if (input == 0)
    return false;
  const int side = diodeGetAlternateSignal(world, pos, state, false);
  if (input > side)
    return true;
  return input == side && !comparatorSubtractOf(state);
}

template <class W>
inline void commitComparator(W &world, Pos pos, const BlockState &state,
                             int oldValue, int outputValue, bool edited) {
  world.setComparatorOutput(pos, outputValue);
  if (oldValue != outputValue || !comparatorSubtractOf(state)) {
    const bool sourceOn = edited ? outputValue > 0
                                 : comparatorShouldTurnOn(world, pos, state);
    const bool isOn = poweredOf(state);
    if (isOn && !sourceOn) {
      world.setBlock(pos, state.with(PropertyKind::Powered, std::uint8_t{0}),
                     2);
    } else if (!isOn && sourceOn) {
      world.setBlock(pos, state.with(PropertyKind::Powered, std::uint8_t{1}),
                     2);
    }
    diodeUpdateNeighborsInFront(world, pos, state);
  }
}

template <class W>
inline void comparatorRefreshOutputState(W &world, Pos pos,
                                         const BlockState &state) {
  const int outputValue = comparatorCalculateOutput(world, pos, state);
  const int oldValue = world.comparatorOutput(pos);
  if constexpr (requires { RedstoneWorldTraits<W>::refreshComparator(
                    world, pos, state, oldValue, outputValue); })
    RedstoneWorldTraits<W>::refreshComparator(world, pos, state, oldValue,
                                              outputValue);
  else
    commitComparator(world, pos, state, oldValue, outputValue, false);
}

template <class W>
inline bool diodeCanSurviveOn(W &world, Pos neighborPos,
                              const BlockState &neighborState) {
  return RedstoneWorldTraits<W>::faceSturdy(world, neighborPos, neighborState,
                                            Direction::Up, SupportType::Rigid);
}

} // namespace diode_detail

template <class W> inline bool diodeCanSurviveT(W &world, Pos pos) {
  const Pos below = pos.relative(Direction::Down);
  return diode_detail::diodeCanSurviveOn(world, below, world.getBlock(below));
}

template <class W>
inline bool diodeHandleDestroyIfCantSurviveT(W &world, Pos pos,
                                             const BlockState &state) {
  if (diodeCanSurviveT(world, pos))
    return false;
  const auto &selfBlock = state.block();
  dropAndRemoveBlock(world, pos, state);
  for (Direction d : kAllDirections)
    world.updateNeighborsAt(pos.relative(d), selfBlock);
  return true;
}

template <class W>
inline BlockState repeaterPlacementStateT(const W &world, Pos pos,
                                          Direction playerHorizontal) {
  const BlockState base = Blocks::REPEATER.defaultState().with(
      PropertyKind::Facing,
      static_cast<std::uint8_t>(opposite(playerHorizontal)));
  return base.with(PropertyKind::Locked,
                   diode_detail::repeaterIsLocked(world, pos, base)
                       ? std::uint8_t{1}
                       : std::uint8_t{0});
}

inline BlockState comparatorPlacementStateT(Direction playerHorizontal) {
  return Blocks::COMPARATOR.defaultState().with(
      PropertyKind::Facing,
      static_cast<std::uint8_t>(opposite(playerHorizontal)));
}

template <class W>
inline void diodeSetPlacedByT(W &world, Pos pos, const BlockState &state) {
  if (state.is(Blocks::REPEATER)) {
    if (diode_detail::diodeGetInputSignal(world, pos, state) > 0)
      world.scheduleTick(pos, state.block(), 1);
  } else if (state.is(Blocks::COMPARATOR)) {
    if (diode_detail::comparatorShouldTurnOn(world, pos, state))
      world.scheduleTick(pos, state.block(), 1);
  }
}

template <class W>
inline bool repeaterUseT(W &world, Pos pos, const BlockState &state) {
  if (!state.is(Blocks::REPEATER))
    return false;
  const int nextDelay = (diode_detail::delayOf(state) % 4) + 1;
  world.setBlock(
      pos, state.with(PropertyKind::Delay, static_cast<std::uint8_t>(nextDelay)),
      3);
  return true;
}

template <class W>
inline bool comparatorUseT(W &world, Pos pos, const BlockState &state) {
  if (!state.is(Blocks::COMPARATOR))
    return false;
  const std::uint8_t nextMode =
      diode_detail::comparatorSubtractOf(state) ? 0 : 1;
  const BlockState next = state.with(PropertyKind::Mode, nextMode);
  RedstoneWorldTraits<W>::playSound(world, "minecraft:block.comparator.click",
                                    pos, 0.3f, nextMode != 0 ? 0.55f : 0.5f);
  if (!writeSignal(world, pos, next, 2))
    return false;
  diode_detail::comparatorRefreshOutputState(world, pos, next);
  return true;
}

template <class W>
inline void repeaterOnPlaceT(W &world, Pos pos, const BlockState &state,
                             const BlockState &, bool) {
  diode_detail::diodeUpdateNeighborsInFront(world, pos, state);
}

template <class W>
inline void repeaterAffectRemovalT(W &world, Pos pos, const BlockState &state,
                                   bool movedByPiston) {
  if (!movedByPiston)
    diode_detail::diodeUpdateNeighborsInFront(world, pos, state);
}

template <class W>
inline void repeaterNeighborChangedT(W &world, Pos pos, const BlockState &state,
                                     const BlockRef &, bool) {
  if (diodeHandleDestroyIfCantSurviveT(world, pos, state))
    return;
  if (!diode_detail::repeaterIsLocked(world, pos, state)) {
    const bool on = poweredOf(state);
    const bool shouldTurnOn =
        diode_detail::diodeGetInputSignal(world, pos, state) > 0;
    if (on != shouldTurnOn && !world.willTickThisTick(pos, state.block())) {
      int priority = kTickPriorityHigh;
      if (diode_detail::diodeShouldPrioritize(world, pos, state))
        priority = kTickPriorityExtremelyHigh;
      else if (on)
        priority = kTickPriorityVeryHigh;
      world.scheduleTick(pos, state.block(), diode_detail::delayOf(state) * 2,
                         priority);
    }
  }
}

template <class W>
inline BlockState repeaterUpdateShapeT(W &world, Pos pos,
                                       const BlockState &state,
                                       Direction direction, Pos neighborPos,
                                       const BlockState &neighbor) {
  if (direction == Direction::Down &&
      !diode_detail::diodeCanSurviveOn(world, neighborPos, neighbor))
    return airState();
  if (directionAxis(direction) !=
      directionAxis(redstone_sim::directionOf(state)))
    return state.with(PropertyKind::Locked,
                      diode_detail::repeaterIsLocked(world, pos, state)
                          ? std::uint8_t{1}
                          : std::uint8_t{0});
  return state;
}

template <class W>
inline void repeaterTickT(W &world, Pos pos, const BlockState &state) {
  if (!diode_detail::repeaterIsLocked(world, pos, state)) {
    const bool on = poweredOf(state);
    const bool shouldTurnOn =
        diode_detail::diodeGetInputSignal(world, pos, state) > 0;
    if (on && !shouldTurnOn) {
      world.setBlock(pos, state.with(PropertyKind::Powered, std::uint8_t{0}),
                     2);
    } else if (!on) {
      if (!writeSignal(world, pos, state.with(PropertyKind::Powered, std::uint8_t{1}), 2))
        return;
      if (!shouldTurnOn)
        world.scheduleTick(pos, state.block(), diode_detail::delayOf(state) * 2,
                           kTickPriorityVeryHigh);
    }
  }
}

template <class W>
inline void comparatorOnPlaceT(W &world, Pos pos, const BlockState &state,
                               const BlockState &, bool) {
  RedstoneWorldTraits<W>::ensureComparatorBlockEntity(world, pos, state);
  diode_detail::diodeUpdateNeighborsInFront(world, pos, state);
}

template <class W>
inline void comparatorAffectRemovalT(W &world, Pos pos, const BlockState &state,
                                     bool movedByPiston) {
  if (!movedByPiston)
    diode_detail::diodeUpdateNeighborsInFront(world, pos, state);
}

template <class W>
inline void comparatorNeighborChangedT(W &world, Pos pos,
                                       const BlockState &state,
                                       const BlockRef &, bool) {
  if (diodeHandleDestroyIfCantSurviveT(world, pos, state))
    return;
  if (!world.willTickThisTick(pos, state.block())) {
    const int outputValue =
        diode_detail::comparatorCalculateOutput(world, pos, state);
    const int oldValue = world.comparatorOutput(pos);
    if (outputValue != oldValue ||
        poweredOf(state) !=
            diode_detail::comparatorShouldTurnOn(world, pos, state)) {
      const int priority = diode_detail::diodeShouldPrioritize(world, pos, state)
                               ? kTickPriorityHigh
                               : kTickPriorityNormal;
      world.scheduleTick(pos, state.block(), 2, priority);
    }
  }
}

template <class W>
inline BlockState comparatorUpdateShapeT(W &world, Pos pos,
                                         const BlockState &state,
                                         Direction direction, Pos neighborPos,
                                         const BlockState &neighborState) {
  (void)pos;
  if (direction == Direction::Down &&
      !diode_detail::diodeCanSurviveOn(world, neighborPos, neighborState))
    return airState();
  return state;
}

template <class W>
inline void comparatorTickT(W &world, Pos pos, const BlockState &state) {
  diode_detail::comparatorRefreshOutputState(world, pos, state);
}

template <class W>
inline bool diodeIsSignalSourceT(const W &, const BlockState &) {
  return true;
}

template <class W>
inline int repeaterGetSignalT(const W &, Pos, const BlockState &state,
                              Direction direction) {
  return (poweredOf(state) && redstone_sim::directionOf(state) == direction)
             ? 15
             : 0;
}

template <class W>
inline int comparatorGetSignalT(const W &world, Pos pos, const BlockState &state,
                                Direction direction) {
  return (poweredOf(state) && redstone_sim::directionOf(state) == direction)
             ? world.comparatorOutput(pos)
             : 0;
}

} // namespace tuff::redstone_sim
