#pragma once

#include "tuff/simulation/collision_kernel.hpp"
#include <limits>
#include <optional>
#include <tuple>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>

namespace tuff::sim {

// Entity.limitPistonMovement limits the accumulated displacement per axis.
inline Vec3 pistonMovement(Vec3 movement, std::int64_t time,
                           std::array<double, 3> &deltas,
                           std::int64_t &lastTime) {
  if (movement.lengthSqr() <= 1.0e-7)
    return movement;
  if (time != lastTime) {
    deltas.fill(0.0);
    lastTime = time;
  }
  auto restrict = [&](int axis, double amount) {
    double next =
        std::clamp(amount + deltas[axis], -0.51, 0.51);
    amount = next - deltas[axis];
    deltas[axis] = next;
    return amount;
  };
  if (movement.x != 0.0) {
    double x = restrict(0, movement.x);
    return std::abs(x) <= 1.0e-5f ? Vec3{} : Vec3{x, 0, 0};
  }
  if (movement.y != 0.0) {
    double y = restrict(1, movement.y);
    return std::abs(y) <= 1.0e-5f ? Vec3{} : Vec3{0, y, 0};
  }
  if (movement.z != 0.0) {
    double z = restrict(2, movement.z);
    return std::abs(z) <= 1.0e-5f ? Vec3{} : Vec3{0, 0, z};
  }
  return {};
}

inline bool shouldMove(Vec3 requested, Vec3 resolved) {
  // Entity.move compares the loss of squared length, including partial clips.
  const double lengthSqr = resolved.lengthSqr();
  return lengthSqr > 1.0e-7 || requested.lengthSqr() - lengthSqr < 1.0e-7;
}

// Collision reporting follows Entity.move, not the smaller sweep tolerance.
inline constexpr double kHorizontalCollisionEpsilon = 1.0e-5f;

// The body can be a host record or a view of one. Hooks own the collision
// reader, support lookup and gameplay effects. No scheduler or spatial index
// is required. A piston with no remaining displacement leaves all flags intact.
template <class Body, class Hooks>
inline void moveEntity(Body &body, Vec3 requested, bool piston, Hooks &&hooks) {
  if (body.noPhysics) {
    body.setPos(body.position + requested);
    body.horizontalCollision = false;
    body.verticalCollision = false;
    body.verticalCollisionBelow = false;
    if constexpr (requires { body.minorHorizontalCollision = false; })
      body.minorHorizontalCollision = false;
    return;
  }
  if (piston) {
    requested = hooks.limitPistonMovement(requested);
    if (requested.x == 0 && requested.y == 0 && requested.z == 0)
      return;
  }
  const Vec3 stuck = hooks.stuckMultiplier();
  if (stuck.lengthSqr() > 1.0e-7) {
    if (!piston)
      requested = requested.multiply(stuck.x, stuck.y, stuck.z);
    hooks.clearStuck();
    body.deltaMovement = {};
  }

  const Vec3 resolved = hooks.collide(requested);
  if (shouldMove(requested, resolved)) {
    if constexpr (requires { hooks.beforeMove(requested, resolved); })
      hooks.beforeMove(requested, resolved);
    body.setPos(body.position + resolved);
  }

  const bool hitX =
      !(std::abs(requested.x - resolved.x) < kHorizontalCollisionEpsilon);
  const bool hitZ =
      !(std::abs(requested.z - resolved.z) < kHorizontalCollisionEpsilon);
  body.horizontalCollision = hitX || hitZ;
  if (std::abs(requested.y) > 0.0 || hooks.authoritative()) {
    body.verticalCollision = requested.y != resolved.y;
    body.verticalCollisionBelow = body.verticalCollision && requested.y < 0.0;
    hooks.updateGround(body.verticalCollisionBelow, resolved);
  }
  hooks.checkFallDamage(resolved.y);
  if constexpr (requires { body.minorHorizontalCollision = false; })
    body.minorHorizontalCollision = false;
  if (body.horizontalCollision) {
    if (hitX)
      body.deltaMovement.x = 0;
    if (hitZ)
      body.deltaMovement.z = 0;
  }
  // Land before applying horizontal drag: the block may change velocity.
  const bool landed = body.verticalCollision && requested.y != resolved.y;
  hooks.afterCollision(landed, resolved);
  const float speed = hooks.speedFactor();
  body.deltaMovement.x *= speed;
  body.deltaMovement.z *= speed;
}

inline bool applyFluidCurrent(Vec3 &motion, Vec3 accumulatedCurrent,
                              int currentCount, double scale, bool isPlayer) {
  if (currentCount == 0 || accumulatedCurrent.lengthSqr() < 1.0e-5)
    return false;
  Vec3 impulse = isPlayer
                     ? accumulatedCurrent * (1.0 / currentCount)
                     : accumulatedCurrent.normalize();
  impulse = impulse * scale;
  if (std::abs(motion.x) < 0.003 && std::abs(motion.z) < 0.003 &&
      impulse.length() < 0.0045000000000000005) {
    impulse = impulse.normalize() * 0.0045000000000000005;
  }
  motion += impulse;
  return true;
}

inline double bubbleVelocity(double y, bool down, bool above) {
  if (above)
    return down ? std::max(-0.9, y - 0.03) : std::min(1.8, y + 0.1);
  return down ? std::max(-0.3, y - 0.03) : std::min(0.7, y + 0.06);
}

template <BlockCollisionReader Reader>
std::optional<Pos> supportingBlock(const Reader &reader, const Aabb &feet,
                                   Vec3 position) {
  std::optional<Pos> best;
  double nearest = std::numeric_limits<double>::max();
  visitBlockCollisionBoxes(reader, feet, 0.0,
      [&](Pos p, double, double, double, double, double, double) {
        const Vec3 center{p.x + 0.5, p.y + 0.5, p.z + 0.5};
        const double dist = (center - position).lengthSqr();
        if (dist < nearest || (dist == nearest &&
            (!best || std::tie(best->y, best->z, best->x) <
                        std::tie(p.y, p.z, p.x)))) {
          nearest = dist;
          best = p;
        }
        return true;
      }, true);
  return best;
}

template <class Find>
std::optional<Pos> supportAfterMove(bool ground, bool &noBlocks, Aabb box,
                                    std::optional<Vec3> movement, Find find) {
  if (!ground) {
    noBlocks = false;
    return {};
  }
  const Aabb feet{box.minX, box.minY - 1.0e-6, box.minZ,
                  box.maxX, box.minY, box.maxZ};
  auto support = find(feet);
  if (!support && !noBlocks && movement)
    support = find(feet.move(-movement->x, 0.0, -movement->z));
  noBlocks = !support;
  return support;
}

template <class Below>
float blockSpeedFactor(BlockState feet, Below below) {
  const float factor = feet.block().metadata().speedFactor;
  if (factor == 1.0f && !feet.is(Blocks::WATER) && !feet.is(Blocks::BUBBLE_COLUMN))
    return below().block().metadata().speedFactor;
  return factor;
}

} // namespace tuff::sim
