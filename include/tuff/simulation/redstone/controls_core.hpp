#pragma once
// 独立红石控制元件与输入源（Lever / Button / PressurePlate / Target /
// Tripwire / TripwireHook / RedstoneOre / DaylightDetector）模板核心。
#include "tuff/simulation/redstone/common.hpp"

#include <algorithm>
#include <array>
#include <cstdint>
#include <optional>
#include <string_view>
#include <type_traits>

namespace tuff::redstone_sim {

namespace controls_detail {

template <class W>
inline void faceAttachedUpdateNeighbours(W &world, Pos pos,
                                         const BlockState &state) {
  const Direction opp = opposite(faceAttachedConnectedDirection(state));
  const auto &source = state.block();
  world.updateNeighborsAt(pos, source);
  world.updateNeighborsAt(pos.relative(opp), source);
}

inline bool buttonCanBeActivatedByArrows(const BlockState &state) {
  return !state.is(Blocks::STONE_BUTTON) &&
         !state.is(Blocks::POLISHED_BLACKSTONE_BUTTON);
}

inline int buttonPressedTime(const BlockState &state) {
  return buttonCanBeActivatedByArrows(state) ? 30 : 20;
}

inline Aabb buttonOutlineBounds(Pos pos, const BlockState &state) {
  const VoxelShape shape = outlineShape(state);
  if (shape.empty()) {
    return Aabb{static_cast<double>(pos.x), static_cast<double>(pos.y),
                static_cast<double>(pos.z), pos.x + 1.0, pos.y + 1.0,
                pos.z + 1.0};
  }
  double minX = shape[0].x0;
  double minY = shape[0].y0;
  double minZ = shape[0].z0;
  double maxX = shape[0].x1;
  double maxY = shape[0].y1;
  double maxZ = shape[0].z1;
  for (std::size_t i = 1; i < shape.size(); ++i) {
    minX = std::min(minX, shape[i].x0);
    minY = std::min(minY, shape[i].y0);
    minZ = std::min(minZ, shape[i].z0);
    maxX = std::max(maxX, shape[i].x1);
    maxY = std::max(maxY, shape[i].y1);
    maxZ = std::max(maxZ, shape[i].z1);
  }
  return Aabb{pos.x + minX / 16.0, pos.y + minY / 16.0, pos.z + minZ / 16.0,
              pos.x + maxX / 16.0, pos.y + maxY / 16.0, pos.z + maxZ / 16.0};
}

inline int pressurePlatePressedTime(const BlockState &state) {
  if (state.is(Blocks::LIGHT_WEIGHTED_PRESSURE_PLATE) ||
      state.is(Blocks::HEAVY_WEIGHTED_PRESSURE_PLATE))
    return 10;
  return 20;
}

template <class W>
inline int pressurePlateComputeSignalStrength(W &world, Pos pos,
                                              const BlockState &state) {
  const Aabb box{pos.x + 1.0 / 16.0, pos.y + 0.0, pos.z + 1.0 / 16.0,
                 pos.x + 15.0 / 16.0, pos.y + 0.25, pos.z + 15.0 / 16.0};
  const bool mobsOnly = state.is(Blocks::STONE_PRESSURE_PLATE) ||
                        state.is(Blocks::POLISHED_BLACKSTONE_PRESSURE_PLATE);
  const int count =
      RedstoneWorldTraits<W>::countPressurePlateEntities(world, box, mobsOnly);
  if (count == 0)
    return 0;
  if (state.is(Blocks::LIGHT_WEIGHTED_PRESSURE_PLATE)) {
    const int capped = std::min(count, 15);
    return std::max(1, (capped * 15 + 14) / 15);
  }
  if (state.is(Blocks::HEAVY_WEIGHTED_PRESSURE_PLATE)) {
    const int capped = std::min(count, 150);
    return (capped * 15 + 149) / 150;
  }
  return 15;
}

template <class W>
inline void pressurePlateUpdateNeighbours(W &world, Pos pos,
                                          const BlockState &state) {
  world.updateNeighborsAt(pos, state.block());
  world.updateNeighborsAt(pos.relative(Direction::Down), state.block());
}

inline std::string_view buttonSoundId(const BlockState &state, bool pressed) {
  if (state.is(Blocks::STONE_BUTTON) ||
      state.is(Blocks::POLISHED_BLACKSTONE_BUTTON)) {
    return pressed ? "minecraft:block.stone_button.click_on"
                   : "minecraft:block.stone_button.click_off";
  }
  if (state.is(Blocks::CHERRY_BUTTON)) {
    return pressed ? "minecraft:block.cherry_wood_button.click_on"
                   : "minecraft:block.cherry_wood_button.click_off";
  }
  if (state.is(Blocks::CRIMSON_BUTTON) || state.is(Blocks::WARPED_BUTTON)) {
    return pressed ? "minecraft:block.nether_wood_button.click_on"
                   : "minecraft:block.nether_wood_button.click_off";
  }
  if (state.is(Blocks::BAMBOO_BUTTON)) {
    return pressed ? "minecraft:block.bamboo_wood_button.click_on"
                   : "minecraft:block.bamboo_wood_button.click_off";
  }
  return pressed ? "minecraft:block.wooden_button.click_on"
                 : "minecraft:block.wooden_button.click_off";
}

inline std::string_view pressurePlateSoundId(const BlockState &state,
                                             bool pressed) {
  if (state.is(Blocks::STONE_PRESSURE_PLATE) ||
      state.is(Blocks::POLISHED_BLACKSTONE_PRESSURE_PLATE)) {
    return pressed ? "minecraft:block.stone_pressure_plate.click_on"
                   : "minecraft:block.stone_pressure_plate.click_off";
  }
  if (state.is(Blocks::LIGHT_WEIGHTED_PRESSURE_PLATE) ||
      state.is(Blocks::HEAVY_WEIGHTED_PRESSURE_PLATE)) {
    return pressed ? "minecraft:block.metal_pressure_plate.click_on"
                   : "minecraft:block.metal_pressure_plate.click_off";
  }
  if (state.is(Blocks::CHERRY_PRESSURE_PLATE)) {
    return pressed ? "minecraft:block.cherry_wood_pressure_plate.click_on"
                   : "minecraft:block.cherry_wood_pressure_plate.click_off";
  }
  if (state.is(Blocks::CRIMSON_PRESSURE_PLATE) ||
      state.is(Blocks::WARPED_PRESSURE_PLATE)) {
    return pressed ? "minecraft:block.nether_wood_pressure_plate.click_on"
                   : "minecraft:block.nether_wood_pressure_plate.click_off";
  }
  if (state.is(Blocks::BAMBOO_PRESSURE_PLATE)) {
    return pressed ? "minecraft:block.bamboo_wood_pressure_plate.click_on"
                   : "minecraft:block.bamboo_wood_pressure_plate.click_off";
  }
  return pressed ? "minecraft:block.wooden_pressure_plate.click_on"
                 : "minecraft:block.wooden_pressure_plate.click_off";
}

template <class W, class E = std::nullptr_t>
inline void pressurePlateApplySignal(W &world, Pos pos, const BlockState &state,
                                     E *sourceEntity, int oldSignal,
                                     int signal) {
  if (oldSignal != signal) {
    const bool weighted = state.is(Blocks::LIGHT_WEIGHTED_PRESSURE_PLATE) ||
                          state.is(Blocks::HEAVY_WEIGHTED_PRESSURE_PLATE);
    const BlockState next =
        weighted ? state.with(PropertyKind::Power,
                              static_cast<std::uint8_t>(signal))
                 : state.with(PropertyKind::Powered,
                              signal > 0 ? std::uint8_t{1} : std::uint8_t{0});
    if (!writeSignal(world, pos, next, 2, &signal))
      return;
    pressurePlateUpdateNeighbours(world, pos, next);
    if (oldSignal == 0 && signal > 0) {
      RedstoneWorldTraits<W>::playSound(world, pressurePlateSoundId(next, true),
                                        pos, 1.0f, 1.0f);
      if constexpr (std::is_same_v<E, std::nullptr_t>) {
        RedstoneWorldTraits<W>::gameEvent(
            world, RedstoneGameEvent::BlockActivate, pos);
      } else {
        RedstoneWorldTraits<W>::gameEvent(
            world, RedstoneGameEvent::BlockActivate, pos, sourceEntity);
      }
    } else if (oldSignal > 0 && signal == 0) {
      RedstoneWorldTraits<W>::playSound(
          world, pressurePlateSoundId(next, false), pos, 1.0f, 1.0f);
      if constexpr (std::is_same_v<E, std::nullptr_t>) {
        RedstoneWorldTraits<W>::gameEvent(
            world, RedstoneGameEvent::BlockDeactivate, pos);
      } else {
        RedstoneWorldTraits<W>::gameEvent(
            world, RedstoneGameEvent::BlockDeactivate, pos, sourceEntity);
      }
    }
  }
  if (signal > 0)
    world.scheduleTick(pos, state.block(), pressurePlatePressedTime(state));
}

template <class W>
inline void buttonCheckPressed(W &world, Pos pos, const BlockState &state) {
  auto firstArrow = [&]() {
    if constexpr (requires {
                    RedstoneWorldTraits<W>::findArrowOnButton(world, Aabb{});
                  }) {
      return buttonCanBeActivatedByArrows(state)
                 ? RedstoneWorldTraits<W>::findArrowOnButton(
                       world, buttonOutlineBounds(pos, state))
                 : decltype(RedstoneWorldTraits<W>::findArrowOnButton(
                       world, Aabb{})){nullptr};
    } else {
      return buttonCanBeActivatedByArrows(state) &&
             RedstoneWorldTraits<W>::hasArrowOnButton(
                 world, buttonOutlineBounds(pos, state));
    }
  }();
  const bool shouldBePressed = static_cast<bool>(firstArrow);
  const bool wasPressed = poweredOf(state);
  if (shouldBePressed != wasPressed) {
    const BlockState next = state.with(
        PropertyKind::Powered,
        shouldBePressed ? std::uint8_t{1} : std::uint8_t{0});
    if (!writeSignal(world, pos, next, 3))
      return;
    faceAttachedUpdateNeighbours(world, pos, state);
    RedstoneWorldTraits<W>::playSound(
        world, buttonSoundId(next, shouldBePressed), pos, 1.0f, 1.0f);
    if constexpr (std::is_pointer_v<decltype(firstArrow)>) {
      RedstoneWorldTraits<W>::gameEvent(world,
                                        shouldBePressed
                                            ? RedstoneGameEvent::BlockActivate
                                            : RedstoneGameEvent::BlockDeactivate,
                                        pos, firstArrow);
    } else {
      RedstoneWorldTraits<W>::gameEvent(world,
                                        shouldBePressed
                                            ? RedstoneGameEvent::BlockActivate
                                            : RedstoneGameEvent::BlockDeactivate,
                                        pos);
    }
  }
  if (shouldBePressed)
    world.scheduleTick(pos, state.block(), buttonPressedTime(state));
}

inline bool tripWireShouldConnectTo(const BlockState &blockState,
                                    Direction direction) {
  if (blockState.is(Blocks::TRIPWIRE_HOOK))
    return redstone_sim::directionOf(blockState) == opposite(direction);
  return blockState.is(Blocks::TRIPWIRE);
}

template <class W>
inline void tripWireUpdateSource(W &world, Pos pos, const BlockState &state) {
  for (Direction dir : {Direction::South, Direction::West}) {
    Pos p = pos;
    for (int i = 1; i < 42; ++i) {
      p = p.relative(dir);
      const BlockState s = world.getBlock(p);
      if (s.is(Blocks::TRIPWIRE_HOOK)) {
        if (redstone_sim::directionOf(s) == opposite(dir)) {
          RedstoneWorldTraits<W>::tripWireHookCalculateState(
              world, p, s, /*isBeingDestroyed=*/false,
              /*canUpdate=*/true, i, state);
        }
        break;
      }
      if (!s.is(Blocks::TRIPWIRE))
        break;
    }
  }
}

template <class W>
inline bool checkTripwireBox(W &world, Pos pos, const BlockState &state) {
  Aabb box{pos.x + 0.0, pos.y + 0.0, pos.z + 0.0,
           pos.x + 1.0, pos.y + 0.5, pos.z + 1.0};
  const VoxelShape shape = outlineShape(state);
  if (!shape.empty()) {
    box = Aabb{pos.x + shape[0].x0 / 16.0, pos.y + shape[0].y0 / 16.0,
               pos.z + shape[0].z0 / 16.0, pos.x + shape[0].x1 / 16.0,
               pos.y + shape[0].y1 / 16.0, pos.z + shape[0].z1 / 16.0};
  }
  return RedstoneWorldTraits<W>::hasTripwireEntity(world, box);
}

template <class W, class E = std::nullptr_t>
inline void checkTripwirePressed(W &world, Pos pos, const BlockState &state,
                                 E *singleEntity) {
  const bool wasPowered = propertyValue(state, PropertyKind::Powered, 0) != 0;
  bool shouldPower = false;
  if constexpr (!std::is_same_v<E, std::nullptr_t>) {
    if (singleEntity != nullptr) {
      shouldPower =
          !singleEntity->isRemoved() &&
          !RedstoneWorldTraits<W>::entityIsIgnoringBlockTriggers(*singleEntity);
    } else {
      shouldPower = checkTripwireBox(world, pos, state);
    }
  } else {
    shouldPower = checkTripwireBox(world, pos, state);
  }
  BlockState next = state;
  if (shouldPower != wasPowered) {
    next = state.with(PropertyKind::Powered,
                      shouldPower ? std::uint8_t{1} : std::uint8_t{0});
    world.setBlock(pos, next, 3);
    tripWireUpdateSource(world, pos, next);
  }
  if (shouldPower)
    world.scheduleTick(pos, Blocks::TRIPWIRE, 10);
}

inline float tripwireDetachPitchUnit(Pos pos, std::int64_t gameTime) noexcept {
  std::uint64_t x =
      static_cast<std::uint64_t>(static_cast<std::uint32_t>(pos.x)) |
      (static_cast<std::uint64_t>(static_cast<std::uint32_t>(pos.y)) << 21) |
      (static_cast<std::uint64_t>(static_cast<std::uint32_t>(pos.z)) << 42);
  x ^= static_cast<std::uint64_t>(gameTime) * 0x9E3779B97F4A7C15ULL;
  x = (x ^ (x >> 30)) * 0xBF58476D1CE4E5B9ULL;
  x = (x ^ (x >> 27)) * 0x94D049BB133111EBULL;
  x ^= (x >> 31);
  return static_cast<float>((x >> 40) & 0xFFFFFFu) /
         static_cast<float>(1u << 24);
}

template <class W>
inline void emitTripwireHookState(W &world, Pos pos, bool attached,
                                  bool powered, bool wasAttached,
                                  bool wasPowered) {
  if (powered && !wasPowered) {
    RedstoneWorldTraits<W>::playSound(world, "minecraft:block.tripwire.click_on",
                                      pos, 0.4f, 0.6f);
    RedstoneWorldTraits<W>::gameEvent(world, RedstoneGameEvent::BlockActivate,
                                      pos);
  } else if (!powered && wasPowered) {
    RedstoneWorldTraits<W>::playSound(
        world, "minecraft:block.tripwire.click_off", pos, 0.4f, 0.5f);
    RedstoneWorldTraits<W>::gameEvent(world, RedstoneGameEvent::BlockDeactivate,
                                      pos);
  } else if (attached && !wasAttached) {
    RedstoneWorldTraits<W>::playSound(world, "minecraft:block.tripwire.attach",
                                      pos, 0.4f, 0.7f);
    RedstoneWorldTraits<W>::gameEvent(world, RedstoneGameEvent::BlockAttach,
                                      pos);
  } else if (!attached && wasAttached) {
    const float pitch =
        1.2f / (tripwireDetachPitchUnit(pos, world.gameTime()) * 0.2f + 0.9f);
    RedstoneWorldTraits<W>::playSound(world, "minecraft:block.tripwire.detach",
                                      pos, 0.4f, pitch);
    RedstoneWorldTraits<W>::gameEvent(world, RedstoneGameEvent::BlockDetach,
                                      pos);
  }
}

template <class W>
inline void tripWireHookNotifyNeighbors(W &world, const Block &block, Pos pos,
                                        Direction dir) {
  const Direction front = opposite(dir);
  world.updateNeighborsAt(pos, block);
  world.updateNeighborsAt(pos.relative(front), block);
}

template <class W>
inline void tripWireHookOnRemoved(const BlockState &state, W &world, Pos pos) {
  const bool attached = propertyValue(state, PropertyKind::Attached, 0) != 0;
  const bool powered = propertyValue(state, PropertyKind::Powered, 0) != 0;
  if (attached || powered) {
    RedstoneWorldTraits<W>::tripWireHookCalculateState(
        world, pos, state, /*isBeingDestroyed=*/true,
        /*canUpdate=*/false, -1, std::nullopt);
  }
  if (powered) {
    tripWireHookNotifyNeighbors(world, state.block(), pos,
                                redstone_sim::directionOf(state));
  }
}

} // namespace controls_detail

template <class W>
inline bool leverCanAttachT(W &world, Pos pos, const BlockState &state) {
  const Direction dir = opposite(faceAttachedConnectedDirection(state));
  const Pos rel = pos.relative(dir);
  return RedstoneWorldTraits<W>::faceSturdy(
      world, rel, world.getBlock(rel), opposite(dir), SupportType::Full);
}

template <class W, class E = std::nullptr_t>
inline bool leverUseT(W &world, Pos pos, const BlockState &state,
                      E *source = nullptr) {
  (void)source;
  if (!state.is(Blocks::LEVER))
    return false;
  const BlockState next =
      state.with(PropertyKind::Powered,
                 poweredOf(state) ? std::uint8_t{0} : std::uint8_t{1});
  if (!writeSignal(world, pos, next, 3))
    return false;
  controls_detail::faceAttachedUpdateNeighbours(world, pos, next);
  RedstoneWorldTraits<W>::playSound(world, "minecraft:block.lever.click", pos,
                                    0.3f, poweredOf(next) ? 0.6f : 0.5f);
  RedstoneWorldTraits<W>::gameEvent(world,
                                    poweredOf(next)
                                        ? RedstoneGameEvent::BlockActivate
                                        : RedstoneGameEvent::BlockDeactivate,
                                    pos);
  return true;
}

template <class W, class E = std::nullptr_t>
inline bool buttonUseT(W &world, Pos pos, const BlockState &state,
                       E *source = nullptr) {
  if (!state.block().isButton() || poweredOf(state))
    return false;
  const BlockState next = state.with(PropertyKind::Powered, std::uint8_t{1});
  if (!writeSignal(world, pos, next, 3))
    return false;
  controls_detail::faceAttachedUpdateNeighbours(world, pos, next);
  world.scheduleTick(pos, next.block(), controls_detail::buttonPressedTime(next));
  const std::optional<int> excludePlayer =
      RedstoneWorldTraits<W>::excludePlayerId(source);
  RedstoneWorldTraits<W>::playSound(world,
                                    controls_detail::buttonSoundId(next, true),
                                    pos, 1.0f, 1.0f, excludePlayer);
  RedstoneWorldTraits<W>::gameEvent(world, RedstoneGameEvent::BlockActivate,
                                    pos, source);
  return true;
}

template <class W> inline bool pressurePlateCanSurviveT(W &world, Pos pos) {
  const Pos below = pos.relative(Direction::Down);
  const BlockState belowState = world.getBlock(below);
  return RedstoneWorldTraits<W>::faceSturdy(
             world, below, belowState, Direction::Up, SupportType::Rigid) ||
         RedstoneWorldTraits<W>::faceSturdy(
             world, below, belowState, Direction::Up, SupportType::Center);
}

template <class W>
inline void targetHitT(W &world, Pos pos, const BlockState &state, int power,
                       int duration = 8) {
  if (!state.is(Blocks::TARGET))
    return;
  const int clamped = std::clamp(power, 0, 15);
  if (!writeSignal(world, pos, state.with(PropertyKind::Power,
                                          static_cast<std::uint8_t>(clamped)), 3))
    return;
  world.scheduleTick(pos, state.block(), duration);
}

template <class W>
inline void leverAffectRemovalT(W &world, Pos pos, const BlockState &state,
                                bool movedByPiston) {
  if (!movedByPiston && poweredOf(state))
    controls_detail::faceAttachedUpdateNeighbours(world, pos, state);
}

template <class W>
inline BlockState leverUpdateShapeT(W &world, Pos pos, const BlockState &state,
                                    Direction direction, Pos,
                                    const BlockState &) {
  if (opposite(faceAttachedConnectedDirection(state)) == direction &&
      !leverCanAttachT(world, pos, state))
    return airState();
  return state;
}

template <class W>
inline void buttonAffectRemovalT(W &world, Pos pos, const BlockState &state,
                                 bool movedByPiston) {
  if (!movedByPiston && poweredOf(state))
    controls_detail::faceAttachedUpdateNeighbours(world, pos, state);
}

template <class W>
inline BlockState buttonUpdateShapeT(W &world, Pos pos, const BlockState &state,
                                     Direction direction, Pos,
                                     const BlockState &) {
  if (opposite(faceAttachedConnectedDirection(state)) == direction &&
      !leverCanAttachT(world, pos, state))
    return airState();
  return state;
}

template <class W>
inline void buttonTickT(W &world, Pos pos, const BlockState &state) {
  if (poweredOf(state))
    controls_detail::buttonCheckPressed(world, pos, state);
}

template <class W, class E>
inline void buttonEntityInsideT(W &world, Pos pos, const BlockState &state,
                                E &) {
  if (controls_detail::buttonCanBeActivatedByArrows(state) && !poweredOf(state))
    controls_detail::buttonCheckPressed(world, pos, state);
}

template <class W>
inline void targetOnPlaceT(W &world, Pos pos, const BlockState &state,
                           const BlockState &oldState, bool) {
  if (!oldState.sameBlock(state) &&
      propertyValue(state, PropertyKind::Power) > 0 &&
      !world.hasScheduledTick(pos, state.block())) {
    world.setBlock(pos, state.with(PropertyKind::Power, std::uint8_t{0}), 18);
  }
}

template <class W>
inline void targetTickT(W &world, Pos pos, const BlockState &state) {
  if (propertyValue(state, PropertyKind::Power) != 0)
    world.setBlock(pos, state.with(PropertyKind::Power, std::uint8_t{0}), 3);
}

template <class W>
inline void pressurePlateAffectRemovalT(W &world, Pos pos,
                                        const BlockState &state,
                                        bool movedByPiston) {
  if (!movedByPiston && pressurePlateSignalOf(state) > 0)
    controls_detail::pressurePlateUpdateNeighbours(world, pos, state);
}

template <class W>
inline BlockState pressurePlateUpdateShapeT(W &world, Pos pos,
                                            const BlockState &state,
                                            Direction direction, Pos,
                                            const BlockState &) {
  if (direction == Direction::Down && !pressurePlateCanSurviveT(world, pos))
    return airState();
  return state;
}

template <class W>
inline void pressurePlateTickT(W &world, Pos pos, const BlockState &state) {
  const int oldSignal = pressurePlateSignalOf(state);
  if (oldSignal <= 0)
    return;
  const int signal =
      controls_detail::pressurePlateComputeSignalStrength(world, pos, state);
  controls_detail::pressurePlateApplySignal(
      world, pos, state, static_cast<std::nullptr_t *>(nullptr), oldSignal,
      signal);
}

template <class W, class E>
inline void pressurePlateEntityInsideT(W &world, Pos pos,
                                       const BlockState &state, E &entity) {
  if (RedstoneWorldTraits<W>::entityIsSpectator(entity) ||
      RedstoneWorldTraits<W>::entityIsIgnoringBlockTriggers(entity))
    return;
  const int oldSignal = pressurePlateSignalOf(state);
  if (oldSignal > 0)
    return;
  const int signal =
      controls_detail::pressurePlateComputeSignalStrength(world, pos, state);
  controls_detail::pressurePlateApplySignal(world, pos, state, &entity,
                                            oldSignal, signal);
}

template <class W>
inline BlockState tripWirePlacementStateT(const W &world, Pos pos) {
  return Blocks::TRIPWIRE.defaultState()
      .with("north",
            controls_detail::tripWireShouldConnectTo(
                world.getBlock(pos.relative(Direction::North)), Direction::North)
                ? "true"
                : "false")
      .with("east",
            controls_detail::tripWireShouldConnectTo(
                world.getBlock(pos.relative(Direction::East)), Direction::East)
                ? "true"
                : "false")
      .with("south",
            controls_detail::tripWireShouldConnectTo(
                world.getBlock(pos.relative(Direction::South)), Direction::South)
                ? "true"
                : "false")
      .with("west",
            controls_detail::tripWireShouldConnectTo(
                world.getBlock(pos.relative(Direction::West)), Direction::West)
                ? "true"
                : "false");
}

template <class W>
inline void tripWireOnPlaceT(W &world, Pos pos, const BlockState &state,
                             const BlockState &oldState, bool) {
  if (!oldState.sameBlock(state))
    controls_detail::tripWireUpdateSource(world, pos, state);
}

template <class W>
inline void tripWireAffectRemovalT(W &world, Pos pos, const BlockState &state,
                                   bool movedByPiston) {
  if (!movedByPiston) {
    controls_detail::tripWireUpdateSource(
        world, pos, state.with(PropertyKind::Powered, std::uint8_t{1}));
  }
}

template <class W>
inline BlockState tripWireUpdateShapeT(W &, Pos, const BlockState &state,
                                       Direction direction, Pos,
                                       const BlockState &neighbor) {
  if (direction == Direction::North || direction == Direction::South ||
      direction == Direction::West || direction == Direction::East) {
    return state.with(
        directionName(direction),
        controls_detail::tripWireShouldConnectTo(neighbor, direction) ? "true"
                                                                      : "false");
  }
  return state;
}

template <class W, class E>
inline void tripWireEntityInsideT(W &world, Pos pos, const BlockState &state,
                                  E &entity) {
  if (RedstoneWorldTraits<W>::entityIsIgnoringBlockTriggers(entity) ||
      propertyValue(state, PropertyKind::Powered, 0) != 0) {
    return;
  }
  controls_detail::checkTripwirePressed(world, pos, state, &entity);
}

template <class W>
inline void tripWireTickT(W &world, Pos pos, const BlockState &state) {
  if (propertyValue(state, PropertyKind::Powered, 0) != 0)
    controls_detail::checkTripwirePressed(
        world, pos, state, static_cast<std::nullptr_t *>(nullptr));
}

template <class W>
inline void tripWireHookCalculateStateT(
    W &world, Pos pos, const BlockState &state, bool isBeingDestroyed,
    bool canUpdate, int wireSource,
    const std::optional<BlockState> &wireSourceState) {
  if (!state.hasProperty("facing"))
    return;
  const Direction direction = redstone_sim::directionOf(state);
  if (!isHorizontal(direction))
    return;
  const bool wasAttached = propertyValue(state, PropertyKind::Attached, 0) != 0;
  const bool wasPowered = propertyValue(state, PropertyKind::Powered, 0) != 0;
  const Block &block = state.block();
  bool attached = !isBeingDestroyed;
  bool powered = false;
  int receiverPos = 0;
  std::array<std::optional<BlockState>, 42> wireStates{};
  const auto step = [&pos, direction](int n) {
    Pos p = pos;
    for (int k = 0; k < n; ++k)
      p = p.relative(direction);
    return p;
  };

  for (int i = 1; i < 42; ++i) {
    const Pos testPos = step(i);
    BlockState wireState = world.getBlock(testPos);
    if (wireState.is(Blocks::TRIPWIRE_HOOK)) {
      if (redstone_sim::directionOf(wireState) == opposite(direction))
        receiverPos = i;
      break;
    }
    if (!wireState.is(Blocks::TRIPWIRE) && i != wireSource) {
      wireStates[static_cast<std::size_t>(i)].reset();
      attached = false;
    } else {
      if (i == wireSource && wireSourceState.has_value())
        wireState = *wireSourceState;
      const bool wireArmed =
          propertyValue(wireState, PropertyKind::Disarmed, 0) == 0;
      const bool wirePowered =
          propertyValue(wireState, PropertyKind::Powered, 0) != 0;
      powered |= wireArmed && wirePowered;
      wireStates[static_cast<std::size_t>(i)] = wireState;
      if (i == wireSource) {
        world.scheduleTick(pos, block, 10);
        attached &= wireArmed;
      }
    }
  }

  attached = attached && receiverPos > 1;
  powered = powered && attached;
  const BlockState newState =
      block.defaultState()
          .with(PropertyKind::Attached,
                attached ? std::uint8_t{1} : std::uint8_t{0})
          .with(PropertyKind::Powered,
                powered ? std::uint8_t{1} : std::uint8_t{0});
  if (receiverPos > 0) {
    const Pos testPos = step(receiverPos);
    const Direction oppositeDir = opposite(direction);
    world.setBlock(
        testPos,
        newState.with(PropertyKind::Facing,
                      static_cast<std::uint8_t>(oppositeDir)),
        3);
    controls_detail::tripWireHookNotifyNeighbors(world, block, testPos,
                                                 oppositeDir);
    if (!world.getBlock(pos).is(Blocks::TRIPWIRE_HOOK)) {
      controls_detail::tripWireHookOnRemoved(newState, world, pos);
      return;
    }
    controls_detail::emitTripwireHookState(world, testPos, attached, powered,
                                           wasAttached, wasPowered);
  }
  controls_detail::emitTripwireHookState(world, pos, attached, powered,
                                         wasAttached, wasPowered);
  if (!isBeingDestroyed) {
    world.setBlock(pos,
                   newState.with(PropertyKind::Facing,
                                 static_cast<std::uint8_t>(direction)),
                   3);
    if (canUpdate)
      controls_detail::tripWireHookNotifyNeighbors(world, block, pos,
                                                   direction);
  }
  if (wasAttached != attached) {
    for (int i = 1; i < receiverPos; ++i) {
      const auto &wireData = wireStates[static_cast<std::size_t>(i)];
      if (!wireData.has_value())
        continue;
      const Pos testPos = step(i);
      const BlockState testPosState = world.getBlock(testPos);
      if (testPosState.is(Blocks::TRIPWIRE) ||
          testPosState.is(Blocks::TRIPWIRE_HOOK)) {
        world.setBlock(testPos,
                       wireData->with(PropertyKind::Attached,
                                      attached ? std::uint8_t{1}
                                               : std::uint8_t{0}),
                       3);
      }
    }
  }
}

template <class W>
inline bool tripWireHookCanSurviveT(W &world, Pos pos, const BlockState &state) {
  const Direction dir = redstone_sim::directionOf(state);
  if (!isHorizontal(dir))
    return false;
  const Pos rel = pos.relative(opposite(dir));
  return RedstoneWorldTraits<W>::faceSturdy(world, rel, world.getBlock(rel),
                                            dir, SupportType::Full);
}

template <class W>
inline BlockState tripWireHookUpdateShapeT(W &world, Pos pos,
                                           const BlockState &state,
                                           Direction direction, Pos,
                                           const BlockState &) {
  if (opposite(direction) == redstone_sim::directionOf(state) &&
      !tripWireHookCanSurviveT(world, pos, state)) {
    return airState();
  }
  return state;
}

template <class W>
inline void tripWireHookSetPlacedByT(W &world, Pos pos,
                                     const BlockState &state) {
  RedstoneWorldTraits<W>::tripWireHookCalculateState(
      world, pos, state, /*isBeingDestroyed=*/false,
      /*canUpdate=*/false, -1, std::nullopt);
}

template <class W>
inline void tripWireHookAffectRemovalT(W &world, Pos pos,
                                       const BlockState &state,
                                       bool movedByPiston) {
  if (!movedByPiston)
    controls_detail::tripWireHookOnRemoved(state, world, pos);
}

template <class W>
inline void tripWireHookTickT(W &world, Pos pos, const BlockState &state) {
  RedstoneWorldTraits<W>::tripWireHookCalculateState(
      world, pos, state, /*isBeingDestroyed=*/false,
      /*canUpdate=*/true, -1, std::nullopt);
}

template <class W, class E>
inline void redstoneOreStepOnT(W &world, Pos pos, const BlockState &state,
                               E &entity) {
  if (RedstoneWorldTraits<W>::entityIsShiftKeyDown(entity))
    return;
  if (state.getView("lit") != "true") {
    world.setBlock(pos, state.with(PropertyKind::Lit, std::uint8_t{1}), 3);
  }
}

template <class W>
inline void redstoneOreTickT(W &world, Pos pos, const BlockState &state) {
  if (state.getView("lit") == "true")
    world.setBlock(pos, state.with(PropertyKind::Lit, std::uint8_t{0}), 3);
}

template <class W>
inline bool alwaysSignalSourceT(const W &, const BlockState &) {
  return true;
}

template <class W>
inline int poweredFullSignalT(const W &, Pos, const BlockState &state,
                              Direction) {
  return poweredOf(state) ? 15 : 0;
}

template <class W>
inline int faceAttachedGetDirectSignalT(const W &, Pos, const BlockState &st,
                                        Direction d) {
  return (poweredOf(st) && faceAttachedConnectedDirection(st) == d) ? 15 : 0;
}

template <class W>
inline int pressurePlateGetSignalT(const W &, Pos, const BlockState &st,
                                   Direction) {
  return pressurePlateSignalOf(st);
}

template <class W>
inline int pressurePlateGetDirectSignalT(const W &, Pos, const BlockState &st,
                                         Direction d) {
  return d == Direction::Up ? pressurePlateSignalOf(st) : 0;
}

template <class W>
inline int powerPropertyGetSignalT(const W &, Pos, const BlockState &state,
                                   Direction) {
  return static_cast<int>(propertyValue(state, PropertyKind::Power));
}

template <class W>
inline int tripWireHookGetDirectSignalT(const W &, Pos, const BlockState &st,
                                        Direction d) {
  return (poweredOf(st) && redstone_sim::directionOf(st) == d) ? 15 : 0;
}

} // namespace tuff::redstone_sim
