#pragma once
// 独立幽匿家族模拟模板核心（零 World / Entity / BlockEntity / GameEvent / tuff_core 依赖）：
// 覆盖 `SculkSensor`、`CalibratedSculkSensor`、`SculkShrieker`、`SculkCatalyst` 与
// `SculkVein` 的 26.1 放置、周期激活/冷却、拆除邻居通知、信号输出及多面体附着更新。
#include "tuff/core/pos.hpp"
#include "tuff/simulation/shapes_core.hpp"
#include "tuff/world/block/block.hpp"
#include "tuff/world/fluid/fluid.hpp"

#include <algorithm>
#include <array>
#include <cstdint>
#include <string_view>

namespace tuff::sculk_sim {

inline constexpr std::array<Direction, 6> kAllDirections{
    Direction::Down,  Direction::Up,   Direction::North,
    Direction::South, Direction::West, Direction::East};

template <class W> struct SculkWorldTraitsDefault {
  static void playSound(W &, std::string_view, Pos, float, float) noexcept {}

  static void gameEvent(W &, Pos, const BlockState &) noexcept {}

  static void updateNeighbourForOutputSignal(W &w, Pos pos,
                                             const Block &block) {
    if constexpr (requires { w.updateNeighbourForOutputSignal(pos, block); }) {
      w.updateNeighbourForOutputSignal(pos, block);
    }
  }

  static bool faceSturdy(W &w, Pos pos, const BlockState &state, Direction dir,
                         SupportType type = SupportType::Full) {
    return tuff::faceSturdyT(w, pos, state, dir, type);
  }

  static VoxelShape collisionShape(W &w, Pos pos, const BlockState &state) {
    return tuff::collisionShapeT(w, pos, state);
  }

  static void deactivateSculkSensorHook(W &, Pos, const BlockState &) noexcept {}

  static void scheduleWaterTick(W &w, Pos pos) {
    if constexpr (requires {
                    w.scheduleFluidTick(pos, FluidRef(Fluids::water()),
                                        Fluids::water().tickDelay());
                  }) {
      w.scheduleFluidTick(pos, FluidRef(Fluids::water()),
                          Fluids::water().tickDelay());
    }
  }

  static void sculkShriekerTryRespond(W &, Pos) noexcept {}

  static int sculkSensorAnalogOutput(W &, Pos, const BlockState &,
                                     Direction) noexcept {
    return 0;
  }
};

template <class W> struct SculkWorldTraits : SculkWorldTraitsDefault<W> {};

inline bool sculkSensorCanActivate(const BlockState &state) noexcept {
  return state.getView("sculk_sensor_phase", "inactive") == "inactive";
}

inline bool sculkSensorIsActive(const BlockState &state) noexcept {
  return state.getView("sculk_sensor_phase", "inactive") == "active";
}

inline bool sculkSensorIsCooldown(const BlockState &state) noexcept {
  return state.getView("sculk_sensor_phase", "inactive") == "cooldown";
}

inline int sculkSensorPowerOf(const BlockState &state) noexcept {
  return static_cast<int>(propertyValue(state, PropertyKind::Power));
}

inline float sculkSensorClickStopPitch(Pos pos,
                                       std::int64_t gameTime) noexcept {
  std::uint64_t x =
      static_cast<std::uint64_t>(static_cast<std::uint32_t>(pos.x)) |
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

template <class W>
inline void updateSculkSensorNeighborsT(W &world, Pos pos,
                                        const BlockState &state) {
  world.updateNeighborsAt(pos, state.block());
  world.updateNeighborsAt(pos.relative(Direction::Down), state.block());
}

template <class W>
inline void sculkSensorActivateT(W &world, Pos pos, const BlockState &state,
                                 int calculatedPower = 15,
                                 int vibrationFrequency = 0) {
  if (!state.is(Blocks::SCULK_SENSOR) &&
      !state.is(Blocks::CALIBRATED_SCULK_SENSOR)) {
    return;
  }
  const int activeTicks =
      state.is(Blocks::CALIBRATED_SCULK_SENSOR) ? 10 : 30;
  const int clampedPower = std::clamp(calculatedPower, 0, 15);
  world.setBlock(
      pos,
      state.with("sculk_sensor_phase", "active")
          .with(PropertyKind::Power, static_cast<std::uint8_t>(clampedPower)),
      3);
  world.scheduleTick(pos, state.block(), activeTicks);
  updateSculkSensorNeighborsT(world, pos, state);
  (void)vibrationFrequency;
}

template <class W>
inline void sculkSensorDeactivateT(W &world, Pos pos, const BlockState &state) {
  world.setBlock(pos,
                 state.with("sculk_sensor_phase", "cooldown").with("power", "0"),
                 3);
  world.scheduleTick(pos, state.block(), 10);
  updateSculkSensorNeighborsT(world, pos, state);
  SculkWorldTraits<W>::deactivateSculkSensorHook(world, pos, state);
}

template <class W>
inline void sculkSensorOnPlaceT(W &world, Pos pos, const BlockState &state,
                                const BlockState &oldState, bool) {
  if (!state.is(oldState.block()) && sculkSensorPowerOf(state) > 0 &&
      !world.hasScheduledTick(pos, state.block())) {
    world.setBlock(pos, state.with("power", "0"), 18);
  }
}

template <class W>
inline void sculkSensorTickT(W &world, Pos pos, const BlockState &state) {
  if (sculkSensorIsActive(state)) {
    sculkSensorDeactivateT(world, pos, state);
  } else if (sculkSensorIsCooldown(state)) {
    world.setBlock(pos, state.with("sculk_sensor_phase", "inactive"), 3);
    if (state.getView("waterlogged", "false") != "true") {
      SculkWorldTraits<W>::playSound(
          world, "minecraft:block.sculk_sensor.clicking_stop", pos, 1.0f,
          sculkSensorClickStopPitch(pos, world.gameTime()));
    }
  }
}

template <class W>
inline void sculkSensorAffectRemovalT(W &world, Pos pos,
                                      const BlockState &state, bool) {
  if (sculkSensorIsActive(state))
    updateSculkSensorNeighborsT(world, pos, state);
}

template <class W>
inline bool sculkSensorIsSignalSourceT(const W &, const BlockState &) {
  return true;
}

template <class W>
inline int sculkSensorGetSignalT(const W &, Pos, const BlockState &st,
                                 Direction) {
  return sculkSensorPowerOf(st);
}

template <class W>
inline int sculkSensorGetDirectSignalT(const W &, Pos, const BlockState &st,
                                       Direction d) {
  return d == Direction::Up ? sculkSensorPowerOf(st) : 0;
}

template <class W>
inline int sculkSensorGetAnalogOutputSignalT(W &world, Pos pos,
                                             const BlockState &state,
                                             Direction dir) {
  return SculkWorldTraits<W>::sculkSensorAnalogOutput(world, pos, state, dir);
}

template <class W>
inline int calibratedSculkSensorGetSignalT(const W &, Pos,
                                           const BlockState &state,
                                           Direction dir) {
  const Direction facing = static_cast<Direction>(
      facingOf(state, static_cast<Facing>(Direction::North)));
  return dir != facing ? sculkSensorPowerOf(state) : 0;
}

template <class W>
inline int calibratedSculkSensorGetDirectSignalT(const W &world, Pos pos,
                                                 const BlockState &state,
                                                 Direction dir) {
  return dir == Direction::Up
             ? calibratedSculkSensorGetSignalT(world, pos, state, dir)
             : 0;
}

template <class W>
inline void sculkShriekerTickT(W &world, Pos pos, const BlockState &state) {
  if (state.getView("shrieking", "false") == "true") {
    world.setBlock(pos, state.with("shrieking", "false"), 3);
    SculkWorldTraits<W>::sculkShriekerTryRespond(world, pos);
  }
}

template <class W>
inline void sculkCatalystTickT(W &world, Pos pos, const BlockState &state) {
  if (state.getView("bloom", "false") == "true")
    world.setBlock(pos, state.with("bloom", "false"), 3);
}

inline std::string_view sculkVeinFaceProp(Direction dir) noexcept {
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

inline bool sculkVeinHasFace(const BlockState &state, Direction dir) noexcept {
  return state.getView(sculkVeinFaceProp(dir), "false") == "true";
}

inline bool sculkVeinHasAnyFace(const BlockState &state) noexcept {
  for (Direction dir : kAllDirections) {
    if (sculk_sim::sculkVeinHasFace(state, dir))
      return true;
  }
  return false;
}

inline bool sculkVeinHasAnyVacantFace(const BlockState &state) noexcept {
  for (Direction dir : kAllDirections) {
    if (!sculk_sim::sculkVeinHasFace(state, dir))
      return true;
  }
  return false;
}

template <class W>
inline bool sculkVeinCanAttachToT(W &world, Pos pos, Direction dirToNeighbour) {
  const Pos neighbourPos = pos.relative(dirToNeighbour);
  const BlockState neighbourState = world.getBlock(neighbourPos);
  const Direction face = opposite(dirToNeighbour);
  if (SculkWorldTraits<W>::faceSturdy(world, neighbourPos, neighbourState, face,
                                      SupportType::Full)) {
    return true;
  }
  return sturdyShape(
      SculkWorldTraits<W>::collisionShape(world, neighbourPos, neighbourState),
      face, SupportType::Full);
}

template <class W>
inline bool sculkVeinCanSurviveT(W &world, Pos pos, const BlockState &state) {
  bool hasFace = false;
  for (Direction dir : kAllDirections) {
    if (sculk_sim::sculkVeinHasFace(state, dir)) {
      if (!sculkVeinCanAttachToT(world, pos, dir))
        return false;
      hasFace = true;
    }
  }
  return hasFace;
}

template <class W>
inline BlockState sculkVeinUpdateShapeT(W &world, Pos pos,
                                        const BlockState &state,
                                        Direction dirToNeighbour, Pos,
                                        const BlockState &) {
  if (waterloggedOf(state))
    SculkWorldTraits<W>::scheduleWaterTick(world, pos);
  if (!sculkVeinHasAnyFace(state))
    return Blocks::AIR.defaultState();
  if (sculk_sim::sculkVeinHasFace(state, dirToNeighbour) &&
      !sculkVeinCanAttachToT(world, pos, dirToNeighbour)) {
    const BlockState removed =
        state.with(sculkVeinFaceProp(dirToNeighbour), "false");
    return sculkVeinHasAnyFace(removed) ? removed : Blocks::AIR.defaultState();
  }
  return state;
}

} // namespace tuff::sculk_sim
