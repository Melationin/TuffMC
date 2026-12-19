#include "tuff/world/entity/ai/navigation/water_bound_path_navigation.hpp"

#include "tuff/world/block/random_tick.hpp"
#include "tuff/world/entity/ai/pathfinder/swim_node_evaluator.hpp"
#include "tuff/world/entity/mob_base.hpp"
#include "tuff/world/level/world.hpp"

namespace tuff {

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
  // The base navigation calls canMoveDirectly without passing its World.
  pathFollowingWorld_ = &world;
  PathNavigation::followThePath(world);
  pathFollowingWorld_ = nullptr;
}

bool WaterBoundPathNavigation::canMoveDirectly(const Vec3 &startPos,
                                               const Vec3 &stopPos) const {
  const Vec3 to{stopPos.x, stopPos.y + mob_.dimensions().height * 0.5,
                stopPos.z};
  return pathFollowingWorld_ && !pathFollowingWorld_->clip(startPos, to);
}

} // namespace tuff
