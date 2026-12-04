#pragma once
/// @file node_evaluator.hpp
/// @brief 26.1 寻路上下文 `PathfindingContext` 与抽象节点评估器基类 `NodeEvaluator`。

#include "tuff/core/flat_hash_map.hpp"
#include "tuff/world/entity/ai/pathfinder/node.hpp"
#include "tuff/world/entity/ai/pathfinder/path_type.hpp"
#include "tuff/world/level/engine_types.hpp"

#include <array>
#include <cstdint>
#include <memory>

namespace tuff {

class BlockState;
class Mob;
class World;
struct WorldTagBundle;

/// 将方块坐标打包为 64 位缓存键（复用原版 `BlockPos.asLong` 位宽：x/z 各 26 位，y 12 位）。
inline constexpr std::uint64_t packPathPos(int x, int y, int z) noexcept {
  return ((static_cast<std::uint64_t>(x) & 0x3FFFFFFULL) << 38) |
         ((static_cast<std::uint64_t>(z) & 0x3FFFFFFULL) << 12) |
         (static_cast<std::uint64_t>(y) & 0xFFFULL);
}

/// 对应 26.1 `net.minecraft.world.level.pathfinder.PathfindingContext`。
/// 持有当前搜索的 `World` 引用、生物起点坐标与单次搜索期 `PathType` 扁平缓存。
class PathfindingContext {
public:
  PathfindingContext(World &world, Pos mobPosition);
  PathfindingContext(World &world, const Mob &mob);

  BlockState getBlockState(Pos pos) const;
  PathType getPathTypeFromState(int x, int y, int z);
  PathType getPathTypeFromState(Pos pos) {
    return getPathTypeFromState(pos.x, pos.y, pos.z);
  }

  void invalidate(Pos pos) {
    cache_.erase(packPathPos(pos.x, pos.y, pos.z));
  }
  void clearCache() { cache_.clear(); }

  World &level() const noexcept { return world_; }
  Pos mobPosition() const noexcept { return mobPosition_; }

private:
  World &world_;
  Pos mobPosition_{};
  FlatHashMap<std::uint64_t, PathType> cache_;
};

/// 对应 26.1 `net.minecraft.world.level.pathfinder.NodeEvaluator`。
/// 拥有单次寻路分配的全部 `Node` 实例（`PosMap<std::unique_ptr<Node>>`），保证指针稳定性。
class NodeEvaluator {
public:
  virtual ~NodeEvaluator() = default;

  virtual void prepare(World &world, const Mob &mob,
                       const PathfindingMalusTable *malus = nullptr);
  virtual void done();

  virtual Node *getStart() = 0;
  virtual Target getTarget(double x, double y, double z) = 0;
  virtual int getNeighbors(std::array<Node *, 32> &neighbors, Node &pos) = 0;
  virtual PathType getPathTypeOfMob(PathfindingContext &context, int x, int y,
                                    int z, const Mob &mob) = 0;
  virtual PathType getPathType(PathfindingContext &context, int x, int y,
                               int z) = 0;

  PathType getPathType(World &world, const Mob &mob, Pos pos);

  void setCanPassDoors(bool value) noexcept { canPassDoors_ = value; }
  void setCanOpenDoors(bool value) noexcept { canOpenDoors_ = value; }
  void setCanFloat(bool value) noexcept { canFloat_ = value; }
  void setCanWalkOverFences(bool value) noexcept { canWalkOverFences_ = value; }

  bool canPassDoors() const noexcept { return canPassDoors_; }
  bool canOpenDoors() const noexcept { return canOpenDoors_; }
  bool canFloat() const noexcept { return canFloat_; }
  bool canWalkOverFences() const noexcept { return canWalkOverFences_; }

  float getMobPathfindingMalus(PathType type) const noexcept;

  static bool isBurningBlock(const World &world, const BlockState &state);
  static bool isBurningBlock(const BlockState &state,
                             const WorldTagBundle *tags = nullptr);

protected:
  Node *getNode(Pos pos);
  Node *getNode(int x, int y, int z);
  Target getTargetNodeAt(double x, double y, double z) const noexcept;

  std::unique_ptr<PathfindingContext> currentContext_;
  const Mob *mob_ = nullptr;
  const PathfindingMalusTable *malus_ = nullptr;
  PosMap<std::unique_ptr<Node>> nodes_;
  int entityWidth_ = 1;
  int entityHeight_ = 1;
  int entityDepth_ = 1;
  bool canPassDoors_ = true;
  bool canOpenDoors_ = false;
  bool canFloat_ = false;
  bool canWalkOverFences_ = false;
};

} // namespace tuff
