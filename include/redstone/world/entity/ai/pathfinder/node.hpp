#pragma once
/// @file node.hpp
/// @brief 26.1 A* 寻路图节点 `Node` 与目标节点 `Target`。

#include "redstone/world/entity/ai/pathfinder/path_type.hpp"
#include "redstone/world/level/engine_types.hpp"

#include <limits>

namespace redstone {

/// 对应 26.1 `net.minecraft.world.level.pathfinder.Node`。
class Node {
public:
  int x = 0;
  int y = 0;
  int z = 0;
  int hash = 0;
  int heapIdx = -1;
  float g = 0.0f;
  float h = 0.0f;
  float f = 0.0f;
  Node *cameFrom = nullptr;
  bool closed = false;
  float walkedDistance = 0.0f;
  float costMalus = 0.0f;
  PathType type = PathType::BLOCKED;

  Node() = default;
  Node(int x, int y, int z) noexcept;
  virtual ~Node() = default;

  Node cloneAndMove(int nx, int ny, int nz) const noexcept;

  /// 与 26.1 `Node.createHash(x, y, z)` 逐位一致（使用无符号位运算避免 C++ 有符号左移 UB）。
  static int createHash(int x, int y, int z) noexcept;

  float distanceTo(const Node &to) const noexcept;
  float distanceToXZ(const Node &to) const noexcept;
  float distanceTo(const Pos &pos) const noexcept;
  float distanceToSqr(const Node &to) const noexcept;
  float distanceToSqr(const Pos &pos) const noexcept;
  float distanceManhattan(const Node &to) const noexcept;
  float distanceManhattan(const Pos &pos) const noexcept;

  Pos asBlockPos() const noexcept { return Pos{x, y, z}; }
  Vec3 asVec3() const noexcept {
    return Vec3{static_cast<double>(x), static_cast<double>(y),
                static_cast<double>(z)};
  }

  int hashCode() const noexcept { return hash; }
  bool inOpenSet() const noexcept { return heapIdx >= 0; }

  bool operator==(const Node &other) const noexcept {
    return hash == other.hash && x == other.x && y == other.y && z == other.z;
  }
};

/// 对应 26.1 `net.minecraft.world.level.pathfinder.Target`：记录距离该目标最近的已访问节点。
class Target final : public Node {
public:
  Target() = default;
  explicit Target(const Node &node) noexcept : Node(node.x, node.y, node.z) {}
  Target(int x, int y, int z) noexcept : Node(x, y, z) {}

  void updateBest(float heuristic, Node *node) noexcept {
    if (heuristic < bestHeuristic_) {
      bestHeuristic_ = heuristic;
      bestNode_ = node;
    }
  }

  Node *getBestNode() const noexcept { return bestNode_; }
  float getBestHeuristic() const noexcept { return bestHeuristic_; }
  void setReached() noexcept { reached_ = true; }
  bool isReached() const noexcept { return reached_; }

private:
  float bestHeuristic_ = std::numeric_limits<float>::max();
  Node *bestNode_ = nullptr;
  bool reached_ = false;
};

} // namespace redstone
