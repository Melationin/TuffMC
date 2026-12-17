#pragma once
// 独立红石粉（RedStoneWireBlock + DefaultRedstoneWireEvaluator）模板核心。
#include "tuff/simulation/redstone/common.hpp"

#include <algorithm>
#include <array>
#include <cstdint>
#include <optional>

namespace tuff::redstone_sim {

namespace wire_detail {

inline bool isWireCross(const BlockState &state) {
  return isWireConnected(state, Direction::North) &&
         isWireConnected(state, Direction::South) &&
         isWireConnected(state, Direction::East) &&
         isWireConnected(state, Direction::West);
}

inline bool isWireDot(const BlockState &state) {
  return !isWireConnected(state, Direction::North) &&
         !isWireConnected(state, Direction::South) &&
         !isWireConnected(state, Direction::East) &&
         !isWireConnected(state, Direction::West);
}

inline BlockState wireCrossState() {
  return Blocks::REDSTONE_WIRE.defaultState()
      .with(PropertyKind::WallNorth, kWireSide)
      .with(PropertyKind::WallEast, kWireSide)
      .with(PropertyKind::WallSouth, kWireSide)
      .with(PropertyKind::WallWest, kWireSide);
}

template <class W>
inline bool wireShouldConnectTo(const W &world, const BlockState &state,
                                std::optional<Direction> direction) {
  if (state.is(Blocks::REDSTONE_WIRE))
    return true;
  if (state.is(Blocks::REPEATER)) {
    const Direction facing = redstone_sim::directionOf(state);
    return direction &&
           (facing == *direction || opposite(facing) == *direction);
  }
  if (state.is(Blocks::OBSERVER))
    return direction &&
           redstone_sim::directionOf(state, Direction::South) == *direction;
  return direction.has_value() &&
         RedstoneWorldTraits<W>::isSignalSource(world, state);
}

inline bool wireCanSurviveOn(const BlockState &belowState) {
  return faceSturdy(belowState, Direction::Up, SupportType::Full) ||
         belowState.is(Blocks::HOPPER);
}

template <class W>
inline std::uint8_t wireGetConnectingSide(const W &world, Pos pos,
                                          Direction direction,
                                          bool canConnectUp) {
  const Pos relativePos = pos.relative(direction);
  const BlockState relativeState = world.getBlock(relativePos);
  if (canConnectUp) {
    const bool isPlaceableAbove =
        relativeState.block().isTrapdoor() || wireCanSurviveOn(relativeState);
    if (isPlaceableAbove &&
        wireShouldConnectTo(world,
                            world.getBlock(relativePos.relative(Direction::Up)),
                            std::nullopt)) {
      if (faceSturdy(relativeState, opposite(direction), SupportType::Full))
        return kWireUp;
      return kWireSide;
    }
  }
  const bool connectSide =
      wireShouldConnectTo(world, relativeState, direction) ||
      (!isRedstoneConductor(relativeState) &&
       wireShouldConnectTo(
           world, world.getBlock(relativePos.relative(Direction::Down)),
           std::nullopt));
  return connectSide ? kWireSide : kWireNone;
}

template <class W>
inline std::uint8_t wireGetConnectingSide(const W &world, Pos pos,
                                          Direction direction) {
  return wireGetConnectingSide(
      world, pos, direction,
      !isRedstoneConductor(world.getBlock(pos.relative(Direction::Up))));
}

template <class W>
inline BlockState wireGetMissingConnections(const W &world, BlockState state,
                                            Pos pos) {
  const bool canConnectUp =
      !isRedstoneConductor(world.getBlock(pos.relative(Direction::Up)));
  for (Direction direction : kHorizontalOrder) {
    if (!isWireConnected(state, direction)) {
      const auto side =
          wireGetConnectingSide(world, pos, direction, canConnectUp);
      state = state.with(wireSideProperty(direction), side);
    }
  }
  return state;
}

template <class W> struct WireSignalGuard {
  const W &world;
  bool prev;
  explicit WireSignalGuard(const W &w)
      : world(w), prev(w.wireShouldSignal()) {
    w.setWireShouldSignal(false);
  }
  ~WireSignalGuard() { world.setWireShouldSignal(prev); }
};

template <class W> inline int wireGetBlockSignal(const W &world, Pos pos) {
  WireSignalGuard<W> guard(world);
  return world.getBestNeighborSignal(pos);
}

inline int wireGetSignalAt(const BlockState &state) {
  return state.is(Blocks::REDSTONE_WIRE) ? wirePowerOf(state) : 0;
}

template <class W> inline int wireGetIncomingSignal(const W &world, Pos pos) {
  int wireSignal = 0;
  const BlockState aboveState = world.getBlock(pos.relative(Direction::Up));
  const bool aboveConductor = isRedstoneConductor(aboveState);
  for (Direction direction : kHorizontalOrder) {
    const Pos neighborPos = pos.relative(direction);
    const BlockState neighborState = world.getBlock(neighborPos);
    wireSignal = std::max(wireSignal, wireGetSignalAt(neighborState));
    const bool neighborConductor = isRedstoneConductor(neighborState);
    if (neighborConductor && !aboveConductor) {
      const Pos upPos = neighborPos.relative(Direction::Up);
      wireSignal =
          std::max(wireSignal, wireGetSignalAt(world.getBlock(upPos)));
    } else if (!neighborConductor) {
      const Pos downPos = neighborPos.relative(Direction::Down);
      wireSignal =
          std::max(wireSignal, wireGetSignalAt(world.getBlock(downPos)));
    }
  }
  return std::max(0, wireSignal - 1);
}

template <class W>
inline void wireUpdatePowerStrength(W &world, Pos pos,
                                    const BlockState &state) {
  const int blockSignal = wireGetBlockSignal(world, pos);
  const int targetStrength =
      blockSignal == 15
          ? 15
          : std::max(blockSignal, wireGetIncomingSignal(world, pos));
  if (wirePowerOf(state) != targetStrength) {
    if (world.getBlock(pos) == state) {
      world.setBlock(pos,
                     state.with(PropertyKind::Power,
                                static_cast<std::uint8_t>(targetStrength)),
                     2);
    }
    std::array<Pos, 7> toUpdate{
        pos,
        pos.relative(kAllDirections[0]),
        pos.relative(kAllDirections[1]),
        pos.relative(kAllDirections[2]),
        pos.relative(kAllDirections[3]),
        pos.relative(kAllDirections[4]),
        pos.relative(kAllDirections[5]),
    };
    std::stable_sort(toUpdate.begin(), toUpdate.end(), [](Pos a, Pos b) {
      return (javaBlockPosHash(a) & 15u) < (javaBlockPosHash(b) & 15u);
    });
    for (Pos target : toUpdate)
      world.updateNeighborsAt(target, Blocks::REDSTONE_WIRE);
  }
}

template <class W> inline void wireCheckCornerChangeAt(W &world, Pos pos) {
  if (world.getBlock(pos).is(Blocks::REDSTONE_WIRE)) {
    world.updateNeighborsAt(pos, Blocks::REDSTONE_WIRE);
    for (Direction d : kAllDirections)
      world.updateNeighborsAt(pos.relative(d), Blocks::REDSTONE_WIRE);
  }
}

template <class W>
inline void wireUpdateNeighborsOfNeighboringWires(W &world, Pos pos) {
  for (Direction d : kHorizontalOrder)
    wireCheckCornerChangeAt(world, pos.relative(d));
  for (Direction d : kHorizontalOrder) {
    const Pos target = pos.relative(d);
    if (isRedstoneConductor(world.getBlock(target)))
      wireCheckCornerChangeAt(world, target.relative(Direction::Up));
    else
      wireCheckCornerChangeAt(world, target.relative(Direction::Down));
  }
}

template <class W>
inline void wireUpdatesOnShapeChange(W &world, Pos pos,
                                     const BlockState &oldState,
                                     const BlockState &newState) {
  for (Direction d : kHorizontalOrder) {
    const Pos rel = pos.relative(d);
    if (isWireConnected(oldState, d) != isWireConnected(newState, d) &&
        isRedstoneConductor(world.getBlock(rel))) {
      world.updateNeighborsAtExceptFromFacing(rel, Blocks::REDSTONE_WIRE,
                                              opposite(d));
    }
  }
}

} // namespace wire_detail

template <class W>
inline BlockState redstoneWireConnectionStateT(const W &world, Pos pos,
                                              const BlockState &state) {
  const bool wasDot = wire_detail::isWireDot(state);
  BlockState out = wire_detail::wireGetMissingConnections(
      world,
      Blocks::REDSTONE_WIRE.defaultState().with(
          PropertyKind::Power, static_cast<std::uint8_t>(wirePowerOf(state))),
      pos);
  if (wasDot && wire_detail::isWireDot(out))
    return out;
  const bool north = isWireConnected(out, Direction::North);
  const bool south = isWireConnected(out, Direction::South);
  const bool east = isWireConnected(out, Direction::East);
  const bool west = isWireConnected(out, Direction::West);
  const bool northSouthEmpty = !north && !south;
  const bool eastWestEmpty = !east && !west;
  if (!west && northSouthEmpty)
    out = out.with(PropertyKind::WallWest, kWireSide);
  if (!east && northSouthEmpty)
    out = out.with(PropertyKind::WallEast, kWireSide);
  if (!north && eastWestEmpty)
    out = out.with(PropertyKind::WallNorth, kWireSide);
  if (!south && eastWestEmpty)
    out = out.with(PropertyKind::WallSouth, kWireSide);
  return out;
}

template <class W>
inline BlockState redstoneWirePlacementStateT(const W &world, Pos pos) {
  return redstoneWireConnectionStateT(world, pos, wire_detail::wireCrossState());
}

template <class W>
inline bool redstoneWireCanSurviveT(W &world, Pos pos) {
  return wire_detail::wireCanSurviveOn(
      world.getBlock(pos.relative(Direction::Down)));
}

template <class W>
inline bool redstoneWireUseT(W &world, Pos pos, const BlockState &state) {
  if (!state.is(Blocks::REDSTONE_WIRE))
    return false;
  if (wire_detail::isWireCross(state) || wire_detail::isWireDot(state)) {
    BlockState next = wire_detail::isWireCross(state)
                          ? Blocks::REDSTONE_WIRE.defaultState()
                          : wire_detail::wireCrossState();
    next = next.with(PropertyKind::Power,
                     static_cast<std::uint8_t>(wirePowerOf(state)));
    next = redstoneWireConnectionStateT(world, pos, next);
    if (!(next == state)) {
      world.setBlock(pos, next, 3);
      wire_detail::wireUpdatesOnShapeChange(world, pos, state, next);
      return true;
    }
  }
  return false;
}

template <class W>
inline void redstoneUpdateIndirectNeighbourShapesT(W &world, Pos pos,
                                                   const BlockState &state,
                                                   int flags, int limit) {
  if (!state.is(Blocks::REDSTONE_WIRE) || limit <= 0)
    return;
  for (Direction d : kHorizontalOrder) {
    if (wireSideOf(state, d) == kWireNone)
      continue;
    const Pos rel = pos.relative(d);
    if (world.getBlock(rel).is(Blocks::REDSTONE_WIRE))
      continue;
    const Pos downPos = rel.relative(Direction::Down);
    if (world.getBlock(downPos).is(Blocks::REDSTONE_WIRE)) {
      const Pos nPos = downPos.relative(opposite(d));
      world.neighborShapeChanged(downPos, opposite(d), nPos,
                                 world.getBlock(nPos), flags, limit);
    }
    const Pos upPos = rel.relative(Direction::Up);
    if (world.getBlock(upPos).is(Blocks::REDSTONE_WIRE)) {
      const Pos nPos = upPos.relative(opposite(d));
      world.neighborShapeChanged(upPos, opposite(d), nPos, world.getBlock(nPos),
                                 flags, limit);
    }
  }
}

template <class W>
inline void redstoneWireOnPlaceT(W &world, Pos pos, const BlockState &state,
                                 const BlockState &oldState, bool) {
  if (!oldState.sameBlock(state)) {
    wire_detail::wireUpdatePowerStrength(world, pos, state);
    for (Direction d : {Direction::Up, Direction::Down})
      world.updateNeighborsAt(pos.relative(d), Blocks::REDSTONE_WIRE);
    wire_detail::wireUpdateNeighborsOfNeighboringWires(world, pos);
  }
}

template <class W>
inline void redstoneWireAffectRemovalT(W &world, Pos pos,
                                       const BlockState &state,
                                       bool movedByPiston) {
  if (!movedByPiston) {
    for (Direction d : kAllDirections)
      world.updateNeighborsAt(pos.relative(d), Blocks::REDSTONE_WIRE);
    wire_detail::wireUpdatePowerStrength(world, pos, state);
    wire_detail::wireUpdateNeighborsOfNeighboringWires(world, pos);
  }
}

template <class W>
inline void redstoneWireNeighborChangedT(W &world, Pos pos,
                                         const BlockState &state,
                                         const BlockRef &, bool) {
  if (redstoneWireCanSurviveT(world, pos))
    wire_detail::wireUpdatePowerStrength(world, pos, state);
  else
    dropAndRemoveBlock(world, pos, state);
}

template <class W>
inline BlockState redstoneWireUpdateShapeT(W &world, Pos pos,
                                           const BlockState &state,
                                           Direction direction, Pos neighborPos,
                                           const BlockState &neighbor) {
  if (direction == Direction::Down)
    return wire_detail::wireCanSurviveOn(neighbor) ? state : airState();
  if (direction == Direction::Up)
    return redstoneWireConnectionStateT(world, pos, state);
  (void)neighborPos;
  const std::uint8_t sideConnection =
      wire_detail::wireGetConnectingSide(world, pos, direction);
  const std::uint8_t currentSide = wireSideOf(state, direction);
  if ((sideConnection != kWireNone) == (currentSide != kWireNone) &&
      !wire_detail::isWireCross(state))
    return state.with(wireSideProperty(direction), sideConnection);
  return redstoneWireConnectionStateT(
      world, pos,
      wire_detail::wireCrossState()
          .with(PropertyKind::Power,
                static_cast<std::uint8_t>(wirePowerOf(state)))
          .with(wireSideProperty(direction), sideConnection));
}

template <class W>
inline bool redstoneWireIsSignalSourceT(const W &world, const BlockState &) {
  return world.wireShouldSignal();
}

template <class W>
inline int redstoneWireGetSignalT(const W &world, Pos pos,
                                  const BlockState &state,
                                  Direction direction) {
  if (!world.wireShouldSignal() || direction == Direction::Down)
    return 0;
  const int power = wirePowerOf(state);
  if (power == 0)
    return 0;
  if (direction == Direction::Up)
    return power;
  const BlockState conn = redstoneWireConnectionStateT(world, pos, state);
  return isWireConnected(conn, opposite(direction)) ? power : 0;
}

} // namespace tuff::redstone_sim
