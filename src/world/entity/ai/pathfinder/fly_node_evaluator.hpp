#pragma once
#include "tuff/core/flat_hash_map.hpp"
#include "tuff/world/entity/ai/pathfinder/walk_node_evaluator.hpp"
#include "tuff/world/entity/mob_base.hpp"
#include "tuff/world/level/world.hpp"

namespace tuff {
class FlyNodeEvaluator final : public WalkNodeEvaluator {
public:
  void prepare(World &world, const Mob &mob,
               const PathfindingMalusTable *malus = nullptr) override {
    WalkNodeEvaluator::prepare(world, mob, malus);
    pathTypeByPosCache_.clear();
  }

  void done() override {
    pathTypeByPosCache_.clear();
    WalkNodeEvaluator::done();
  }

  Node *getStart() override {
    int startY = 0;
    if (canFloat() && mob_->isInWater()) {
      startY = mob_->blockPosition().y;
      Pos check{mob_->blockPosition().x, startY, mob_->blockPosition().z};
      while (check.y < currentContext_->level().maxY() &&
             currentContext_->getBlockState(check).is(Blocks::WATER)) {
        ++startY;
        check.y = startY;
      }
    } else {
      startY = static_cast<int>(std::floor(mob_->position.y + 0.5));
    }

    const Pos startPos{static_cast<int>(std::floor(mob_->position.x)), startY,
                       static_cast<int>(std::floor(mob_->position.z))};
    if (!canStartAtPos(startPos)) {
      const Aabb bb = mob_->boundingBox();
      const int minX = static_cast<int>(std::floor(bb.minX));
      const int minY = static_cast<int>(std::floor(bb.minY));
      const int minZ = static_cast<int>(std::floor(bb.minZ));
      const int maxX = static_cast<int>(std::floor(bb.maxX));
      const int maxY = static_cast<int>(std::floor(bb.maxY));
      const int maxZ = static_cast<int>(std::floor(bb.maxZ));
      for (int y = minY; y <= maxY; ++y) {
        for (int x = minX; x <= maxX; ++x) {
          for (int z = minZ; z <= maxZ; ++z) {
            const Pos cand{x, y, z};
            if (canStartAtPos(cand)) {
              return getStartNode(cand);
            }
          }
        }
      }
    }
    return getStartNode(startPos);
  }

  Target getTarget(double x, double y, double z) override {
    return getTargetNodeAt(x, y, z);
  }

