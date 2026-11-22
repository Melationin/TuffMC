#include "redstone/world/entity/ai/navigation/ground_path_navigation.hpp"
#include "redstone/world/block/block.hpp"
#include "redstone/world/entity/ai/pathfinder/walk_node_evaluator.hpp"
#include "redstone/world/entity/mob.hpp"
#include "redstone/world/fluid/fluid.hpp"
#include "redstone/world/level/engine.hpp"

#include <cmath>

namespace redstone {

GroundPathNavigation::GroundPathNavigation(Mob &mob) : PathNavigation(mob) {
  ensurePathFinder();
}

std::unique_ptr<PathFinder>
GroundPathNavigation::createPathFinder(int maxVisitedNodes) {
  auto evaluator = std::make_unique<WalkNodeEvaluator>();
  nodeEvaluator_ = evaluator.get();
  return std::make_unique<PathFinder>(std::move(evaluator), maxVisitedNodes);
}

bool GroundPathNavigation::canUpdatePath() const {
  return mob_.onGround || mob_.isInWater() || mob_.isInLava() ||
         mob_.isPassenger();
}

Vec3 GroundPathNavigation::getTempMobPos(World &world) const {
  return Vec3{mob_.position.x, static_cast<double>(getSurfaceY(world)),
              mob_.position.z};
}

std::unique_ptr<Path> GroundPathNavigation::createPath(World &world, Pos pos,
                                                       int accuracy) {
  const int chunkX = pos.x >> 4;
  const int chunkZ = pos.z >> 4;
  if (!world.isChunkLoaded(chunkX, chunkZ)) {
    return nullptr;
  }
  if (!canPathToTargetsBelowSurface_) {
    pos = findSurfacePosition(world, pos, accuracy);
  }
  return PathNavigation::createPath(world, pos, accuracy);
}

std::unique_ptr<Path>
GroundPathNavigation::createPath(World &world, const Entity &target,
                                 int accuracy) {
  return createPath(world, target.blockPosition(), accuracy);
}

Pos GroundPathNavigation::findSurfacePosition(World &world, Pos pos,
                                              int accuracy) const {
  (void)accuracy;
  if (world.getBlock(pos).isAir()) {
    Pos columnPos{pos.x, pos.y - 1, pos.z};
    while (columnPos.y >= world.minY() && world.getBlock(columnPos).isAir()) {
      --columnPos.y;
    }
    if (columnPos.y >= world.minY()) {
      return Pos{columnPos.x, columnPos.y + 1, columnPos.z};
    }
    columnPos.y = pos.y + 1;
    while (columnPos.y < world.maxY() && world.getBlock(columnPos).isAir()) {
      ++columnPos.y;
    }
    pos = columnPos;
  }

  if (!blocksMotion(world.getBlock(pos))) {
    return pos;
  }
  Pos columnPos{pos.x, pos.y + 1, pos.z};
  while (columnPos.y < world.maxY() && blocksMotion(world.getBlock(columnPos))) {
    ++columnPos.y;
  }
  return columnPos;
}

int GroundPathNavigation::getSurfaceY(World &world) const {
  if (mob_.isInWater() && canFloat()) {
    int surface = mob_.blockPosition().y;
    const int bx = static_cast<int>(std::floor(mob_.position.x));
    const int bz = static_cast<int>(std::floor(mob_.position.z));
    BlockState state = world.getBlock(Pos{bx, surface, bz});
    int steps = 0;
    while (state.is(Blocks::WATER) ||
           fluidStateOf(state).is(Fluids::water())) {
      ++surface;
      state = world.getBlock(Pos{bx, surface, bz});
      if (++steps > 16) {
        return mob_.blockPosition().y;
      }
    }
    return surface;
  }
  return static_cast<int>(std::floor(mob_.position.y + 0.5));
}

void GroundPathNavigation::trimPath(World &world) {
  PathNavigation::trimPath(world);
  if (avoidSun_ && path_) {
    const Pos mobBlock{static_cast<int>(std::floor(mob_.position.x)),
                       static_cast<int>(std::floor(mob_.position.y + 0.5)),
                       static_cast<int>(std::floor(mob_.position.z))};
    if (world.canSeeSky(mobBlock)) {
      return;
    }
    for (int i = 0; i < path_->getNodeCount(); ++i) {
      const Node &node = path_->getNode(i);
      if (world.canSeeSky(Pos{node.x, node.y, node.z})) {
        path_->truncateNodes(i);
        return;
      }
    }
  }
}

bool GroundPathNavigation::hasValidPathType(PathType pathType) const noexcept {
  return pathType != PathType::WATER && pathType != PathType::LAVA &&
         pathType != PathType::OPEN;
}

void GroundPathNavigation::setCanWalkOverFences(bool canWalkOverFences) {
  if (auto *eval = getNodeEvaluator()) {
    eval->setCanWalkOverFences(canWalkOverFences);
  }
}

} // namespace redstone
