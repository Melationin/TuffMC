#pragma once
/// @file path.hpp
/// @brief 26.1 寻路结果 `Path`（自持有 `Node` 值序列，跨刻持久安全）。

#include "redstone/world/entity/ai/pathfinder/node.hpp"

#include <limits>
#include <vector>

namespace redstone {

class Entity;

/// 对应 26.1 `net.minecraft.world.level.pathfinder.Path`。
/// 内部按值持有路径节点列表，不依赖 `NodeEvaluator` 搜索期节点池的生命周期。
class Path final {
public:
  Path(std::vector<Node> nodes, Pos target, bool reached);

  void advance() noexcept { ++nextNodeIndex_; }
  bool notStarted() const noexcept { return nextNodeIndex_ <= 0; }
  bool isDone() const noexcept {
    return nextNodeIndex_ >= static_cast<int>(nodes_.size());
  }

  const Node *getEndNode() const noexcept {
    return nodes_.empty() ? nullptr : &nodes_.back();
  }
  Node *getEndNode() noexcept {
    return nodes_.empty() ? nullptr : &nodes_.back();
  }

  const Node &getNode(int i) const {
    return nodes_.at(static_cast<std::size_t>(i));
  }
  Pos getNodePos(int index) const { return getNode(index).asBlockPos(); }

  void truncateNodes(int index);
  void replaceNode(int index, const Node &replaceWith);

  int getNodeCount() const noexcept { return static_cast<int>(nodes_.size()); }
  int getNextNodeIndex() const noexcept { return nextNodeIndex_; }
  void setNextNodeIndex(int nextNodeIndex) noexcept {
    nextNodeIndex_ = nextNodeIndex;
  }

  Vec3 getEntityPosAtNode(const Entity &entity, int index) const;
  Vec3 getNextEntityPos(const Entity &entity) const {
    return getEntityPosAtNode(entity, nextNodeIndex_);
  }
  Pos getNextNodePos() const { return getNode(nextNodeIndex_).asBlockPos(); }
  const Node &getNextNode() const { return getNode(nextNodeIndex_); }
  const Node *getPreviousNode() const noexcept {
    return nextNodeIndex_ > 0
               ? &nodes_[static_cast<std::size_t>(nextNodeIndex_ - 1)]
               : nullptr;
  }

  bool sameAs(const Path *path) const noexcept;
  bool canReach() const noexcept { return reached_; }
  Pos getTarget() const noexcept { return target_; }
  float getDistToTarget() const noexcept { return distToTarget_; }

  Path copy() const;

  const std::vector<Node> &nodes() const noexcept { return nodes_; }

private:
  std::vector<Node> nodes_;
  int nextNodeIndex_ = 0;
  Pos target_{};
  float distToTarget_ = std::numeric_limits<float>::max();
  bool reached_ = false;
};

} // namespace redstone