  int getNeighbors(std::array<Node *, 32> &neighbors, Node &pos) override {
    int count = 0;
    auto isOpen = [](const Node *node) noexcept {
      return node != nullptr && !node->closed;
    };
    auto hasMalus = [](const Node *node) noexcept {
      return node != nullptr && node->costMalus >= 0.0f;
    };

    Node *south = findAcceptedFlyNode(pos.x, pos.y, pos.z + 1);
    if (isOpen(south)) {
      neighbors[count++] = south;
    }
    Node *west = findAcceptedFlyNode(pos.x - 1, pos.y, pos.z);
    if (isOpen(west)) {
      neighbors[count++] = west;
    }
    Node *east = findAcceptedFlyNode(pos.x + 1, pos.y, pos.z);
    if (isOpen(east)) {
      neighbors[count++] = east;
    }
    Node *north = findAcceptedFlyNode(pos.x, pos.y, pos.z - 1);
    if (isOpen(north)) {
      neighbors[count++] = north;
    }
    Node *up = findAcceptedFlyNode(pos.x, pos.y + 1, pos.z);
    if (isOpen(up)) {
      neighbors[count++] = up;
    }
    Node *down = findAcceptedFlyNode(pos.x, pos.y - 1, pos.z);
    if (isOpen(down)) {
      neighbors[count++] = down;
    }

    Node *southUp = findAcceptedFlyNode(pos.x, pos.y + 1, pos.z + 1);
    if (isOpen(southUp) && hasMalus(south) && hasMalus(up)) {
      neighbors[count++] = southUp;
    }
    Node *westUp = findAcceptedFlyNode(pos.x - 1, pos.y + 1, pos.z);
    if (isOpen(westUp) && hasMalus(west) && hasMalus(up)) {
      neighbors[count++] = westUp;
    }
    Node *eastUp = findAcceptedFlyNode(pos.x + 1, pos.y + 1, pos.z);
    if (isOpen(eastUp) && hasMalus(east) && hasMalus(up)) {
      neighbors[count++] = eastUp;
    }
    Node *northUp = findAcceptedFlyNode(pos.x, pos.y + 1, pos.z - 1);
    if (isOpen(northUp) && hasMalus(north) && hasMalus(up)) {
      neighbors[count++] = northUp;
    }

    Node *southDown = findAcceptedFlyNode(pos.x, pos.y - 1, pos.z + 1);
    if (isOpen(southDown) && hasMalus(south) && hasMalus(down)) {
      neighbors[count++] = southDown;
    }
    Node *westDown = findAcceptedFlyNode(pos.x - 1, pos.y - 1, pos.z);
    if (isOpen(westDown) && hasMalus(west) && hasMalus(down)) {
      neighbors[count++] = westDown;
    }
    Node *eastDown = findAcceptedFlyNode(pos.x + 1, pos.y - 1, pos.z);
    if (isOpen(eastDown) && hasMalus(east) && hasMalus(down)) {
      neighbors[count++] = eastDown;
    }
    Node *northDown = findAcceptedFlyNode(pos.x, pos.y - 1, pos.z - 1);
    if (isOpen(northDown) && hasMalus(north) && hasMalus(down)) {
      neighbors[count++] = northDown;
    }

    Node *northEast = findAcceptedFlyNode(pos.x + 1, pos.y, pos.z - 1);
    if (isOpen(northEast) && hasMalus(north) && hasMalus(east)) {
      neighbors[count++] = northEast;
    }
    Node *southEast = findAcceptedFlyNode(pos.x + 1, pos.y, pos.z + 1);
    if (isOpen(southEast) && hasMalus(south) && hasMalus(east)) {
      neighbors[count++] = southEast;
    }
    Node *northWest = findAcceptedFlyNode(pos.x - 1, pos.y, pos.z - 1);
    if (isOpen(northWest) && hasMalus(north) && hasMalus(west)) {
      neighbors[count++] = northWest;
    }
    Node *southWest = findAcceptedFlyNode(pos.x - 1, pos.y, pos.z + 1);
    if (isOpen(southWest) && hasMalus(south) && hasMalus(west)) {
      neighbors[count++] = southWest;
    }

    Node *northEastUp = findAcceptedFlyNode(pos.x + 1, pos.y + 1, pos.z - 1);
    if (isOpen(northEastUp) && hasMalus(northEast) && hasMalus(north) &&
        hasMalus(east) && hasMalus(up) && hasMalus(northUp) &&
        hasMalus(eastUp)) {
      neighbors[count++] = northEastUp;
    }
    Node *southEastUp = findAcceptedFlyNode(pos.x + 1, pos.y + 1, pos.z + 1);
    if (isOpen(southEastUp) && hasMalus(southEast) && hasMalus(south) &&
        hasMalus(east) && hasMalus(up) && hasMalus(southUp) &&
        hasMalus(eastUp)) {
      neighbors[count++] = southEastUp;
    }
    Node *northWestUp = findAcceptedFlyNode(pos.x - 1, pos.y + 1, pos.z - 1);
    if (isOpen(northWestUp) && hasMalus(northWest) && hasMalus(north) &&
        hasMalus(west) && hasMalus(up) && hasMalus(northUp) &&
        hasMalus(westUp)) {
      neighbors[count++] = northWestUp;
    }
    Node *southWestUp = findAcceptedFlyNode(pos.x - 1, pos.y + 1, pos.z + 1);
    if (isOpen(southWestUp) && hasMalus(southWest) && hasMalus(south) &&
        hasMalus(west) && hasMalus(up) && hasMalus(southUp) &&
        hasMalus(westUp)) {
      neighbors[count++] = southWestUp;
    }

    Node *northEastDown = findAcceptedFlyNode(pos.x + 1, pos.y - 1, pos.z - 1);
    if (isOpen(northEastDown) && hasMalus(northEast) && hasMalus(north) &&
        hasMalus(east) && hasMalus(down) && hasMalus(northDown) &&
        hasMalus(eastDown)) {
      neighbors[count++] = northEastDown;
    }
    Node *southEastDown = findAcceptedFlyNode(pos.x + 1, pos.y - 1, pos.z + 1);
    if (isOpen(southEastDown) && hasMalus(southEast) && hasMalus(south) &&
        hasMalus(east) && hasMalus(down) && hasMalus(southDown) &&
        hasMalus(eastDown)) {
      neighbors[count++] = southEastDown;
    }
    Node *northWestDown = findAcceptedFlyNode(pos.x - 1, pos.y - 1, pos.z - 1);
    if (isOpen(northWestDown) && hasMalus(northWest) && hasMalus(north) &&
        hasMalus(west) && hasMalus(down) && hasMalus(northDown) &&
        hasMalus(westDown)) {
      neighbors[count++] = northWestDown;
    }
    Node *southWestDown = findAcceptedFlyNode(pos.x - 1, pos.y - 1, pos.z + 1);
    if (isOpen(southWestDown) && hasMalus(southWest) && hasMalus(south) &&
        hasMalus(west) && hasMalus(down) && hasMalus(southDown) &&
        hasMalus(westDown)) {
      neighbors[count++] = southWestDown;
    }

    return count;
  }

