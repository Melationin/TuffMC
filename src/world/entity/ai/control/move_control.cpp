#include "rotation_math.hpp"
#include "tuff/world/levelgen/value_providers.hpp"
#include "tuff/world/entity/ai/control/move_control.hpp"
#include "tuff/world/entity/ai/control/look_control.hpp"
#include "tuff/world/entity/mob_base.hpp"
#include "tuff/core/shapes.hpp"

#include <algorithm>
#include <cmath>
#include <numbers>

namespace tuff {

MoveControl::MoveControl(Mob &mob) : mob_(mob) {}

void MoveControl::setWantedPosition(double x, double y, double z,
                                  double speedModifier) {
  wantedX_ = x;
  wantedY_ = y;
  wantedZ_ = z;
  speedModifier_ = speedModifier;
  if (operation_ != Operation::Jump) {
    operation_ = Operation::MoveTo;
  }
}

void MoveControl::strafe(float forwards, float right) {
  operation_ = Operation::Strafe;
  strafeForwards_ = forwards;
  strafeRight_ = right;
  speedModifier_ = 0.25;
}

void MoveControl::tick(World &world) {
  if (operation_ == Operation::Strafe) {
    const float speed =
        static_cast<float>(mob_.attributeValue(AttributeId::MovementSpeed));
    const float speedModified = static_cast<float>(speedModifier_) * speed;
    float xa = strafeForwards_;
    float za = strafeRight_;
    float dist = std::sqrt(xa * xa + za * za);
    if (dist < 1.0f) {
      dist = 1.0f;
    }

    dist = speedModified / dist;
    xa *= dist;
    za *= dist;
    const float rad = mob_.yaw * static_cast<float>(std::numbers::pi / 180.0);
    const float sinYaw = worldgen::worldgen_math::minecraftSin(rad);
    const float cosYaw = worldgen::worldgen_math::minecraftCos(rad);
    const float dx = xa * cosYaw - za * sinYaw;
    const float dz = za * cosYaw + xa * sinYaw;
    if (!isWalkable(world, dx, dz)) {
      strafeForwards_ = 1.0f;
      strafeRight_ = 0.0f;
    }

    mob_.setSpeed(speedModified);
    mob_.zza = strafeForwards_;
    mob_.xxa = strafeRight_;
    operation_ = Operation::Wait;
  } else if (operation_ == Operation::MoveTo) {
    operation_ = Operation::Wait;
    const double xd = wantedX_ - mob_.position.x;
    const double zd = wantedZ_ - mob_.position.z;
    const double yd = wantedY_ - mob_.position.y;
    const double dd = xd * xd + yd * yd + zd * zd;
    if (dd < static_cast<double>(kMinSpeedSqr)) {
      mob_.zza = 0.0f;
      return;
    }

    const float yRotD = ai_control::atan2Degrees(zd, xd) - 90.0f;
    mob_.yaw = rotlerp(mob_.yaw, yRotD, static_cast<float>(kMaxTurn));
    mob_.setSpeed(static_cast<float>(
        speedModifier_ * mob_.attributeValue(AttributeId::MovementSpeed)));

    const Pos pos = mob_.blockPosition();
    const BlockState blockState = world.getBlock(pos);
    const VoxelShape shape = blockState.is(Blocks::MOVING_PISTON)
                                 ? collisionShape(world, pos, blockState)
                                 : collisionShape(blockState);
    double shapeMaxY = 0.0;
    if (!shape.empty()) {
      double maxPixelY = 0.0;
      for (const ShapeBox &box : shape) {
        maxPixelY = std::max(maxPixelY, box.y1);
      }
      shapeMaxY = maxPixelY / 16.0;
    }

    const bool isDoor =
        blockState.block().isDoor() ||
        world.hasBlockTag(blockState, "minecraft:doors").value_or(false);
    const bool isFence =
        blockState.block().isFence() ||
        world.hasBlockTag(blockState, "minecraft:fences").value_or(false);
    const double horizSqr = xd * xd + zd * zd;
    const double minHoriz =
        std::max(1.0, static_cast<double>(mob_.dimensions().width));

    if ((yd > static_cast<double>(mob_.maxUpStep()) && horizSqr < minHoriz) ||
        (!shape.empty() &&
         mob_.position.y < shapeMaxY + static_cast<double>(pos.y) && !isDoor &&
         !isFence)) {
      mob_.jumpControl().jump();
      operation_ = Operation::Jump;
    }
  } else if (operation_ == Operation::Jump) {
    mob_.setSpeed(static_cast<float>(
        speedModifier_ * mob_.attributeValue(AttributeId::MovementSpeed)));
    if (mob_.onGround ||
        ((mob_.isInWater() || mob_.isInLava()) && mob_.isAffectedByFluids())) {
      operation_ = Operation::Wait;
    }
  } else {
    mob_.zza = 0.0f;
  }
}

bool MoveControl::isWalkable(World &world, float dx, float dz) const {
  if (NodeEvaluator *nodeEvaluator = mob_.navigation().getNodeEvaluator()) {
    const Pos probe{
        static_cast<int>(std::floor(mob_.position.x + static_cast<double>(dx))),
        mob_.blockPosition().y,
        static_cast<int>(std::floor(mob_.position.z + static_cast<double>(dz)))};
    if (nodeEvaluator->getPathType(world, mob_, probe) != PathType::WALKABLE) {
      return false;
    }
  }
  return true;
}

float MoveControl::rotlerp(float a, float b, float max) const noexcept {
  const float diff = std::clamp(ai_control::degreesDifference(a, b), -max, max);
  float result = a + diff;
  if (result < 0.0f) {
    result += 360.0f;
  } else if (result > 360.0f) {
    result -= 360.0f;
  }
  return result;
}

} // namespace tuff
