#pragma once

#include "tuff/simulation/rail_core.hpp"

#include <algorithm>
#include <cmath>
#include <numbers>
#include <optional>

namespace tuff::minecart_sim {

inline std::optional<Vec3> pushImpulse(Vec3 position, Vec3 target) {
  double xa = target.x - position.x;
  double za = target.z - position.z;
  double dd = xa * xa + za * za;
  if (dd >= static_cast<double>(1.0e-4f)) {
    dd = std::sqrt(dd);
    xa /= dd;
    za /= dd;
    double pow = 1.0 / dd;
    if (pow > 1.0)
      pow = 1.0;
    xa *= pow * static_cast<double>(0.1f) * 0.5;
    za *= pow * static_cast<double>(0.1f) * 0.5;
    return Vec3{xa, 0.0, za};
  }
  return std::nullopt;
}

// AbstractMinecart.push runs on the neighbour, so its yaw gates the collision.
template <class Cart, class Push>
void pushCarts(Cart &self, Cart *other, Vec3 impulse, bool experimental,
               bool furnace, bool otherFurnace, Push push) {
  const auto normalizeVanilla = [](Vec3 v) {
    const double len = v.length();
    return len < static_cast<double>(1.0e-5f) ? Vec3{} : v * (1.0 / len);
  };
  const double xa = impulse.x, za = impulse.z;
  auto &deltaMovement = self.deltaMovement;
  const auto position = self.position;
  const auto yaw = self.yaw;
  const double xo =
      experimental ? deltaMovement.x : (other->position.x - position.x);
  const double zo =
      experimental ? deltaMovement.z : (other->position.z - position.z);
  const Vec3 dir = normalizeVanilla({xo, 0.0, zo});
  const Vec3 facing = normalizeVanilla(
      {std::cos(yaw * std::numbers::pi / 180.0), 0.0,
       std::sin(yaw * std::numbers::pi / 180.0)});
  const double dotValue = std::abs(dir.x * facing.x + dir.z * facing.z);
  if (!(dotValue < static_cast<double>(0.8f)) || experimental) {
    const Vec3 movement = deltaMovement;
    const Vec3 entityMovement = other->deltaMovement;
    if (otherFurnace && !furnace) {
      deltaMovement = movement.multiply(0.2, 1.0, 0.2);
      push(self, entityMovement.x - xa, 0.0, entityMovement.z - za);
      other->deltaMovement = entityMovement.multiply(0.95, 1.0, 0.95);
    } else if (!otherFurnace && furnace) {
      other->deltaMovement = entityMovement.multiply(0.2, 1.0, 0.2);
      push(*other, movement.x + xa, 0.0, movement.z + za);
      deltaMovement = movement.multiply(0.95, 1.0, 0.95);
    } else {
      const double xdd = (entityMovement.x + movement.x) / 2.0;
      const double zdd = (entityMovement.z + movement.z) / 2.0;
      deltaMovement = movement.multiply(0.2, 1.0, 0.2);
      push(self, xdd - xa, 0.0, zdd - za);
      other->deltaMovement = entityMovement.multiply(0.2, 1.0, 0.2);
      push(*other, xdd + xa, 0.0, zdd + za);
    }
  }
}

inline constexpr double gravity(bool inWater) noexcept {
  return inWater ? 0.005 : 0.04;
}

inline constexpr double oldMaxSpeed(bool inWater) noexcept {
  return inWater ? 0.2 : 0.4;
}

inline Vec3 naturalSlowdown(Vec3 movement, bool inWater, bool occupied,
                            bool improvements) noexcept {
  const double factor = occupied ? 0.997 : (improvements ? 0.975 : 0.96);
  Vec3 result = movement.multiply(factor, 0.0, factor);
  if (inWater)
    result = result * static_cast<double>(0.95f);
  return result;
}

template <class W>
Pos railBlockPos(const W &world, Vec3 position) {
  int xt = static_cast<int>(std::floor(position.x));
  int yt = static_cast<int>(std::floor(position.y));
  int zt = static_cast<int>(std::floor(position.z));
  if (isRailBlock(world.getBlock({xt, yt - 1, zt})))
    --yt;
  return {xt, yt, zt};
}

template <class W>
std::optional<Vec3> railPosAt(const W &world, double x, double y,
                              double z) {
  const auto [xt, yt, zt] = railBlockPos(world, {x, y, z});
  const BlockState state = world.getBlock({xt, yt, zt});
  if (!isRailBlock(state))
    return std::nullopt;
  const RailShape shape = railShapeOf(state);
  const auto exits = railExits(shape);
  const Pos exit0 = exits.first, exit1 = exits.second;
  const double x0 = xt + 0.5 + exit0.x * 0.5;
  const double y0 = yt + 0.0625 + exit0.y * 0.5;
  const double z0 = zt + 0.5 + exit0.z * 0.5;
  const double x1 = xt + 0.5 + exit1.x * 0.5;
  const double y1 = yt + 0.0625 + exit1.y * 0.5;
  const double z1 = zt + 0.5 + exit1.z * 0.5;
  const double xD = x1 - x0;
  const double yD = (y1 - y0) * 2.0;
  const double zD = z1 - z0;
  double progress;
  if (xD == 0.0)
    progress = z - zt;
  else if (zD == 0.0)
    progress = x - xt;
  else {
    const double xx = x - x0, zz = z - z0;
    progress = (xx * xD + zz * zD) * 2.0;
  }
  x = x0 + xD * progress;
  y = y0 + yD * progress;
  z = z0 + zD * progress;
  if (yD < 0.0)
    y += 1.0;
  else if (yD > 0.0)
    y += 0.5;
  return Vec3{x, y, z};
}

template <class Cart, class Move>
void comeOffTrack(Cart &cart, double max, Move move) {
  Vec3 &velocity = cart.deltaMovement;
  velocity = {std::clamp(velocity.x, -max, max), velocity.y,
              std::clamp(velocity.z, -max, max)};
  if (cart.onGround)
    velocity = velocity * 0.5;
  move(velocity);
  if (!cart.onGround)
    velocity = velocity * 0.95;
}

// OldMinecartBehavior.moveAlongTrack. Keep collision-aware movement on the
// host. The speed cap is queried after snapping to the rail, drag after moving
// (container and furnace minecarts supply their own drag on the full host).
template <class W, class Cart, class MaxSpeed, class Slowdown>
void moveAlongTrack(W &world, Cart &cart, Pos pos, const BlockState &state,
                    bool inWater, double scale, MaxSpeed maxSpeed,
                    Slowdown slowdown) {
  const Vec3 &position = cart.position;
  Vec3 &deltaMovement = cart.deltaMovement;
  cart.fallDistance = 0.0;
  double x = position.x, y = position.y, z = position.z;
  const auto oldP = railPosAt(world, x, y, z);
  y = pos.y;
  bool powerTrack = false, haltTrack = false;
  if (state.is(Blocks::POWERED_RAIL)) {
    powerTrack = poweredOf(state);
    haltTrack = !powerTrack;
  }
  const double slideSpeed = 0.0078125 * (inWater ? 0.2 : 1.0);
  const RailShape shape = railShapeOf(state);
  switch (shape) {
  case RailShape::AscendingEast:
    deltaMovement.x -= slideSpeed;
    ++y;
    break;
  case RailShape::AscendingWest:
    deltaMovement.x += slideSpeed;
    ++y;
    break;
  case RailShape::AscendingNorth:
    deltaMovement.z += slideSpeed;
    ++y;
    break;
  case RailShape::AscendingSouth:
    deltaMovement.z -= slideSpeed;
    ++y;
    break;
  default:
    break;
  }
  Vec3 movement = deltaMovement;
  const auto exits = railExits(shape);
  const Pos exit0 = exits.first, exit1 = exits.second;
  double xD = exit1.x - exit0.x, zD = exit1.z - exit0.z;
  const double length = std::sqrt(xD * xD + zD * zD);
  if (movement.x * xD + movement.z * zD < 0.0) {
    xD = -xD;
    zD = -zD;
  }
  const double pow = std::min(2.0, movement.horizontalDistance());
  deltaMovement = {pow * xD / length, movement.y, pow * zD / length};
  if (haltTrack) {
    const double speedLength = deltaMovement.horizontalDistance();
    if (speedLength < 0.03)
      deltaMovement = {};
    else
      deltaMovement = deltaMovement.multiply(0.5, 0.0, 0.5);
  }
  const double x0 = pos.x + 0.5 + exit0.x * 0.5;
  const double z0 = pos.z + 0.5 + exit0.z * 0.5;
  const double x1 = pos.x + 0.5 + exit1.x * 0.5;
  const double z1 = pos.z + 0.5 + exit1.z * 0.5;
  xD = x1 - x0;
  zD = z1 - z0;
  double progress;
  if (xD == 0.0)
    progress = z - pos.z;
  else if (zD == 0.0)
    progress = x - pos.x;
  else {
    const double xx = x - x0, zz = z - z0;
    progress = (xx * xD + zz * zD) * 2.0;
  }
  x = x0 + xD * progress;
  z = z0 + zD * progress;
  cart.setPos(x, y, z);
  const double max = maxSpeed();
  movement = deltaMovement;
  cart.move(world, {std::clamp(scale * movement.x, -max, max), 0.0,
                    std::clamp(scale * movement.z, -max, max)});
  if (exit0.y != 0 &&
      static_cast<int>(std::floor(position.x)) - pos.x == exit0.x &&
      static_cast<int>(std::floor(position.z)) - pos.z == exit0.z)
    cart.setPos(position.x, position.y + exit0.y, position.z);
  else if (exit1.y != 0 &&
           static_cast<int>(std::floor(position.x)) - pos.x == exit1.x &&
           static_cast<int>(std::floor(position.z)) - pos.z == exit1.z)
    cart.setPos(position.x, position.y + exit1.y, position.z);
  deltaMovement = slowdown(deltaMovement);
  const auto newP = railPosAt(world, position.x, position.y, position.z);
  if (newP && oldP) {
    const double speed = (oldP->y - newP->y) * 0.05;
    const double otherPow = deltaMovement.horizontalDistance();
    if (otherPow > 0.0)
      deltaMovement = deltaMovement.multiply((otherPow + speed) / otherPow,
                                             1.0,
                                             (otherPow + speed) / otherPow);
    cart.setPos(position.x, newP->y, position.z);
  }
  const int xn = static_cast<int>(std::floor(position.x));
  const int zn = static_cast<int>(std::floor(position.z));
  if (xn != pos.x || zn != pos.z) {
    const double otherPow = deltaMovement.horizontalDistance();
    deltaMovement = {otherPow * (xn - pos.x), deltaMovement.y,
                     otherPow * (zn - pos.z)};
  }
  if (powerTrack) {
    const double speedLength = deltaMovement.horizontalDistance();
    if (speedLength > 0.01)
      deltaMovement += Vec3{deltaMovement.x / speedLength * 0.06, 0.0,
                            deltaMovement.z / speedLength * 0.06};
    else {
      double dx = deltaMovement.x, dz = deltaMovement.z;
      if (shape == RailShape::EastWest) {
        if (isRedstoneConductor(world.getBlock(pos.relative(Direction::West))))
          dx = 0.02;
        else if (isRedstoneConductor(
                     world.getBlock(pos.relative(Direction::East))))
          dx = -0.02;
      } else if (shape == RailShape::NorthSouth) {
        if (isRedstoneConductor(
                world.getBlock(pos.relative(Direction::North))))
          dz = 0.02;
        else if (isRedstoneConductor(
                     world.getBlock(pos.relative(Direction::South))))
          dz = -0.02;
      }
      deltaMovement = {dx, deltaMovement.y, dz};
    }
  }
}

template <class Cart> void updateRotation(Cart &cart) {
  cart.pitch = 0;
  double xDiff = cart.oldPosition.x - cart.position.x;
  double zDiff = cart.oldPosition.z - cart.position.z;
  if (xDiff * xDiff + zDiff * zDiff > 0.001) {
    cart.yaw = static_cast<float>(std::atan2(zDiff, xDiff) * 180.0 /
                                  std::numbers::pi);
    if (cart.flipped)
      cart.yaw += 180.0f;
  }
  double diff =
      std::fmod(static_cast<double>(cart.yaw) - cart.oldYaw + 180.0, 360.0);
  if (diff < 0.0)
    diff += 360.0;
  const float rotDiff = static_cast<float>(diff - 180.0);
  if (rotDiff < -170.0f || rotDiff >= 170.0f) {
    cart.yaw += 180.0f;
    cart.flipped = !cart.flipped;
  }
  cart.yaw = std::fmod(cart.yaw, 360.0f);
  cart.pitch = std::fmod(cart.pitch, 360.0f);
}

// OldMinecartBehavior.tick. The cart owns its state, and the host supplies
// environmental queries, passenger-specific drag and externally visible effects.
template <class Level, class Cart, class Wet, class Speed, class Slowdown,
          class Activate, class Contacts>
void stepDefault(Level &level, Cart &cart, Wet wet, Speed speed,
                 Slowdown slowdown, double passengerScale, Activate activate,
                 Contacts contacts) {
  const bool inWater = wet();
  if (!cart.isNoGravity())
    cart.deltaMovement.y -= gravity(inWater);
  const Pos pos = railBlockPos(level, cart.position);
  const auto state = level.getBlock(pos);
  cart.onRails = isRailBlock(state);
  if (cart.onRails) {
    moveAlongTrack(level, cart, pos, state, inWater, passengerScale, speed,
                   slowdown);
    if (state.is(Blocks::ACTIVATOR_RAIL))
      activate(pos, poweredOf(state));
  } else {
    comeOffTrack(cart, speed(), [&](Vec3 v) { cart.move(level, v); });
  }
  cart.applyEffectsFromBlocks(level);
  updateRotation(cart);
  contacts();
}

} // namespace tuff::minecart_sim