  PathType getPathType(PathfindingContext &context, int x, int y,
                       int z) override {
    PathType blockPathType = context.getPathTypeFromState(x, y, z);
    if (blockPathType == PathType::OPEN && y >= context.level().minY() + 1) {
      const Pos belowPos{x, y - 1, z};
      const PathType belowType =
          context.getPathTypeFromState(belowPos.x, belowPos.y, belowPos.z);
      if (belowType == PathType::FIRE || belowType == PathType::LAVA) {
        blockPathType = PathType::FIRE;
      } else if (belowType == PathType::DAMAGING) {
        blockPathType = PathType::DAMAGING;
      } else if (belowType == PathType::COCOA) {
        blockPathType = PathType::COCOA;
      } else if (belowType == PathType::FENCE) {
        if (belowPos != context.mobPosition()) {
          blockPathType = PathType::FENCE;
        }
      } else {
        blockPathType =
            (belowType != PathType::WALKABLE && belowType != PathType::OPEN &&
             belowType != PathType::WATER)
                ? PathType::WALKABLE
                : PathType::OPEN;
      }
    }
    if (blockPathType == PathType::WALKABLE ||
        blockPathType == PathType::OPEN) {
      blockPathType = checkNeighbourBlocks(context, x, y, z, blockPathType);
    }
    return blockPathType;
  }

private:
  bool canStartAtPos(Pos pos) {
    const PathType blockPathType = getCachedFlyType(pos.x, pos.y, pos.z);
    return mob_->getPathfindingMalus(blockPathType) >= 0.0f;
  }

  PathType getCachedFlyType(int x, int y, int z) {
    const std::uint64_t key = packPathPos(x, y, z);
    if (auto it = pathTypeByPosCache_.find(key);
        it != pathTypeByPosCache_.end()) {
      return it->second;
    }
    const PathType pt = getPathTypeOfMob(*currentContext_, x, y, z, *mob_);
    pathTypeByPosCache_.emplace(key, pt);
    return pt;
  }

  Node *findAcceptedFlyNode(int x, int y, int z) {
    const PathType pathType = getCachedFlyType(x, y, z);
    const float pathCost = mob_->getPathfindingMalus(pathType);
    if (pathCost < 0.0f) {
      return nullptr;
    }
    Node *best = getNode(x, y, z);
    best->type = pathType;
    best->costMalus = std::max(best->costMalus, pathCost);
    if (pathType == PathType::WALKABLE) {
      best->costMalus += 1.0f;
    }
    return best;
  }

  FlatHashMap<std::uint64_t, PathType> pathTypeByPosCache_;
};

} // namespace tuff
