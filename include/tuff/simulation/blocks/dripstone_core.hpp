#pragma once
// 独立滴水石锥与紫水晶簇/芽模拟模板核心（零 World / Entity / tuff_core 依赖）：
// 精确复刻 MC Java 26.1 `PointedDripstoneBlock` 与 `AmethystClusterBlock` 的
// 形状更新、粗细推导、支撑脱落与悬垂坠落逻辑。
#include "tuff/core/pos.hpp"
#include "tuff/simulation/shapes_core.hpp"
#include "tuff/world/block/block.hpp"
#include "tuff/world/fluid/fluid.hpp"

#include <string_view>

namespace tuff::dripstone_sim {

inline Direction dirOf(const BlockState &state,
                       Direction fallback = Direction::Up) noexcept {
  if (state.isSchemaState()) {
    return static_cast<Direction>(
        facingOf(state, static_cast<Facing>(fallback)));
  }
  const std::string_view v = state.getView("facing");
  return v.empty() ? fallback : directionFromString(v);
}

template <class W> struct DripstoneWorldTraits {
  static bool faceSturdy(W &w, Pos pos, const BlockState &state, Direction dir,
                         SupportType type = SupportType::Full) {
    return tuff::faceSturdyT(w, pos, state, dir, type);
  }

  static void scheduleWaterTick(W &w, Pos pos) {
    w.scheduleFluidTick(pos, FluidRef(Fluids::water()),
                        Fluids::water().tickDelay());
  }

  static void destroyBlockWithFluidFallback(W &w, Pos pos, bool) {
    const BlockState current = w.getBlock(pos);
    if (current.isAir())
      return;
    const FluidState fluidState = fluidStateOf(current);
    w.setBlock(pos, fluidState.getType().createLegacyBlock(fluidState), 3);
  }

  static void spawnFallingDripstone(W &w, Pos fallPos,
                                    const BlockState &fallState, bool, int) {
    w.spawnFallingBlock(fallPos, fallState);
  }
};

// ---------------------------------------------------------------------------
// PointedDripstoneBlock
// ---------------------------------------------------------------------------
inline bool isPointedDripstoneWithDir(const BlockState &state, Direction dir) {
  return state.is(Blocks::POINTED_DRIPSTONE) &&
         state.getView("vertical_direction") == directionName(dir);
}

template <class W>
inline bool isValidPointedDripstonePlacementT(W &world, Pos pos,
                                              Direction tipDirection) {
  const Pos behindPos = pos.relative(opposite(tipDirection));
  const BlockState behindState = world.getBlock(behindPos);
  return DripstoneWorldTraits<W>::faceSturdy(world, behindPos, behindState,
                                             tipDirection) ||
         isPointedDripstoneWithDir(behindState, tipDirection);
}

template <class W>
inline std::string_view calculateDripstoneThicknessT(W &world, Pos pos,
                                                     Direction tipDir,
                                                     bool mergeOpposingTips) {
  const Direction baseDir = opposite(tipDir);
  const BlockState inFront = world.getBlock(pos.relative(tipDir));
  if (isPointedDripstoneWithDir(inFront, baseDir)) {
    return (!mergeOpposingTips && inFront.getView("thickness") != "tip_merge")
               ? "tip"
               : "tip_merge";
  }
  if (!isPointedDripstoneWithDir(inFront, tipDir))
    return "tip";
  const std::string_view frontThick = inFront.getView("thickness");
  if (frontThick == "tip" || frontThick == "tip_merge")
    return "frustum";
  const BlockState behind = world.getBlock(pos.relative(baseDir));
  return !isPointedDripstoneWithDir(behind, tipDir) ? "base" : "middle";
}

template <class W>
inline bool pointedDripstoneCanSurviveT(W &world, Pos pos,
                                        const BlockState &state) {
  const Direction tipDir = state.getView("vertical_direction") == "down"
                               ? Direction::Down
                               : Direction::Up;
  return isValidPointedDripstonePlacementT(world, pos, tipDir);
}

template <class W>
inline BlockState pointedDripstoneUpdateShapeT(W &world, Pos pos,
                                               const BlockState &state,
                                               Direction direction, Pos,
                                               const BlockState &) {
  if (waterloggedOf(state))
    DripstoneWorldTraits<W>::scheduleWaterTick(world, pos);
  if (direction != Direction::Up && direction != Direction::Down)
    return state;
  const Direction tipDir = state.getView("vertical_direction") == "down"
                               ? Direction::Down
                               : Direction::Up;
  if (tipDir == Direction::Down && world.hasScheduledTick(pos, state.block()))
    return state;
  if (direction == opposite(tipDir) &&
      !isValidPointedDripstonePlacementT(world, pos, tipDir)) {
    world.scheduleTick(pos, state.block(), tipDir == Direction::Down ? 2 : 1);
    return state;
  }
  const bool mergeOpposing = state.getView("thickness") == "tip_merge";
  const std::string_view nextThick =
      calculateDripstoneThicknessT(world, pos, tipDir, mergeOpposing);
  return state.with("thickness", nextThick);
}

template <class W>
inline void pointedDripstoneTickT(W &world, Pos pos, const BlockState &state) {
  if (state.getView("vertical_direction") == "up" &&
      !isValidPointedDripstonePlacementT(world, pos, Direction::Up)) {
    DripstoneWorldTraits<W>::destroyBlockWithFluidFallback(world, pos, true);
    return;
  }
  Pos fallPos = pos;
  BlockState fallState = state;
  while (isPointedDripstoneWithDir(fallState, Direction::Down)) {
    const std::string_view thick = fallState.getView("thickness");
    const bool isTip = (thick == "tip" || thick == "tip_merge");
    DripstoneWorldTraits<W>::spawnFallingDripstone(world, fallPos, fallState,
                                                   isTip, pos.y);
    if (isTip)
      break;
    fallPos = fallPos.relative(Direction::Down);
    fallState = world.getBlock(fallPos);
  }
}

// ---------------------------------------------------------------------------
// AmethystClusterBlock（含 3 种紫水晶芽）
// ---------------------------------------------------------------------------
inline bool isAmethystClusterOrBud(const Block &block) noexcept {
  return &block == &Blocks::AMETHYST_CLUSTER ||
         &block == &Blocks::LARGE_AMETHYST_BUD ||
         &block == &Blocks::MEDIUM_AMETHYST_BUD ||
         &block == &Blocks::SMALL_AMETHYST_BUD;
}

template <class W>
inline bool amethystClusterCanSurviveT(W &world, Pos pos,
                                       const BlockState &state) {
  const Direction facing = dripstone_sim::dirOf(state, Direction::Up);
  const Pos supportPos = pos.relative(opposite(facing));
  return DripstoneWorldTraits<W>::faceSturdy(world, supportPos,
                                             world.getBlock(supportPos), facing);
}

template <class W>
inline BlockState amethystClusterUpdateShapeT(W &world, Pos pos,
                                              const BlockState &state,
                                              Direction direction, Pos,
                                              const BlockState &) {
  if (waterloggedOf(state))
    DripstoneWorldTraits<W>::scheduleWaterTick(world, pos);
  const Direction facing = dripstone_sim::dirOf(state, Direction::Up);
  if (direction == opposite(facing) &&
      !amethystClusterCanSurviveT(world, pos, state)) {
    return airState();
  }
  return state;
}

} // namespace tuff::dripstone_sim
