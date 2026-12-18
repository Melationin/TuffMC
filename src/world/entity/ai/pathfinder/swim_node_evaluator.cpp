#include "tuff/world/entity/ai/pathfinder/swim_node_evaluator.hpp"

#include "tuff/world/block/block.hpp"
#include "tuff/world/entity/mob_base.hpp"
#include "tuff/world/fluid/fluid.hpp"
#include "tuff/world/level/world.hpp"

#include <cmath>

namespace tuff {

namespace {

constexpr std::array<Direction, 6> kAllDirections = {
    Direction::Down,  Direction::Up,   Direction::North,
    Direction::South, Direction::West, Direction::East};

constexpr std::array<Direction, 4> kHorizontalDirections = {
    Direction::South, Direction::West, Direction::North, Direction::East};

constexpr int stepX(Direction d) noexcept {
  switch (d) {
  case Direction::West:
    return -1;
  case Direction::East:
    return 1;
  default:
    return 0;
  }
}

constexpr int stepY(Direction d) noexcept {
  switch (d) {
  case Direction::Down:
    return -1;
  case Direction::Up:
    return 1;
  default:
    return 0;
  }
}

constexpr int stepZ(Direction d) noexcept {
  switch (d) {
  case Direction::North:
    return -1;
  case Direction::South:
    return 1;
  default:
    return 0;
  }
}

/// 对应 26.1 `BlockStateBase.isPathfindable(PathComputationType.WATER)`。
bool isPathfindableWater(const BlockState &state) {
  if (state.is(Blocks::POWDER_SNOW)) {
    return true;
  }
  if (!fluidHasTag(fluidStateOf(state).getType(), FluidTag::Water)) {
    return false;
  }

  // Water-pathfinding overrides on waterlogged blocks in Java 26.1.
  const Block &block = state.block();
  const std::string_view name = state.nameView();
  return !(block.isStairs() || block.isDoor() || block.isFence() ||
           block.isFenceGate() || block.isWall() || block.isChest() ||
           block.isIronBars() || state.is(Blocks::ENDER_CHEST) ||
           state.is(Blocks::DRIED_GHAST) || state.is(Blocks::SEA_PICKLE) ||
           state.is(Blocks::CONDUIT) || state.is(Blocks::CAMPFIRE) ||
           state.is(Blocks::SOUL_CAMPFIRE) || state.is(Blocks::SCULK_SENSOR) ||
           state.is(Blocks::CALIBRATED_SCULK_SENSOR) ||
           state.is(Blocks::LIGHTNING_ROD) || state.is(Blocks::POINTED_DRIPSTONE) ||
           state.is(Blocks::DECORATED_POT) || state.is(Blocks::HEAVY_CORE) ||
           state.is(Blocks::LANTERN) || name.ends_with("_lantern") ||
           name.ends_with("_lightning_rod") || name.ends_with("_chain") ||
           name.ends_with("_wall_hanging_sign") || name.ends_with("_bars") ||
           name.ends_with("_pane"));
}

} // namespace

SwimNodeEvaluator::SwimNodeEvaluator(bool allowBreaching)
    : allowBreaching_(allowBreaching) {}

void SwimNodeEvaluator::prepare(World &world, const Mob &mob,
                                const PathfindingMalusTable *malus) {
  NodeEvaluator::prepare(world, mob, malus);
  pathTypesByPosCache_.clear();
}

void SwimNodeEvaluator::done() {
  NodeEvaluator::done();
  pathTypesByPosCache_.clear();
}

Node *SwimNodeEvaluator::getStart() {
  if (!mob_)
    return nullptr;
  const Aabb bb = mob_->boundingBox();
  return getNode(static_cast<int>(std::floor(bb.minX)),
                 static_cast<int>(std::floor(bb.minY + 0.5)),
                 static_cast<int>(std::floor(bb.minZ)));
}

Target SwimNodeEvaluator::getTarget(double x, double y, double z) {
  return getTargetNodeAt(x, y, z);
}

int SwimNodeEvaluator::getNeighbors(std::array<Node *, 32> &neighbors,
                                    Node &pos) {
  int count = 0;
  std::array<Node *, 6> cardinalNodes{};

  for (const Direction dir : kAllDirections) {
    Node *node = findAcceptedNode(pos.x + stepX(dir), pos.y + stepY(dir),
                                  pos.z + stepZ(dir));
    cardinalNodes[static_cast<std::size_t>(dir)] = node;
    if (isNodeValid(node)) {
      neighbors[static_cast<std::size_t>(count++)] = node;
    }
  }

  for (std::size_t i = 0; i < kHorizontalDirections.size(); ++i) {
    const Direction dir = kHorizontalDirections[i];
    const Direction secondDir = kHorizontalDirections[(i + 1) & 3u];
    const Node *firstNode = cardinalNodes[static_cast<std::size_t>(dir)];
    const Node *secondNode = cardinalNodes[static_cast<std::size_t>(secondDir)];
    if (hasMalus(firstNode) && hasMalus(secondNode)) {
      Node *diagonalNode = findAcceptedNode(
          pos.x + stepX(dir) + stepX(secondDir), pos.y,
          pos.z + stepZ(dir) + stepZ(secondDir));
      if (isNodeValid(diagonalNode)) {
        neighbors[static_cast<std::size_t>(count++)] = diagonalNode;
      }
    }
  }

  return count;
}

bool SwimNodeEvaluator::isNodeValid(const Node *node) const noexcept {
  return node != nullptr && !node->closed;
}

bool SwimNodeEvaluator::hasMalus(const Node *node) noexcept {
  return node != nullptr && node->costMalus >= 0.0f;
}

Node *SwimNodeEvaluator::findAcceptedNode(int x, int y, int z) {
  Node *best = nullptr;
  const PathType pathType = getCachedBlockType(x, y, z);
  if ((allowBreaching_ && pathType == PathType::BREACH) ||
      pathType == PathType::WATER) {
    const float pathCost = getMobPathfindingMalus(pathType);
    if (pathCost >= 0.0f) {
      best = getNode(x, y, z);
      best->type = pathType;
      best->costMalus = std::max(best->costMalus, pathCost);
      if (fluidStateOf(currentContext_->getBlockState(Pos{x, y, z})).isEmpty()) {
        best->costMalus += 8.0f;
      }
    }
  }
  return best;
}

PathType SwimNodeEvaluator::getCachedBlockType(int x, int y, int z) {
  const std::uint64_t key = packPathPos(x, y, z);
  if (auto it = pathTypesByPosCache_.find(key);
      it != pathTypesByPosCache_.end()) {
    return it->second;
  }
  const PathType type = getPathType(*currentContext_, x, y, z);
  pathTypesByPosCache_.emplace(key, type);
  return type;
}

PathType SwimNodeEvaluator::getPathType(PathfindingContext &context, int x,
                                       int y, int z) {
  return classifyPathType(context, x, y, z);
}

PathType SwimNodeEvaluator::getPathTypeOfMob(PathfindingContext &context, int x,
                                            int y, int z, const Mob &) {
  return classifyPathType(context, x, y, z);
}

PathType SwimNodeEvaluator::classifyPathType(PathfindingContext &context, int x,
                                            int y, int z) const {
  Pos probe{x, y, z};

  for (int xx = x; xx < x + entityWidth_; ++xx) {
    for (int yy = y; yy < y + entityHeight_; ++yy) {
      for (int zz = z; zz < z + entityDepth_; ++zz) {
        probe = Pos{xx, yy, zz};
        const BlockState blockState = context.getBlockState(probe);
        const FluidState fluidState = fluidStateOf(blockState);
        const BlockState belowState =
            context.getBlockState(Pos{xx, yy - 1, zz});
        if (fluidState.isEmpty() && isPathfindableWater(belowState) &&
            blockState.isAir()) {
          return PathType::BREACH;
        }
        if (!fluidHasTag(fluidState.getType(), FluidTag::Water)) {
          return PathType::BLOCKED;
        }
      }
    }
  }

  const BlockState lastState = context.getBlockState(probe);
  return isPathfindableWater(lastState) ? PathType::WATER : PathType::BLOCKED;
}

} // namespace tuff
