#pragma once
/// @file binary_heap.hpp
/// @brief 26.1 A* 开放集合最小二叉堆（`BinaryHeap`），按 `Node::f` 排序并维护 `Node::heapIdx`。

#include "redstone/world/entity/ai/pathfinder/node.hpp"

#include <vector>

namespace redstone {

/// 对应 26.1 `net.minecraft.world.level.pathfinder.BinaryHeap`。
class BinaryHeap {
public:
  BinaryHeap() { heap_.reserve(128); }

  Node *insert(Node *node);
  void clear() noexcept { heap_.clear(); }
  Node *peek() const;
  Node *pop();
  void remove(Node *node);
  void changeCost(Node *node, float newCost);

  int size() const noexcept { return static_cast<int>(heap_.size()); }
  bool isEmpty() const noexcept { return heap_.empty(); }
  std::vector<Node *> getHeap() const { return heap_; }

private:
  void upHeap(int idx);
  void downHeap(int idx);

  std::vector<Node *> heap_;
};

} // namespace redstone
