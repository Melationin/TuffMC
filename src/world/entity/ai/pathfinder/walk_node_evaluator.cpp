#include "tuff/world/entity/ai/pathfinder/walk_node_evaluator.hpp"

#include "tuff/core/shapes.hpp"
#include "tuff/world/block/block.hpp"
#include "tuff/world/entity/mob_base.hpp"
#include "tuff/world/fluid/fluid.hpp"
#include "tuff/world/level/world.hpp"

#include <algorithm>
#include <bit>
#include <cmath>

namespace tuff {

namespace {

constexpr std::array<Direction, 4> kHorizontalDirections = {
    // Direction.Plane.HORIZONTAL iteration order, not get2DDataValue().
    Direction::North, Direction::East, Direction::South, Direction::West};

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

/// 对应 26.1 `BlockStateBase.isPathfindable(PathComputationType.LAND)`。
/// 多数非完整碰撞方块（台阶、楼梯、铁栏杆、箱子、耕地、灵魂沙等）在原版覆写为 false，
/// 而地毯与 1..4 层雪片对陆行生物保持可穿过。
bool isPathfindableLand(const World &world, const BlockState &state) {
  if (state.is(Blocks::SNOW)) {
    return propertyValue(state, PropertyKind::Layers, 1) < 5;
  }
  const Block &block = state.block();
  if (world.hasTag(state, BlockTag::FenceGates)) {
    return openOf(state);
  }
  if (block.isDoor() || block.isTrapdoor()) {
    return openOf(state);
  }
  if (block.isCarpet()) {
    return true;
  }
  if (block.isSlab() || block.isStairs() || block.isIronBars() ||
      block.isBed() || block.isChest() || block.isShulkerBox() ||
      block.isCauldron() || block.isSkull() || block.isCandleCake() ||
      block.isPiston() || block.isMovingPiston()) {
    return false;
  }
  if (state.is(Blocks::BAMBOO) || state.is(Blocks::CAKE) ||
      state.is(Blocks::AZALEA) || state.is(Blocks::FLOWERING_AZALEA) ||
      state.is(Blocks::DECORATED_POT) || state.is(Blocks::SEA_PICKLE) ||
      state.is(Blocks::END_ROD) || state.is(Blocks::LIGHTNING_ROD) ||
      state.is(Blocks::CHORUS_PLANT) || state.is(Blocks::CHORUS_FLOWER) ||
      state.is(Blocks::DRIED_GHAST) || state.is(Blocks::HEAVY_CORE) ||
      state.is(Blocks::SNIFFER_EGG) ||
      world.hasTag(state, BlockTag::Lanterns) ||
      world.hasTag(state, BlockTag::Chains)) {
    return false;
  }
  return !blocksMotion(state) &&
         stateCollisionKindId(state.id()) != BlockCollisionKind::FullCube;
}

} // namespace

std::size_t
WalkNodeEvaluator::AabbKeyHash::operator()(const AabbKey &k) const noexcept {
  const auto mix = [](double v) noexcept -> std::uint64_t {
    // 规范化 -0.0 到 +0.0，确保相等浮点键值拥有相同哈希。
    return std::bit_cast<std::uint64_t>(v == 0.0 ? 0.0 : v);
  };
  std::uint64_t h = mix(k.minX) * 0x9E3779B97F4A7C15ULL;
  h ^= mix(k.minY) * 0xC2B2AE3D27D4EB4FULL;
  h ^= mix(k.minZ) * 0x165667B19E3779F9ULL;
  h ^= mix(k.maxX) * 0x85EBCA77C2B2AE63ULL;
  h ^= mix(k.maxY) * 0x27D4EB2F165667C5ULL;
  h ^= mix(k.maxZ) * 0x9E3779B185EBCA87ULL;
  h ^= h >> 32;
  return static_cast<std::size_t>(h);
}

void WalkNodeEvaluator::prepare(World &world, const Mob &mob,
                                const PathfindingMalusTable *malus) {
  NodeEvaluator::prepare(world, mob, malus);
  pathTypesByPosCacheByMob_.clear();
  collisionCache_.clear();
  reusableNeighbors_.fill(nullptr);
  maxFallDistance_ = mob.getMaxFallDistance();
}

void WalkNodeEvaluator::done() {
  pathTypesByPosCacheByMob_.clear();
  collisionCache_.clear();
  reusableNeighbors_.fill(nullptr);
  NodeEvaluator::done();
}

Node *WalkNodeEvaluator::getStart() {
  const int mobX = static_cast<int>(std::floor(mob_->position.x));
  const int mobZ = static_cast<int>(std::floor(mob_->position.z));
  int startY = static_cast<int>(std::floor(mob_->position.y));
  BlockState blockState =
      currentContext_->getBlockState(Pos{mobX, startY, mobZ});

  if (!mob_->canStandOnFluid(fluidStateOf(blockState))) {
    if (canFloat() && mob_->isInWater()) {
      while (blockState.is(Blocks::WATER) ||
             fluidStateOf(blockState).is(Fluids::water())) {
        ++startY;
        blockState = currentContext_->getBlockState(Pos{mobX, startY, mobZ});
      }
      --startY;
    } else if (mob_->onGround) {
      startY = static_cast<int>(std::floor(mob_->position.y + 0.5));
    } else {
      int probeY = static_cast<int>(std::floor(mob_->position.y + 1.0));
      const int minY = currentContext_->level().minY();
      while (probeY > minY) {
        startY = probeY;
        --probeY;
        const BlockState belowBlockState =
            currentContext_->getBlockState(Pos{mobX, probeY, mobZ});
        if (!belowBlockState.isAir() &&
            !isPathfindableLand(currentContext_->level(), belowBlockState)) {
          break;
        }
      }
    }
  } else {
    while (mob_->canStandOnFluid(fluidStateOf(blockState))) {
      ++startY;
      blockState = currentContext_->getBlockState(Pos{mobX, startY, mobZ});
    }
    --startY;
  }

  const Pos startPos{mobX, startY, mobZ};
  if (!canStartAt(startPos)) {
    const Aabb bb = mob_->boundingBox();
    const std::array<Pos, 4> corners = {
        Pos{static_cast<int>(std::floor(bb.minX)), startY,
            static_cast<int>(std::floor(bb.minZ))},
        Pos{static_cast<int>(std::floor(bb.minX)), startY,
            static_cast<int>(std::floor(bb.maxZ))},
        Pos{static_cast<int>(std::floor(bb.maxX)), startY,
            static_cast<int>(std::floor(bb.minZ))},
        Pos{static_cast<int>(std::floor(bb.maxX)), startY,
            static_cast<int>(std::floor(bb.maxZ))},
    };
    for (const Pos &corner : corners) {
      if (canStartAt(corner)) {
        return getStartNode(corner);
      }
    }
  }

  return getStartNode(startPos);
}

Node *WalkNodeEvaluator::getStartNode(Pos pos) {
  Node *node = getNode(pos);
  node->type = getCachedPathType(node->x, node->y, node->z);
  node->costMalus = getMobPathfindingMalus(node->type);
  return node;
}

bool WalkNodeEvaluator::canStartAt(Pos pos) {
  const PathType blockPathType = getCachedPathType(pos.x, pos.y, pos.z);
  return blockPathType != PathType::OPEN &&
         getMobPathfindingMalus(blockPathType) >= 0.0f;
}

Target WalkNodeEvaluator::getTarget(double x, double y, double z) {
  return getTargetNodeAt(x, y, z);
}

int WalkNodeEvaluator::getNeighbors(std::array<Node *, 32> &neighbors,
                                    Node &pos) {
  int p = 0;
  int jumpSize = 0;
  const PathType blockPathTypeAbove =
      getCachedPathType(pos.x, pos.y + 1, pos.z);
  const PathType blockPathTypeCurrent = getCachedPathType(pos.x, pos.y, pos.z);
  if (getMobPathfindingMalus(blockPathTypeAbove) >= 0.0f &&
      blockPathTypeCurrent != PathType::STICKY_HONEY) {
    jumpSize =
        static_cast<int>(std::floor(std::max(1.0f, mob_->maxUpStep())));
  }

  const double posHeight = getFloorLevel(Pos{pos.x, pos.y, pos.z});

  for (std::size_t i = 0; i < kHorizontalDirections.size(); ++i) {
    const Direction dir = kHorizontalDirections[i];
    Node *node = findAcceptedNode(pos.x + stepX(dir), pos.y, pos.z + stepZ(dir),
                                  jumpSize, posHeight, dir,
                                  blockPathTypeCurrent);
    reusableNeighbors_[i] = node;
    if (isNeighborValid(node, pos)) {
      neighbors[static_cast<std::size_t>(p++)] = node;
    }
  }

  for (std::size_t i = 0; i < kHorizontalDirections.size(); ++i) {
    const Direction dir = kHorizontalDirections[i];
    const std::size_t cwIdx = (i + 1) & 3u;
    const Direction secondDir = kHorizontalDirections[cwIdx];
    if (isDiagonalValid(pos, reusableNeighbors_[i],
                        reusableNeighbors_[cwIdx])) {
      Node *diagonalNode = findAcceptedNode(
          pos.x + stepX(dir) + stepX(secondDir), pos.y,
          pos.z + stepZ(dir) + stepZ(secondDir), jumpSize, posHeight, dir,
          blockPathTypeCurrent);
      if (isDiagonalValid(diagonalNode)) {
        neighbors[static_cast<std::size_t>(p++)] = diagonalNode;
      }
    }
  }

  return p;
}

bool WalkNodeEvaluator::isNeighborValid(const Node *neighbor,
                                        const Node &current) const noexcept {
  return neighbor != nullptr && !neighbor->closed &&
         (neighbor->costMalus >= 0.0f || current.costMalus < 0.0f);
}

bool WalkNodeEvaluator::isDiagonalValid(const Node &pos, const Node *ew,
                                        const Node *ns) const noexcept {
  if (ns == nullptr || ew == nullptr || ns->y > pos.y || ew->y > pos.y) {
    return false;
  }
  if (ew->type == PathType::WALKABLE_DOOR ||
      ns->type == PathType::WALKABLE_DOOR) {
    return false;
  }
  if (mob_->dimensions().width > 1.0f &&
      (ew->costMalus > 0.0f || ns->costMalus > 0.0f)) {
    return false;
  }
  const bool canPassBetweenPosts =
      ns->type == PathType::FENCE && ew->type == PathType::FENCE &&
      static_cast<double>(mob_->dimensions().width) < kSpaceBetweenWallPosts;
  return (ns->y < pos.y || ns->costMalus >= 0.0f || canPassBetweenPosts) &&
         (ew->y < pos.y || ew->costMalus >= 0.0f || canPassBetweenPosts);
}

bool WalkNodeEvaluator::isDiagonalValid(const Node *diagonal) const noexcept {
  if (diagonal == nullptr || diagonal->closed) {
    return false;
  }
  return diagonal->type != PathType::WALKABLE_DOOR &&
         diagonal->costMalus >= 0.0f;
}

bool WalkNodeEvaluator::doesBlockHavePartialCollision(PathType type) noexcept {
  return type == PathType::FENCE || type == PathType::DOOR_WOOD_CLOSED ||
         type == PathType::DOOR_IRON_CLOSED;
}

bool WalkNodeEvaluator::canReachWithoutCollision(const Node &posTo) {
  Aabb bb = mob_->boundingBox();
  Vec3 delta{static_cast<double>(posTo.x) - mob_->position.x +
                 bb.getXsize() / 2.0,
             static_cast<double>(posTo.y) - mob_->position.y +
                 bb.getYsize() / 2.0,
             static_cast<double>(posTo.z) - mob_->position.z +
                 bb.getZsize() / 2.0};
  const double avgSize =
      (bb.getXsize() + bb.getYsize() + bb.getZsize()) / 3.0;
  const int steps = avgSize > 0.0
                        ? std::max(1, static_cast<int>(
                                          std::ceil(delta.length() / avgSize)))
                        : 1;
  delta = delta * (1.0 / static_cast<double>(steps));

  for (int i = 1; i <= steps; ++i) {
    bb = bb.move(delta);
    if (hasCollisions(bb)) {
      return false;
    }
  }
  return true;
}

double WalkNodeEvaluator::getFloorLevel(Pos pos) {
  World &level = currentContext_->level();
  if ((canFloat() || isAmphibious()) &&
      fluidHasTag(fluidStateOf(level.getBlock(pos)).getType(),
                  FluidTag::Water)) {
    return static_cast<double>(pos.y) + 0.5;
  }
  return getFloorLevel(level, pos);
}

double WalkNodeEvaluator::getFloorLevel(World &world, Pos pos) {
  const Pos target{pos.x, pos.y - 1, pos.z};
  const BlockState state = world.getBlock(target);
  VoxelShape moving;
  const VoxelShape &shape = state.is(Blocks::MOVING_PISTON)
                                ? (moving = collisionShape(world, target, state),
                                   moving)
                                : collisionShape(state);
  if (shape.empty()) {
    return static_cast<double>(target.y);
  }
  double maxPixelY = 0.0;
  for (const ShapeBox &box : shape) {
    maxPixelY = std::max(maxPixelY, box.y1);
  }
  // `ShapeBox` 坐标以 0..16 像素为单位，需除以 16 转为世界方块高度。
  return static_cast<double>(target.y) + maxPixelY / 16.0;
}

Node *WalkNodeEvaluator::findAcceptedNode(int x, int y, int z, int jumpSize,
                                          double nodeHeight,
                                          Direction travelDirection,
                                          PathType blockPathTypeCurrent) {
  Node *best = nullptr;
  const double maxYTarget = getFloorLevel(Pos{x, y, z});
  if (maxYTarget - nodeHeight > getMobJumpHeight()) {
    return nullptr;
  }

  const PathType pathType = getCachedPathType(x, y, z);
  const float pathCost = getMobPathfindingMalus(pathType);
  if (pathCost >= 0.0f) {
    best = getNodeAndUpdateCostToMax(x, y, z, pathType, pathCost);
  }

  if (doesBlockHavePartialCollision(blockPathTypeCurrent) && best != nullptr &&
      best->costMalus >= 0.0f && !canReachWithoutCollision(*best)) {
    best = nullptr;
  }

  if (pathType != PathType::WALKABLE &&
      (!isAmphibious() || pathType != PathType::WATER)) {
    if ((best == nullptr || best->costMalus < 0.0f) && jumpSize > 0 &&
        (pathType != PathType::FENCE || canWalkOverFences()) &&
        pathType != PathType::UNPASSABLE_RAIL &&
        pathType != PathType::TRAPDOOR &&
        pathType != PathType::POWDER_SNOW) {
      best = tryJumpOn(x, y, z, jumpSize, nodeHeight, travelDirection,
                       blockPathTypeCurrent);
    } else if (!isAmphibious() && pathType == PathType::WATER && !canFloat()) {
      best = tryFindFirstNonWaterBelow(x, y, z, best);
    } else if (pathType == PathType::OPEN) {
      best = tryFindFirstGroundNodeBelow(x, y, z);
    } else if (doesBlockHavePartialCollision(pathType) && best == nullptr) {
      best = getClosedNode(x, y, z, pathType);
    }
  }

  return best;
}

double WalkNodeEvaluator::getMobJumpHeight() const noexcept {
  return std::max(kDefaultMobJumpHeight,
                  static_cast<double>(mob_->maxUpStep()));
}

Node *WalkNodeEvaluator::getNodeAndUpdateCostToMax(int x, int y, int z,
                                                   PathType pathType,
                                                   float cost) {
  Node *node = getNode(x, y, z);
  node->type = pathType;
  node->costMalus = std::max(node->costMalus, cost);
  return node;
}

Node *WalkNodeEvaluator::getBlockedNode(int x, int y, int z) {
  Node *node = getNode(x, y, z);
  node->type = PathType::BLOCKED;
  node->costMalus = -1.0f;
  return node;
}

Node *WalkNodeEvaluator::getClosedNode(int x, int y, int z, PathType pathType) {
  Node *node = getNode(x, y, z);
  node->closed = true;
  node->type = pathType;
  node->costMalus = defaultPathTypeMalus(pathType);
  return node;
}

Node *WalkNodeEvaluator::tryJumpOn(int x, int y, int z, int jumpSize,
                                   double nodeHeight,
                                   Direction travelDirection,
                                   PathType blockPathTypeCurrent) {
  Node *nodeAbove =
      findAcceptedNode(x, y + 1, z, jumpSize - 1, nodeHeight, travelDirection,
                       blockPathTypeCurrent);
  if (nodeAbove == nullptr) {
    return nullptr;
  }
  if (mob_->dimensions().width >= 1.0f) {
    return nodeAbove;
  }
  if (nodeAbove->type != PathType::OPEN &&
      nodeAbove->type != PathType::WALKABLE) {
    return nodeAbove;
  }

  const double centerX = static_cast<double>(x - stepX(travelDirection)) + 0.5;
  const double centerZ = static_cast<double>(z - stepZ(travelDirection)) + 0.5;
  const double halfWidth = static_cast<double>(mob_->dimensions().width) / 2.0;
  const Pos jumpOrigin{static_cast<int>(std::floor(centerX)), y + 1,
                       static_cast<int>(std::floor(centerZ))};
  const Aabb grow{
      centerX - halfWidth,
      getFloorLevel(jumpOrigin) + 0.001,
      centerZ - halfWidth,
      centerX + halfWidth,
      static_cast<double>(mob_->dimensions().height) +
          getFloorLevel(Pos{nodeAbove->x, nodeAbove->y, nodeAbove->z}) - 0.002,
      centerZ + halfWidth};
  return hasCollisions(grow) ? nullptr : nodeAbove;
}

Node *WalkNodeEvaluator::tryFindFirstNonWaterBelow(int x, int y, int z,
                                                   Node *best) {
  --y;
  const int minY = currentContext_->level().minY();
  while (y > minY) {
    const PathType pathTypeLocal = getCachedPathType(x, y, z);
    if (pathTypeLocal != PathType::WATER) {
      return best;
    }
    best = getNodeAndUpdateCostToMax(x, y, z, pathTypeLocal,
                                     getMobPathfindingMalus(pathTypeLocal));
    --y;
  }
  return best;
}

Node *WalkNodeEvaluator::tryFindFirstGroundNodeBelow(int x, int y, int z) {
  const int minY = currentContext_->level().minY();
  for (int currentY = y - 1; currentY >= minY; --currentY) {
    if (y - currentY > maxFallDistance_) {
      return getBlockedNode(x, currentY, z);
    }

    const PathType pathType = getCachedPathType(x, currentY, z);
    const float pathCost = getMobPathfindingMalus(pathType);
    if (pathType != PathType::OPEN) {
      if (pathCost >= 0.0f) {
        return getNodeAndUpdateCostToMax(x, currentY, z, pathType, pathCost);
      }
      return getBlockedNode(x, currentY, z);
    }
  }
  return getBlockedNode(x, y, z);
}

bool WalkNodeEvaluator::hasCollisions(const Aabb &aabb) {
  const AabbKey key{aabb.minX, aabb.minY, aabb.minZ,
                    aabb.maxX, aabb.maxY, aabb.maxZ};
  if (auto it = collisionCache_.find(key); it != collisionCache_.end()) {
    return it->second;
  }
  const bool collided = !currentContext_->level().noCollision(mob_, aabb);
  collisionCache_.emplace(key, collided);
  return collided;
}

PathType WalkNodeEvaluator::getCachedPathType(int x, int y, int z) {
  const std::uint64_t key = packPathPos(x, y, z);
  if (auto it = pathTypesByPosCacheByMob_.find(key);
      it != pathTypesByPosCacheByMob_.end()) {
    return it->second;
  }
  const PathType type = getPathTypeOfMob(*currentContext_, x, y, z, *mob_);
  pathTypesByPosCacheByMob_.emplace(key, type);
  return type;
}

PathType WalkNodeEvaluator::getPathTypeOfMob(PathfindingContext &context, int x,
                                             int y, int z, const Mob &mob) {
  (void)mob;
  const std::uint32_t blockTypesMask =
      getPathTypeWithinMobBB(context, x, y, z);
  auto hasType = [blockTypesMask](PathType t) noexcept {
    return (blockTypesMask & (1u << static_cast<unsigned>(t))) != 0u;
  };

  if (std::popcount(blockTypesMask) == 1) {
    return static_cast<PathType>(std::countr_zero(blockTypesMask));
  }
  if (hasType(PathType::FENCE)) {
    return PathType::FENCE;
  }
  if (hasType(PathType::UNPASSABLE_RAIL)) {
    return PathType::UNPASSABLE_RAIL;
  }

  PathType highestMalusPathType = PathType::BLOCKED;
  float highestMalus = getMobPathfindingMalus(highestMalusPathType);

  for (std::size_t i = 0; i < kPathTypeCount; ++i) {
    const PathType pt = static_cast<PathType>(i);
    if (!hasType(pt)) {
      continue;
    }
    const float malusForPathType = getMobPathfindingMalus(pt);
    if (malusForPathType < 0.0f) {
      return pt;
    }
    if (malusForPathType >= highestMalus) {
      highestMalus = malusForPathType;
      highestMalusPathType = pt;
    }
  }

  const PathType currentNodePathType = getPathType(context, x, y, z);
  if (entityWidth_ > 1) {
    const bool isCurrentNodeCheaper =
        getMobPathfindingMalus(currentNodePathType) < highestMalus;
    const bool capMalusDueToCheapNode =
        isCurrentNodeCheaper &&
        getMobPathfindingMalus(PathType::BIG_MOBS_CLOSE_TO_DANGER) <
            highestMalus;
    return capMalusDueToCheapNode ? PathType::BIG_MOBS_CLOSE_TO_DANGER
                                  : highestMalusPathType;
  }
  return (currentNodePathType == PathType::OPEN &&
          highestMalusPathType != PathType::OPEN && highestMalus == 0.0f)
             ? PathType::OPEN
             : highestMalusPathType;
}

std::uint32_t WalkNodeEvaluator::getPathTypeWithinMobBB(
    PathfindingContext &context, int x, int y, int z) {
  std::uint32_t mask = 0u;
  const Pos mobPos = context.mobPosition();
  const bool passDoors = canPassDoors();
  const bool openDoors = canOpenDoors();

  for (int dx = 0; dx < entityWidth_; ++dx) {
    for (int dy = 0; dy < entityHeight_; ++dy) {
      for (int dz = 0; dz < entityDepth_; ++dz) {
        PathType blockType = getPathType(context, dx + x, dy + y, dz + z);
        if (blockType == PathType::DOOR_WOOD_CLOSED && openDoors && passDoors) {
          blockType = PathType::WALKABLE_DOOR;
        }
        if (blockType == PathType::DOOR_OPEN && !passDoors) {
          blockType = PathType::BLOCKED;
        }
        if (blockType == PathType::RAIL &&
            getPathType(context, mobPos.x, mobPos.y, mobPos.z) !=
                PathType::RAIL &&
            getPathType(context, mobPos.x, mobPos.y - 1, mobPos.z) !=
                PathType::RAIL) {
          blockType = PathType::UNPASSABLE_RAIL;
        }
        mask |= (1u << static_cast<unsigned>(blockType));
      }
    }
  }

  return mask;
}

PathType WalkNodeEvaluator::getPathType(PathfindingContext &context, int x,
                                        int y, int z) {
  return getPathTypeStatic(context, Pos{x, y, z});
}

PathType WalkNodeEvaluator::getPathTypeStatic(World &world, const Mob &mob,
                                              Pos pos) {
  PathfindingContext ctx(world, mob);
  return getPathTypeStatic(ctx, pos);
}

PathType WalkNodeEvaluator::getPathTypeStatic(World &world, Pos pos) {
  PathfindingContext ctx(world, pos);
  return getPathTypeStatic(ctx, pos);
}

PathType WalkNodeEvaluator::getPathTypeStatic(PathfindingContext &context,
                                              Pos pos) {
  const int x = pos.x;
  const int y = pos.y;
  const int z = pos.z;
  const PathType blockPathType = context.getPathTypeFromState(x, y, z);
  if (blockPathType == PathType::OPEN && y >= context.level().minY() + 1) {
    switch (context.getPathTypeFromState(x, y - 1, z)) {
    case PathType::OPEN:
    case PathType::WATER:
    case PathType::LAVA:
    case PathType::WALKABLE:
      return PathType::OPEN;
    case PathType::FIRE:
      return PathType::FIRE;
    case PathType::DAMAGING:
      return PathType::DAMAGING;
    case PathType::STICKY_HONEY:
      return PathType::STICKY_HONEY;
    case PathType::POWDER_SNOW:
      return PathType::ON_TOP_OF_POWDER_SNOW;
    case PathType::DAMAGE_CAUTIOUS:
      return PathType::DAMAGE_CAUTIOUS;
    case PathType::TRAPDOOR:
      // 26.1 刷怪塔关键机制：无论活板门开启或关闭，其上方空气均视为可站立的 ON_TOP_OF_TRAPDOOR (malus 0.0)。
      return PathType::ON_TOP_OF_TRAPDOOR;
    default:
      return checkNeighbourBlocks(context, x, y, z, PathType::WALKABLE);
    }
  }
  return blockPathType;
}

PathType WalkNodeEvaluator::checkNeighbourBlocks(PathfindingContext &context,
                                                 int x, int y, int z,
                                                 PathType blockPathType) {
  for (int dx = -1; dx <= 1; ++dx) {
    for (int dy = -1; dy <= 1; ++dy) {
      for (int dz = -1; dz <= 1; ++dz) {
        if (dx != 0 || dz != 0) {
          const PathType pathType =
              context.getPathTypeFromState(x + dx, y + dy, z + dz);
          if (pathType == PathType::DAMAGING) {
            return PathType::DAMAGING_IN_NEIGHBOR;
          }
          if (pathType == PathType::FIRE || pathType == PathType::LAVA) {
            return PathType::FIRE_IN_NEIGHBOR;
          }
          if (pathType == PathType::WATER) {
            return PathType::WATER_BORDER;
          }
          if (pathType == PathType::DAMAGE_CAUTIOUS) {
            return PathType::DAMAGE_CAUTIOUS;
          }
        }
      }
    }
  }
  return blockPathType;
}

PathType WalkNodeEvaluator::getPathTypeFromState(const World &world, Pos pos) {
  const BlockState state = world.getBlock(pos);
  const Block &block = state.block();

  if (state.isAir()) {
    return PathType::OPEN;
  }
  if (world.hasTag(state, BlockTag::Trapdoors) ||
      state.is(Blocks::LILY_PAD) || state.is(Blocks::BIG_DRIPLEAF)) {
    return PathType::TRAPDOOR;
  }
  if (state.is(Blocks::POWDER_SNOW)) {
    return PathType::POWDER_SNOW;
  }
  if (state.is(Blocks::CACTUS) || state.is(Blocks::SWEET_BERRY_BUSH)) {
    return PathType::DAMAGING;
  }
  if (state.is(Blocks::HONEY_BLOCK)) {
    return PathType::STICKY_HONEY;
  }
  if (state.is(Blocks::COCOA)) {
    return PathType::COCOA;
  }
  if (state.is(Blocks::WITHER_ROSE) || state.is(Blocks::POINTED_DRIPSTONE)) {
    return PathType::DAMAGE_CAUTIOUS;
  }

  const FluidState fluidState = fluidStateOf(state);
  if (fluidHasTag(fluidState.getType(), FluidTag::Lava)) {
    return PathType::LAVA;
  }
  if (NodeEvaluator::isBurningBlock(world, state)) {
    return PathType::FIRE;
  }
  if (block.isDoor()) {
    if (openOf(state)) {
      return PathType::DOOR_OPEN;
    }
    // 26.1 WalkNodeEvaluator: door.type().canOpenByHand() corresponds to
    // #minecraft:mob_interactable_doors (wooden + copper doors, excluding iron_door).
    return world.hasTag(state, BlockTag::MobInteractableDoors)
               ? PathType::DOOR_WOOD_CLOSED
               : PathType::DOOR_IRON_CLOSED;
  }
  if (block.isRail()) {
    return PathType::RAIL;
  }
  if (block.isLeaves()) {
    return PathType::LEAVES;
  }
  if (world.hasTag(state, BlockTag::Fences) ||
      world.hasTag(state, BlockTag::Walls) ||
      (world.hasTag(state, BlockTag::FenceGates) && !openOf(state))) {
    return PathType::FENCE;
  }
  if (!isPathfindableLand(world, state)) {
    return PathType::BLOCKED;
  }
  return fluidHasTag(fluidState.getType(), FluidTag::Water) ? PathType::WATER
                                                            : PathType::OPEN;
}

} // namespace tuff
