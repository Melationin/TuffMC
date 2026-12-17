#pragma once
// 独立建筑结构、几何连接、装饰与铜家族公共基础（零 World / Entity / Fluid /
// GameEvent / Loot / tuff_core 依赖）：
// 提供纯方向/标签/属性辅助，以及宿主世界适配特征 `BuildingWorldTraits<W>`。
#include "tuff/core/pos.hpp"
#include "tuff/generated/tags.hpp"
#include "tuff/simulation/shapes_core.hpp"
#include "tuff/world/block/block.hpp"
#include "tuff/world/fluid/fluid.hpp"

#include <array>
#include <cstdint>
#include <string_view>

namespace tuff::building_sim {

inline constexpr std::array<Direction, 4> kHorizontalDirections{
    Direction::North, Direction::East, Direction::South, Direction::West};

inline constexpr std::array<Direction, 6> kJavaDirectionValues{
    Direction::Down,  Direction::Up,   Direction::North,
    Direction::South, Direction::West, Direction::East};

enum class BuildingGameEvent : std::uint8_t {
  BlockOpen = 0,
  BlockClose = 1,
  BlockDestroy = 2,
};

inline Direction dirOf(const BlockState &state,
                       Direction fallback = Direction::North) noexcept {
  if (state.isSchemaState()) {
    return static_cast<Direction>(
        facingOf(state, static_cast<Facing>(fallback)));
  }
  const std::string_view v = state.getView("facing");
  return v.empty() ? fallback : directionFromString(v);
}

inline constexpr bool isHorizontalDir(Direction d) noexcept {
  return d == Direction::North || d == Direction::South ||
         d == Direction::East || d == Direction::West;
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

inline constexpr Direction clockwise(Direction d) noexcept {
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

inline constexpr Direction counterClockwise(Direction d) noexcept {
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
  return parseIntView(state.getView(key), fallback);
}

inline bool isLanternBlock(const Block &block) noexcept {
  return block.is(Blocks::LANTERN) || block.is(Blocks::SOUL_LANTERN) ||
         block.shortName().ends_with("copper_lantern");
}

inline bool isCopperGolemStatueBlock(const Block &block) noexcept {
  return block.shortName().ends_with("copper_golem_statue");
}

inline bool isLightningRodBlock(const Block &block) noexcept {
  return block.shortName().ends_with("lightning_rod");
}

inline bool isAllHangingSignBlock(const Block &block) noexcept {
  return block.isSign() && block.shortName().ends_with("_hanging_sign");
}

inline bool isWallHangingSignBlock(const Block &block) noexcept {
  return block.isSign() && block.shortName().ends_with("_wall_hanging_sign");
}

inline bool isCeilingHangingSignBlock(const Block &block) noexcept {
  return isAllHangingSignBlock(block) && !isWallHangingSignBlock(block);
}

inline bool isWallSignBlock(const Block &block) noexcept {
  return block.isSign() && block.shortName().ends_with("_wall_sign");
}

inline bool isStandingSignBlock(const Block &block) noexcept {
  return block.isSign() && !isAllHangingSignBlock(block) &&
         !isWallSignBlock(block) && block.shortName().ends_with("_sign");
}

inline bool isConcretePowderBlock(const Block &block) noexcept {
  return block.shortName().ends_with("_concrete_powder");
}

inline bool isStandingBannerBlock(const Block &block) noexcept {
  return block.isBanner() && !block.shortName().ends_with("_wall_banner");
}

inline bool isWallBannerBlock(const Block &block) noexcept {
  return block.isBanner() && block.shortName().ends_with("_wall_banner");
}

inline bool isStandingTorchBlock(const Block &block) noexcept {
  return block.is(Blocks::TORCH) || block.is(Blocks::SOUL_TORCH) ||
         block.is(Blocks::COPPER_TORCH);
}

inline bool isWallTorchBlock(const Block &block) noexcept {
  return block.is(Blocks::WALL_TORCH) || block.is(Blocks::SOUL_WALL_TORCH) ||
         block.is(Blocks::COPPER_WALL_TORCH);
}

template <class W> struct BuildingWorldTraits {
  static bool faceSturdy(W &w, Pos pos, const BlockState &state, Direction dir,
                         SupportType type = SupportType::Full) {
    return tuff::faceSturdyT(w, pos, state, dir, type);
  }

  static void playSound(W &, std::string_view, Pos, float, float) noexcept {}

  static void playSoundRandomPitch(W &, std::string_view, Pos) noexcept {}

  static void gameEvent(W &, BuildingGameEvent, Pos) noexcept {}

  static void scheduleWaterTick(W &w, Pos pos) {
    if constexpr (requires {
                    w.scheduleFluidTick(pos, FluidRef(Fluids::water()),
                                        Fluids::water().tickDelay());
                  }) {
      w.scheduleFluidTick(pos, FluidRef(Fluids::water()),
                          Fluids::water().tickDelay());
    }
  }

  static void spawnFallingBlock(W &w, Pos pos, const BlockState &state) {
    w.spawnFallingBlock(pos, state);
  }

  static void destroyBlockWithFluidFallback(W &w, Pos pos, bool) {
    w.removeBlock(pos, false);
  }

  static bool isReplaceableForFalling(const W &, const BlockState &state) {
    return state.block().metadata().replaceable;
  }

  static bool isWaterAt(const W &, Pos, const BlockState &state) noexcept {
    return waterloggedOf(state) || state.is(Blocks::WATER) ||
           state.is(Blocks::BUBBLE_COLUMN) || state.is(Blocks::KELP) ||
           state.is(Blocks::KELP_PLANT) || state.is(Blocks::SEAGRASS) ||
           state.is(Blocks::TALL_SEAGRASS);
  }

  static bool hasTag(const W &w, const BlockState &state,
                     BlockTag tag) noexcept {
    return w.hasTag(state, tag);
  }

  static bool hasBlockTag(const W &w, const BlockState &state,
                          std::string_view tagName) {
    if constexpr (requires { w.hasBlockTag(state, tagName); }) {
      if (const auto r = w.hasBlockTag(state, tagName))
        return *r;
    }
    if (tagName == "minecraft:walls")
      return hasTag(w, state, BlockTag::Walls) || state.block().isWall();
    if (tagName == "minecraft:fences")
      return hasTag(w, state, BlockTag::Fences) || state.block().isFence();
    if (tagName == "minecraft:wooden_fences")
      return hasTag(w, state, BlockTag::WoodenFences) ||
             (state.block().isFence() && !state.is(Blocks::NETHER_BRICK_FENCE));
    if (tagName == "minecraft:all_hanging_signs")
      return isAllHangingSignBlock(state.block());
    if (tagName == "minecraft:wall_hanging_signs")
      return isWallHangingSignBlock(state.block());
    if (tagName == "minecraft:ceiling_hanging_signs")
      return isCeilingHangingSignBlock(state.block());
    if (tagName == "minecraft:wall_signs")
      return isWallSignBlock(state.block());
    if (tagName == "minecraft:standing_signs")
      return isStandingSignBlock(state.block());
    if (tagName == "minecraft:unstable_bottom_center")
      return hasTag(w, state, BlockTag::UnstableBottomCenter) ||
             state.block().isFenceGate();
    if (tagName == "minecraft:fire")
      return hasTag(w, state, BlockTag::Fire);
    if (tagName == "minecraft:lanterns")
      return isLanternBlock(state.block());
    return false;
  }

  static bool canSurvive(W &, Pos, const BlockState &) noexcept { return true; }

  static BlockState wallUpdateShape(W &w, Pos pos, const BlockState &state,
                                    Direction dir, const BlockState &neighbor) {
    return tuff::wallUpdateShapeT(w, pos, state, dir, neighbor);
  }

  static BlockState stairUpdateShape(W &w, Pos pos, const BlockState &state,
                                     Direction dir,
                                     const BlockState &neighbor) {
    return tuff::stairUpdateShapeT(w, pos, state, dir, neighbor);
  }

  static BlockState fenceUpdateShape(W &w, Pos pos, const BlockState &state,
                                     Direction dir,
                                     const BlockState &neighbor) {
    return tuff::fenceUpdateShapeT(w, pos, state, dir, neighbor);
  }

  static BlockState ironBarsUpdateShape(W &w, Pos pos, const BlockState &state,
                                        Direction dir,
                                        const BlockState &neighbor) {
    return tuff::ironBarsUpdateShapeT(w, pos, state, dir, neighbor);
  }
};

} // namespace tuff::building_sim
