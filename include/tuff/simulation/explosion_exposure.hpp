#pragma once

#include "tuff/simulation/collision_kernel.hpp"

#include <cmath>
#include <limits>

namespace tuff::explosion {

// BlockGetter.traverseBlocks. Visit every crossed cell in vanilla tie order.
// The host clips against the original segment, not its expanded endpoints.
template <class Hits>
bool traverseSegment(Vec3 from, Vec3 to, Hits hits) {
  const double rawX = to.x - from.x;
  const double rawY = to.y - from.y;
  const double rawZ = to.z - from.z;
  const double fromX = from.x - rawX * 1.0e-7;
  const double fromY = from.y - rawY * 1.0e-7;
  const double fromZ = from.z - rawZ * 1.0e-7;
  const double toX = to.x + rawX * 1.0e-7;
  const double toY = to.y + rawY * 1.0e-7;
  const double toZ = to.z + rawZ * 1.0e-7;

  int cellX = collisionFloorToInt(fromX);
  int cellY = collisionFloorToInt(fromY);
  int cellZ = collisionFloorToInt(fromZ);
  if (hits(cellX, cellY, cellZ))
    return true;

  const double dx = toX - fromX;
  const double dy = toY - fromY;
  const double dz = toZ - fromZ;
  const int stepX = dx == 0.0 ? 0 : (dx > 0.0 ? 1 : -1);
  const int stepY = dy == 0.0 ? 0 : (dy > 0.0 ? 1 : -1);
  const int stepZ = dz == 0.0 ? 0 : (dz > 0.0 ? 1 : -1);
  const double deltaX =
      stepX == 0 ? std::numeric_limits<double>::max() : stepX / dx;
  const double deltaY =
      stepY == 0 ? std::numeric_limits<double>::max() : stepY / dy;
  const double deltaZ =
      stepZ == 0 ? std::numeric_limits<double>::max() : stepZ / dz;
  const double fracX = fromX - std::floor(fromX);
  const double fracY = fromY - std::floor(fromY);
  const double fracZ = fromZ - std::floor(fromZ);
  double nextX = deltaX * (stepX > 0 ? 1.0 - fracX : fracX);
  double nextY = deltaY * (stepY > 0 ? 1.0 - fracY : fracY);
  double nextZ = deltaZ * (stepZ > 0 ? 1.0 - fracZ : fracZ);

  while (nextX <= 1.0 || nextY <= 1.0 || nextZ <= 1.0) {
    if (nextX < nextY) {
      if (nextX < nextZ) {
        cellX += stepX;
        nextX += deltaX;
      } else {
        cellZ += stepZ;
        nextZ += deltaZ;
      }
    } else if (nextY < nextZ) {
      cellY += stepY;
      nextY += deltaY;
    } else {
      cellZ += stepZ;
      nextZ += deltaZ;
    }
    if (hits(cellX, cellY, cellZ))
      return true;
  }
  return false;
}

// ServerExplosion.getSeenPercent samples a lattice on the entity bounds.
// Keep the horizontal offsets available for the full world's empty-box cache.
struct ExposureSamples {
  Aabb bb;
  double xs, ys, zs, xOffset, zOffset;

  explicit ExposureSamples(Aabb box) noexcept
      : bb(box), xs(1.0 / ((bb.maxX - bb.minX) * 2.0 + 1.0)),
        ys(1.0 / ((bb.maxY - bb.minY) * 2.0 + 1.0)),
        zs(1.0 / ((bb.maxZ - bb.minZ) * 2.0 + 1.0)),
        xOffset((1.0 - std::floor(1.0 / xs) * xs) / 2.0),
        zOffset((1.0 - std::floor(1.0 / zs) * zs) / 2.0) {}

  bool valid() const noexcept { return xs > 0 && ys > 0 && zs > 0; }

  template <class Blocked>
  double visibleFraction(Blocked blocked) const {
    if (!valid())
      return 0.0;
    int hits = 0, count = 0;
    for (double xx = 0; xx <= 1.0; xx += xs)
      for (double yy = 0; yy <= 1.0; yy += ys)
        for (double zz = 0; zz <= 1.0; zz += zs) {
          Vec3 from{bb.minX + xx * (bb.maxX - bb.minX) + xOffset,
                    bb.minY + yy * (bb.maxY - bb.minY),
                    bb.minZ + zz * (bb.maxZ - bb.minZ) + zOffset};
          if (!blocked(from))
            ++hits;
          ++count;
        }
    return count ? static_cast<double>(hits) / count : 0;
  }
};

inline Aabb entitySearchBox(Vec3 center, double doubleRadius) noexcept {
  return {std::floor(center.x - doubleRadius - 1.0),
          std::floor(center.y - doubleRadius - 1.0),
          std::floor(center.z - doubleRadius - 1.0),
          std::floor(center.x + doubleRadius + 1.0) + 1.0,
          std::floor(center.y + doubleRadius + 1.0) + 1.0,
          std::floor(center.z + doubleRadius + 1.0) + 1.0};
}

struct Impact {
  double power;
  float damage;
};

inline Impact entityImpact(double distanceFraction, double exposure,
                           double doubleRadius) noexcept {
  const double power = (1.0 - distanceFraction) * exposure;
  return {power, static_cast<float>(
                     (power * power + power) / 2.0 * 7.0 * doubleRadius + 1.0)};
}

// Snapshot candidates before applying damage. Dropped items and other
// entities created by a callback do not participate in this explosion.
template <class Level, class Entity, class Visit>
void visitTargets(Level &level, Entity *source, Vec3 center, float radius,
                  Visit visit) {
  if (radius < 1.0e-5f)
    return;
  const double diameter = static_cast<double>(radius) * 2.0;
  const double limit = diameter * diameter * (1.0 + 1.0e-12);
  auto candidates = level.entitiesIn(entitySearchBox(center, diameter));
  for (Entity *entity : candidates) {
    if (!entity || entity == source || entity->isRemoved())
      continue;
    const double distSqr = entity->distanceToSqr(center);
    if (distSqr > limit)
      continue;
    const double dist = std::sqrt(distSqr) / diameter;
    if (dist <= 1.0)
      visit(entity, dist, diameter);
  }
}

} // namespace tuff::explosion
