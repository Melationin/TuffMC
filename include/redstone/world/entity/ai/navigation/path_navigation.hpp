#pragma once
/// @file path_navigation.hpp
/// @brief 26.1 生物路径导航基类 `PathNavigation`。
///
/// 源码对照：`net.minecraft.world.entity.ai.navigation.PathNavigation`。

#include "redstone/world/entity/ai/pathfinder/node_evaluator.hpp"
#include "redstone/world/entity/ai/pathfinder/path.hpp"
#include "redstone/world/entity/ai/pathfinder/path_finder.hpp"
#include "redstone/world/level/engine_types.hpp"

#include <cstdint>
#include <memory>
#include <optional>
#include <vector>

namespace redstone {

class Entity;
class Mob;
class World;

/// 生物寻路导航控制器，对应原版 26.1 `net.minecraft.world.entity.ai.navigation.PathNavigation`。
class PathNavigation {
public:
  static constexpr int kMaxTimeRecompute = 20;
  static constexpr int kStuckCheckInterval = 100;
  static constexpr float kStuckThresholdDistanceFactor = 0.25f;

  explicit PathNavigation(Mob &mob);
  virtual ~PathNavigation() = default;

  void updatePathfinderMaxVisitedNodes();
  void setRequiredPathLength(float length);
  void resetMaxVisitedNodesMultiplier() noexcept { maxVisitedNodesMultiplier_ = 1.0f; }
  void setMaxVisitedNodesMultiplier(float value) noexcept {
    maxVisitedNodesMultiplier_ = value;
  }

  std::optional<Pos> getTargetPos() const noexcept { return targetPos_; }
  void setSpeedModifier(double speedModifier) noexcept {
    speedModifier_ = speedModifier;
  }

  void recomputePath(World &world);

  std::unique_ptr<Path> createPath(World &world, double x, double y, double z,
                                   int accuracy);
  virtual std::unique_ptr<Path> createPath(World &world, Pos pos, int accuracy);
  virtual std::unique_ptr<Path> createPath(World &world, Pos pos, int accuracy,
                                           int maxPathLength);
  virtual std::unique_ptr<Path> createPath(World &world, const Entity &target,
                                           int accuracy);
  std::unique_ptr<Path> createPath(World &world,
                                   const std::vector<Pos> &positions,
                                   int accuracy);

  bool moveTo(World &world, double x, double y, double z, double speed);
  bool moveTo(World &world, double x, double y, double z, int accuracy,
              double speed);
  virtual bool moveTo(World &world, const Entity &target, double speed);
  bool moveTo(std::unique_ptr<Path> newPath, double speed);
  bool moveTo(World &world, std::unique_ptr<Path> newPath, double speed);

  Path *getPath() noexcept { return path_.get(); }
  const Path *getPath() const noexcept { return path_.get(); }

  virtual void tick(World &world);
  virtual bool isDone() const noexcept {
    return path_ == nullptr || path_->isDone();
  }
  bool isInProgress() const noexcept { return !isDone(); }
  void stop() noexcept { path_.reset(); }

  NodeEvaluator *getNodeEvaluator();
  const NodeEvaluator *getNodeEvaluator() const;

  void setCanFloat(bool canFloat);
  bool canFloat() const;
  void setCanOpenDoors(bool canOpenDoors);
  void setCanPassDoors(bool canPassDoors);

  virtual bool isStableDestination(World &world, Pos pos) const;
  virtual bool canNavigateGround() const noexcept = 0;

  bool shouldRecomputePath(Pos pos) const;
  float getMaxDistanceToWaypoint() const noexcept {
    return maxDistanceToWaypoint_;
  }
  bool isStuck() const noexcept { return isStuck_; }
  bool canCutCorner(PathType pathType) const noexcept;

protected:
  virtual std::unique_ptr<PathFinder> createPathFinder(int maxVisitedNodes) = 0;
  void ensurePathFinder() const;

  virtual std::unique_ptr<Path> createPath(World &world,
                                           const std::vector<Pos> &targets,
                                           int radiusOffset, bool above,
                                           int accuracy);
  virtual std::unique_ptr<Path> createPath(World &world,
                                           const std::vector<Pos> &targets,
                                           int radiusOffset, bool above,
                                           int accuracy, float maxPathLength);

  virtual Vec3 getTempMobPos(World &world) const = 0;
  virtual bool canUpdatePath() const = 0;
  virtual double getGroundY(World &world, const Vec3 &target) const;
  virtual void followThePath(World &world);
  void doStuckDetection(Vec3 mobPos);
  virtual void trimPath(World &world);
  virtual bool canMoveDirectly(const Vec3 &startPos, const Vec3 &stopPos) const {
    (void)startPos;
    (void)stopPos;
    return false;
  }

  float getMaxPathLength() const;
  bool shouldTargetNextNodeInDirection(const Vec3 &mobPosition) const;
  void resetStuckTimeout() noexcept;
  void timeoutPath() noexcept;

  Mob &mob_;
  std::unique_ptr<Path> path_;
  double speedModifier_ = 1.0;
  int tick_ = 0;
  int lastStuckCheck_ = 0;
  Vec3 lastStuckCheckPos_{};
  Pos timeoutCachedNode_{};
  std::int64_t timeoutTimer_ = 0;
  std::int64_t lastTimeoutCheck_ = 0;
  std::int64_t lastGameTime_ = 0;
  double timeoutLimit_ = 0.0;
  float maxDistanceToWaypoint_ = 0.5f;
  bool hasDelayedRecomputation_ = false;
  std::int64_t timeLastRecompute_ = 0;
  std::optional<Pos> targetPos_;
  int reachRange_ = 0;
  float maxVisitedNodesMultiplier_ = 1.0f;
  mutable std::unique_ptr<PathFinder> pathFinder_;
  mutable NodeEvaluator *nodeEvaluator_ = nullptr;
  bool isStuck_ = false;
  float requiredPathLength_ = 16.0f;
};

} // namespace redstone
