#ifdef TUFF_CARPET
#include "mods/carpet/events.hpp"
#include <chrono>
#endif
#include "tuff/world/entity/ai/navigation/path_navigation.hpp"
#include "world/entity/ai/pathfinder/node_budget.hpp"
#include "tuff/world/block/block.hpp"
#include "tuff/world/block/random_tick.hpp"
#include "tuff/world/entity/ai/pathfinder/walk_node_evaluator.hpp"
#include "tuff/world/entity/mob_base.hpp"
#include "tuff/world/level/world.hpp"

#include <algorithm>
#include <cmath>

namespace tuff {

PathNavigation::PathNavigation(Mob &mob) : mob_(mob) {}

void PathNavigation::ensurePathFinder() const {
  if (!pathFinder_) {
    // PathNavigation constructs with the double base value. Later attribute
    // updates use the effective range and required length, both as floats.
    const double base = mob_.attributes().getBaseValue(AttributeId::FollowRange);
    const int maxVisited = pathfinding::narrowNodeBudget(std::floor(base * 16.0));
    pathFinder_ =
        const_cast<PathNavigation *>(this)->createPathFinder(maxVisited);
    if (pathFinder_) {
      nodeEvaluator_ = &pathFinder_->nodeEvaluator();
    }
  }
}

void PathNavigation::updatePathfinderMaxVisitedNodes() {
  ensurePathFinder();
  if (pathFinder_) {
    const int maxVisitedNodes =
        pathfinding::narrowNodeBudget(std::floor(getMaxPathLength() * 16.0f));
    pathFinder_->setMaxVisitedNodes(maxVisitedNodes);
  }
}

void PathNavigation::setRequiredPathLength(float length) {
  requiredPathLength_ = length;
  updatePathfinderMaxVisitedNodes();
}

float PathNavigation::getMaxPathLength() const {
  return std::max(
      static_cast<float>(mob_.attributeValue(AttributeId::FollowRange)),
      requiredPathLength_);
}

void PathNavigation::recomputePath(World &world) {
  if (world.gameTime() - timeLastRecompute_ <= kMaxTimeRecompute ||
      !canUpdatePath()) {
    hasDelayedRecomputation_ = true;
  } else if (targetPos_.has_value()) {
    path_.reset();
    path_ = createPath(world, *targetPos_, reachRange_);
    timeLastRecompute_ = world.gameTime();
    hasDelayedRecomputation_ = false;
  }
}

std::unique_ptr<Path> PathNavigation::createPath(World &world, double x,
                                                 double y, double z,
                                                 int accuracy) {
  return createPath(world,
                    Pos{static_cast<int>(std::floor(x)),
                        static_cast<int>(std::floor(y)),
                        static_cast<int>(std::floor(z))},
                    accuracy);
}

std::unique_ptr<Path> PathNavigation::createPath(World &world, Pos pos,
                                                 int accuracy) {
  return createPath(world, std::vector<Pos>{pos}, 8, false, accuracy);
}

std::unique_ptr<Path> PathNavigation::createPath(World &world, Pos pos,
                                                 int accuracy,
                                                 int maxPathLength) {
  return createPath(world, std::vector<Pos>{pos}, 8, false, accuracy,
                    static_cast<float>(maxPathLength));
}

std::unique_ptr<Path> PathNavigation::createPath(World &world,
                                                 const Entity &target,
                                                 int accuracy) {
  return createPath(world, std::vector<Pos>{target.blockPosition()}, 16, true,
                    accuracy);
}

std::unique_ptr<Path>
PathNavigation::createPath(World &world, const std::vector<Pos> &positions,
                           int accuracy) {
  return createPath(world, positions, 8, false, accuracy);
}

std::unique_ptr<Path>
PathNavigation::createPath(World &world, const std::vector<Pos> &targets,
                           int radiusOffset, bool above, int accuracy) {
  return createPath(world, targets, radiusOffset, above, accuracy,
                    getMaxPathLength());
}

std::unique_ptr<Path>
PathNavigation::createPath(World &world, const std::vector<Pos> &targets,
                           int radiusOffset, bool above, int accuracy,
                           float maxPathLength) {
  (void)radiusOffset;
  (void)above;
  if (targets.empty()) {
    return nullptr;
  }
  if (mob_.position.y < static_cast<double>(world.minY())) {
    return nullptr;
  }
  if (!canUpdatePath()) {
    return nullptr;
  }
  if (path_ && !path_->isDone() && targetPos_.has_value() &&
      std::find(targets.begin(), targets.end(), *targetPos_) != targets.end()) {
    return std::make_unique<Path>(path_->copy());
  }

  ensurePathFinder();
  if (!pathFinder_) {
    return nullptr;
  }
#ifdef TUFF_CARPET
  using Clock = std::chrono::steady_clock;
  auto start = carpet::monitor::audience.pathfinding ? Clock::now() : Clock::time_point{};
#endif
  auto result =
      pathFinder_->findPath(world, mob_, targets, maxPathLength, accuracy,
                            maxVisitedNodesMultiplier_, &mob_.pathfindingMalus());
#ifdef TUFF_CARPET
  if (carpet::monitor::audience.pathfinding) {
    const auto ms = std::chrono::duration_cast<std::chrono::microseconds>(Clock::now() - start).count() / 1000.0f;
    if (ms >= 1)
      for (const Pos pos : targets)
        carpet::monitor::slowPath(mob_, {pos.x + 0.5, double(pos.y), pos.z + 0.5}, ms, !!result);
  }
#endif
  if (result) {
    targetPos_ = result->getTarget();
    reachRange_ = accuracy;
    resetStuckTimeout();
  }
  return result;
}

bool PathNavigation::moveTo(World &world, double x, double y, double z,
                            double speed) {
  return moveTo(world, createPath(world, x, y, z, 1), speed);
}

bool PathNavigation::moveTo(World &world, double x, double y, double z,
                            int accuracy, double speed) {
  return moveTo(world, createPath(world, x, y, z, accuracy), speed);
}

bool PathNavigation::moveTo(World &world, const Entity &target, double speed) {
  auto newPath = createPath(world, target, 1);
  return newPath != nullptr && moveTo(world, std::move(newPath), speed);
}

bool PathNavigation::moveTo(std::unique_ptr<Path> newPath, double speed) {
  if (!newPath) {
    path_.reset();
    return false;
  }
  if (!newPath->sameAs(path_.get())) {
    path_ = std::move(newPath);
  }
  if (isDone()) {
    return false;
  }
  if (path_->getNodeCount() <= 0) {
    return false;
  }
  speedModifier_ = speed;
  lastStuckCheck_ = tick_;
  lastStuckCheckPos_ = mob_.position;
  return true;
}

bool PathNavigation::moveTo(World &world, std::unique_ptr<Path> newPath,
                            double speed) {
  if (!newPath) {
    path_.reset();
    return false;
  }
  if (!newPath->sameAs(path_.get())) {
    path_ = std::move(newPath);
  }
  if (isDone()) {
    return false;
  }
  trimPath(world);
  if (path_->getNodeCount() <= 0) {
    return false;
  }
  speedModifier_ = speed;
  lastStuckCheck_ = tick_;
  lastStuckCheckPos_ = getTempMobPos(world);
  return true;
}

void PathNavigation::tick(World &world) {
  ++tick_;
  lastGameTime_ = world.gameTime();
  if (hasDelayedRecomputation_) {
    recomputePath(world);
  }

  if (!isDone()) {
    if (canUpdatePath()) {
      followThePath(world);
    } else if (path_ && !path_->isDone()) {
      const Vec3 mobPos = getTempMobPos(world);
      const Vec3 pos = path_->getNextEntityPos(mob_);
      if (mobPos.y > pos.y && !mob_.onGround &&
          static_cast<int>(std::floor(mobPos.x)) ==
              static_cast<int>(std::floor(pos.x)) &&
          static_cast<int>(std::floor(mobPos.z)) ==
              static_cast<int>(std::floor(pos.z))) {
        path_->advance();
      }
    }

    if (!isDone()) {
      const Vec3 target = path_->getNextEntityPos(mob_);
      mob_.moveControl().setWantedPosition(target.x, getGroundY(world, target),
                                           target.z, speedModifier_);
    }
  }
}

double PathNavigation::getGroundY(World &world, const Vec3 &target) const {
  const Pos blockPos{static_cast<int>(std::floor(target.x)),
                     static_cast<int>(std::floor(target.y)),
                     static_cast<int>(std::floor(target.z))};
  return world.getBlock(blockPos.relative(Direction::Down)).isAir()
             ? target.y
             : WalkNodeEvaluator::getFloorLevel(world, blockPos);
}

void PathNavigation::followThePath(World &world) {
  const Vec3 mobPos = getTempMobPos(world);
  const float bbWidth = mob_.dimensions().width;
  maxDistanceToWaypoint_ =
      bbWidth > 0.75f ? bbWidth / 2.0f : 0.75f - bbWidth / 2.0f;
  const Pos currentNodePos = path_->getNextNodePos();
  const double xDistance =
      std::abs(mob_.position.x - (static_cast<double>(currentNodePos.x) + 0.5));
  const double yDistance =
      std::abs(mob_.position.y - static_cast<double>(currentNodePos.y));
  const double zDistance =
      std::abs(mob_.position.z - (static_cast<double>(currentNodePos.z) + 0.5));
  const bool isCloseEnoughToCurrentNode =
      xDistance < static_cast<double>(maxDistanceToWaypoint_) &&
      zDistance < static_cast<double>(maxDistanceToWaypoint_) &&
      yDistance < 1.0;

  if (isCloseEnoughToCurrentNode ||
      (canCutCorner(path_->getNextNode().type) &&
       shouldTargetNextNodeInDirection(mobPos))) {
    path_->advance();
  }

  doStuckDetection(mobPos);
}

bool PathNavigation::shouldTargetNextNodeInDirection(
    const Vec3 &mobPosition) const {
  if (!path_ || path_->getNextNodeIndex() + 1 >= path_->getNodeCount()) {
    return false;
  }
  const Pos cur = path_->getNextNodePos();
  const Vec3 currentNode{static_cast<double>(cur.x) + 0.5,
                         static_cast<double>(cur.y),
                         static_cast<double>(cur.z) + 0.5};
  if ((mobPosition - currentNode).lengthSqr() >= 4.0) {
    return false;
  }
  if (canMoveDirectly(mobPosition, path_->getNextEntityPos(mob_))) {
    return true;
  }
  const Pos nxt = path_->getNodePos(path_->getNextNodeIndex() + 1);
  const Vec3 nextNode{static_cast<double>(nxt.x) + 0.5,
                      static_cast<double>(nxt.y),
                      static_cast<double>(nxt.z) + 0.5};
  const Vec3 mobToCurrent = currentNode - mobPosition;
  const Vec3 mobToNext = nextNode - mobPosition;
  const double mobToCurrentSqr = mobToCurrent.lengthSqr();
  const double mobToNextSqr = mobToNext.lengthSqr();
  const bool closerToNextThanCurrent = mobToNextSqr < mobToCurrentSqr;
  const bool withinCurrentBlock = mobToCurrentSqr < 0.5;
  if (!closerToNextThanCurrent && !withinCurrentBlock) {
    return false;
  }
  const Vec3 mobDirection = mobToCurrent.normalize();
  const Vec3 pathDirection = mobToNext.normalize();
  const double dotProduct = pathDirection.x * mobDirection.x +
                            pathDirection.y * mobDirection.y +
                            pathDirection.z * mobDirection.z;
  return dotProduct < 0.0;
}

void PathNavigation::doStuckDetection(Vec3 mobPos) {
  if (tick_ - lastStuckCheck_ > kStuckCheckInterval) {
    const float speed = mob_.speed();
    const float effectiveSpeed = speed >= 1.0f ? speed : speed * speed;
    const float thresholdDistance =
        effectiveSpeed * 100.0f * kStuckThresholdDistanceFactor;
    if ((mobPos - lastStuckCheckPos_).lengthSqr() <
        static_cast<double>(thresholdDistance * thresholdDistance)) {
      isStuck_ = true;
      stop();
    } else {
      isStuck_ = false;
    }

    lastStuckCheck_ = tick_;
    lastStuckCheckPos_ = mobPos;
  }

  if (path_ && !path_->isDone()) {
    const Pos pos = path_->getNextNodePos();
    const std::int64_t time = lastGameTime_;
    if (pos == timeoutCachedNode_) {
      timeoutTimer_ += (time - lastTimeoutCheck_);
    } else {
      timeoutCachedNode_ = pos;
      const Vec3 nodeBottomCenter{static_cast<double>(pos.x) + 0.5,
                                  static_cast<double>(pos.y),
                                  static_cast<double>(pos.z) + 0.5};
      const double distToNode = (mobPos - nodeBottomCenter).length();
      timeoutLimit_ =
          mob_.speed() > 0.0f
              ? distToNode / static_cast<double>(mob_.speed()) * 20.0
              : 0.0;
    }

    if (timeoutLimit_ > 0.0 &&
        static_cast<double>(timeoutTimer_) > timeoutLimit_ * 3.0) {
      timeoutPath();
    }

    lastTimeoutCheck_ = time;
  }
}

void PathNavigation::timeoutPath() noexcept {
  resetStuckTimeout();
  stop();
}

void PathNavigation::resetStuckTimeout() noexcept {
  timeoutCachedNode_ = Pos{};
  timeoutTimer_ = 0;
  timeoutLimit_ = 0.0;
  isStuck_ = false;
}

void PathNavigation::trimPath(World &world) {
  if (!path_) {
    return;
  }
  for (int i = 0; i < path_->getNodeCount(); ++i) {
    const Node node = path_->getNode(i);
    const Node *nextNode =
        i + 1 < path_->getNodeCount() ? &path_->getNode(i + 1) : nullptr;
    const BlockState state = world.getBlock(Pos{node.x, node.y, node.z});
    if (state.block().isCauldron() ||
        world.hasBlockTag(state, "minecraft:cauldrons").value_or(false)) {
      path_->replaceNode(i, node.cloneAndMove(node.x, node.y + 1, node.z));
      if (nextNode != nullptr && node.y >= nextNode->y) {
        path_->replaceNode(
            i + 1, node.cloneAndMove(nextNode->x, node.y + 1, nextNode->z));
      }
    }
  }
}

bool PathNavigation::canCutCorner(PathType pathType) const noexcept {
  return pathType != PathType::FIRE_IN_NEIGHBOR &&
         pathType != PathType::DAMAGING_IN_NEIGHBOR &&
         pathType != PathType::WALKABLE_DOOR;
}

bool PathNavigation::isStableDestination(World &world, Pos pos) const {
  return isSolidRenderState(world.getBlock(pos.relative(Direction::Down)));
}

NodeEvaluator *PathNavigation::getNodeEvaluator() {
  ensurePathFinder();
  return nodeEvaluator_;
}

const NodeEvaluator *PathNavigation::getNodeEvaluator() const {
  ensurePathFinder();
  return nodeEvaluator_;
}

void PathNavigation::setCanFloat(bool canFloat) {
  if (auto *eval = getNodeEvaluator()) {
    eval->setCanFloat(canFloat);
  }
}

bool PathNavigation::canFloat() const {
  if (const auto *eval = getNodeEvaluator()) {
    return eval->canFloat();
  }
  return false;
}

void PathNavigation::setCanOpenDoors(bool canOpenDoors) {
  if (auto *eval = getNodeEvaluator()) {
    eval->setCanOpenDoors(canOpenDoors);
  }
}

void PathNavigation::setCanPassDoors(bool canPassDoors) {
  if (auto *eval = getNodeEvaluator()) {
    eval->setCanPassDoors(canPassDoors);
  }
}

bool PathNavigation::shouldRecomputePath(Pos pos) const {
  if (hasDelayedRecomputation_) {
    return false;
  }
  if (path_ && !path_->isDone() && path_->getNodeCount() != 0) {
    if (const Node *target = path_->getEndNode()) {
      const Vec3 middlePos{(static_cast<double>(target->x) + mob_.position.x) /
                               2.0,
                           (static_cast<double>(target->y) + mob_.position.y) /
                               2.0,
                           (static_cast<double>(target->z) + mob_.position.z) /
                               2.0};
      const Vec3 center{static_cast<double>(pos.x) + 0.5,
                        static_cast<double>(pos.y) + 0.5,
                        static_cast<double>(pos.z) + 0.5};
      const double maxDist =
          static_cast<double>(path_->getNodeCount() - path_->getNextNodeIndex());
      return (center - middlePos).lengthSqr() < maxDist * maxDist;
    }
  }
  return false;
}

} // namespace tuff
