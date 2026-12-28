#pragma once
// 存储无关的 MC Java 26.1 实体碰撞扫掠与台阶步进内核（零 World/Entity 依赖）：
// 仅依赖基础几何、整格坐标、方块状态粗分类与标准库，通过 `BlockCollisionReader`
// 概念解耦底层区块存储。
#include "tuff/core/geometry.hpp"
#include "tuff/core/pos.hpp"
#include "tuff/world/block/block.hpp"

#include <algorithm>
#include <cmath>
#include <concepts>
#include <cstddef>
#include <span>
#include <utility>
#include <vector>

namespace tuff {

inline constexpr double kCollisionEps = 1.0e-7;

// Shapes.joinIsNotEmpty(AND): IndirectMerger folds planes when the lower
// coordinate is >= upper - 1e-7. Keep this local to shape intersections:
// entity queries (including hopper inventory searches) use strict AABBs.
inline bool voxelPartIntersects(const Aabb &a, const Aabb &b,
                                double eps = kCollisionEps) noexcept {
  // Compare opposing faces directly. The query's upper planes are invariant
  // over the shape loop, and separated parts can short-circuit on one axis.
  return a.minX < b.maxX - eps && b.minX < a.maxX - eps &&
         a.minY < b.maxY - eps && b.minY < a.maxY - eps &&
         a.minZ < b.maxZ - eps && b.minZ < a.maxZ - eps;
}

// BlockCollisions.computeNext uses a strict AABB test for Shapes.block().
// Static full cubes already bypass the part loop. Contextual shapes can
// also resolve to a full cube (e.g. powder snow).
inline double blockShapeEpsilon(BlockCollisionKind kind, const VoxelShape &shape,
                                double shrinkEps = 0.0) noexcept {
  if (kind == BlockCollisionKind::Dynamic && shape.size() == 1 &&
      shape.front() == ShapeBox{0, 0, 0, 16, 16, 16})
    return shrinkEps;
  return std::max(shrinkEps, kCollisionEps);
}

inline int collisionFloorToInt(double v) noexcept {
  return static_cast<int>(std::floor(v));
}

// 按轴索引（0=X、1=Y、2=Z）访问 ShapeBox/Aabb 边界，使三轴碰撞解算共用同一套逻辑。
inline double boxMin(const ShapeBox &b, int axis) noexcept {
  return axis == 0 ? b.x0 : axis == 1 ? b.y0 : b.z0;
}

inline double boxMax(const ShapeBox &b, int axis) noexcept {
  return axis == 0 ? b.x1 : axis == 1 ? b.y1 : b.z1;
}

inline double aabbMin(const Aabb &b, int axis) noexcept {
  return axis == 0 ? b.minX : axis == 1 ? b.minY : b.minZ;
}

inline double aabbMax(const Aabb &b, int axis) noexcept {
  return axis == 0 ? b.maxX : axis == 1 ? b.maxY : b.maxZ;
}

// 判断实体 Aabb 与碰撞盒 ShapeBox 在除当前移动轴外的其余两轴上是否存在有效重叠（带 kCollisionEps 容差）。
inline bool overlapsOtherAxes(const Aabb &box, const ShapeBox &shape,
                              int axis) noexcept {
  for (int other = 0; other < 3; ++other) {
    if (other == axis)
      continue;
    if (!(aabbMax(box, other) > boxMin(shape, other) + kCollisionEps &&
          aabbMin(box, other) < boxMax(shape, other) - kCollisionEps))
      return false;
  }
  return true;
}

// 沿单一轴向计算实体 Aabb 移动 distance 时受碰撞箱集合阻挡后的实际可移动距离，
// 用于对齐原版分轴扫掠碰撞（先 Y 后 X/Z）而非同时三轴裁剪。
inline double collideAxis(int axis, const Aabb &box,
                          std::span<const ShapeBox> colliders,
                          double distance) noexcept {
  for (const auto &part : colliders) {
    if (std::abs(distance) < kCollisionEps)
      return 0.0;
    if (!overlapsOtherAxes(box, part, axis))
      continue;
    if (distance > 0.0) {
      if (boxMin(part, axis) < aabbMax(box, axis) - kCollisionEps)
        continue;
      distance = std::min(distance, boxMin(part, axis) - aabbMax(box, axis));
    } else {
      if (boxMax(part, axis) > aabbMin(box, axis) + kCollisionEps)
        continue;
      distance = std::max(distance, boxMax(part, axis) - aabbMin(box, axis));
    }
  }
  return distance;
}

// 对齐原版 `Entity.collideWithShapes`（Y 轴优先，随后按较大水平分量优先依次裁剪 X/Z）。
inline Vec3 collideWithShapes(Vec3 movement, const Aabb &box,
                              std::span<const ShapeBox> colliders) noexcept {
  if (colliders.empty())
    return movement;
  Vec3 resolved{};
  auto step = [&](int axis, double value) noexcept {
    if (value == 0.0)
      return;
    const double result =
        collideAxis(axis, box.move(resolved.x, resolved.y, resolved.z),
                    colliders, value);
    if (axis == 0)
      resolved.x = result;
    else if (axis == 1)
      resolved.y = result;
    else
      resolved.z = result;
  };
  // Direction.axisStepOrder: Y first, then the larger horizontal component.
  step(1, movement.y);
  if (std::abs(movement.x) < std::abs(movement.z)) {
    step(2, movement.z);
    step(0, movement.x);
  } else {
    step(0, movement.x);
    step(2, movement.z);
  }
  return resolved;
}

// 收集台阶步进候选高度（排序并去重，跳过 stepHeightToSkip）。
std::vector<float> collectCandidateStepUpHeights(
    const Aabb &box, std::span<const ShapeBox> colliders,
    float maxStepHeight, float stepHeightToSkip);

// 使用 slab 平板求交法判定线段 [from, to] 是否命中碰撞箱 ShapeBox。
inline bool rayBox(Vec3 from, Vec3 to, const ShapeBox &box) noexcept {
  double tmin = 0.0, tmax = 1.0;
  const double lo[3] = {box.x0, box.y0, box.z0};
  const double hi[3] = {box.x1, box.y1, box.z1};
  const double start[3] = {from.x, from.y, from.z};
  const double delta[3] = {to.x - from.x, to.y - from.y, to.z - from.z};
  for (int axis = 0; axis < 3; ++axis) {
    if (std::abs(delta[axis]) < kCollisionEps) {
      if (start[axis] < lo[axis] || start[axis] > hi[axis])
        return false;
      continue;
    }
    double a = (lo[axis] - start[axis]) / delta[axis];
    double b = (hi[axis] - start[axis]) / delta[axis];
    if (a > b)
      std::swap(a, b);
    tmin = std::max(tmin, a);
    tmax = std::min(tmax, b);
    if (tmin > tmax)
      return false;
  }
  return tmax >= tmin;
}

template <class Reader>
concept BlockCollisionReader = requires(
    const Reader &reader, const Pos pos, const BlockState::Id stateId,
    VoxelShape &scratch) {
  { reader.minY() } -> std::convertible_to<int>;
  { reader.maxY() } -> std::convertible_to<int>;
  { reader.blockStateIdAt(pos) } -> std::same_as<BlockState::Id>;
  {
    reader.collisionShapeAt(pos, stateId, scratch)
  } -> std::convertible_to<const VoxelShape &>;
};

// 遍历与 `box`（向内收缩 `shrinkEps`）相交的方块世界坐标碰撞盒。
// 命中时调用 `onHit(bx0, by0, bz0, bx1, by1, bz1)`。
// 返回值语义（与 `World::visitBlockCollisions` 保持一致）：
// - 若某次 `onHit` 返回 `false`，则立即早停并返回 `true`（表示检测到提前中止/命中）；
// - 若遍历全部候选格且 `onHit` 从未返回 `false`，则返回 `false`。
template <BlockCollisionReader Reader, class OnHit>
bool visitBlockCollisionBoxes(const Reader &reader, const Aabb &box,
                              const double shrinkEps, OnHit &&onHit,
                              const bool expandHorizontalShell = false) {
  // A support query also needs the original cell for overhanging shapes.
  auto visit = [&](Pos pos, double x0, double y0, double z0,
                   double x1, double y1, double z1) {
    if constexpr (std::invocable<OnHit &, double, double, double, double,
                                 double, double>)
      return onHit(x0, y0, z0, x1, y1, z1);
    else
      return onHit(pos, x0, y0, z0, x1, y1, z1);
  };
  const int x0 = expandHorizontalShell
                     ? (collisionFloorToInt(box.minX - kCollisionEps) - 1)
                     : collisionFloorToInt(box.minX - kCollisionEps);
  const int y0 = collisionFloorToInt(box.minY - kCollisionEps) - 1;
  const int z0 = expandHorizontalShell
                     ? (collisionFloorToInt(box.minZ - kCollisionEps) - 1)
                     : collisionFloorToInt(box.minZ - kCollisionEps);
  const int x1 = expandHorizontalShell
                     ? (collisionFloorToInt(box.maxX + kCollisionEps) + 1)
                     : collisionFloorToInt(box.maxX + kCollisionEps);
  const int y1 = expandHorizontalShell
                     ? (collisionFloorToInt(box.maxY + kCollisionEps) + 1)
                     : collisionFloorToInt(box.maxY + kCollisionEps);
  const int z1 = expandHorizontalShell
                     ? (collisionFloorToInt(box.maxZ + kCollisionEps) + 1)
                     : collisionFloorToInt(box.maxZ + kCollisionEps);
  const int yClamped0 = std::max(y0, static_cast<int>(reader.minY()));
  const int yClamped1 = std::min(y1, static_cast<int>(reader.maxY()) - 1);
  if (yClamped0 > yClamped1)
    return false;

  VoxelShape scratch;
  for (int x = x0; x <= x1; ++x) {
    const int sx = expandHorizontalShell ? int(x == x0 || x == x1) : 0;
    for (int y = yClamped0; y <= yClamped1; ++y) {
      const int sxy =
          sx + (expandHorizontalShell ? int(y == y0 || y == y1) : int(y == y0));
      for (int z = z0; z <= z1; ++z) {
        const int shellAxes =
            expandHorizontalShell ? (sxy + int(z == z0 || z == z1)) : sxy;
        if (shellAxes == 3)
          continue;
        const Pos cellPos{x, y, z};
        const BlockState::Id stateId = reader.blockStateIdAt(cellPos);
        if (stateId == 0)
          continue;
        const BlockCollisionKind kind = stateCollisionKindId(stateId);
        if (kind == BlockCollisionKind::Empty && !expandHorizontalShell)
          continue;
        if (kind == BlockCollisionKind::FullCube) {
          if (shellAxes != 0)
            continue;
          const double dx0 = static_cast<double>(x);
          const double dy0 = static_cast<double>(y);
          const double dz0 = static_cast<double>(z);
          if (dx0 + 1.0 > box.minX + shrinkEps &&
              dx0 < box.maxX - shrinkEps &&
              dy0 + 1.0 > box.minY + shrinkEps &&
              dy0 < box.maxY - shrinkEps &&
              dz0 + 1.0 > box.minZ + shrinkEps &&
              dz0 < box.maxZ - shrinkEps) {
            if (!visit(cellPos, dx0, dy0, dz0, dx0 + 1.0, dy0 + 1.0, dz0 + 1.0))
              return true;
          }
          continue;
        }
        // 对齐 World::visitBlockCollisions：仅移动活塞（MOVING_PISTON）在
        // expandHorizontalShell 启用时放宽 1/2 轴外壳限制，其余上下文动态方块仍受外壳限制。
        const bool isMovingPiston =
            expandHorizontalShell &&
            BlockState::fromId(stateId).is(Blocks::MOVING_PISTON);
        if (kind == BlockCollisionKind::Empty && !isMovingPiston)
          continue;
        if (shellAxes == 2 && !isMovingPiston)
          continue;
        if (shellAxes == 1 && kind != BlockCollisionKind::Oversized &&
            !isMovingPiston)
          continue;
        scratch.clear();
        const VoxelShape &shape =
            reader.collisionShapeAt(cellPos, stateId, scratch);
        if (shape.empty())
          continue;
        const double eps = blockShapeEpsilon(kind, shape, shrinkEps);
        for (const auto &b : shape) {
          const double bx0 = b.x0 / 16.0 + x;
          const double by0 = b.y0 / 16.0 + y;
          const double bz0 = b.z0 / 16.0 + z;
          const double bx1 = b.x1 / 16.0 + x;
          const double by1 = b.y1 / 16.0 + y;
          const double bz1 = b.z1 / 16.0 + z;
          if (voxelPartIntersects(box, {bx0, by0, bz0, bx1, by1, bz1}, eps)) {
            if (!visit(cellPos, bx0, by0, bz0, bx1, by1, bz1))
              return true;
          }
        }
      }
    }
  }
  return false;
}

template <BlockCollisionReader Reader>
bool hasBlockCollision(const Reader &reader, const Aabb &box,
                       const bool expandHorizontalShell = false) {
  return visitBlockCollisionBoxes(
      reader, box, 0.0,
      [](double, double, double, double, double, double) noexcept -> bool {
        return false;
      },
      expandHorizontalShell);
}

template <BlockCollisionReader Reader>
void collectBlockCollisionBoxes(const Reader &reader, const Aabb &box,
                                std::vector<ShapeBox> &out,
                                const bool expandHorizontalShell = false) {
  out.clear();
  visitBlockCollisionBoxes(
      reader, box, 0.0,
      [&](double bx0, double by0, double bz0, double bx1, double by1,
          double bz1) -> bool {
        out.push_back({bx0, by0, bz0, bx1, by1, bz1});
        return true;
      },
      expandHorizontalShell);
}

template <BlockCollisionReader Reader>
double collideBlocksOnAxis(const Reader &reader, const int axis,
                           const Aabb &box, const double distance,
                           const bool expandHorizontalShell = false) {
  if (std::abs(distance) < kCollisionEps)
    return 0.0;
  double clipped = distance;
  const Aabb swept =
      axis == 0
          ? box.expandTowards({distance, 0.0, 0.0})
          : (axis == 1 ? box.expandTowards({0.0, distance, 0.0})
                       : box.expandTowards({0.0, 0.0, distance}));
  visitBlockCollisionBoxes(
      reader, swept, 0.0,
      [&](double bx0, double by0, double bz0, double bx1, double by1,
          double bz1) noexcept -> bool {
        const ShapeBox part{bx0, by0, bz0, bx1, by1, bz1};
        if (!overlapsOtherAxes(box, part, axis))
          return true;
        if (clipped > 0.0) {
          if (boxMin(part, axis) < aabbMax(box, axis) - kCollisionEps)
            return true;
          clipped = std::min(clipped, boxMin(part, axis) - aabbMax(box, axis));
        } else {
          if (boxMax(part, axis) > aabbMin(box, axis) + kCollisionEps)
            return true;
          clipped = std::max(clipped, boxMax(part, axis) - aabbMin(box, axis));
        }
        if (std::abs(clipped) < kCollisionEps) {
          clipped = 0.0;
          return false;
        }
        return true;
      },
      expandHorizontalShell);
  return clipped;
}

// The host supplies efficient block-axis clipping and step candidates.
// Keep the requested Y for landing detection even when a support cache has
// already resolved vertical movement to zero.
template <class BlockAxis, class Steps>
Vec3 resolveCollisionAxes(const Aabb &box, Vec3 movement, double vertical,
                          float maxUpStep, bool onGround,
                          std::span<const ShapeBox> entityColliders,
                          BlockAxis blockAxis, Steps steps) {
  auto resolveAxis = [&](int axis, const Aabb &curBox, double dist) -> double {
    if (dist == 0.0)
      return 0.0;
    if (!entityColliders.empty())
      dist = collideAxis(axis, curBox, entityColliders, dist);
    if (std::abs(dist) < kCollisionEps)
      return 0.0;
    return blockAxis(axis, curBox, dist);
  };

  Vec3 movementStep{};
  movementStep.y = (vertical == 0.0) ? 0.0 : resolveAxis(1, box, vertical);
  if (std::abs(movement.x) < std::abs(movement.z)) {
    movementStep.z =
        resolveAxis(2, box.move(0.0, movementStep.y, 0.0), movement.z);
    movementStep.x = resolveAxis(
        0, box.move(0.0, movementStep.y, movementStep.z), movement.x);
  } else {
    movementStep.x =
        resolveAxis(0, box.move(0.0, movementStep.y, 0.0), movement.x);
    movementStep.z = resolveAxis(
        2, box.move(movementStep.x, movementStep.y, 0.0), movement.z);
  }

  const bool xCollision = movement.x != movementStep.x;
  const bool yCollision = movement.y != movementStep.y;
  const bool zCollision = movement.z != movementStep.z;
  const bool onGroundAfterCollision = yCollision && movement.y < 0.0;
  if (maxUpStep > 0.0f && (onGroundAfterCollision || onGround) &&
      (xCollision || zCollision)) {
    const Aabb groundedBox =
        onGroundAfterCollision ? box.move(0.0, movementStep.y, 0.0) : box;
    Aabb stepUpBox =
        groundedBox.expandTowards({movement.x, maxUpStep, movement.z});
    if (!onGroundAfterCollision)
      stepUpBox = stepUpBox.expandTowards({0.0, -1.0e-5f, 0.0});
    const auto colliders = steps(groundedBox, stepUpBox, movementStep);
    if (colliders.empty())
      return movementStep;
    const auto candidates = collectCandidateStepUpHeights(
        groundedBox, colliders, maxUpStep, static_cast<float>(movementStep.y));
    for (float h : candidates) {
      const Vec3 stepFromGround = collideWithShapes(
          {movement.x, static_cast<double>(h), movement.z}, groundedBox,
          colliders);
      if (stepFromGround.horizontalDistanceSqr() >
          movementStep.horizontalDistanceSqr()) {
        const double distToGround = box.minY - groundedBox.minY;
        return stepFromGround - Vec3{0.0, distToGround, 0.0};
      }
    }
  }
  return movementStep;
}

template <BlockCollisionReader Reader>
Vec3 resolveEntityCollision(const Reader &reader, const Aabb &box,
                            const Vec3 movement, const float maxUpStep,
                            const bool onGround,
                            std::span<const ShapeBox> entityColliders = {},
                            const bool expandHorizontalShell = false,
                            std::vector<ShapeBox> *stepUpScratch = nullptr) {
  if (movement.x == 0.0 && movement.y == 0.0 && movement.z == 0.0)
    return movement;

  const Aabb swept = box.expandTowards(movement);
  const bool hasSubEpsAxis =
      (movement.x != 0.0 && std::abs(movement.x) < kCollisionEps) ||
      (movement.y != 0.0 && std::abs(movement.y) < kCollisionEps) ||
      (movement.z != 0.0 && std::abs(movement.z) < kCollisionEps);
  if (hasSubEpsAxis) {
    // 对齐 World::collectEntityCollisions(swept.inflate(1e-7)) + Entity::collide：
    // 使用外扩 EPS 后的 swept 包围盒判定是否存在邻近实体碰撞体。
    const Aabb entitySwept = swept.inflate(kCollisionEps);
    bool hasEntityHit = false;
    for (const auto &c : entityColliders) {
      if (c.x1 > entitySwept.minX && c.x0 < entitySwept.maxX &&
          c.y1 > entitySwept.minY && c.y0 < entitySwept.maxY &&
          c.z1 > entitySwept.minZ && c.z0 < entitySwept.maxZ) {
        hasEntityHit = true;
        break;
      }
    }
    if (!hasEntityHit &&
        !hasBlockCollision(reader, swept, expandHorizontalShell)) {
      return movement;
    }
  }

  std::vector<ShapeBox> localColliders;
  auto blockAxis = [&](int axis, const Aabb &curBox, double dist) {
    return collideBlocksOnAxis(reader, axis, curBox, dist, expandHorizontalShell);
  };
  auto steps = [&](const Aabb &, const Aabb &stepUpBox, Vec3)
      -> std::span<const ShapeBox> {
    std::vector<ShapeBox> &colliders =
        stepUpScratch ? *stepUpScratch : localColliders;
    collectBlockCollisionBoxes(reader, stepUpBox, colliders,
                               expandHorizontalShell);
    if (!entityColliders.empty()) {
      colliders.insert(colliders.end(), entityColliders.begin(),
                       entityColliders.end());
    }
    return colliders;
  };
  return resolveCollisionAxes(box, movement, movement.y, maxUpStep, onGround,
                              entityColliders, blockAxis, steps);
}

} // namespace tuff
