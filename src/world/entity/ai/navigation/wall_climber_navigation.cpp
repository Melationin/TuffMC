#include "tuff/world/entity/ai/navigation/wall_climber_navigation.hpp"
#include "tuff/world/entity/mob_base.hpp"
#include "tuff/world/level/world.hpp"

#include <cmath>

namespace tuff {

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
  const double widthSqr = bbWidth * bbWidth;
  const double dx = static_cast<double>(target.x) + 0.5 - mob_.position.x;
  const double dy = static_cast<double>(target.y) + 0.5 - mob_.position.y;
  const double dz = static_cast<double>(target.z) + 0.5 - mob_.position.z;
  const double horizDistSqr = dx * dx + dz * dz;
  const double projectedDy =
      std::floor(mob_.position.y) + 0.5 - mob_.position.y;
  const bool withinTarget = horizDistSqr + dy * dy < widthSqr;
  const bool withinProjectedTarget =
      mob_.position.y > static_cast<double>(target.y) &&
      horizDistSqr + projectedDy * projectedDy < widthSqr;

  if (!withinTarget && !withinProjectedTarget) {
    mob_.moveControl().setWantedPosition(static_cast<double>(target.x),
                                         static_cast<double>(target.y),
                                         static_cast<double>(target.z),
                                         speedModifier_);
  } else {
    pathToPosition_.reset();
  }
}

} // namespace tuff
