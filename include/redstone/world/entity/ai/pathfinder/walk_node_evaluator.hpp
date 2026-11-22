#pragma once
/// @file walk_node_evaluator.hpp
/// @brief 26.1 陆行生物寻路节点评估器 `WalkNodeEvaluator`。

#include "redstone/world/entity/ai/pathfinder/node_evaluator.hpp"

#include <array>
#include <cstdint>

namespace redstone {

/// 对应 26.1 `net.minecraft.world.level.pathfinder.WalkNodeEvaluator`。
class WalkNodeEvaluator : public NodeEvaluator {
public:
  static constexpr double kSpaceBetweenWallPosts = 0.5;
  static constexpr double kDefaultMobJumpHeight = 1.125;

  void prepare(World &world, const Mob &mob,
               const PathfindingMalusTable *malus = nullptr) override;
  void done() override;

  Node *getStart() override;
  Target getTarget(double x, double y, double z) override;
  int getNeighbors(std::array<Node *, 32> &neighbors, Node &pos) override;
  PathType getPathTypeOfMob(PathfindingContext &context, int x, int y, int z,
                            const Mob &mob) override;
  PathType getPathType(PathfindingContext &context, int x, int y,
                       int z) override;

  void setMaxFallDistance(int maxFallDistance) noexcept {
    maxFallDistance_ = maxFallDistance;
  }
  int maxFallDistance() const noexcept { return maxFallDistance_; }

  static PathType getPathTypeStatic(PathfindingContext &context, Pos pos);
  static PathType getPathTypeStatic(World &world, const Mob &mob, Pos pos);
  static PathType getPathTypeStatic(World &world, Pos pos);
  static PathType checkNeighbourBlocks(PathfindingContext &context, int x,
                                       int y, int z, PathType blockPathType);
  static PathType getPathTypeFromState(const World &world, Pos pos);
  static double getFloorLevel(World &world, Pos pos);

protected:
  Node *getStartNode(Pos pos);
  bool canStartAt(Pos pos);
  bool isNeighborValid(const Node *neighbor, const Node &current) const noexcept;
  bool isDiagonalValid(const Node &pos, const Node *ew,
                       const Node *ns) const noexcept;
  bool isDiagonalValid(const Node *diagonal) const noexcept;
  virtual double getFloorLevel(Pos pos);
  virtual bool isAmphibious() const noexcept { return false; }

  Node *findAcceptedNode(int x, int y, int z, int jumpSize, double nodeHeight,
                         Direction travelDirection,
                         PathType blockPathTypeCurrent);
  PathType getCachedPathType(int x, int y, int z);
  std::uint32_t getPathTypeWithinMobBB(PathfindingContext &context, int x,
                                       int y, int z);

private:
  struct AabbKey {
    double minX, minY, minZ, maxX, maxY, maxZ;
    bool operator==(const AabbKey &) const noexcept = default;
  };
  struct AabbKeyHash {
    std::size_t operator()(const AabbKey &k) const noexcept;
  };

  static bool doesBlockHavePartialCollision(PathType type) noexcept;
  bool canReachWithoutCollision(const Node &posTo);
  double getMobJumpHeight() const noexcept;
  Node *getNodeAndUpdateCostToMax(int x, int y, int z, PathType pathType,
                                  float cost);
  Node *getBlockedNode(int x, int y, int z);
  Node *getClosedNode(int x, int y, int z, PathType pathType);
  Node *tryJumpOn(int x, int y, int z, int jumpSize, double nodeHeight,
                  Direction travelDirection, PathType blockPathTypeCurrent);
  Node *tryFindFirstNonWaterBelow(int x, int y, int z, Node *best);
  Node *tryFindFirstGroundNodeBelow(int x, int y, int z);
  bool hasCollisions(const Aabb &aabb);

  FlatHashMap<std::uint64_t, PathType> pathTypesByPosCacheByMob_;
  FlatHashMap<AabbKey, bool, AabbKeyHash> collisionCache_;
  std::array<Node *, 4> reusableNeighbors_{};
  int maxFallDistance_ = 3;
};

} // namespace redstone
