#pragma once
// 独立农作物、植物、树叶与眼花模拟公共基础（零 World / Entity / Fluid /
// GameEvent / Loot / RandomTickAccess / tuff_core 依赖）：
// 提供纯方向/标签/属性辅助，以及宿主世界适配特征 `PlantWorldTraits<W>`。
#include "tuff/core/pos.hpp"
#include "tuff/generated/tags.hpp"
#include "tuff/simulation/shapes_core.hpp"
#include "tuff/world/block/block.hpp"
#include "tuff/world/fluid/fluid.hpp"

#include <array>
#include <cstdint>
#include <optional>
#include <string_view>

namespace tuff::plant_sim {

inline constexpr std::array<Direction, 6> kAllDirections{
    Direction::Down,  Direction::Up,   Direction::North,
    Direction::South, Direction::West, Direction::East};

inline constexpr std::array<Direction, 4> kHorizontalDirections{
    Direction::North, Direction::East, Direction::South, Direction::West};

// `Direction.values()` 的固定顺序（Java `LeavesBlock.updateDistance` 专用）。
inline constexpr std::array<Direction, 6> kJavaDirectionValues{
    Direction::Down,  Direction::Up,   Direction::North,
    Direction::South, Direction::West, Direction::East};

inline std::string_view intDigitView(int value) noexcept {
  static constexpr std::array<std::string_view, 26> kInts{
      "0",  "1",  "2",  "3",  "4",  "5",  "6",  "7",  "8",
      "9",  "10", "11", "12", "13", "14", "15", "16", "17",
      "18", "19", "20", "21", "22", "23", "24", "25"};
  return (value >= 0 && value < static_cast<int>(kInts.size()))
             ? kInts[static_cast<std::size_t>(value)]
             : std::string_view{};
}

inline int parseIntView(std::string_view view, int fallback = 0) noexcept {
  if (view.empty())
    return fallback;
  int out = 0;
  for (char c : view) {
    if (c < '0' || c > '9')
      return fallback;
    out = out * 10 + (c - '0');
  }
  return out;
}

inline int parseIntProp(const BlockState &state, std::string_view key,
                        int fallback) noexcept {
  return plant_sim::parseIntView(state.getView(key), fallback);
}

inline std::string_view facePropertyName(Direction d) noexcept {
  switch (d) {
  case Direction::North:
    return "north";
  case Direction::South:
    return "south";
  case Direction::West:
    return "west";
  case Direction::East:
    return "east";
  case Direction::Up:
    return "up";
  default:
    return {};
  }
}

inline std::string_view multifaceFacePropertyName(Direction d) noexcept {
  switch (d) {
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
  return {};
}

inline constexpr int axisOfDir(Direction d) noexcept {
  switch (d) {
  case Direction::East:
  case Direction::West:
    return 0;
  case Direction::Up:
  case Direction::Down:
    return 1;
  case Direction::North:
  case Direction::South:
    return 2;
  }
  return 1;
}

template <class W> struct PlantWorldTraits {
  static bool faceSturdy(W &w, Pos pos, const BlockState &state, Direction dir,
                         SupportType type = SupportType::Full) {
    return tuff::faceSturdyT(w, pos, state, dir, type);
  }

  static bool isFaceFullBlockSupportOrCollision(W &w, Pos neighbourPos,
                                                const BlockState &neighbourState,
                                                Direction dirToNeighbour) {
    if (faceSturdy(w, neighbourPos, neighbourState,
                   tuff::opposite(dirToNeighbour), SupportType::Full)) {
      return true;
    }
    if (neighbourState.block().isLeaves()) {
      return true;
    }
    for (const auto &b :
         tuff::collisionShapeT(w, neighbourPos, neighbourState)) {
      if (b.x0 <= 0.0 && b.y0 <= 0.0 && b.z0 <= 0.0 && b.x1 >= 16.0 &&
          b.y1 >= 16.0 && b.z1 >= 16.0) {
        return true;
      }
    }
    return false;
  }

  static bool isSolidRender(const W &, Pos, const BlockState &state) noexcept {
    const BlockLightProperties &lp = tuff::lightPropertiesOf(state);
    return lp.supported && lp.canOcclude && lp.dampening == 15;
  }

  static std::optional<int> rawBrightness(const W &w, Pos pos) noexcept {
    if constexpr (requires { w.rawBrightness(pos); }) {
      return w.rawBrightness(pos);
    } else {
      return 15;
    }
  }

  static bool hasBlockTag(const W &w, const BlockState &s,
                          std::string_view tagName) {
    if constexpr (requires { w.hasBlockTag(s, tagName); }) {
      if (const auto r = w.hasBlockTag(s, tagName))
        return *r;
    }
    return false;
  }

  static bool hasTag(const W &w, const BlockState &s, BlockTag tag) noexcept {
    if constexpr (requires { w.hasTag(s, tag); }) {
      return w.hasTag(s, tag);
    } else {
      return false;
    }
  }

  static void scheduleWaterTick(W &w, Pos pos) {
    if constexpr (requires {
                    w.scheduleFluidTick(pos, FluidRef(Fluids::water()),
                                        Fluids::water().tickDelay());
                  }) {
      w.scheduleFluidTick(pos, FluidRef(Fluids::water()),
                          Fluids::water().tickDelay());
    }
  }

  static void dropBlockLoot(W &, Pos, const BlockState &) noexcept {}

  static void removeBlock(W &w, Pos pos, bool movedByPiston) {
    w.removeBlock(pos, movedByPiston);
  }

  static void destroyBlockWithFluidFallback(W &w, Pos pos, bool) {
    const BlockState current = w.getBlock(pos);
    if (current.isAir())
      return;
    const FluidState fluidState = tuff::fluidStateOf(current);
    w.setBlock(pos, fluidState.getType().createLegacyBlock(fluidState), 3);
  }

  static void playSound(W &, std::string_view, Pos, float, float) noexcept {}

  static void gameEventBlockChange(W &, Pos, const BlockState &) noexcept {}

  static void sendEyeblossomTrailParticle(W &, Pos, bool, double, double,
                                           double, double) noexcept {}

  static std::int64_t dayTime(const W &w) noexcept {
    if constexpr (requires { w.dayTime(); }) {
      return w.dayTime();
    } else {
      return 0;
    }
  }

  static bool isOverworldNatural(const W &w) noexcept {
    if constexpr (requires { w.isOverworldNatural(); }) {
      return w.isOverworldNatural();
    } else {
      return true;
    }
  }

  static std::optional<bool> eyeblossomOpen(const W &w) noexcept {
    if (!isOverworldNatural(w))
      return std::nullopt;
    constexpr std::int64_t kPeriod = 24000;
    constexpr std::int64_t kOpenStart = 12600;
    constexpr std::int64_t kOpenEnd = 23401;
    std::int64_t ticks = dayTime(w) % kPeriod;
    if (ticks < 0)
      ticks += kPeriod;
    return ticks >= kOpenStart && ticks < kOpenEnd;
  }

  static bool isPeaceful(const W &) noexcept { return false; }

  static bool canSurvive(W &, Pos, const BlockState &) noexcept { return true; }

  static void turnToDirt(W &w, Pos pos) {
    w.setBlock(pos, Blocks::DIRT.defaultState(), 3);
  }
};

} // namespace tuff::plant_sim
