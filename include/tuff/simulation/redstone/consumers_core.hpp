#pragma once
// 独立红石消耗元件（DoorBlock / TrapDoorBlock / CopperBulbBlock）模板核心。
#include "tuff/simulation/redstone/common.hpp"

#include <cstdint>
#include <string_view>

namespace tuff::redstone_sim {

namespace consumers_detail {

inline std::string_view doorSoundId(const BlockState &state, bool open) {
  if (state.is(Blocks::IRON_DOOR)) {
    return open ? "minecraft:block.iron_door.open"
                : "minecraft:block.iron_door.close";
  }
  if (state.block().shortName().ends_with("copper_door")) {
    return open ? "minecraft:block.copper_door.open"
                : "minecraft:block.copper_door.close";
  }
  if (state.is(Blocks::CHERRY_DOOR)) {
    return open ? "minecraft:block.cherry_wood_door.open"
                : "minecraft:block.cherry_wood_door.close";
  }
  if (state.is(Blocks::CRIMSON_DOOR) || state.is(Blocks::WARPED_DOOR)) {
    return open ? "minecraft:block.nether_wood_door.open"
                : "minecraft:block.nether_wood_door.close";
  }
  if (state.is(Blocks::BAMBOO_DOOR)) {
    return open ? "minecraft:block.bamboo_wood_door.open"
                : "minecraft:block.bamboo_wood_door.close";
  }
  return open ? "minecraft:block.wooden_door.open"
              : "minecraft:block.wooden_door.close";
}

inline std::string_view trapdoorSoundId(const BlockState &state, bool open) {
  if (state.is(Blocks::IRON_TRAPDOOR)) {
    return open ? "minecraft:block.iron_trapdoor.open"
                : "minecraft:block.iron_trapdoor.close";
  }
  if (state.block().shortName().ends_with("copper_trapdoor")) {
    return open ? "minecraft:block.copper_trapdoor.open"
                : "minecraft:block.copper_trapdoor.close";
  }
  if (state.is(Blocks::CHERRY_TRAPDOOR)) {
    return open ? "minecraft:block.cherry_wood_trapdoor.open"
                : "minecraft:block.cherry_wood_trapdoor.close";
  }
  if (state.is(Blocks::CRIMSON_TRAPDOOR) ||
      state.is(Blocks::WARPED_TRAPDOOR)) {
    return open ? "minecraft:block.nether_wood_trapdoor.open"
                : "minecraft:block.nether_wood_trapdoor.close";
  }
  if (state.is(Blocks::BAMBOO_TRAPDOOR)) {
    return open ? "minecraft:block.bamboo_wood_trapdoor.open"
                : "minecraft:block.bamboo_wood_trapdoor.close";
  }
  return open ? "minecraft:block.wooden_trapdoor.open"
              : "minecraft:block.wooden_trapdoor.close";
}

template <class W>
inline void copperBulbCheckAndFlip(W &world, Pos pos, const BlockState &state) {
  const bool signal = world.hasNeighborSignal(pos);
  if (signal != poweredOf(state)) {
    BlockState next = state;
    if (!poweredOf(state)) {
      next = next.with(PropertyKind::Lit,
                       litOf(state) ? std::uint8_t{0} : std::uint8_t{1});
      RedstoneWorldTraits<W>::playSound(
          world,
          litOf(next) ? "minecraft:block.copper_bulb.turn_on"
                      : "minecraft:block.copper_bulb.turn_off",
          pos, 1.0f, 1.0f);
    }
    world.setBlock(
        pos,
        next.with(PropertyKind::Powered,
                  signal ? std::uint8_t{1} : std::uint8_t{0}),
        3);
  }
}

template <class W> inline float nextPitchUnit(W &world) noexcept {
  if constexpr (requires { world.random.nextFloat(); }) {
    return world.random.nextFloat();
  } else {
    (void)world;
    return 0.5f;
  }
}

} // namespace consumers_detail

template <class W>
inline void doorNeighborChangedT(W &world, Pos pos, const BlockState &state,
                                 const BlockRef &source, bool) {
  if (state.is(source.block() ? *source.block() : Blocks::AIR))
    return;
  const bool isLower = state.getView("half", "lower") == "lower";
  const bool signal =
      world.hasNeighborSignal(pos) ||
      world.hasNeighborSignal(
          pos.relative(isLower ? Direction::Up : Direction::Down));
  if (signal != poweredOf(state)) {
    if (signal != openOf(state)) {
      const float pitch =
          consumers_detail::nextPitchUnit(world) * 0.1f + 0.9f;
      RedstoneWorldTraits<W>::playSound(
          world, consumers_detail::doorSoundId(state, signal), pos, 1.0f,
          pitch);
      RedstoneWorldTraits<W>::gameEvent(
          world,
          signal ? RedstoneGameEvent::BlockOpen : RedstoneGameEvent::BlockClose,
          pos);
    }
    const BlockState next =
        state
            .with(PropertyKind::Powered,
                  signal ? std::uint8_t{1} : std::uint8_t{0})
            .with(PropertyKind::Open,
                  signal ? std::uint8_t{1} : std::uint8_t{0});
    world.setBlock(pos, next, 2);
  }
}

template <class W>
inline BlockState doorUpdateShapeT(W &world, Pos, const BlockState &state,
                                   Direction direction, Pos neighborPos,
                                   const BlockState &neighbor) {
  const bool isLower = state.getView("half", "lower") == "lower";
  const bool matchAxis =
      (direction == Direction::Up && isLower) ||
      (direction == Direction::Down && !isLower);
  if (!matchAxis) {
    if (isLower && direction == Direction::Down &&
        !RedstoneWorldTraits<W>::faceSturdy(
            world, neighborPos, neighbor, Direction::Up, SupportType::Full))
      return airState();
    return state;
  }
  if (neighbor.block().isDoor() &&
      neighbor.getView("half") != state.getView("half")) {
    return neighbor.with("half", isLower ? "lower" : "upper");
  }
  return airState();
}

template <class W>
inline void trapdoorNeighborChangedT(W &world, Pos pos, const BlockState &state,
                                     const BlockRef &, bool) {
  const bool signal = world.hasNeighborSignal(pos);
  if (signal != poweredOf(state)) {
    BlockState next =
        state.with(PropertyKind::Powered,
                   signal ? std::uint8_t{1} : std::uint8_t{0});
    if (openOf(state) != signal) {
      next = next.with(PropertyKind::Open,
                       signal ? std::uint8_t{1} : std::uint8_t{0});
      const float pitch =
          consumers_detail::nextPitchUnit(world) * 0.1f + 0.9f;
      RedstoneWorldTraits<W>::playSound(
          world, consumers_detail::trapdoorSoundId(state, signal), pos, 1.0f,
          pitch);
      RedstoneWorldTraits<W>::gameEvent(
          world,
          signal ? RedstoneGameEvent::BlockOpen : RedstoneGameEvent::BlockClose,
          pos);
    }
    world.setBlock(pos, next, 2);
    if (waterloggedOf(next))
      RedstoneWorldTraits<W>::scheduleWaterTick(world, pos);
  }
}

template <class W>
inline void copperBulbOnPlaceT(W &world, Pos pos, const BlockState &state,
                               const BlockState &oldState, bool) {
  if (!oldState.sameBlock(state))
    consumers_detail::copperBulbCheckAndFlip(world, pos, state);
}

template <class W>
inline void copperBulbNeighborChangedT(W &world, Pos pos,
                                       const BlockState &state,
                                       const BlockRef &, bool) {
  consumers_detail::copperBulbCheckAndFlip(world, pos, state);
}

} // namespace tuff::redstone_sim
