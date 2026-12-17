#pragma once
// 独立建筑结构方块模拟模板核心（零 World / Entity / Fluid / tuff_core 依赖）：
// 覆盖 `FenceGate`、`Door`、`TrapDoor`、`Bed`、`Wall`、`Stair`、`Fence`、
// `IronBars`、`Carpet`、`FallingBlock` 与 `Scaffolding` 的 26.1 核心模拟回调。
#include "tuff/simulation/blocks/common.hpp"
#include "tuff/simulation/redstone/consumers_core.hpp"
#include "tuff/simulation/shapes_core.hpp"

#include <algorithm>
#include <cstdint>
#include <string_view>

namespace tuff::building_sim {

inline std::string_view fenceGateSoundId(const BlockState &state, bool open) {
  if (state.is(Blocks::CHERRY_FENCE_GATE)) {
    return open ? "minecraft:block.cherry_wood_fence_gate.open"
                : "minecraft:block.cherry_wood_fence_gate.close";
  }
  if (state.is(Blocks::CRIMSON_FENCE_GATE) ||
      state.is(Blocks::WARPED_FENCE_GATE)) {
    return open ? "minecraft:block.nether_wood_fence_gate.open"
                : "minecraft:block.nether_wood_fence_gate.close";
  }
  if (state.is(Blocks::BAMBOO_FENCE_GATE)) {
    return open ? "minecraft:block.bamboo_wood_fence_gate.open"
                : "minecraft:block.bamboo_wood_fence_gate.close";
  }
  return open ? "minecraft:block.fence_gate.open"
              : "minecraft:block.fence_gate.close";
}

// ---- FenceGateBlock ----
template <class W>
inline void fenceGateNeighborChangedT(W &world, Pos p, const BlockState &state,
                                      const BlockRef &, bool) {
  const bool signal = world.hasNeighborSignal(p);
  const bool powered = poweredOf(state);
  if (signal != powered) {
    world.setBlock(p,
                   state
                       .with(PropertyKind::Powered,
                             signal ? std::uint8_t{1} : std::uint8_t{0})
                       .with(PropertyKind::Open,
                             signal ? std::uint8_t{1} : std::uint8_t{0}),
                   2);
    if (openOf(state) != signal) {
      BuildingWorldTraits<W>::playSoundRandomPitch(
          world, fenceGateSoundId(state, signal), p);
      BuildingWorldTraits<W>::gameEvent(
          world,
          signal ? BuildingGameEvent::BlockOpen : BuildingGameEvent::BlockClose,
          p);
    }
  }
}

template <class W>
inline BlockState fenceGateUpdateShapeT(W &world, Pos p,
                                        const BlockState &state,
                                        Direction direction, Pos,
                                        const BlockState &neighbor) {
  const Direction facing = dirOf(state);
  const bool facingZ =
      facing == Direction::North || facing == Direction::South;
  const bool directionX =
      direction == Direction::East || direction == Direction::West;
  const bool directionZ =
      direction == Direction::North || direction == Direction::South;
  if ((facingZ && directionX) || (!facingZ && directionZ)) {
    const bool inWall =
        BuildingWorldTraits<W>::hasTag(world, neighbor, BlockTag::Walls) ||
        BuildingWorldTraits<W>::hasTag(
            world, world.getBlock(p.relative(opposite(direction))),
            BlockTag::Walls);
    return state.with("in_wall", inWall ? "true" : "false");
  }
  return state;
}

// ---- Wall / Stair / Fence / IronBars / Carpet ----
template <class W>
inline BlockState wallBlockUpdateShapeT(W &world, Pos p,
                                        const BlockState &state,
                                        Direction direction, Pos,
                                        const BlockState &neighbor) {
  if (direction != Direction::Down)
    return BuildingWorldTraits<W>::wallUpdateShape(world, p, state, direction,
                                                   neighbor);
  return state;
}

template <class W>
inline BlockState stairBlockUpdateShapeT(W &world, Pos p,
                                         const BlockState &state,
                                         Direction direction, Pos,
                                         const BlockState &neighbor) {
  return BuildingWorldTraits<W>::stairUpdateShape(world, p, state, direction,
                                                  neighbor);
}

template <class W>
inline BlockState fenceBlockUpdateShapeT(W &world, Pos p,
                                         const BlockState &state,
                                         Direction direction, Pos,
                                         const BlockState &neighbor) {
  return BuildingWorldTraits<W>::fenceUpdateShape(world, p, state, direction,
                                                  neighbor);
}

template <class W>
inline BlockState ironBarsBlockUpdateShapeT(W &world, Pos p,
                                            const BlockState &state,
                                            Direction direction, Pos,
                                            const BlockState &neighbor) {
  return BuildingWorldTraits<W>::ironBarsUpdateShape(world, p, state, direction,
                                                     neighbor);
}

template <class W>
inline BlockState carpetUpdateShapeT(W &world, Pos p, const BlockState &state,
                                     Direction, Pos, const BlockState &) {
  return world.getBlock(p.relative(Direction::Down)).isAir() ? airState()
                                                             : state;
}

// ---- DoorBlock ----
template <class W>
inline bool doorCanSurviveT(W &world, Pos pos, const BlockState &state) {
  const Pos below = pos.relative(Direction::Down);
  const BlockState belowState = world.getBlock(below);
  if (state.getView("half", "lower") == "lower")
    return BuildingWorldTraits<W>::faceSturdy(world, below, belowState,
                                              Direction::Up);
  return belowState.is(state.block());
}

template <class W>
inline BlockState doorUpdateShapeImplT(W &world, Pos pos,
                                       const BlockState &state, Direction dir,
                                       Pos, const BlockState &neighborState) {
  const bool isLower = state.getView("half", "lower") == "lower";
  if ((dir == Direction::Up || dir == Direction::Down) &&
      (isLower == (dir == Direction::Up))) {
    if (neighborState.block().isDoor() &&
        neighborState.getView("half") != state.getView("half")) {
      return neighborState.with("half", isLower ? "lower" : "upper");
    }
    return airState();
  }
  if (isLower && dir == Direction::Down && !doorCanSurviveT(world, pos, state))
    return airState();
  return state;
}

template <class W>
inline void doorNeighborChangedImplT(W &world, Pos pos, const BlockState &state,
                                     const BlockRef &source,
                                     bool movedByPiston) {
  redstone_sim::doorNeighborChangedT(world, pos, state, source, movedByPiston);
}

// ---- TrapDoorBlock ----
template <class W>
inline void trapdoorNeighborChangedImplT(W &world, Pos pos,
                                         const BlockState &state,
                                         const BlockRef &source,
                                         bool movedByPiston) {
  redstone_sim::trapdoorNeighborChangedT(world, pos, state, source,
                                         movedByPiston);
}

template <class W>
inline BlockState trapdoorUpdateShapeImplT(W &world, Pos pos,
                                           const BlockState &state, Direction,
                                           Pos, const BlockState &) {
  if (waterloggedOf(state))
    BuildingWorldTraits<W>::scheduleWaterTick(world, pos);
  return state;
}

// ---- BedBlock ----
template <class W>
inline BlockState bedUpdateShapeImplT(W &, Pos, const BlockState &state,
                                      Direction dir, Pos,
                                      const BlockState &neighborState) {
  const Direction facing = dirOf(state, Direction::North);
  const bool isFoot = state.getView("part", "foot") == "foot";
  const Direction partnerDir = isFoot ? facing : opposite(facing);
  if (dir == partnerDir) {
    if (neighborState.is(state.block()) &&
        neighborState.getView("part") != state.getView("part")) {
      return state.with("occupied", neighborState.getView("occupied", "false"));
    }
    return airState();
  }
  return state;
}

// ---- FallingBlock ----
template <class W>
inline void fallingBlockOnPlaceT(W &world, Pos p, const BlockState &state,
                                 const BlockState &oldState, bool) {
  if (!oldState.sameBlock(state))
    world.scheduleTick(p, state.block(), 2);
}

template <class W>
inline bool fallingBlockIsFreeT(const W &world, const BlockState &state) {
  return state.isAir() ||
         BuildingWorldTraits<W>::hasTag(world, state, BlockTag::Fire) ||
         isLiquidBlock(state) || state.block().metadata().replaceable ||
         BuildingWorldTraits<W>::isReplaceableForFalling(world, state);
}

template <class W>
inline BlockState fallingBlockUpdateShapeT(W &world, Pos p,
                                           const BlockState &state, Direction,
                                           Pos, const BlockState &) {
  // FallingBlock.updateShape schedules on every direction, even if the block
  // currently has support. Scheduled-tick deduplication preserves the first due time.
  world.scheduleTick(p, state.block(), 2);
  return state;
}

template <class W>
inline void fallingBlockTickT(W &world, Pos pos, const BlockState &s) {
  if (pos.y >= world.minY() &&
      fallingBlockIsFreeT(world, world.getBlock(pos.relative(Direction::Down)))) {
    BuildingWorldTraits<W>::spawnFallingBlock(world, pos, s);
  }
}

// ---- ScaffoldingBlock ----
template <class W> inline int scaffoldingDistanceT(W &world, Pos pos) {
  const Pos belowPos = pos.relative(Direction::Down);
  const BlockState belowState = world.getBlock(belowPos);
  int distance = 7;
  if (belowState.is(Blocks::SCAFFOLDING)) {
    distance =
        static_cast<int>(propertyValue(belowState, PropertyKind::Distance, 7));
  } else if (BuildingWorldTraits<W>::faceSturdy(world, belowPos, belowState,
                                                Direction::Up)) {
    return 0;
  }
  for (Direction d : kHorizontalDirections) {
    const BlockState relativeState = world.getBlock(pos.relative(d));
    if (!relativeState.is(Blocks::SCAFFOLDING))
      continue;
    const int neighborDistance = static_cast<int>(
        propertyValue(relativeState, PropertyKind::Distance, 7));
    distance = std::min(distance, neighborDistance + 1);
    if (distance == 1)
      break;
  }
  return distance;
}

template <class W>
inline bool scaffoldingIsBottomT(W &world, Pos pos, int distance) {
  return distance > 0 &&
         !world.getBlock(pos.relative(Direction::Down)).is(Blocks::SCAFFOLDING);
}

template <class W>
inline void scaffoldingOnPlaceT(W &world, Pos pos, const BlockState &state,
                                const BlockState &, bool) {
  world.scheduleTick(pos, state.block(), 1);
}

template <class W>
inline BlockState scaffoldingUpdateShapeT(W &world, Pos pos,
                                          const BlockState &state, Direction,
                                          Pos, const BlockState &) {
  if (waterloggedOf(state))
    BuildingWorldTraits<W>::scheduleWaterTick(world, pos);
  world.scheduleTick(pos, state.block(), 1);
  return state;
}

template <class W>
inline void scaffoldingTickT(W &world, Pos pos, const BlockState &state) {
  const int distance = scaffoldingDistanceT(world, pos);
  const BlockState newState =
      state.with(PropertyKind::Distance, static_cast<std::uint8_t>(distance))
          .with(PropertyKind::Bottom,
                scaffoldingIsBottomT(world, pos, distance) ? std::uint8_t{1}
                                                           : std::uint8_t{0});
  if (distance == 7) {
    if (static_cast<int>(propertyValue(state, PropertyKind::Distance, 7)) == 7)
      BuildingWorldTraits<W>::spawnFallingBlock(world, pos, newState);
    else
      BuildingWorldTraits<W>::destroyBlockWithFluidFallback(world, pos, true);
  } else if (state != newState) {
    world.setBlock(pos, newState, 3);
  }
}

} // namespace tuff::building_sim
