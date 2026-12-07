#pragma once
/// @file swim_node_evaluator.hpp
/// @brief 26.1 水生生物寻路节点评估器 `SwimNodeEvaluator`。
///
/// 源码对照：`net.minecraft.world.level.pathfinder.SwimNodeEvaluator`。

#include "tuff/core/flat_hash_map.hpp"
#include "tuff/world/entity/ai/pathfinder/node_evaluator.hpp"

#include <array>
#include <cstdint>

namespace tuff {

/// 对应 26.1 `net.minecraft.world.level.pathfinder.SwimNodeEvaluator`。
/// 评估水体（及可选的破水而出 `BREACH` 空气格）的 3D 寻路节点与邻接关系。
class SwimNodeEvaluator : public NodeEvaluator {
public:
  explicit SwimNodeEvaluator(bool allowBreaching = false);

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
  using NodeEvaluator::getPathType;

  bool allowBreaching() const noexcept { return allowBreaching_; }

protected:
  bool isNodeValid(const Node *node) const noexcept;
  Node *findAcceptedNode(int x, int y, int z);
  PathType getCachedBlockType(int x, int y, int z);

private:
  static bool hasMalus(const Node *node) noexcept;
  PathType classifyPathType(PathfindingContext &context, int x, int y,
                           int z) const;

  bool allowBreaching_ = false;
  FlatHashMap<std::uint64_t, PathType> pathTypesByPosCache_;
};

} // namespace tuff
