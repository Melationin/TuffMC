#pragma once
// 独立方块体素形状与几何连接内核（零 World/Entity/tuff_core 依赖）：
// 提供静态 `collisionShape(state)` / `outlineShape(state)` / `sturdyShape` /
// `faceSturdy(state)` 以及模板化 `movingPistonCollisionShapeT<W>` /
// `faceSturdyT<W>` / `coralCanSurviveT<W>` / `wallUpdateShapeT<W>` /
// `fenceUpdateShapeT<W>` / `ironBarsUpdateShapeT<W>` / `stairUpdateShapeT<W>`，
// 供完整 `World` 与 `FixedGridWorld` 共用同一份 26.1 几何语义。
#include "tuff/core/geometry.hpp"
#include "tuff/core/pos.hpp"
#include "tuff/generated/tags.hpp"
#include "tuff/world/block/block.hpp"

#include <array>
#include <stdexcept>
#include <string_view>
#include <vector>

namespace tuff {

// 对应原版 `SupportType`：分别检查方块面是否覆盖整面（`Full`）、
// 中心 2x2 像素（`Center`，如火把）或外圈 2 像素框（`Rigid`，如铁轨支撑）。
enum class SupportType { Full, Center, Rigid };

// 静态方块状态的碰撞形状不可变，按 `ShapeSpan` 去重缓存，进程生命周期内有效。
const VoxelShape &collisionShape(const BlockState &);
// 获取方块轮廓形状（部分方块如红石线、按钮无碰撞体但仍有可交互轮廓）。
VoxelShape outlineShape(const BlockState &);
// 判定体素形状的指定朝向面是否满足 `SupportType` 支撑要求。
bool sturdyShape(const VoxelShape &shape, Direction d, SupportType type);
// 判定静态方块状态指定朝向的面是否满足 `SupportType` 支撑要求。
bool faceSturdy(const BlockState &, Direction,
                SupportType = SupportType::Full);
// 判定是否为铁栏杆、铜栏杆或玻璃板类薄片连接方块。
bool isIronBarsBlock(const BlockState &);
// 对应原版 `Block.isExceptionForConnection`：树叶、屏障、南瓜、西瓜、潜影盒等
// 即使具有完整实体面，也不应与墙、栅栏或铁栏杆相连。
bool isExceptionForConnection(const BlockState &);
// 判定是否为铜格栅（含氧化与涂蜡变体）或 16 色染色玻璃方块。
bool isCopperGrate(const Block &);
bool isStainedGlass(const Block &);
// 判定栅栏门在给定水平方向上是否允许与墙/栅栏形成连接（朝向需垂直于连接轴）。
bool fenceGateConnectsToDirection(const BlockState &, Direction);

namespace shapes_detail {

struct ShapeFaceRect {
  double a, b, c, d;
};

std::vector<ShapeFaceRect> extractFaceRects(const VoxelShape &shape,
                                            Direction d);
bool rectsCover(const std::vector<ShapeFaceRect> &rs, ShapeFaceRect target);

inline constexpr std::array<Direction, 4> kWallHorizontalDirs{
    Direction::North, Direction::East, Direction::South, Direction::West};

constexpr ShapeFaceRect wallCoverageTestRect(Direction d) noexcept {
  switch (d) {
  case Direction::North:
    return {7, 0, 9, 9};
  case Direction::South:
    return {7, 7, 9, 16};
  case Direction::West:
    return {0, 7, 9, 9};
  default:
    return {7, 7, 16, 9};
  }
}

inline constexpr bool isHorizontalDir(Direction d) noexcept {
  return d == Direction::North || d == Direction::South ||
         d == Direction::East || d == Direction::West;
}

inline constexpr int horizontalAxis(Direction d) noexcept {
  return (d == Direction::East || d == Direction::West) ? 0
         : (d == Direction::North || d == Direction::South) ? 2
                                                            : 1;
}

inline constexpr Direction counterClockWise(Direction d) noexcept {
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

template <class W>
inline bool hasBlockTagOrFallback(const W &w, const BlockState &s,
                                  std::string_view tagName, BlockTag tag,
                                  bool fallback) noexcept {
  if constexpr (requires { w.hasBlockTag(s, tagName); }) {
    return w.hasBlockTag(s, tagName).value_or(fallback);
  } else {
    (void)tagName;
    (void)fallback;
    return w.hasTag(s, tag);
  }
}

inline Direction stairFacingOf(const BlockState &s) noexcept {
  if (s.isSchemaState()) {
    return static_cast<Direction>(
        tuff::facingOf(s, static_cast<Facing>(Direction::North)));
  }
  return tuff::directionFromString(s.getView("facing", "north"));
}

} // namespace shapes_detail

// 活塞动态形状与 `CollisionContext` 无关（`PistonMovingBlockEntity.getCollisionShape`
// 只读进度与方向），供 `World` 与 `FixedGridWorld` 共享同一份实现。
template <class W>
inline VoxelShape movingPistonCollisionShapeT(W &w, Pos p) {
  auto e = w.pistonEntityAt(p);
  if (!e)
    return {};
  VoxelShape result;
  if (w.pistonNoClip && e->progress < 1.0f &&
      e->movementDirection() == *w.pistonNoClip) {
    // PistonMovingBlockEntity.getCollisionShape's NOCLIP branch: a piston base
    // being retracted still exposes its extended head shape, while moved blocks
    // expose nothing so the pushed entity can travel through the moving space.
    if (!e->extending && e->source &&
        (e->movedState.is(Blocks::PISTON) ||
         e->movedState.is(Blocks::STICKY_PISTON)))
      result = collisionShape(e->movedState.with("extended", "true"));
    return result;
  }
  if (!e->extending && e->source &&
      (e->movedState.is(Blocks::PISTON) ||
       e->movedState.is(Blocks::STICKY_PISTON)))
    result = collisionShape(e->movedState.with("extended", "true"));
  auto moved =
      e->source
          ? defaultState("piston_head")
                .with("facing", directionName(e->direction))
                .with("short", (e->extending != (1.0f - e->progress < 0.25f))
                                   ? "true"
                                   : "false")
          : e->movedState;
  const auto &parts = collisionShape(moved);
  result.reserve(result.size() + parts.size());
  double offset = (e->extending ? e->progress - 1.0 : 1.0 - e->progress) * 16;
  auto next = p.relative(e->direction);
  double dx = (next.x - p.x) * offset, dy = (next.y - p.y) * offset,
         dz = (next.z - p.z) * offset;
  for (auto b : parts)
    result.push_back(
        {b.x0 + dx, b.y0 + dy, b.z0 + dz, b.x1 + dx, b.y1 + dy, b.z1 + dz});
  return result;
}

template <class W>
inline VoxelShape collisionShapeT(W &w, Pos p, const BlockState &s) {
  if (!s.is(Blocks::MOVING_PISTON))
    return collisionShape(s);
  // Static-only readers do not need a piston entity store. A dynamic host can
  // expose either native piston data or its ordinary collision query.
  if constexpr (requires { w.pistonEntityAt(p); w.pistonNoClip; }) {
    return movingPistonCollisionShapeT(w, p);
  } else if constexpr (requires(VoxelShape &scratch) {
                         w.collisionShapeAt(p, s.id(), scratch);
                       }) {
    VoxelShape scratch;
    return w.collisionShapeAt(p, s.id(), scratch);
  } else {
    throw std::logic_error("moving piston requires a dynamic shape reader");
  }
}

template <class W>
inline bool faceSturdyT(W &w, Pos p, const BlockState &s, Direction d,
                        SupportType type = SupportType::Full) {
  if (s.block().isLeaves())
    return false;
  if (s.is(Blocks::MUD) || s.is(Blocks::SOUL_SAND))
    return true;
  if constexpr (requires { w.shulkerBoxSupportShapeOverride(p, s); }) {
    if (s.block().isShulkerBox())
      return sturdyShape(w.shulkerBoxSupportShapeOverride(p, s), d, type);
  }
  if (!s.is(Blocks::MOVING_PISTON))
    return faceSturdy(s, d, type);
  return sturdyShape(collisionShapeT(w, p, s), d, type);
}

template <class W>
inline bool coralCanSurviveT(W &w, Pos p, const BlockState &state) {
  const auto facing =
      isDeadCoralWallFan(state) || state.block().isCoralWallFan()
          ? static_cast<Direction>(
                facingOf(state, static_cast<Facing>(Direction::North)))
          : Direction::Up;
  const auto support = p.relative(opposite(facing));
  return faceSturdyT(w, support, w.getBlock(support), facing);
}

template <class W>
inline BlockState wallUpdateShapeT(W &w, Pos p, const BlockState &s,
                                   Direction changed,
                                   const BlockState &capturedNeighbor) {
  if (changed == Direction::Down)
    return s;
  bool connections[4];
  for (int i = 0; i < 4; ++i) {
    auto d = shapes_detail::kWallHorizontalDirs[i];
    auto n = changed == d ? capturedNeighbor : w.getBlock(p.relative(d));
    const bool connects =
        isWallBlock(n) || fenceGateConnectsToDirection(n, d) ||
        isIronBarsBlock(n) ||
        (!isExceptionForConnection(n) &&
         faceSturdyT(w, p.relative(d), n, opposite(d)));
    connections[i] =
        changed == d ? connects : s.getView(directionName(d), "none") != "none";
  }
  auto above = changed == Direction::Up ? capturedNeighbor
                                        : w.getBlock(p.relative(Direction::Up));
  VoxelShape movingCoverage;
  const auto &aboveShape =
      above.is(Blocks::MOVING_PISTON)
          ? (movingCoverage =
                 collisionShapeT(w, p.relative(Direction::Up), above),
             movingCoverage)
          : collisionShape(above);
  auto coverage = shapes_detail::extractFaceRects(aboveShape, Direction::Down);
  BlockState out = s;
  for (int i = 0; i < 4; ++i)
    out = out.with(
        directionName(shapes_detail::kWallHorizontalDirs[i]),
        connections[i]
            ? (shapes_detail::rectsCover(
                   coverage, shapes_detail::wallCoverageTestRect(
                                 shapes_detail::kWallHorizontalDirs[i]))
                   ? "tall"
                   : "low")
            : "none");
  bool n = connections[0], e = connections[1], south = connections[2],
       west = connections[3];
  bool corner = (!n && !e && !south && !west) || (n != south) || (e != west);
  bool high =
      (out.getView("north") == "tall" && out.getView("south") == "tall") ||
      (out.getView("east") == "tall" && out.getView("west") == "tall");
  bool post = (isWallBlock(above) && above.getView("up", "true") == "true") ||
              corner ||
              (!high && (w.hasTag(above, BlockTag::WallPostOverride) ||
                         shapes_detail::rectsCover(coverage, {7, 7, 9, 9})));
  return out.with("up", post ? "true" : "false");
}

template <class W>
inline BlockState wallUpdateShapeT(W &w, Pos p, const BlockState &s,
                                   Direction changed) {
  return wallUpdateShapeT(w, p, s, changed, w.getBlock(p.relative(changed)));
}

namespace shapes_detail {

template <class W>
inline bool faceSturdyDispatch(W &w, Pos p, const BlockState &s, Direction d,
                               SupportType type = SupportType::Full) {
  if constexpr (requires(W &ww) { faceSturdy(ww, p, s, d, type); }) {
    return faceSturdy(w, p, s, d, type);
  } else {
    return faceSturdyT(w, p, s, d, type);
  }
}

template <class W>
inline BlockState computeStairShapeT(W &w, Pos p, const BlockState &s,
                                     const Direction *overrideDir,
                                     const BlockState *overrideState) {
  const auto neighborAt = [&](Direction d) -> BlockState {
    if (overrideDir && overrideState && d == *overrideDir)
      return *overrideState;
    return w.getBlock(p.relative(d));
  };
  const Direction facing = stairFacingOf(s);
  const auto half = s.getView("half", "bottom");
  const auto canTakeShape = [&](Direction neighbourDir) {
    const BlockState ns = neighborAt(neighbourDir);
    return !ns.block().isStairs() || stairFacingOf(ns) != facing ||
           ns.getView("half", "bottom") != half;
  };
  const BlockState behindState = neighborAt(facing);
  if (behindState.block().isStairs() &&
      half == behindState.getView("half", "bottom")) {
    const Direction behindFacing = stairFacingOf(behindState);
    if (horizontalAxis(behindFacing) != horizontalAxis(facing) &&
        canTakeShape(opposite(behindFacing))) {
      return s.with("shape", behindFacing == counterClockWise(facing)
                                 ? "outer_left"
                                 : "outer_right");
    }
  }
  const BlockState frontState = neighborAt(opposite(facing));
  if (frontState.block().isStairs() &&
      half == frontState.getView("half", "bottom")) {
    const Direction frontFacing = stairFacingOf(frontState);
    if (horizontalAxis(frontFacing) != horizontalAxis(facing) &&
        canTakeShape(frontFacing)) {
      return s.with("shape", frontFacing == counterClockWise(facing)
                                 ? "inner_left"
                                 : "inner_right");
    }
  }
  return s.with("shape", "straight");
}

} // namespace shapes_detail

template <class W>
inline BlockState fenceUpdateShapeT(W &w, Pos p, const BlockState &s,
                                    Direction changed,
                                    const BlockState &capturedNeighbor) {
  if (!shapes_detail::isHorizontalDir(changed))
    return s;
  const bool sameFence =
      shapes_detail::hasBlockTagOrFallback(w, capturedNeighbor, "minecraft:fences",
                                           BlockTag::Fences, false) &&
      shapes_detail::hasBlockTagOrFallback(
          w, capturedNeighbor, "minecraft:wooden_fences",
          BlockTag::WoodenFences, false) ==
          shapes_detail::hasBlockTagOrFallback(
              w, s, "minecraft:wooden_fences", BlockTag::WoodenFences, false);
  const bool gate =
      fenceGateConnectsToDirection(capturedNeighbor, opposite(changed));
  const bool solid =
      !isExceptionForConnection(capturedNeighbor) &&
      shapes_detail::faceSturdyDispatch(w, p.relative(changed), capturedNeighbor,
                                        opposite(changed));
  return s.with(directionNameView(changed),
                (sameFence || gate || solid) ? "true" : "false");
}

template <class W>
inline BlockState fenceUpdateShapeT(W &w, Pos p, const BlockState &s,
                                    Direction changed) {
  return fenceUpdateShapeT(w, p, s, changed, w.getBlock(p.relative(changed)));
}

template <class W>
inline BlockState ironBarsUpdateShapeT(W &w, Pos p, const BlockState &s,
                                       Direction changed,
                                       const BlockState &capturedNeighbor) {
  if (!shapes_detail::isHorizontalDir(changed))
    return s;
  const bool wallAttach = shapes_detail::hasBlockTagOrFallback(
      w, capturedNeighbor, "minecraft:walls", BlockTag::Walls,
      isWallBlock(capturedNeighbor));
  const bool attach =
      isIronBarsBlock(capturedNeighbor) || wallAttach ||
      (!isExceptionForConnection(capturedNeighbor) &&
       shapes_detail::faceSturdyDispatch(
           w, p.relative(changed), capturedNeighbor, opposite(changed)));
  return s.with(directionNameView(changed), attach ? "true" : "false");
}

template <class W>
inline BlockState ironBarsUpdateShapeT(W &w, Pos p, const BlockState &s,
                                       Direction changed) {
  return ironBarsUpdateShapeT(w, p, s, changed,
                              w.getBlock(p.relative(changed)));
}

template <class W>
inline BlockState stairUpdateShapeT(W &w, Pos p, const BlockState &s) {
  return shapes_detail::computeStairShapeT(w, p, s, nullptr, nullptr);
}

template <class W>
inline BlockState stairUpdateShapeT(W &w, Pos p, const BlockState &s,
                                    Direction changed,
                                    const BlockState &capturedNeighbor) {
  if (!shapes_detail::isHorizontalDir(changed))
    return s;
  return shapes_detail::computeStairShapeT(w, p, s, &changed,
                                           &capturedNeighbor);
}

} // namespace tuff
