#pragma once
// 独立红石元件与信号系统公共基础（零 World / Entity / Fluid / GameEvent / tuff_core 依赖）：
// 提供红石粉连接常量、Java BlockPos 哈希、方向旋转与属性快速访问器、
// 计划刻优先级常量、火把烧毁记录结构，以及宿主世界适配特征 `RedstoneWorldTraits<W>`。
#include "tuff/core/geometry.hpp"
#include "tuff/core/pos.hpp"
#include "tuff/simulation/shapes_core.hpp"
#include "tuff/world/block/block.hpp"

#include <array>
#include <cstdint>
#include <optional>
#include <string_view>

namespace tuff::redstone_sim {

inline constexpr std::uint8_t kWireNone = 0;
inline constexpr std::uint8_t kWireSide = 5;
inline constexpr std::uint8_t kWireUp = 6;

inline constexpr std::array<Direction, 4> kHorizontalOrder{
    Direction::North, Direction::East, Direction::South, Direction::West};
inline constexpr std::array<Direction, 6> kAllDirections{
    Direction::Down,  Direction::Up,   Direction::North,
    Direction::South, Direction::West, Direction::East};

inline constexpr int kTickPriorityExtremelyHigh = -3;
inline constexpr int kTickPriorityVeryHigh = -2;
inline constexpr int kTickPriorityHigh = -1;
inline constexpr int kTickPriorityNormal = 0;

struct GridTorchToggle {
  Pos pos{};
  std::int64_t when = 0;
};

enum class RedstoneGameEvent : std::uint8_t {
  BlockActivate = 0,
  BlockDeactivate = 1,
  BlockOpen = 2,
  BlockClose = 3,
  BlockAttach = 4,
  BlockDetach = 5,
};

inline constexpr std::uint32_t javaBlockPosHash(Pos p) noexcept {
  const std::uint32_t x = static_cast<std::uint32_t>(p.x);
  const std::uint32_t y = static_cast<std::uint32_t>(p.y);
  const std::uint32_t z = static_cast<std::uint32_t>(p.z);
  const std::uint32_t h = (y + z * 31u) * 31u + x;
  return h ^ (h >> 16);
}

inline bool isHorizontal(Direction d) noexcept {
  return d == Direction::North || d == Direction::South ||
         d == Direction::East || d == Direction::West;
}

inline Direction clockWise(Direction d) noexcept {
  switch (d) {
  case Direction::North:
    return Direction::East;
  case Direction::East:
    return Direction::South;
  case Direction::South:
    return Direction::West;
  case Direction::West:
    return Direction::North;
  default:
    return d;
  }
}

inline Direction counterClockWise(Direction d) noexcept {
  switch (d) {
  case Direction::North:
    return Direction::West;
  case Direction::West:
    return Direction::South;
  case Direction::South:
    return Direction::East;
  case Direction::East:
    return Direction::North;
  default:
    return d;
  }
}

inline int directionAxis(Direction d) noexcept {
  if (d == Direction::Up || d == Direction::Down)
    return 1;
  if (d == Direction::East || d == Direction::West)
    return 0;
  return 2;
}

inline Direction directionOf(const BlockState &state,
                             Direction fallback = Direction::North) {
  return static_cast<Direction>(
      facingOf(state, static_cast<Facing>(fallback)));
}

inline PropertyKind wireSideProperty(Direction d) noexcept {
  switch (d) {
  case Direction::North:
    return PropertyKind::WallNorth;
  case Direction::East:
    return PropertyKind::WallEast;
  case Direction::South:
    return PropertyKind::WallSouth;
  case Direction::West:
    return PropertyKind::WallWest;
  default:
    return PropertyKind::WallNorth;
  }
}

inline std::uint8_t wireSideOf(const BlockState &state, Direction d) {
  return static_cast<std::uint8_t>(propertyValue(state, wireSideProperty(d)));
}

inline bool isWireConnected(const BlockState &state, Direction d) {
  return wireSideOf(state, d) != kWireNone;
}

inline int wirePowerOf(const BlockState &state) {
  return static_cast<int>(propertyValue(state, PropertyKind::Power));
}

inline Direction faceAttachedConnectedDirection(const BlockState &state) {
  const auto face = propertyValue(state, PropertyKind::Face, 1);
  if (face == 0)
    return Direction::Up;
  if (face == 2)
    return Direction::Down;
  return static_cast<Direction>(
      facingOf(state, static_cast<Facing>(Direction::North)));
}

inline int pressurePlateSignalOf(const BlockState &state) {
  if (state.is(Blocks::LIGHT_WEIGHTED_PRESSURE_PLATE) ||
      state.is(Blocks::HEAVY_WEIGHTED_PRESSURE_PLATE))
    return static_cast<int>(propertyValue(state, PropertyKind::Power));
  return poweredOf(state) ? 15 : 0;
}

inline bool isDiodeBlock(const BlockState &state) noexcept {
  return state.is(Blocks::REPEATER) || state.is(Blocks::COMPARATOR);
}

template <class W>
inline void tripWireHookCalculateStateT(
    W &world, Pos pos, const BlockState &state, bool isBeingDestroyed = false,
    bool canUpdate = false, int wireSource = -1,
    const std::optional<BlockState> &wireSourceState = std::nullopt);

template <class W> struct RedstoneWorldTraits {
  static void dropBlockLoot(W &, Pos, const BlockState &) noexcept {}

  static void playSound(W &, std::string_view, Pos, float, float,
                        std::optional<int> = std::nullopt) noexcept {}

  template <class E = std::nullptr_t>
  static void gameEvent(W &, RedstoneGameEvent, Pos, E * = nullptr) noexcept {}

  static void levelEventTorchBurnout(W &, Pos) noexcept {}

  static void scheduleWaterTick(W &, Pos) noexcept {}

  static void ensureComparatorBlockEntity(W &, Pos, const BlockState &) noexcept {
  }

  static bool faceSturdy(W &w, Pos pos, const BlockState &state, Direction dir,
                         SupportType type = SupportType::Full) {
    return tuff::faceSturdyT(w, pos, state, dir, type);
  }

  static bool isSignalSource(const W &w, const BlockState &state) {
    return w.isSignalSource(state);
  }

  static bool hasAnalogOutputSignal(const W &w, const BlockState &state) {
    return w.hasAnalogOutputSignal(state);
  }

  static int getAnalogOutputSignal(W &w, Pos pos, const BlockState &state,
                                   Direction dir) {
    return w.getAnalogOutputSignal(pos, state, dir);
  }

  static int itemFrameAnalogOutput(W &, Pos, Direction) noexcept { return -1; }

  static int countPressurePlateEntities(W &w, const Aabb &box, bool mobsOnly) {
    int count = 0;
    for (auto *e : w.entitiesIn(box)) {
      if (!e || e->isRemoved())
        continue;
      if constexpr (requires { e->isSpectator(); }) {
        if (e->isSpectator())
          continue;
      }
      if constexpr (requires { e->isIgnoringBlockTriggers(); }) {
        if (e->isIgnoringBlockTriggers())
          continue;
      }
      if (mobsOnly) {
        if constexpr (requires { e->isLiving(); }) {
          if (!e->isLiving())
            continue;
        } else {
          continue;
        }
      }
      ++count;
    }
    return count;
  }

  static bool hasArrowOnButton(W &w, const Aabb &box) {
    for (auto *e : w.entitiesIn(box)) {
      if (!e || e->isRemoved())
        continue;
      if constexpr (requires { e->isArrow(); }) {
        if (e->isArrow() && e->boundingBox().intersects(box))
          return true;
      }
    }
    return false;
  }

  static bool hasTripwireEntity(W &w, const Aabb &box) {
    for (auto *e : w.entitiesIn(box)) {
      if (!e || e->isRemoved())
        continue;
      if constexpr (requires { e->isSpectator(); }) {
        if (e->isSpectator())
          continue;
      }
      if constexpr (requires { e->isIgnoringBlockTriggers(); }) {
        if (e->isIgnoringBlockTriggers())
          continue;
      }
      if (e->boundingBox().intersects(box))
        return true;
    }
    return false;
  }

  static void tripWireHookCalculateState(
      W &world, Pos pos, const BlockState &state, bool isBeingDestroyed,
      bool canUpdate, int wireSource,
      const std::optional<BlockState> &wireSourceState) {
    tripWireHookCalculateStateT(world, pos, state, isBeingDestroyed, canUpdate,
                                wireSource, wireSourceState);
  }

  template <class E>
  static bool entityIsSpectator(const E &entity) noexcept {
    if constexpr (requires { entity.isSpectator(); }) {
      return entity.isSpectator();
    } else {
      (void)entity;
      return false;
    }
  }

  template <class E>
  static bool entityIsIgnoringBlockTriggers(const E &entity) noexcept {
    if constexpr (requires { entity.isIgnoringBlockTriggers(); }) {
      return entity.isIgnoringBlockTriggers();
    } else {
      (void)entity;
      return false;
    }
  }

  template <class E>
  static bool entityIsShiftKeyDown(const E &entity) noexcept {
    if constexpr (requires { entity.isShiftKeyDown(); }) {
      return entity.isShiftKeyDown();
    } else {
      (void)entity;
      return false;
    }
  }

  template <class E>
  static std::optional<int> excludePlayerId(const E *source) noexcept {
    if constexpr (requires { source->isPlayer(); source->id; }) {
      return (source && source->isPlayer()) ? std::optional<int>(source->id)
                                            : std::nullopt;
    } else {
      (void)source;
      return std::nullopt;
    }
  }
};

// A host may veto a signal write before the follow-up sounds, notifications
// and scheduled ticks. Preserve the existing unrestricted path for other hosts.
template <class W>
inline bool writeSignal(W &world, Pos pos, BlockState state, int flags,
                        int *strength = nullptr) {
  if constexpr (requires { RedstoneWorldTraits<W>::writeSignal(
                    world, pos, state, flags, strength); })
    return RedstoneWorldTraits<W>::writeSignal(world, pos, state, flags, strength);
  world.setBlock(pos, state, flags);
  return true;
}

template <class W>
inline void dropAndRemoveBlock(W &world, Pos pos, const BlockState &state) {
  if constexpr (requires { RedstoneWorldTraits<W>::dropAndRemove(
                    world, pos, state); }) {
    RedstoneWorldTraits<W>::dropAndRemove(world, pos, state);
  } else {
    RedstoneWorldTraits<W>::dropBlockLoot(world, pos, state);
    world.removeBlock(pos, false);
  }
}

} // namespace tuff::redstone_sim
