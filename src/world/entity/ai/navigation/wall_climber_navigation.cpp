#include "redstone/world/entity/ai/navigation/wall_climber_navigation.hpp"
#include "redstone/world/entity/mob.hpp"
#include "redstone/world/level/engine.hpp"

#include <algorithm>
#include <cmath>

namespace redstone {

WallClimberNavigation::WallClimberNavigation(Mob &mob)
    : GroundPathNavigation(mob) {}

std::unique_ptr<Path> WallClimberNavigation::createPath(World &world, Pos pos,
                                                        int accuracy) {
  pathToPosition_ = pos;
  return GroundPathNavigation::createPath(world, pos, accuracy);
}

std::unique_ptr<Path>
WallClimberNavigation::createPath(World &world, const Entity &target,
                                  int accuracy) {
  pathToPosition_ = target.blockPosition();
  return GroundPathNavigation::createPath(world, target, accuracy);
}

bool WallClimberNavigation::moveTo(World &world, const Entity &target,
                                   double speed) {
  auto newPath = createPath(world, target, 0);
  if (newPath != nullptr) {
    return GroundPathNavigation::moveTo(world, std::move(newPath), speed);
  }
  pathToPosition_ = target.blockPosition();
  speedModifier_ = speed;
  return true;
}

void WallClimberNavigation::tick(World &world) {
  if (!isDone()) {
    GroundPathNavigation::tick(world);
    return;
  }
  if (!pathToPosition_.has_value()) {
    return;
  }

  const Pos target = *pathToPosition_;
  const double bbWidth = static_cast<double>(mob_.dimensions().width);
  const double horizRadius = std::max(bbWidth, 1.0);
  const double dx = static_cast<double>(target.x) + 0.5 - mob_.position.x;
  const double dy = static_cast<double>(target.y) + 0.5 - mob_.position.y;
  const double dz = static_cast<double>(target.z) + 0.5 - mob_.position.z;
  const double horizDistSqr = dx * dx + dz * dz;
  const double horizRadiusSqr = horizRadius * horizRadius;
  const double floorMobY = std::floor(mob_.position.y) + 0.5 - mob_.position.y;

  const bool withinTarget =
      horizDistSqr < horizRadiusSqr &&
      (std::abs(mob_.position.y - static_cast<double>(target.y)) <= bbWidth ||
       (horizDistSqr + dy * dy) < horizRadiusSqr);
  const bool aboveAndHorizontallyClose =
      mob_.position.y > static_cast<double>(target.y) &&
      (horizDistSqr + floorMobY * floorMobY) < horizRadiusSqr;

  if (!withinTarget && !aboveAndHorizontallyClose) {
    mob_.moveControl().setWantedPosition(static_cast<double>(target.x),
                                         static_cast<double>(target.y),
                                         static_cast<double>(target.z),
                                         speedModifier_);
  } else {
    pathToPosition_.reset();
  }
}

} // namespace redstone
