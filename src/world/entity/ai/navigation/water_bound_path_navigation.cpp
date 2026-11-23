#include "redstone/world/entity/ai/navigation/water_bound_path_navigation.hpp"

#include "redstone/world/block/random_tick.hpp"
#include "redstone/world/entity/ai/pathfinder/swim_node_evaluator.hpp"
#include "redstone/world/entity/mob.hpp"
#include "redstone/world/level/engine.hpp"

#include <algorithm>
#include <cmath>

namespace redstone {

WaterBoundPathNavigation::WaterBoundPathNavigation(Mob &mob,
                                                   bool allowBreaching)
    : PathNavigation(mob),
      allowBreaching_(allowBreaching || mob.typeName() == "minecraft:dolphin") {
  ensurePathFinder();
}

std::unique_ptr<PathFinder>
WaterBoundPathNavigation::createPathFinder(int maxVisitedNodes) {
  allowBreaching_ = allowBreaching_ || mob_.typeName() == "minecraft:dolphin";
  auto evaluator = std::make_unique<SwimNodeEvaluator>(allowBreaching_);
  evaluator->setCanPassDoors(false);
  nodeEvaluator_ = evaluator.get();
  return std::make_unique<PathFinder>(std::move(evaluator), maxVisitedNodes);
}

bool WaterBoundPathNavigation::canUpdatePath() const {
  return allowBreaching_ || mob_.isInWater() || mob_.isInLava();
}

Vec3 WaterBoundPathNavigation::getTempMobPos(World &world) const {
  (void)world;
  return Vec3{mob_.position.x,
              mob_.position.y +
                  static_cast<double>(mob_.dimensions().height) * 0.5,
              mob_.position.z};
}

double WaterBoundPathNavigation::getGroundY(World &world,
                                            const Vec3 &target) const {
  (void)world;
  return target.y;
}

bool WaterBoundPathNavigation::isStableDestination(World &world,
                                                   Pos pos) const {
  return !isSolidRenderState(world.getBlock(pos));
}

void WaterBoundPathNavigation::followThePath(World &world) {
  const Vec3 mobPos = getTempMobPos(world);
  const float bbWidth = mob_.dimensions().width;
  maxDistanceToWaypoint_ =
      bbWidth > 0.75f ? bbWidth / 2.0f : 0.75f - bbWidth / 2.0f;

  const Pos currentNodePos = path_->getNextNodePos();
  const double halfOffset = static_cast<int>(bbWidth + 1.0f) * 0.5;
  const double xDistance =
      std::abs(mob_.position.x - (static_cast<double>(currentNodePos.x) + halfOffset));
  const double yDistance =
      std::abs(mob_.position.y - static_cast<double>(currentNodePos.y));
  const double zDistance =
      std::abs(mob_.position.z - (static_cast<double>(currentNodePos.z) + halfOffset));

  const double yThreshold = std::min(
      1.0, std::max(static_cast<double>(maxDistanceToWaypoint_),
                    static_cast<double>(mob_.dimensions().height) * 0.5));
  const bool isCloseEnoughToCurrentNode =
      xDistance < static_cast<double>(maxDistanceToWaypoint_) &&
      zDistance < static_cast<double>(maxDistanceToWaypoint_) &&
      yDistance < yThreshold;

  if (isCloseEnoughToCurrentNode ||
      (canCutCorner(path_->getNextNode().type) &&
       shouldTargetNextNodeInDirection(mobPos))) {
    path_->advance();
  }

  doStuckDetection(mobPos);
}

} // namespace redstone
