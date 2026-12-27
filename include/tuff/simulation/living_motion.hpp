#pragma once

#include "tuff/core/geometry.hpp"
#include <algorithm>
#include <cmath>

namespace tuff::sim::living {

// LivingEntity.aiStep, before handling input. Players stop as a pair on XZ.
inline void trimMotion(Vec3 &v, bool player) noexcept {
  if (player) {
    if (v.horizontalDistanceSqr() < 9.0e-6)
      v.x = v.z = 0.0;
  } else {
    if (std::abs(v.x) < 0.003)
      v.x = 0.0;
    if (std::abs(v.z) < 0.003)
      v.z = 0.0;
  }
  if (std::abs(v.y) < 0.003)
    v.y = 0.0;
}

inline double gravity(double attribute, bool disabled, bool slowFalling = false) {
  return disabled ? 0.0 : slowFalling ? std::min(attribute, 0.01) : attribute;
}

inline float jumpPower(float strength, float multiplier, float blockFactor,
                       float boost = 0.0f) {
  return strength * multiplier * blockFactor + boost;
}

// Capture ground contact and friction BEFORE moving. Collision can change
// both the supporting block and onGround. Apply gravity to the resulting Y.
struct AirTravel {
  float friction;
  float acceleration;

  Vec3 finish(Vec3 v, double gravity, int levitationLevel = 0) const {
    if (levitationLevel > 0)
      v.y += (0.05 * levitationLevel - v.y) * 0.2;
    else
      v.y -= gravity;
    return v.multiply(friction, 0.98f, friction);
  }
};

inline AirTravel air(bool grounded, float blockFriction, float speed) {
  if (!grounded)
    return {0.91f, 0.02f};
  const float f = blockFriction;
  return {f * 0.91f, speed * (0.21600002f / (f * f * f))};
}

// LivingEntity.travelInFluid samples gravity and falling direction before
// moving. Water and shallow lava use the same sinking correction.
inline Vec3 sink(Vec3 v, double gravity, bool falling, bool sprinting) {
  if (gravity != 0.0 && !sprinting) {
    if (falling && std::abs(v.y - 0.005) >= 0.003 &&
        std::abs(v.y - gravity / 16.0) < 0.003)
      v.y = -0.003;
    else
      v.y -= gravity / 16.0;
  }
  return v;
}

struct WaterTravel {
  float friction;
  float acceleration;

  Vec3 finish(Vec3 v, double gravity, bool falling, bool sprinting) const {
    return sink(v.multiply(friction, 0.8f, friction), gravity, falling, sprinting);
  }
};

inline WaterTravel water(bool grounded, float speed, float efficiency,
                         bool sprinting = false, float drag = 0.8f,
                         bool dolphinsGrace = false) {
  float friction = sprinting ? 0.9f : drag;
  float acceleration = 0.02f;
  if (!grounded)
    efficiency *= 0.5f;
  if (efficiency > 0.0f) {
    friction += (0.54600006f - friction) * efficiency;
    acceleration += (speed - acceleration) * efficiency;
  }
  return {dolphinsGrace ? 0.96f : friction, acceleration};
}

inline Vec3 finishLava(Vec3 v, double gravity, bool falling, bool sprinting,
                       bool shallow) {
  v = shallow ? sink(v.multiply(0.5, 0.8f, 0.5), gravity, falling, sprinting)
              : v * 0.5;
  if (gravity != 0.0)
    v.y -= gravity / 4.0;
  return v;
}

template <class IsFree>
void jumpOutOfFluid(Vec3 &v, bool hitWall, double y, double oldY, IsFree isFree) {
  if (hitWall && isFree(v.x, v.y + static_cast<double>(0.6f) - y + oldY, v.z))
    v.y = 0.3f;
}

} // namespace tuff::sim::living
