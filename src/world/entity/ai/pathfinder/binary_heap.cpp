#include "tuff/world/entity/ai/pathfinder/binary_heap.hpp"

#include <limits>
#include <stdexcept>

namespace tuff {

Node *BinaryHeap::insert(Node *node) {
  if (node == nullptr) {
    throw std::invalid_argument("Cannot insert null Node into BinaryHeap");
  }
  if (node->heapIdx >= 0) {
    throw std::logic_error("Node is already in BinaryHeap");
  }
  const int idx = static_cast<int>(heap_.size());
  heap_.push_back(node);
  node->heapIdx = idx;
  upHeap(idx);
  return node;
}

Node *BinaryHeap::peek() const {
  if (heap_.empty()) {
    throw std::out_of_range("BinaryHeap::peek on empty heap");
  }
  return heap_.front();
}

Node *BinaryHeap::pop() {
  if (heap_.empty()) {
    throw std::out_of_range("BinaryHeap::pop on empty heap");
  }
  Node *popped = heap_.front();
  Node *last = heap_.back();
  heap_.pop_back();
  if (!heap_.empty()) {
    heap_.front() = last;
    last->heapIdx = 0;
    downHeap(0);
  }
  popped->heapIdx = -1;
  return popped;
}

bool BinaryHeap::inOpenSet(const Node *node) const noexcept {
  if (node == nullptr || node->heapIdx < 0)
    return false;
  const auto idx = static_cast<std::size_t>(node->heapIdx);
  return idx < heap_.size() && heap_[idx] == node;
}

void BinaryHeap::remove(Node *node) {
  if (!inOpenSet(node)) {
    return;
  }
  const int idx = node->heapIdx;
  Node *last = heap_.back();
  heap_.pop_back();
  if (idx < static_cast<int>(heap_.size())) {
    heap_[static_cast<std::size_t>(idx)] = last;
    last->heapIdx = idx;
    if (last->f < node->f) {
      upHeap(idx);
    } else {
      downHeap(idx);
    }
  }
  node->heapIdx = -1;
}

void BinaryHeap::changeCost(Node *node, float newCost) {
  if (!inOpenSet(node)) {
    return;
  }
  const float oldCost = node->f;
  node->f = newCost;
  if (newCost < oldCost) {
    upHeap(node->heapIdx);
  } else {
    downHeap(node->heapIdx);
  }
}

void BinaryHeap::upHeap(int idx) {
  Node *node = heap_[static_cast<std::size_t>(idx)];
  const float cost = node->f;
  while (idx > 0) {
    const int parentIdx = (idx - 1) >> 1;
    Node *parent = heap_[static_cast<std::size_t>(parentIdx)];
    if (!(cost < parent->f)) {
      break;
    }
    heap_[static_cast<std::size_t>(idx)] = parent;
    parent->heapIdx = idx;
    idx = parentIdx;
  }
  heap_[static_cast<std::size_t>(idx)] = node;
  node->heapIdx = idx;
}

void BinaryHeap::downHeap(int idx) {
  Node *node = heap_[static_cast<std::size_t>(idx)];
  const float cost = node->f;
  const int n = static_cast<int>(heap_.size());

  while (true) {
    const int leftIdx = 1 + (idx << 1);
    const int rightIdx = leftIdx + 1;
    if (leftIdx >= n) {
      break;
    }

    Node *leftNode = heap_[static_cast<std::size_t>(leftIdx)];
    const float leftCost = leftNode->f;
    Node *rightNode = nullptr;
    float rightCost = std::numeric_limits<float>::infinity();
    if (rightIdx < n) {
      rightNode = heap_[static_cast<std::size_t>(rightIdx)];
      rightCost = rightNode->f;
    }

    if (leftCost < rightCost) {
      if (!(leftCost < cost)) {
        break;
      }
      heap_[static_cast<std::size_t>(idx)] = leftNode;
      leftNode->heapIdx = idx;
      idx = leftIdx;
    } else {
      if (!(rightCost < cost)) {
        break;
      }
      heap_[static_cast<std::size_t>(idx)] = rightNode;
      rightNode->heapIdx = idx;
      idx = rightIdx;
    }
  }

  heap_[static_cast<std::size_t>(idx)] = node;
  node->heapIdx = idx;
}

} // namespace tuff
