#pragma once
/// @file path_finder.hpp
/// @brief 26.1 A* 寻路驱动器 `PathFinder`。

#include "redstone/world/entity/ai/pathfinder/binary_heap.hpp"
#include "redstone/world/entity/ai/pathfinder/node_evaluator.hpp"
#include "redstone/world/entity/ai/pathfinder/path.hpp"

#include <array>
#include <memory>
#include <vector>

namespace redstone {

class Mob;
class World;

/// 对应 26.1 `net.minecraft.world.level.pathfinder.PathFinder`。
class PathFinder {
public:
  static constexpr float kFudging = 1.5f;

  PathFinder(std::unique_ptr<NodeEvaluator> nodeEvaluator, int maxVisitedNodes);

  void setMaxVisitedNodes(int maxVisitedNodes) noexcept {
    maxVisitedNodes_ = maxVisitedNodes;
  }
  int maxVisitedNodes() const noexcept { return maxVisitedNodes_; }

  NodeEvaluator &nodeEvaluator() noexcept { return *nodeEvaluator_; }
  const NodeEvaluator &nodeEvaluator() const noexcept { return *nodeEvaluator_; }

  /// 在 `world` 中为 `mob` 搜索到达 `targets` 任一目标的最优或最近部分路径。
  std::unique_ptr<Path>
  findPath(World &world, const Mob &mob, const std::vector<Pos> &targets,
           float maxRange, int accuracy, float searchDepthMultiplier,
           const PathfindingMalusTable *malus = nullptr);

protected:
  virtual float distance(const Node &from, const Node &to) const noexcept {
    return from.distanceTo(to);
  }

private:
  struct TargetEntry {
    Target target;
    Pos originalPos{};
  };

  std::unique_ptr<Path> findPath(Node *from,
                                 std::vector<TargetEntry> &targetEntries,
                                 float maxPathLength, int reachRange,
                                 float maxVisitedNodesMultiplier);
  float getBestH(Node *from, std::vector<TargetEntry> &targetEntries) const noexcept;
  std::unique_ptr<Path> reconstructPath(const Node *closest, Pos target,
                                        bool reached) const;

  std::array<Node *, 32> neighbors_{};
  int maxVisitedNodes_ = 0;
  std::unique_ptr<NodeEvaluator> nodeEvaluator_;
  BinaryHeap openSet_;
};

} // namespace redstone
