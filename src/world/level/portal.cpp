#include "tuff/world/entity/entity_section_manager.hpp"
#include "tuff/world/entity/mob/warden.hpp"
#include "tuff/world/entity/mob/breeze.hpp"
#include "tuff/world/entity/mob/creaking.hpp"
#include "tuff/world/entity/mob/happy_ghast.hpp"
#include "tuff/world/entity/mob/piglin.hpp"
#include "tuff/world/entity/mob/nether_mobs.hpp"
#include "tuff/world/entity/mob/villager.hpp"
#include "tuff/world/entity/mob/sniffer.hpp"
#include "tuff/world/entity/mob/illagers.hpp"
#include "tuff/world/entity/mob/allay.hpp"
#include "tuff/world/entity/ai/brain/brain.hpp"
#include "tuff/world/entity/item/item_entity.hpp"
#include "tuff/world/level/portal.hpp"
#include "tuff/world/entity/entity_codec.hpp"
#include "tuff/world/entity/item/falling_block.hpp"

#include "tuff/core/shapes.hpp"
#include "tuff/world/block/entity/storage_entities.hpp"
#include "tuff/world/entity/living_entity.hpp"
#include "tuff/world/entity/mob_base.hpp"
#include "tuff/world/entity/player.hpp"
#include "tuff/world/level/poi.hpp"
#include "tuff/world/level/raid.hpp"
#include "tuff/world/level/server_worlds.hpp"
#include "tuff/world/level/tickets.hpp"
#include "tuff/world/level/world_chunk_manager.hpp"
#include "tuff/world/levelgen/random_source.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <numbers>
#include <vector>

namespace tuff {

namespace {

constexpr int kMinPortalYOffsetFromMax = 1;

constexpr Direction negativeDir(BlockAxis axis) noexcept {
  switch (axis) {
  case BlockAxis::X:
    return Direction::West;
  case BlockAxis::Y:
    return Direction::Down;
  case BlockAxis::Z:
    return Direction::North;
  }
  return Direction::Down;
}

constexpr Direction positiveHorizontal(PortalAxis axis) noexcept {
  return axis == PortalAxis::X ? Direction::East : Direction::South;
}

constexpr Direction clockWise(Direction d) noexcept {
  switch (d) {
  case Direction::North:
    return Direction::East;
  case Direction::East:
    return Direction::South;
  case Direction::South:
    return Direction::West;
  case Direction::West:
    return Direction::North;
  default:
    return d;
  }
}

constexpr int stepX(Direction d) noexcept {
  return d == Direction::East ? 1 : (d == Direction::West ? -1 : 0);
}

constexpr int stepY(Direction d) noexcept {
  return d == Direction::Up ? 1 : (d == Direction::Down ? -1 : 0);
}

constexpr int stepZ(Direction d) noexcept {
  return d == Direction::South ? 1 : (d == Direction::North ? -1 : 0);
}

constexpr Pos movePos(Pos p, Direction d, int steps = 1) noexcept {
  return {p.x + stepX(d) * steps, p.y + stepY(d) * steps, p.z + stepZ(d) * steps};
}

constexpr Pos offsetPos(Pos p, BlockAxis axis, int delta) noexcept {
  switch (axis) {
  case BlockAxis::X:
    return {p.x + delta, p.y, p.z};
  case BlockAxis::Y:
    return {p.x, p.y + delta, p.z};
  case BlockAxis::Z:
    return {p.x, p.y, p.z + delta};
  }
  return p;
}

int getLimit(const std::function<bool(Pos)> &test, Pos center,
             Direction direction, int limit) {
  int count = 0;
  Pos cur = center;
  while (count < limit) {
    cur = cur.relative(direction);
    if (!test(cur))
      break;
    ++count;
  }
  return count;
}

struct IntBounds {
  int min = 0;
  int max = 0;
};

std::pair<IntBounds, int>
getMaxRectangleLocation(const std::vector<int> &columns) {
  int maxStart = 0;
  int maxEnd = 0;
  int maxHeight = 0;
  std::vector<int> stack;
  stack.reserve(columns.size() + 1);
  stack.push_back(0);

  for (int column = 1; column <= static_cast<int>(columns.size()); ++column) {
    const int height =
        column == static_cast<int>(columns.size()) ? 0 : columns[column];
    while (!stack.empty()) {
      const int topIdx = stack.back();
      const int stackHeight = columns[topIdx];
      if (height >= stackHeight) {
        stack.push_back(column);
        break;
      }
      stack.pop_back();
      const int start = stack.empty() ? 0 : stack.back() + 1;
      if (stackHeight * (column - start) > maxHeight * (maxEnd - maxStart)) {
        maxEnd = column;
        maxStart = start;
        maxHeight = stackHeight;
      }
    }
    if (stack.empty())
      stack.push_back(column);
  }
  return {{maxStart, maxEnd - 1}, maxHeight};
}

double coordForAxis(const Vec3 &v, PortalAxis axis) noexcept {
  return axis == PortalAxis::X ? v.x : v.z;
}

int blockCoordForAxis(const Pos &p, PortalAxis axis) noexcept {
  return axis == PortalAxis::X ? p.x : p.z;
}

double inverseLerp(double value, double start, double end) noexcept {
  const double delta = end - start;
  return delta == 0.0 ? 0.0 : (value - start) / delta;
}

// Subtracts box `hole` from every AABB in `boxes` (VoxelShape BooleanOp.ONLY_FIRST).
void subtractBox(std::vector<Aabb> &boxes, const Aabb &hole) {
  std::vector<Aabb> next;
  next.reserve(boxes.size());
  for (const Aabb &b : boxes) {
    if (hole.maxX <= b.minX || hole.minX >= b.maxX || hole.maxY <= b.minY ||
        hole.minY >= b.maxY || hole.maxZ <= b.minZ || hole.minZ >= b.maxZ) {
      next.push_back(b);
      continue;
    }
    const double ix0 = std::max(b.minX, hole.minX);
    const double ix1 = std::min(b.maxX, hole.maxX);
    const double iy0 = std::max(b.minY, hole.minY);
    const double iy1 = std::min(b.maxY, hole.maxY);
    const double iz0 = std::max(b.minZ, hole.minZ);
    const double iz1 = std::min(b.maxZ, hole.maxZ);

    if (b.minX < ix0)
      next.push_back({b.minX, b.minY, b.minZ, ix0, b.maxY, b.maxZ});
    if (ix1 < b.maxX)
      next.push_back({ix1, b.minY, b.minZ, b.maxX, b.maxY, b.maxZ});
    if (b.minY < iy0)
      next.push_back({ix0, b.minY, b.minZ, ix1, iy0, b.maxZ});
    if (iy1 < b.maxY)
      next.push_back({ix0, iy1, b.minZ, ix1, b.maxY, b.maxZ});
    if (b.minZ < iz0)
      next.push_back({ix0, iy0, b.minZ, ix1, iy1, iz0});
    if (iz1 < b.maxZ)
      next.push_back({ix0, iy0, iz1, ix1, iy1, b.maxZ});
  }
  boxes.swap(next);
}

int getDistanceUntilEdgeAboveFrame(const World &world, Pos pos,
                                   Direction direction) {
  for (int width = 0; width <= PortalShape::kMaxWidth; ++width) {
    const Pos cur = movePos(pos, direction, width);
    const BlockState state = world.getBlock(cur);
    if (!PortalShape::isEmptyBlock(world, state)) {
      if (PortalShape::isFrameBlock(state))
        return width;
      break;
    }
    const Pos below = movePos(cur, Direction::Down, 1);
    if (!PortalShape::isFrameBlock(world.getBlock(below)))
      break;
  }
  return 0;
}

std::optional<Pos> calculateBottomLeft(const World &world, Direction rightDir,
                                       Pos pos) {
  const int minY = std::max(world.minY(), pos.y - PortalShape::kMaxHeight);
  while (pos.y > minY &&
         PortalShape::isEmptyBlock(world, world.getBlock(movePos(pos, Direction::Down)))) {
    --pos.y;
  }
  const Direction leftDir = opposite(rightDir);
  const int edge = getDistanceUntilEdgeAboveFrame(world, pos, leftDir) - 1;
  return edge < 0 ? std::nullopt : std::optional<Pos>(movePos(pos, leftDir, edge));
}

int calculateWidth(const World &world, Pos bottomLeft, Direction rightDir) {
  const int width = getDistanceUntilEdgeAboveFrame(world, bottomLeft, rightDir);
  return (width >= PortalShape::kMinWidth && width <= PortalShape::kMaxWidth)
             ? width
             : 0;
}

bool hasTopFrame(const World &world, Pos bottomLeft, Direction rightDir,
                 int width, int height) {
  for (int i = 0; i < width; ++i) {
    const Pos framePos =
        movePos(movePos(bottomLeft, Direction::Up, height), rightDir, i);
    if (!PortalShape::isFrameBlock(world.getBlock(framePos)))
      return false;
  }
  return true;
}

int getDistanceUntilTop(const World &world, Pos bottomLeft, Direction rightDir,
                        int width, int &portalBlockCount) {
  for (int height = 0; height < PortalShape::kMaxHeight; ++height) {
    const Pos leftFrame =
        movePos(movePos(bottomLeft, Direction::Up, height), rightDir, -1);
    if (!PortalShape::isFrameBlock(world.getBlock(leftFrame)))
      return height;

    const Pos rightFrame =
        movePos(movePos(bottomLeft, Direction::Up, height), rightDir, width);
    if (!PortalShape::isFrameBlock(world.getBlock(rightFrame)))
      return height;

    for (int i = 0; i < width; ++i) {
      const Pos interior =
          movePos(movePos(bottomLeft, Direction::Up, height), rightDir, i);
      const BlockState state = world.getBlock(interior);
      if (!PortalShape::isEmptyBlock(world, state))
        return height;
      if (state.is(Blocks::NETHER_PORTAL))
        ++portalBlockCount;
    }
  }
  return PortalShape::kMaxHeight;
}

int calculateHeight(const World &world, Pos bottomLeft, Direction rightDir,
                    int width, int &portalBlockCount) {
  const int height =
      getDistanceUntilTop(world, bottomLeft, rightDir, width, portalBlockCount);
  if (height >= PortalShape::kMinHeight && height <= PortalShape::kMaxHeight &&
      hasTopFrame(world, bottomLeft, rightDir, width, height)) {
    return height;
  }
  return 0;
}

template <class Fn>
void spiralAroundColumns(Pos center, int radius, Direction firstDir,
                         Direction secondDir, Fn &&fn) {
  const std::array<Direction, 4> dirs{
      firstDir, secondDir, opposite(firstDir), opposite(secondDir)};
  Pos cursor = movePos(center, secondDir, 1);
  const int legs = 4 * radius;
  int leg = -1;
  int legSize = 0;
  int legIndex = 0;
  while (true) {
    cursor = movePos(cursor, dirs[(leg + 4) & 3], 1);
    if (legIndex >= legSize) {
      if (leg >= legs)
        break;
      ++leg;
      legIndex = 0;
      legSize = leg / 2 + 1;
    }
    ++legIndex;
    fn(cursor);
  }
}

} // namespace

FoundRectangle getLargestRectangleAround(Pos center, BlockAxis axis1,
                                         int limit1, BlockAxis axis2,
                                         int limit2,
                                         const std::function<bool(Pos)> &test) {
  const Direction neg1 = negativeDir(axis1);
  const Direction pos1 = opposite(neg1);
  const Direction neg2 = negativeDir(axis2);
  const Direction pos2 = opposite(neg2);

  const int negDelta1 = getLimit(test, center, neg1, limit1);
  const int posDelta1 = getLimit(test, center, pos1, limit1);
  const int centerIdx1 = negDelta1;
  std::vector<IntBounds> bounds(static_cast<std::size_t>(negDelta1 + 1 + posDelta1));
  bounds[centerIdx1] = {
      getLimit(test, center, neg2, limit2),
      getLimit(test, center, pos2, limit2),
  };
  const int centerIdx2 = bounds[centerIdx1].min;

  for (int i = 1; i <= negDelta1; ++i) {
    const IntBounds &last = bounds[centerIdx1 - (i - 1)];
    const Pos base = movePos(center, neg1, i);
    bounds[centerIdx1 - i] = {
        getLimit(test, base, neg2, last.min),
        getLimit(test, base, pos2, last.max),
    };
  }
  for (int i = 1; i <= posDelta1; ++i) {
    const IntBounds &last = bounds[centerIdx1 + i - 1];
    const Pos base = movePos(center, pos1, i);
    bounds[centerIdx1 + i] = {
        getLimit(test, base, neg2, last.min),
        getLimit(test, base, pos2, last.max),
    };
  }

  int minAxis1 = 0;
  int minAxis2 = 0;
  int sizeAxis1 = 0;
  int sizeAxis2 = 0;
  std::vector<int> columns(bounds.size(), 0);

  for (int i2 = centerIdx2; i2 >= 0; --i2) {
    for (std::size_t i1 = 0; i1 < bounds.size(); ++i1) {
      const int min2 = centerIdx2 - bounds[i1].min;
      const int max2 = centerIdx2 + bounds[i1].max;
      columns[i1] = (i2 >= min2 && i2 <= max2) ? (max2 + 1 - i2) : 0;
    }
    const auto [bounds1, newSize2] = getMaxRectangleLocation(columns);
    const int newSize1 = 1 + bounds1.max - bounds1.min;
    if (newSize1 * newSize2 > sizeAxis1 * sizeAxis2) {
      minAxis1 = bounds1.min;
      minAxis2 = i2;
      sizeAxis1 = newSize1;
      sizeAxis2 = newSize2;
    }
  }

  Pos minCorner = offsetPos(center, axis1, minAxis1 - centerIdx1);
  minCorner = offsetPos(minCorner, axis2, minAxis2 - centerIdx2);
  return {minCorner, sizeAxis1, sizeAxis2};
}

bool PortalShape::isEmptyBlock(const World &world, const BlockState &state) {
  // Matches 26.1 PortalShape.isEmpty (PortalShape.java:181-183):
  // air, nether_portal, or any block in #minecraft:fire (respecting datapack overrides).
  return state.isAir() || state.is(Blocks::NETHER_PORTAL) ||
         world.tagBundle()
             .blocks.contains("minecraft:fire", state.block().index())
             .value_or(false);
}

bool PortalShape::isFrameBlock(const BlockState &state) {
  return state.is(Blocks::OBSIDIAN);
}

std::optional<PortalShape>
PortalShape::findEmptyPortalShape(const World &world, Pos pos,
                                  PortalAxis preferredAxis) {
  return findPortalShape(
      world, pos,
      [](const PortalShape &s) {
        return s.isValid() && s.numPortalBlocks() == 0;
      },
      preferredAxis);
}

std::optional<PortalShape>
PortalShape::findPortalShape(const World &world, Pos pos,
                             const std::function<bool(const PortalShape &)> &isValidFn,
                             PortalAxis preferredAxis) {
  const PortalShape first = findAnyShape(world, pos, preferredAxis);
  if (isValidFn && isValidFn(first))
    return first;
  const PortalShape second = findAnyShape(world, pos, otherPortalAxis(preferredAxis));
  if (isValidFn && isValidFn(second))
    return second;
  return std::nullopt;
}

PortalShape PortalShape::findAnyShape(const World &world, Pos pos,
                                      PortalAxis axis) {
  const Direction rightDir =
      axis == PortalAxis::X ? Direction::West : Direction::South;
  const std::optional<Pos> bottomLeft = calculateBottomLeft(world, rightDir, pos);
  if (!bottomLeft.has_value())
    return PortalShape(axis, 0, rightDir, pos, 0, 0);
  const int width = calculateWidth(world, *bottomLeft, rightDir);
  if (width == 0)
    return PortalShape(axis, 0, rightDir, *bottomLeft, 0, 0);
  int portalBlockCount = 0;
  const int height =
      calculateHeight(world, *bottomLeft, rightDir, width, portalBlockCount);
  return PortalShape(axis, portalBlockCount, rightDir, *bottomLeft, width, height);
}

void PortalShape::createPortalBlocks(World &world) const {
  if (!isValid())
    return;
  const BlockState portalState = Blocks::NETHER_PORTAL.defaultState().with(
      "axis", axis_ == PortalAxis::X ? "x" : "z");
  for (int h = 0; h < height_; ++h) {
    for (int w = 0; w < width_; ++w) {
      const Pos p = movePos(movePos(bottomLeft_, Direction::Up, h), rightDir_, w);
      world.setBlock(p, portalState, 18);
    }
  }
}

Vec3 PortalShape::getRelativePosition(const FoundRectangle &rect,
                                      PortalAxis axis, Vec3 position,
                                      double entityWidth,
                                      double entityHeight) {
  const double width = static_cast<double>(rect.axis1Size) - entityWidth;
  const double height = static_cast<double>(rect.axis2Size) - entityHeight;
  double relativeRight = 0.5;
  if (width > 0.0) {
    const double bottomStart =
        static_cast<double>(blockCoordForAxis(rect.minCorner, axis)) +
        entityWidth / 2.0;
    relativeRight = std::clamp(
        inverseLerp(coordForAxis(position, axis) - bottomStart, 0.0, width), 0.0,
        1.0);
  }
  double relativeUp = 0.0;
  if (height > 0.0) {
    relativeUp = std::clamp(
        inverseLerp(position.y - static_cast<double>(rect.minCorner.y), 0.0,
                    height),
        0.0, 1.0);
  }
  const PortalAxis forwardAxis = otherPortalAxis(axis);
  const double relativeForward =
      coordForAxis(position, forwardAxis) -
      (static_cast<double>(blockCoordForAxis(rect.minCorner, forwardAxis)) +
       0.5);
  return {relativeRight, relativeUp, relativeForward};
}

Vec3 PortalShape::findCollisionFreePosition(Vec3 bottomCenter, World &world,
                                            double entityWidth,
                                            double entityHeight) {
  if (entityWidth > 4.0 || entityHeight > 4.0)
    return bottomCenter;

  const double halfW = entityWidth / 2.0;
  const double halfH = entityHeight / 2.0;
  const Vec3 center{bottomCenter.x, bottomCenter.y + halfH, bottomCenter.z};
  const Aabb allowedAabb =
      Aabb{center.x - halfW, center.y, center.z - halfW,
           center.x + halfW, center.y + 1.0, center.z + halfW}
          .inflate(1.0e-6);
  std::vector<Aabb> freeBoxes{allowedAabb};

  const Aabb searchArea =
      allowedAabb.inflate(entityWidth, entityHeight, entityWidth);
  std::vector<ShapeBox> colliders;
  world.collectCollisionBoxes(searchArea, colliders);
  for (const ShapeBox &box : colliders) {
    subtractBox(freeBoxes, {box.x0 - halfW, box.y0 - halfH, box.z0 - halfW,
                            box.x1 + halfW, box.y1 + halfH, box.z1 + halfW});
    if (freeBoxes.empty())
      return bottomCenter;
  }

  double bestDistSq = std::numeric_limits<double>::infinity();
  Vec3 bestCenter = center;
  bool found = false;
  for (const Aabb &b : freeBoxes) {
    const double cx = std::clamp(center.x, b.minX, b.maxX);
    const double cy = std::clamp(center.y, b.minY, b.maxY);
    const double cz = std::clamp(center.z, b.minZ, b.maxZ);
    const double dx = cx - center.x;
    const double dy = cy - center.y;
    const double dz = cz - center.z;
    const double distSq = dx * dx + dy * dy + dz * dz;
    if (!found || distSq < bestDistSq) {
      bestDistSq = distSq;
      bestCenter = {cx, cy, cz};
      found = true;
    }
  }
  if (!found)
    return bottomCenter;
  return {bestCenter.x, bestCenter.y - halfH, bestCenter.z};
}

bool WorldBorderBounds::isWithinBounds(Pos pos) const noexcept {
  return static_cast<double>(pos.x) >= minX &&
         static_cast<double>(pos.x) < maxX &&
         static_cast<double>(pos.z) >= minZ &&
         static_cast<double>(pos.z) < maxZ;
}

bool WorldBorderBounds::isWithinBounds(const Aabb &box) const noexcept {
  return box.maxX > minX && box.minX < maxX && box.maxZ > minZ &&
         box.minZ < maxZ;
}

Pos WorldBorderBounds::clampToBounds(double x, double y, double z) const noexcept {
  const double cx = std::clamp(x, minX, maxX - 1.0e-5);
  const double cz = std::clamp(z, minZ, maxZ - 1.0e-5);
  return {static_cast<int>(std::floor(cx)), static_cast<int>(std::floor(y)),
          static_cast<int>(std::floor(cz))};
}

Pos WorldBorderBounds::clampToBounds(Pos pos) const noexcept {
  return clampToBounds(static_cast<double>(pos.x), static_cast<double>(pos.y),
                       static_cast<double>(pos.z));
}

static void loadPortalArea(WorldChunkManager *manager, Pos center,
                           int blockRadius, WorldChunkManager::AreaLoad mode,
                           const WorldBorderBounds &border) {
  if (!manager || blockRadius < 0)
    return;
  const double minX =
      std::max(static_cast<double>(center.x - blockRadius), std::floor(border.minX));
  const double maxX = std::min(static_cast<double>(center.x + blockRadius),
                               std::ceil(border.maxX) - 1.0);
  const double minZ =
      std::max(static_cast<double>(center.z - blockRadius), std::floor(border.minZ));
  const double maxZ = std::min(static_cast<double>(center.z + blockRadius),
                               std::ceil(border.maxZ) - 1.0);
  if (minX > maxX || minZ > maxZ)
    return;
  const int minCx = static_cast<int>(std::floor(minX)) >> 4;
  const int maxCx = static_cast<int>(std::floor(maxX)) >> 4;
  const int minCz = static_cast<int>(std::floor(minZ)) >> 4;
  const int maxCz = static_cast<int>(std::floor(maxZ)) >> 4;
  manager->ensureAreaLoadedSync({minCx, minCz}, {maxCx, maxCz}, mode);
}

void PortalForcer::ensureAreaLoaded(Pos center, int blockRadius,
                                    bool allowGenerate,
                                    const WorldBorderBounds &border) const {
  using Mode = WorldChunkManager::AreaLoad;
  loadPortalArea(chunkManager_, center, blockRadius,
                 allowGenerate ? Mode::Generate : Mode::Existing, border);
}

bool PortalForcer::isChunkColumnLoaded(int x, int z) const noexcept {
  return world_.isChunkLoaded(x >> 4, z >> 4);
}

bool PortalForcer::canPortalReplaceBlock(Pos pos) const {
  if (pos.y < world_.minY() || pos.y >= world_.maxY())
    return false;
  if (!isChunkColumnLoaded(pos.x, pos.z))
    return false;
  const BlockState state = world_.getBlock(pos);
  return state.block().metadata().replaceable && fluidStateOf(state).isEmpty();
}

bool PortalForcer::canHostFrame(Pos origin, Direction direction,
                                int offset) const {
  const Direction cw = clockWise(direction);
  for (int width = -1; width < 3; ++width) {
    for (int height = -1; height < 4; ++height) {
      const Pos p{
          origin.x + stepX(direction) * width + stepX(cw) * offset,
          origin.y + height,
          origin.z + stepZ(direction) * width + stepZ(cw) * offset,
      };
      if (p.y < world_.minY() || p.y >= world_.maxY() ||
          !isChunkColumnLoaded(p.x, p.z)) {
        return false;
      }
      if (height < 0 && !blocksMotion(world_.getBlock(p)))
        return false;
      if (height >= 0 && !canPortalReplaceBlock(p))
        return false;
    }
  }
  return true;
}

int PortalForcer::surfaceMotionBlockingY(int x, int z) const {
  if (!isChunkColumnLoaded(x, z))
    return world_.minY();
  const Heightmap *map =
      world_.heightmap(x >> 4, z >> 4, HeightmapType::MotionBlocking);
  if (map)
    return map->firstAvailable(x & 15, z & 15);
  for (int y = world_.maxY() - 1; y >= world_.minY(); --y) {
    const BlockState state = world_.getBlock({x, y, z});
    if (blocksMotion(state) || !fluidStateOf(state).isEmpty())
      return y + 1;
  }
  return world_.minY();
}

std::optional<Pos> PortalForcer::findClosestPortalPosition(
    Pos approximateExitPos, bool toNether,
    const WorldBorderBounds &border) const {
  const int radius = toNether ? kNetherPortalRadius : kOverworldPortalRadius;
  // 26.1 PortalForcer.java:342 / PoiManager.ensureLoadedAndValid: ensure chunks
  // in search radius are loaded (from disk when WorldChunkManager is attached).
  loadPortalArea(chunkManager_, approximateExitPos, radius,
                 WorldChunkManager::AreaLoad::PortalSearch, border);
  const PoiPos center{approximateExitPos.x, approximateExitPos.y,
                      approximateExitPos.z};
  const std::optional<PoiPos> match = world_.pois().findClosestPortal(
      center, radius, [&](const PoiMatch &poiMatch) {
        const Pos p{poiMatch.pos.x, poiMatch.pos.y, poiMatch.pos.z};
        if (!border.isWithinBounds(p))
          return false;
        if (!isChunkColumnLoaded(p.x, p.z))
          return false;
        return world_.getBlock(p).hasProperty("axis");
      });
  if (!match.has_value())
    return std::nullopt;
  return Pos{match->x, match->y, match->z};
}

std::optional<FoundRectangle> PortalForcer::createPortal(
    Pos origin, PortalAxis portalAxis, const WorldBorderBounds &border) {
  if (chunkManager_) {
    // Load existing chunks from disk, and generate missing ones when worldgen
    // is enabled on the target dimension's WorldChunkManager.
    ensureAreaLoaded(origin, kNetherPortalRadius + 2,
                     chunkManager_->chunkGenerationEnabled(), border);
  }
  // TODO: when no WorldChunkManager is attached or worldgen is disabled and
  // destination chunks are missing on disk, refuse to carve/construct a portal.
  if (!isChunkColumnLoaded(origin.x, origin.z))
    return std::nullopt;

  const Direction direction = positiveHorizontal(portalAxis);
  double closestFullDistSqr = -1.0;
  Pos closestFullPos{};
  double closestPartialDistSqr = -1.0;
  Pos closestPartialPos{};

  const int maxPlaceableY = std::min(
      world_.maxY(),
      world_.minY() + world_.dimension().logicalHeight - kMinPortalYOffsetFromMax);

  auto distSqrToOrigin = [&](Pos p) -> double {
    const double dx = static_cast<double>(p.x - origin.x);
    const double dy = static_cast<double>(p.y - origin.y);
    const double dz = static_cast<double>(p.z - origin.z);
    return dx * dx + dy * dy + dz * dz;
  };

  spiralAroundColumns(
      origin, kNetherPortalRadius, Direction::East, Direction::South,
      [&](Pos column) {
        if (!isChunkColumnLoaded(column.x, column.z))
          return;
        const int height =
            std::min(maxPlaceableY, surfaceMotionBlockingY(column.x, column.z));
        const Pos forwardColumn = movePos(column, direction, 1);
        if (!border.isWithinBounds(column) ||
            !border.isWithinBounds(forwardColumn)) {
          return;
        }
        for (int y = height; y >= world_.minY(); --y) {
          Pos candidate{column.x, y, column.z};
          if (!canPortalReplaceBlock(candidate))
            continue;
          const int firstEmptyY = y;
          while (y > world_.minY() &&
                 canPortalReplaceBlock({column.x, y - 1, column.z})) {
            --y;
          }
          if (y + 4 > maxPlaceableY)
            continue;
          const int deltaY = firstEmptyY - y;
          if (deltaY > 0 && deltaY < 3)
            continue;
          candidate.y = y;
          if (!canHostFrame(candidate, direction, 0))
            continue;
          const double distance = distSqrToOrigin(candidate);
          if (canHostFrame(candidate, direction, -1) &&
              canHostFrame(candidate, direction, 1) &&
              (closestFullDistSqr == -1.0 || closestFullDistSqr > distance)) {
            closestFullDistSqr = distance;
            closestFullPos = candidate;
          }
          if (closestFullDistSqr == -1.0 &&
              (closestPartialDistSqr == -1.0 ||
               closestPartialDistSqr > distance)) {
            closestPartialDistSqr = distance;
            closestPartialPos = candidate;
          }
        }
      });

  if (closestFullDistSqr == -1.0 && closestPartialDistSqr != -1.0) {
    closestFullPos = closestPartialPos;
    closestFullDistSqr = closestPartialDistSqr;
  }

  bool needsFallbackPlatform = false;
  if (closestFullDistSqr == -1.0) {
    const int minStartY = std::max(world_.minY() + 1, 70);
    const int maxStartY = maxPlaceableY - 9;
    if (maxStartY < minStartY)
      return std::nullopt;

    closestFullPos = border.clampToBounds({
        origin.x - stepX(direction),
        std::clamp(origin.y, minStartY, maxStartY),
        origin.z - stepZ(direction),
    });
    needsFallbackPlatform = true;
  }

  // Verify the complete frame / fallback footprint lies within loaded chunks so
  // we never silently drop portal or obsidian blocks across an ungenerated edge.
  const Direction cw = clockWise(direction);
  if (needsFallbackPlatform) {
    for (int box = -1; box < 2; ++box) {
      for (int width = 0; width < 2; ++width) {
        for (int h = -1; h < 3; ++h) {
          const Pos target{
              closestFullPos.x + width * stepX(direction) + box * stepX(cw),
              closestFullPos.y + h,
              closestFullPos.z + width * stepZ(direction) + box * stepZ(cw),
          };
          if (target.y < world_.minY() || target.y >= world_.maxY() ||
              !isChunkColumnLoaded(target.x, target.z)) {
            // TODO: ungenerated/unloaded chunk in fallback footprint; refusing
            // partial portal/platform without world generation.
            return std::nullopt;
          }
        }
      }
    }
  }
  for (int width = -1; width < 3; ++width) {
    for (int h = -1; h < 4; ++h) {
      const Pos target{
          closestFullPos.x + width * stepX(direction),
          closestFullPos.y + h,
          closestFullPos.z + width * stepZ(direction),
      };
      if (target.y < world_.minY() || target.y >= world_.maxY() ||
          !isChunkColumnLoaded(target.x, target.z)) {
        return std::nullopt;
      }
    }
  }

  if (needsFallbackPlatform) {
    for (int box = -1; box < 2; ++box) {
      for (int width = 0; width < 2; ++width) {
        for (int h = -1; h < 3; ++h) {
          const Pos target{
              closestFullPos.x + width * stepX(direction) + box * stepX(cw),
              closestFullPos.y + h,
              closestFullPos.z + width * stepZ(direction) + box * stepZ(cw),
          };
          const BlockState fill =
              h < 0 ? Blocks::OBSIDIAN.defaultState() : Blocks::AIR.defaultState();
          world_.setBlock(target, fill, 3);
        }
      }
    }
  }

  const BlockState obsidian = Blocks::OBSIDIAN.defaultState();
  for (int width = -1; width < 3; ++width) {
    for (int h = -1; h < 4; ++h) {
      if (width == -1 || width == 2 || h == -1 || h == 3) {
        const Pos target{
            closestFullPos.x + width * stepX(direction),
            closestFullPos.y + h,
            closestFullPos.z + width * stepZ(direction),
        };
        world_.setBlock(target, obsidian, 3);
      }
    }
  }

  const BlockState portalState = Blocks::NETHER_PORTAL.defaultState().with(
      "axis", portalAxis == PortalAxis::X ? "x" : "z");
  for (int width = 0; width < 2; ++width) {
    for (int h = 0; h < 3; ++h) {
      const Pos target{
          closestFullPos.x + width * stepX(direction),
          closestFullPos.y + h,
          closestFullPos.z + width * stepZ(direction),
      };
      world_.setBlock(target, portalState, 18);
    }
  }

  return FoundRectangle{closestFullPos, 2, 3};
}

namespace {

// 26.1 NetherPortalBlock.createDimensionTransition + PositionMoveRotation.calculateAbsolute:
// Relative.DELTA + Relative.ROTATION rotates current deltaMovement by
// (source.xRot - clampedXRot) around X and (source.yRot - absoluteYRot) = -yawDelta around Y.
Vec3 rotateDeltaMovementForPortal(const Vec3 &delta, float yawDelta,
                                  float pitch) noexcept {
  const float clampedPitch = std::clamp(pitch, -90.0f, 90.0f);
  const float diffXRot = pitch - clampedPitch;
  const float diffYRot = -yawDelta;
  Vec3 result = delta;
  if (diffXRot != 0.0f) {
    const double xRad =
        static_cast<double>(diffXRot) * (std::numbers::pi / 180.0);
    const float cosX = static_cast<float>(std::cos(xRad));
    const float sinX = static_cast<float>(std::sin(xRad));
    const double yy = result.y * cosX + result.z * sinX;
    const double zz = result.z * cosX - result.y * sinX;
    result.y = yy;
    result.z = zz;
  }
  if (diffYRot != 0.0f) {
    float cosY = 0.0f;
    float sinY = 0.0f;
    if (diffYRot == -90.0f) {
      cosY = 0.0f;
      sinY = -1.0f;
    } else if (diffYRot == 90.0f) {
      cosY = 0.0f;
      sinY = 1.0f;
    } else if (diffYRot == 180.0f || diffYRot == -180.0f) {
      cosY = -1.0f;
      sinY = 0.0f;
    } else {
      const double yRad =
          static_cast<double>(diffYRot) * (std::numbers::pi / 180.0);
      cosY = static_cast<float>(std::cos(yRad));
      sinY = static_cast<float>(std::sin(yRad));
    }
    const double xx = result.x * cosY + result.z * sinY;
    const double zz = result.z * cosY - result.x * sinY;
    result.x = xx;
    result.z = zz;
  }
  return result;
}

bool isEntityRegisteredInWorld(const World &world,
                               const std::shared_ptr<Entity> &entity) {
  return entity && world.entitySectionManager().findById(entity->id) == entity;
}

bool isCollisionShapeFullBlock(const BlockState &state) {
  const auto &cs = collisionShape(state);
  return cs.size() == 1 && cs[0].x0 <= 0.0 && cs[0].y0 <= 0.0 &&
         cs[0].z0 <= 0.0 && cs[0].x1 >= 16.0 && cs[0].y1 >= 16.0 &&
         cs[0].z1 >= 16.0;
}

std::int64_t blockPosAsLong(Pos p) noexcept {
  constexpr std::uint64_t kHorizontalMask = (1ULL << 26) - 1ULL;
  constexpr std::uint64_t kYMask = (1ULL << 12) - 1ULL;
  const std::uint64_t ux =
      static_cast<std::uint64_t>(static_cast<std::int64_t>(p.x)) &
      kHorizontalMask;
  const std::uint64_t uy =
      static_cast<std::uint64_t>(static_cast<std::int64_t>(p.y)) & kYMask;
  const std::uint64_t uz =
      static_cast<std::uint64_t>(static_cast<std::int64_t>(p.z)) &
      kHorizontalMask;
  return static_cast<std::int64_t>((ux << 38) | (uz << 12) | uy);
}

float wrapDegrees(float deg) noexcept {
  float r = std::fmod(deg, 360.0f);
  if (r >= 180.0f)
    r -= 360.0f;
  if (r < -180.0f)
    r += 360.0f;
  return r;
}

// 26.1 ServerPlayer.RespawnPosAngle.calculateLookAtYaw
float calculateLookAtYaw(Vec3 fromPos, Pos lookAtBlockPos) noexcept {
  const double dx = static_cast<double>(lookAtBlockPos.x) + 0.5 - fromPos.x;
  const double dz = static_cast<double>(lookAtBlockPos.z) + 0.5 - fromPos.z;
  const double dy = static_cast<double>(lookAtBlockPos.y) - fromPos.y;
  const double len = std::sqrt(dx * dx + dy * dy + dz * dz);
  if (len <= 1.0e-7)
    return 0.0f;
  const double yawDeg =
      std::atan2(dz / len, dx / len) * (180.0 / std::numbers::pi) - 90.0;
  return wrapDegrees(static_cast<float>(yawDeg));
}

// 26.1 Entity.adjustSpawnLocation + PlayerSpawnFinder.fixupSpawnHeight fallback
Vec3 adjustWorldSpawnPos(World &targetWorld, Pos spawnBlock, bool isPlayer) {
  if (!targetWorld.isLoaded(spawnBlock)) {
    return Vec3{static_cast<double>(spawnBlock.x) + 0.5,
                static_cast<double>(spawnBlock.y),
                static_cast<double>(spawnBlock.z) + 0.5};
  }
  const int rawHeight = targetWorld.height(HeightmapType::MotionBlockingNoLeaves,
                                           spawnBlock.x, spawnBlock.z);
  if (rawHeight >= targetWorld.minY()) {
    const int spawnY = std::clamp(rawHeight + 1, targetWorld.minY(),
                                  targetWorld.maxY() - 1);
    return Vec3{static_cast<double>(spawnBlock.x) + 0.5,
                static_cast<double>(spawnY),
                static_cast<double>(spawnBlock.z) + 0.5};
  }
  (void)isPlayer;
  return Vec3{static_cast<double>(spawnBlock.x) + 0.5,
              static_cast<double>(spawnBlock.y),
              static_cast<double>(spawnBlock.z) + 0.5};
}

// 26.1 TheEndGatewayBlockEntity.findTallestBlock (lines 205-224)
Pos findTallestGatewayBlock(const World &world, Pos around, int dist,
                            bool allowBedrock) {
  std::optional<Pos> tallest;
  for (int xd = -dist; xd <= dist; ++xd) {
    for (int zd = -dist; zd <= dist; ++zd) {
      if (xd != 0 || zd != 0 || allowBedrock) {
        const int minYLimit = tallest ? tallest->y : world.minY();
        for (int y = world.maxY() - 1; y > minYLimit; --y) {
          const Pos pos{around.x + xd, y, around.z + zd};
          if (!world.isLoaded(pos))
            continue;
          const BlockState state = world.getBlock(pos);
          if (isCollisionShapeFullBlock(state) &&
              (allowBedrock || !state.is(Blocks::BEDROCK))) {
            tallest = pos;
            break;
          }
        }
      }
    }
  }
  return tallest.value_or(around);
}

Pos findGatewayExitPosition(const World &world, Pos exitPortal) {
  const Pos pos = findTallestGatewayBlock(
      world, Pos{exitPortal.x, exitPortal.y + 2, exitPortal.z}, 5, false);
  return Pos{pos.x, pos.y + 1, pos.z};
}

void ensureGatewayChunkLoaded(World &world, WorldChunkManager *chunkManager,
                              int cx, int cz) {
  if (!chunkManager || world.isChunkLoaded(cx, cz))
    return;
  const std::array<ChunkTicketPos, 1> single{{{cx, cz}}};
  chunkManager->ensureChunksLoadedSync(single,
                                       chunkManager->chunkGenerationEnabled());
}

bool isGatewayChunkEmpty(World &world, WorldChunkManager *chunkManager,
                         Vec3 xzPos, bool &outLoaded) {
  const int cx = static_cast<int>(std::floor(xzPos.x / 16.0));
  const int cz = static_cast<int>(std::floor(xzPos.z / 16.0));
  ensureGatewayChunkLoaded(world, chunkManager, cx, cz);
  const WorldChunk *chunk = world.chunkMap().findWorldChunk(cx, cz);
  if (!chunk || !chunk->loaded) {
    outLoaded = false;
    return true;
  }
  outLoaded = true;
  for (const BlockSection &sec : chunk->sections) {
    if (!sec.hasOnlyAir())
      return false;
  }
  return true;
}

Vec3 findExitPortalXZPosTentative(World &world, WorldChunkManager *chunkManager,
                                  Pos endGatewayPos) {
  const double gx = static_cast<double>(endGatewayPos.x);
  const double gz = static_cast<double>(endGatewayPos.z);
  const double len = std::sqrt(gx * gx + gz * gz);
  // Matches Vec3.normalize() (Vec3.java:84-86) and
  // TheEndGatewayBlockEntity.findExitPortalXZPosTentative: zero-length
  // horizontal vector preserves (0, 0, 0) instead of substituting (+1, 0, 0).
  const Vec3 dir = len < static_cast<double>(1.0e-5f)
                       ? Vec3{0.0, 0.0, 0.0}
                       : Vec3{gx / len, 0.0, gz / len};
  Vec3 tentative = dir * 1024.0;

  for (int chunkLimit = 16; chunkLimit-- > 0;) {
    bool loaded = false;
    if (isGatewayChunkEmpty(world, chunkManager, tentative, loaded))
      break;
    const Vec3 prev = tentative - dir * 16.0;
    const int pcx = static_cast<int>(std::floor(prev.x / 16.0));
    const int pcz = static_cast<int>(std::floor(prev.z / 16.0));
    ensureGatewayChunkLoaded(world, chunkManager, pcx, pcz);
    if (!world.isChunkLoaded(pcx, pcz))
      break;
    tentative = prev;
  }

  for (int chunkLimit = 16; chunkLimit-- > 0;) {
    bool loaded = false;
    if (!isGatewayChunkEmpty(world, chunkManager, tentative, loaded))
      break;
    const Vec3 next = tentative + dir * 16.0;
    const int ncx = static_cast<int>(std::floor(next.x / 16.0));
    const int ncz = static_cast<int>(std::floor(next.z / 16.0));
    ensureGatewayChunkLoaded(world, chunkManager, ncx, ncz);
    if (!world.isChunkLoaded(ncx, ncz))
      break;
    tentative = next;
  }

  return tentative;
}

std::optional<Pos> findValidGatewaySpawnInChunk(const World &world, int cx,
                                                int cz) {
  const WorldChunk *chunk = world.chunkMap().findWorldChunk(cx, cz);
  if (!chunk || !chunk->loaded)
    return std::nullopt;
  int highestSectionSy = -1;
  for (int sy = static_cast<int>(chunk->sections.size()) - 1; sy >= 0; --sy) {
    if (!chunk->sections[static_cast<std::size_t>(sy)].hasOnlyAir()) {
      highestSectionSy = sy;
      break;
    }
  }
  if (highestSectionSy < 0)
    return std::nullopt;
  const int startY = std::max(30, world.minY());
  const int maxY = std::min(world.maxY() - 3,
                            world.minY() + highestSectionSy * 16 + 15);
  if (startY > maxY)
    return std::nullopt;
  const int minX = cx << 4;
  const int minZ = cz << 4;
  std::optional<Pos> closest;
  double closestDist = 0.0;
  for (int z = minZ; z < minZ + 16; ++z) {
    for (int y = startY; y <= maxY; ++y) {
      for (int x = minX; x < minX + 16; ++x) {
        const Pos pos{x, y, z};
        const BlockState state = world.getBlock(pos);
        if (!state.is(Blocks::END_STONE))
          continue;
        if (isCollisionShapeFullBlock(world.getBlock({x, y + 1, z})) ||
            isCollisionShapeFullBlock(world.getBlock({x, y + 2, z}))) {
          continue;
        }
        const double dx = static_cast<double>(x) + 0.5;
        const double dy = static_cast<double>(y) + 0.5;
        const double dz = static_cast<double>(z) + 0.5;
        const double dist = dx * dx + dy * dy + dz * dz;
        if (!closest.has_value() || dist < closestDist) {
          closest = pos;
          closestDist = dist;
        }
      }
    }
  }
  return closest;
}

void placeEndIsland(World &world, Pos origin) {
  worldgen::LegacyRandomSource rng(blockPosAsLong(origin));
  float size = static_cast<float>(rng.nextInt(3)) + 4.0f;
  for (int y = 0; size > 0.5f; --y) {
    const int minX = static_cast<int>(std::floor(-size));
    const int maxX = static_cast<int>(std::ceil(size));
    const int minZ = static_cast<int>(std::floor(-size));
    const int maxZ = static_cast<int>(std::ceil(size));
    for (int x = minX; x <= maxX; ++x) {
      for (int z = minZ; z <= maxZ; ++z) {
        if (static_cast<float>(x * x + z * z) <=
            (size + 1.0f) * (size + 1.0f)) {
          const Pos p{origin.x + x, origin.y + y, origin.z + z};
          if (world.isLoaded(p))
            world.setBlock(p, Blocks::END_STONE.defaultState(), 2);
        }
      }
    }
    size -= static_cast<float>(rng.nextInt(2)) + 0.5f;
  }
}

void spawnGatewayPortalStructure(World &world, Pos origin, Pos exitTarget,
                                 bool exact) {
  for (int dz = -1; dz <= 1; ++dz) {
    for (int dy = -2; dy <= 2; ++dy) {
      for (int dx = -1; dx <= 1; ++dx) {
        const Pos pos{origin.x + dx, origin.y + dy, origin.z + dz};
        if (!world.isLoaded(pos))
          continue;
        const bool sameX = dx == 0;
        const bool sameY = dy == 0;
        const bool sameZ = dz == 0;
        const bool end = std::abs(dy) == 2;
        if (sameX && sameY && sameZ) {
          world.setBlock(pos, Blocks::END_GATEWAY.defaultState(), 3);
          if (auto gw = world.getBlockEntity<EndGatewayBlockEntity>(pos)) {
            gw->setExitPosition(exitTarget, exact);
            storageSetChanged(world, pos, BlockEntityType::EndGateway);
          }
        } else if (sameY) {
          world.setBlock(pos, Blocks::AIR.defaultState(), 3);
        } else if (end && sameX && sameZ) {
          world.setBlock(pos, Blocks::BEDROCK.defaultState(), 3);
        } else if ((sameX || sameZ) && !end) {
          world.setBlock(pos, Blocks::BEDROCK.defaultState(), 3);
        } else {
          world.setBlock(pos, Blocks::AIR.defaultState(), 3);
        }
      }
    }
  }
}

std::optional<Pos> findOrCreateValidGatewayTeleportPos(
    World &world, WorldChunkManager *chunkManager, Pos endGatewayPos,
    const WorldBorderBounds &border) {
  const Vec3 tentative =
      findExitPortalXZPosTentative(world, chunkManager, endGatewayPos);
  const int cx = static_cast<int>(std::floor(tentative.x / 16.0));
  const int cz = static_cast<int>(std::floor(tentative.z / 16.0));
  ensureGatewayChunkLoaded(world, chunkManager, cx, cz);
  if (!world.isChunkLoaded(cx, cz))
    return std::nullopt;

  std::optional<Pos> exitPortalPos =
      findValidGatewaySpawnInChunk(world, cx, cz);
  if (!exitPortalPos.has_value()) {
    const Pos newExitPortalPos{
        static_cast<int>(std::floor(tentative.x + 0.5)), 75,
        static_cast<int>(std::floor(tentative.z + 0.5))};
    if (chunkManager) {
      PortalForcer(world, chunkManager)
          .ensureAreaLoaded(newExitPortalPos, 16,
                            chunkManager->chunkGenerationEnabled(), border);
    }
    placeEndIsland(world, newExitPortalPos);
    exitPortalPos = newExitPortalPos;
  } else if (chunkManager) {
    PortalForcer(world, chunkManager)
        .ensureAreaLoaded(*exitPortalPos, 16,
                          chunkManager->chunkGenerationEnabled(), border);
  }
  return findTallestGatewayBlock(world, *exitPortalPos, 16, true);
}

void clearBrainCrossDimensionState(World &sourceWorld, LivingEntity &body,
                                   Brain &brain) {
  brain.stopAll(sourceWorld, body);
  static constexpr std::array<MemoryModuleType, 41> kCrossDimensionMemories = {
      MemoryModuleType::NearestLivingEntities,
      MemoryModuleType::NearestVisibleLivingEntities,
      MemoryModuleType::VisibleVillagerBabies,
      MemoryModuleType::NearestPlayers,
      MemoryModuleType::NearestVisiblePlayer,
      MemoryModuleType::NearestVisibleAttackablePlayer,
      MemoryModuleType::NearestVisibleAttackablePlayers,
      MemoryModuleType::WalkTarget,
      MemoryModuleType::LookTarget,
      MemoryModuleType::AttackTarget,
      MemoryModuleType::InteractTarget,
      MemoryModuleType::BreedTarget,
      MemoryModuleType::RideTarget,
      MemoryModuleType::Path,
      MemoryModuleType::DoorsToClose,
      MemoryModuleType::NearestBed,
      MemoryModuleType::HurtBy,
      MemoryModuleType::HurtByEntity,
      MemoryModuleType::AvoidTarget,
      MemoryModuleType::NearestHostile,
      MemoryModuleType::NearestAttackable,
      MemoryModuleType::HidingPlace,
      MemoryModuleType::CantReachWalkTargetSince,
      MemoryModuleType::NearestVisibleAdult,
      MemoryModuleType::NearestVisibleWantedItem,
      MemoryModuleType::NearestVisibleNemesis,
      MemoryModuleType::TemptingPlayer,
      MemoryModuleType::RamTarget,
      MemoryModuleType::CelebrateLocation,
      MemoryModuleType::NearestRepellent,
      MemoryModuleType::DisturbanceLocation,
      MemoryModuleType::NearestVisibleAdultPiglins,
      MemoryModuleType::NearbyAdultPiglins,
      MemoryModuleType::NearestPlayerHoldingWantedItem,
      MemoryModuleType::NearestTargetablePlayerNotWearingGold,
      MemoryModuleType::NearestVisibleZombified,
      MemoryModuleType::NearestVisibleHuntableHoglin,
      MemoryModuleType::NearestVisibleBabyHoglin,
      MemoryModuleType::RoarTarget,
      MemoryModuleType::BreezeJumpTarget,
      MemoryModuleType::SnifferSniffingTarget,
  };
  for (MemoryModuleType mem : kCrossDimensionMemories) {
    brain.eraseMemory(mem);
  }
}

void clearCrossDimensionCombatAndAiState(World &sourceWorld, Entity &entity) {
  prepareEntityDimensionTransfer(sourceWorld, entity);
}

bool teleportEntityTreeThroughPortal(
    World &sourceWorld, std::shared_ptr<Entity> entity,
    World &targetWorld, WorldChunkManager *sourceChunkManager,
    WorldChunkManager *targetChunkManager,
    const PortalTransitionResult &transition, bool asPassenger,
    const PlayerPortalTransferHandler &playerTransferHandler,
    std::shared_ptr<Entity> *replacement = nullptr) {
  if (!entity || entity->isRemoved() ||
      !isEntityRegisteredInWorld(sourceWorld, entity)) {
    return false;
  }
  if (!asPassenger && !entity->canTeleport(sourceWorld, targetWorld)) {
    return false;
  }

  // Capture cooldown delay before ejectPassengers(), since vehicles carrying a
  // ServerPlayer delegate dimensionChangingDelay() to their first passenger (10 vs 300).
  const int cooldownDelay =
      (!asPassenger && !entity->isOnPortalCooldown())
          ? entity->dimensionChangingDelay()
          : entity->portalCooldown;

  const bool sameDimension = (&sourceWorld == &targetWorld);

  if (!asPassenger)
    entity->stopRiding();

  if (sameDimension) {
    // 26.1 Entity.teleportSameDimension (Entity.java:2996-3011):
    // teleport passengers relative to root without ejecting or removing/re-adding entity.
    for (const std::shared_ptr<Entity> &passenger : entity->getPassengers()) {
      if (!passenger || passenger->isRemoved())
        continue;
      PortalTransitionResult passengerTransition = transition;
      passengerTransition.position =
          transition.position + (passenger->position - entity->position);
      if (transition.absoluteYaw.has_value()) {
        passengerTransition.absoluteYaw =
            *transition.absoluteYaw + (passenger->yaw - entity->yaw);
      }
      passengerTransition.deltaMovement = rotateDeltaMovementForPortal(
          passenger->deltaMovement, transition.yawDelta, passenger->pitch);
      teleportEntityTreeThroughPortal(
          sourceWorld, passenger, targetWorld, sourceChunkManager,
          targetChunkManager, passengerTransition, /*asPassenger=*/true,
          playerTransferHandler);
    }

    if (entity->isPlayer() && playerTransferHandler) {
      if (!asPassenger)
        entity->setPortalCooldown(cooldownDelay);
      entity->clearPortalProcess();
      if (playerTransferHandler(PlayerPortalTransferRequest{
              sourceWorld,
              targetWorld,
              sourceChunkManager,
              targetChunkManager,
              entity,
              transition,
              asPassenger,
          })) {
        return true;
      }
    }

    const Vec3 prevPos = entity->position;
    entity->setPos(transition.position);
    entity->deltaMovement = transition.deltaMovement;
    ++entity->motionRevision;
    const float nextYaw =
        transition.absoluteYaw.value_or(entity->yaw + transition.yawDelta);
    const float nextPitch =
        transition.absolutePitch.value_or(entity->pitch);
    entity->yaw = std::fmod(nextYaw, 360.0f);
    entity->pitch = std::clamp(nextPitch, -90.0f, 90.0f);
    entity->setYHeadRot(entity->yaw);
    if (auto *living = dynamic_cast<LivingEntity *>(entity.get())) {
      living->yHeadRotO = living->yHeadRot;
    }
    entity->setOldPosAndRot();
    if (!asPassenger)
      entity->setPortalCooldown(cooldownDelay);
    entity->clearPortalProcess();
    sourceWorld.synchronizeEntityAfterMove(*entity, prevPos);
    if (auto *item = dynamic_cast<ItemEntity *>(entity.get()))
      item->afterTeleport(sourceWorld);
    return true;
  }

  // 26.1 Entity.teleportCrossDimension (Entity.java:3014-3048):
  // eject and recursively teleport passenger tree, then re-attach in targetWorld.
  const std::vector<std::shared_ptr<Entity>> oldPassengers =
      entity->getPassengers();
  std::vector<std::shared_ptr<Entity>> newPassengers;
  newPassengers.reserve(oldPassengers.size());
  entity->ejectPassengers();

  for (const std::shared_ptr<Entity> &passenger : oldPassengers) {
    if (!passenger || passenger->isRemoved())
      continue;
    PortalTransitionResult passengerTransition = transition;
    passengerTransition.position =
        transition.position + (passenger->position - entity->position);
    if (transition.absoluteYaw.has_value()) {
      passengerTransition.absoluteYaw =
          *transition.absoluteYaw + (passenger->yaw - entity->yaw);
    }
    passengerTransition.deltaMovement = rotateDeltaMovementForPortal(
        passenger->deltaMovement, transition.yawDelta, passenger->pitch);
    std::shared_ptr<Entity> restored;
    if (teleportEntityTreeThroughPortal(
            sourceWorld, passenger, targetWorld, sourceChunkManager,
            targetChunkManager, passengerTransition, /*asPassenger=*/true,
            playerTransferHandler, &restored)) {
      newPassengers.push_back(restored ? restored : passenger);
    }
  }

  if (entity->isPlayer() && playerTransferHandler) {
    if (&sourceWorld != &targetWorld)
      clearCrossDimensionCombatAndAiState(sourceWorld, *entity);
    if (!asPassenger)
      entity->setPortalCooldown(cooldownDelay);
    entity->clearPortalProcess();
    if (transition.showEndCredits) {
      // TODO(S3D-P1-18): First-time End return pending-respawn waiting for
      // ClientboundGameEventPacket(WIN_GAME) -> ServerboundClientCommandPacket(PERFORM_RESPAWN)
      // is deferred to the player respawn/dimension-transition state machine.
      auto *sp = static_cast<ServerPlayer *>(entity.get());
      sp->wonGame = true;
      sp->seenCredits = true;
    }
    if (playerTransferHandler(PlayerPortalTransferRequest{
            sourceWorld,
            targetWorld,
            sourceChunkManager,
            targetChunkManager,
            entity,
            transition,
            asPassenger,
        })) {
      for (const std::shared_ptr<Entity> &newPassenger : newPassengers) {
        if (newPassenger && !newPassenger->isRemoved()) {
          newPassenger->startRiding(*entity, /*force=*/true, /*sendEvent=*/false);
        }
      }
      return true;
    }
  }

  if (&sourceWorld != &targetWorld)
    clearCrossDimensionCombatAndAiState(sourceWorld, *entity);

  // A falling block may still land in the source world after teleport().
  // Keep its owner alive until the source tick and removal callbacks finish.
  auto oldBlock = std::dynamic_pointer_cast<FallingBlockEntity>(entity);
  if (oldBlock) {
    if (targetWorld.hasEntityUuid(oldBlock->uuid))
      return false;
    entity = entity_codec::restoreForDimensionChange(targetWorld, *oldBlock);
    if (!entity)
      return false;
    oldBlock->discard();
  } else if (!sourceWorld.detachEntityForDimensionTransfer(entity)) {
    return false;
  }

  entity->setPos(transition.position);
  entity->deltaMovement = transition.deltaMovement;
  ++entity->motionRevision;
  const float nextYaw =
      transition.absoluteYaw.value_or(entity->yaw + transition.yawDelta);
  const float nextPitch = transition.absolutePitch.value_or(entity->pitch);
  entity->yaw = std::fmod(nextYaw, 360.0f);
  entity->pitch = std::clamp(nextPitch, -90.0f, 90.0f);
  entity->setYHeadRot(entity->yaw);
  if (auto *living = dynamic_cast<LivingEntity *>(entity.get())) {
    living->yHeadRotO = living->yHeadRot;
  }
  entity->setOldPosAndRot();
  // 26.1 Entity.java:2561,2977: handlePortal sets cooldown on the root traveler,
  // while teleportCrossDimension (restoreFrom) preserves passengers' existing cooldown.
  if (!asPassenger)
    entity->setPortalCooldown(cooldownDelay);
  if (!oldBlock)
    entity->clearPortalProcess();
  if (transition.showEndCredits && entity->isPlayer()) {
    auto *sp = static_cast<ServerPlayer *>(entity.get());
    sp->wonGame = true;
    sp->seenCredits = true;
  }

  if (!targetWorld.addEntity(entity))
    return false;
  if (oldBlock) {
    if (replacement)
      *replacement = entity;
    oldBlock->forceTickAfterTeleportToDuplicate =
        sourceWorld.dimensionId() != targetWorld.dimensionId() &&
        (sourceWorld.dimensionId() == "minecraft:the_end" ||
         targetWorld.dimensionId() == "minecraft:the_end");
  }

  for (const std::shared_ptr<Entity> &newPassenger : newPassengers) {
    if (newPassenger && !newPassenger->isRemoved()) {
      newPassenger->startRiding(*entity, /*force=*/true, /*sendEvent=*/false);
    }
  }
  if (auto *item = dynamic_cast<ItemEntity *>(entity.get()))
    item->afterTeleport(targetWorld);
  return true;
}

} // namespace

void prepareEntityDimensionTransfer(World &sourceWorld, Entity &entity) {
  if (auto *raider = dynamic_cast<Raider *>(&entity)) {
    if (auto raidSp = raider->currentRaidShared()) {
      if (raider->isPatrolLeader())
        raidSp->removeLeader(raider->wave());
      raidSp->removeFromRaid(sourceWorld, *raider, true);
    }
    raider->clearCurrentRaid();
  }
  auto *living = dynamic_cast<LivingEntity *>(&entity);
  if (!living)
    return;
  living->setLastHurtByMob(nullptr);
  // Entity.restoreFrom keeps the player's UUID and remaining kill credit
  // (LivingEntity.addAdditionalSaveData/readAdditionalSaveData).
  living->clearStabbedEntities();
  auto *mob = dynamic_cast<Mob *>(living);
  if (!mob)
    return;
  mob->setTarget(nullptr);
  if (mob->isAiInitialized()) {
    mob->navigation().stop();
    mob->sensing().tick();
  }
  if (auto *e = dynamic_cast<Allay *>(mob)) {
    clearBrainCrossDimensionState(sourceWorld, *living, e->brain());
  } else if (auto *e = dynamic_cast<AbstractPiglin *>(mob)) {
    clearBrainCrossDimensionState(sourceWorld, *living, e->brain());
  } else if (auto *e = dynamic_cast<Zoglin *>(mob)) {
    clearBrainCrossDimensionState(sourceWorld, *living, e->brain());
  } else if (auto *e = dynamic_cast<Villager *>(mob)) {
    clearBrainCrossDimensionState(sourceWorld, *living, e->brain());
  } else if (auto *e = dynamic_cast<Warden *>(mob)) {
    clearBrainCrossDimensionState(sourceWorld, *living, e->brain());
  } else if (auto *e = dynamic_cast<Breeze *>(mob)) {
    clearBrainCrossDimensionState(sourceWorld, *living, e->brain());
  } else if (auto *e = dynamic_cast<Creaking *>(mob)) {
    clearBrainCrossDimensionState(sourceWorld, *living, e->brain());
  } else if (auto *e = dynamic_cast<Sniffer *>(mob)) {
    clearBrainCrossDimensionState(sourceWorld, *living, e->brain());
  } else if (auto *e = dynamic_cast<HappyGhast *>(mob)) {
    clearBrainCrossDimensionState(sourceWorld, *living, e->brain());
  }
}

bool isInPortalDimension(const World &world) noexcept {
  return world.dimensionId() == "minecraft:overworld" ||
         world.dimensionId() == "minecraft:the_nether";
}

void createEndPlatform(World &world, Pos origin, bool dropResources) {
  for (int dz = -2; dz <= 2; ++dz) {
    for (int dx = -2; dx <= 2; ++dx) {
      for (int dy = -1; dy < 3; ++dy) {
        const Pos blockPos{origin.x + dx, origin.y + dy, origin.z + dz};
        if (!world.isLoaded(blockPos))
          continue;
        const Block &targetBlock =
            (dy == -1) ? Blocks::OBSIDIAN : Blocks::AIR;
        const BlockState existing = world.getBlock(blockPos);
        if (!existing.is(targetBlock)) {
          if (dropResources && !existing.isAir()) {
            world.dropBlockLoot(blockPos, existing);
            world.setBlock(blockPos, airState(), 3);
          }
          world.setBlock(blockPos, targetBlock.defaultState(), 3);
        }
      }
    }
  }
}

std::optional<Vec3> getEndGatewayPortalPosition(
    World &world, Pos gatewayPos, WorldChunkManager *chunkManager,
    const WorldBorderBounds &border) {
  auto gw = world.getBlockEntity<EndGatewayBlockEntity>(gatewayPos);
  if (!gw)
    return std::nullopt;

  if (!gw->exitPortal.has_value() && world.dimensionId() == "minecraft:the_end") {
    std::optional<Pos> foundSurface = findOrCreateValidGatewayTeleportPos(
        world, chunkManager, gatewayPos, border);
    if (!foundSurface.has_value())
      return std::nullopt;
    Pos exitPortalPos = *foundSurface;
    exitPortalPos.y += EndGatewayBlockEntity::kGatewayHeightAboveSurface;
    if (chunkManager) {
      PortalForcer(world, chunkManager)
          .ensureAreaLoaded(exitPortalPos, 2,
                            chunkManager->chunkGenerationEnabled(), border);
    }
    spawnGatewayPortalStructure(world, exitPortalPos, gatewayPos,
                                /*exact=*/false);
    gw->setExitPosition(exitPortalPos, gw->exactTeleport);
    storageSetChanged(world, gatewayPos, BlockEntityType::EndGateway);
  }

  if (!gw->exitPortal.has_value())
    return std::nullopt;

  if (chunkManager) {
    const int radius = gw->exactTeleport ? 0 : 5;
    PortalForcer(world, chunkManager)
        .ensureAreaLoaded(*gw->exitPortal, radius,
                          chunkManager->chunkGenerationEnabled(), border);
  }
  if (!world.isLoaded(*gw->exitPortal))
    return std::nullopt;

  const Pos destPos = gw->exactTeleport
                          ? *gw->exitPortal
                          : findGatewayExitPosition(world, *gw->exitPortal);
  return Vec3{static_cast<double>(destPos.x) + 0.5,
              static_cast<double>(destPos.y),
              static_cast<double>(destPos.z) + 0.5};
}

std::optional<PortalTransitionResult> computeNetherPortalTransition(
    World &sourceWorld, const Entity &entity, Pos portalEntryPos,
    const std::function<World *(std::string_view)> &findWorld,
    const WorldBorderBounds &targetBorder,
    const std::function<WorldChunkManager *(std::string_view)>
        &findChunkManager) {
  if (!findWorld) {
    return std::nullopt;
  }

  // 26.1 NetherPortalBlock.getPortalDestination (NetherPortalBlock.java:134):
  // any non-Nether dimension (Overworld, End, or custom) enters the_nether; the_nether returns to overworld.
  const std::string targetDimensionId =
      sourceWorld.dimensionId() == "minecraft:the_nether"
          ? "minecraft:overworld"
          : "minecraft:the_nether";
  if (targetDimensionId == "minecraft:the_nether" &&
      !sourceWorld.rules.allowEnteringNetherUsingPortals) {
    return std::nullopt;
  }
  World *targetWorld = findWorld(targetDimensionId);
  if (!targetWorld) {
    return std::nullopt;
  }

  const bool toNether = targetDimensionId == "minecraft:the_nether";
  const double scale =
      teleportationScale(sourceWorld.dimension(), targetWorld->dimension());
  const Pos approximateExitPos = targetBorder.clampToBounds(
      entity.position.x * scale, entity.position.y, entity.position.z * scale);

  WorldChunkManager *targetChunkManager =
      findChunkManager ? findChunkManager(targetDimensionId) : nullptr;
  PortalForcer forcer(*targetWorld, targetChunkManager);
  std::optional<Pos> existingPortalPos =
      forcer.findClosestPortalPosition(approximateExitPos, toNether, targetBorder);

  FoundRectangle exitPortal{};
  bool createdPortal = false;
  Pos exitAnchorPos{};
  if (existingPortalPos.has_value()) {
    exitAnchorPos = *existingPortalPos;
    const BlockState exitState = targetWorld->getBlock(exitAnchorPos);
    exitPortal = getLargestRectangleAround(
        exitAnchorPos,
        portalAxisOfState(exitState) == PortalAxis::X ? BlockAxis::X : BlockAxis::Z,
        PortalShape::kMaxWidth, BlockAxis::Y, PortalShape::kMaxHeight,
        [&](Pos p) { return targetWorld->getBlock(p) == exitState; });
  } else {
    const BlockState entryState = sourceWorld.getBlock(portalEntryPos);
    const PortalAxis sourceAxis = entryState.hasProperty("axis")
                                      ? portalAxisOfState(entryState)
                                      : PortalAxis::X;
    const std::optional<FoundRectangle> created =
        forcer.createPortal(approximateExitPos, sourceAxis, targetBorder);
    if (!created.has_value()) {
      return std::nullopt;
    }
    exitPortal = *created;
    exitAnchorPos = exitPortal.minCorner;
    createdPortal = true;
  }

  const BlockState entryState = sourceWorld.getBlock(portalEntryPos);
  PortalAxis sourceAxis = PortalAxis::X;
  Vec3 relOffset{0.5, 0.0, 0.0};
  // Matches Java 26.1 Entity.getRelativePortalPosition (Entity.java:3130-3132)
  // and NetherPortalBlock.createDimensionTransition (NetherPortalBlock.java:218-227):
  // use the entity's current pose dimensions instead of static standing type dimensions.
  const EntityDimensions currentDims = entity.getDimensions(entity.pose());
  const double entityWidth = static_cast<double>(currentDims.width);
  const double entityHeight = static_cast<double>(currentDims.height);
  if (entryState.hasProperty("axis")) {
    sourceAxis = portalAxisOfState(entryState);
    const FoundRectangle sourceRect = getLargestRectangleAround(
        portalEntryPos, sourceAxis == PortalAxis::X ? BlockAxis::X : BlockAxis::Z,
        PortalShape::kMaxWidth, BlockAxis::Y, PortalShape::kMaxHeight,
        [&](Pos p) { return sourceWorld.getBlock(p) == entryState; });
    relOffset = PortalShape::getRelativePosition(
        sourceRect, sourceAxis, entity.position, entityWidth, entityHeight);
  }

  const BlockState targetAnchorState = targetWorld->getBlock(exitPortal.minCorner);
  const PortalAxis targetAxis = targetAnchorState.hasProperty("axis")
                                    ? portalAxisOfState(targetAnchorState)
                                    : PortalAxis::X;
  const float yawDelta = sourceAxis == targetAxis ? 0.0f : 90.0f;
  const Vec3 exitVelocity = rotateDeltaMovementForPortal(
      entity.deltaMovement, yawDelta, entity.pitch);
  const double offsetRight =
      entityWidth / 2.0 +
      (static_cast<double>(exitPortal.axis1Size) - entityWidth) * relOffset.x;
  const double offsetUp =
      (static_cast<double>(exitPortal.axis2Size) - entityHeight) * relOffset.y;
  const double offsetForward = 0.5 + relOffset.z;
  const bool xAligned = targetAxis == PortalAxis::X;
  const Vec3 targetPos{
      static_cast<double>(exitPortal.minCorner.x) +
          (xAligned ? offsetRight : offsetForward),
      static_cast<double>(exitPortal.minCorner.y) + offsetUp,
      static_cast<double>(exitPortal.minCorner.z) +
          (xAligned ? offsetForward : offsetRight),
  };
  const Vec3 freePos = PortalShape::findCollisionFreePosition(
      targetPos, *targetWorld, entityWidth, entityHeight);

  return PortalTransitionResult{
      targetDimensionId,
      freePos,
      exitVelocity,
      yawDelta,
      exitAnchorPos,
      createdPortal,
      std::nullopt,
      std::nullopt,
      false,
  };
}

std::optional<PortalTransitionResult> computeEndPortalTransition(
    World &sourceWorld, const Entity &entity, Pos /*portalEntryPos*/,
    const std::function<World *(std::string_view)> &findWorld,
    const WorldBorderBounds &targetBorder,
    const std::function<WorldChunkManager *(std::string_view)>
        &findChunkManager) {
  if (!findWorld)
    return std::nullopt;

  const bool fromEnd = sourceWorld.dimensionId() == "minecraft:the_end";
  if (!fromEnd) {
    World *targetWorld = findWorld("minecraft:the_end");
    if (!targetWorld)
      return std::nullopt;
    WorldChunkManager *targetChunkManager =
        findChunkManager ? findChunkManager("minecraft:the_end") : nullptr;
    constexpr Pos kEndSpawnPoint{100, 50, 0};
    constexpr Pos kPlatformOrigin{100, 49, 0};
    if (targetChunkManager) {
      PortalForcer(*targetWorld, targetChunkManager)
          .ensureAreaLoaded(kPlatformOrigin, 2,
                            targetChunkManager->chunkGenerationEnabled(),
                            targetBorder);
    }
    if (!targetWorld->isLoaded(kEndSpawnPoint))
      return std::nullopt;

    createEndPlatform(*targetWorld, kPlatformOrigin, /*dropResources=*/true);
    Vec3 spawnPos{100.5, 50.0, 0.5};
    if (entity.isPlayer())
      spawnPos.y -= 1.0;

    // 26.1 EndPortalBlock.java:89-96 + Relative.java:23 + PositionMoveRotation.java:40-63:
    // yRot = Direction.WEST.toYRot() (90°), xRot = 0° with relatives =
    // Relative.union(Relative.DELTA, Set.of(Relative.X_ROT)).
    // Relative.DELTA contains {DELTA_X, DELTA_Y, DELTA_Z, ROTATE_DELTA}, so
    // PositionMoveRotation.calculateAbsolute rotates deltaMovement by
    // diffXRot = source.xRot - clamp(source.xRot, -90, 90) and
    // diffYRot = source.yRot - 90° = -yawDelta.
    constexpr float kWestYaw = 90.0f;
    const float yawDelta = kWestYaw - entity.yaw;
    const Vec3 exitVelocity =
        rotateDeltaMovementForPortal(entity.deltaMovement, yawDelta,
                                     entity.pitch);
    return PortalTransitionResult{
        "minecraft:the_end",
        spawnPos,
        exitVelocity,
        yawDelta,
        kEndSpawnPoint,
        false,
        kWestYaw,
        std::nullopt,
        false,
    };
  }

  // Exiting minecraft:the_end -> respawn block (ServerPlayer) or Overworld spawn.
  const std::string defaultDimId = sourceWorld.worldSpawnDimension().empty()
                                       ? std::string("minecraft:overworld")
                                       : sourceWorld.worldSpawnDimension();
  if (entity.isPlayer()) {
    // TODO(S3D-P1-18): First-time End return pending-respawn waiting for
    // PERFORM_RESPAWN is deferred to the player respawn/dimension-transition
    // state machine; currently computeEndPortalTransition immediately computes
    // the Overworld respawn target with showEndCredits = !seenCredits.
    const auto &sp = static_cast<const ServerPlayer &>(entity);
    const bool showCredits = !sp.seenCredits;
    if (sp.respawnPos.has_value()) {
      std::string respawnDimId = sp.respawnDimensionId.empty()
                                     ? defaultDimId
                                     : normalizeDimensionId(sp.respawnDimensionId);
      if (World *respawnWorld = findWorld(respawnDimId)) {
        WorldChunkManager *respawnMgr =
            findChunkManager ? findChunkManager(respawnDimId) : nullptr;
        const Pos rPos = *sp.respawnPos;
        if (respawnMgr) {
          PortalForcer(*respawnWorld, respawnMgr)
              .ensureAreaLoaded(rPos, 2, respawnMgr->chunkGenerationEnabled(),
                                targetBorder);
        }
        if (respawnWorld->isLoaded(rPos)) {
          const BlockState rState = respawnWorld->getBlock(rPos);
          std::optional<Vec3> standUp;
          if (rState.is(Blocks::RESPAWN_ANCHOR)) {
            const int charges =
                static_cast<int>(propertyValue(rState, PropertyKind::Charges, 0));
            const bool anchorWorks =
                respawnWorld->dimensionId() == "minecraft:the_nether" ||
                (respawnWorld->dimension().waterEvaporates &&
                 !respawnWorld->dimension().bedWorks);
            if (charges > 0 && anchorWorks) {
              standUp = findRespawnAnchorStandUpPosition(
                  sp.type(), *respawnWorld, rPos);
            }
          } else if (rState.block().isBed() &&
                     respawnWorld->dimension().bedWorks) {
            const Direction facing =
                directionFromString(rState.getView("facing", "north"));
            standUp = findBedStandUpPosition(sp.type(), *respawnWorld, rPos,
                                             facing, sp.respawnYaw);
          }
          if (standUp.has_value()) {
            const float lookYaw = calculateLookAtYaw(*standUp, rPos);
            return PortalTransitionResult{
                respawnWorld->dimensionId(),
                *standUp,
                Vec3{},
                lookYaw - entity.yaw,
                rPos,
                false,
                lookYaw,
                0.0f,
                showCredits,
            };
          }
        }
      }
    }

    World *targetWorld = findWorld(defaultDimId);
    if (!targetWorld)
      return std::nullopt;
    WorldChunkManager *targetMgr =
        findChunkManager ? findChunkManager(defaultDimId) : nullptr;
    const Pos spawnBlock = targetWorld->worldSpawn;
    if (targetMgr) {
      PortalForcer(*targetWorld, targetMgr)
          .ensureAreaLoaded(spawnBlock, 1, targetMgr->chunkGenerationEnabled(),
                            targetBorder);
    }
    if (!targetWorld->isLoaded(spawnBlock))
      return std::nullopt;
    const Vec3 spawnPos = adjustWorldSpawnPos(*targetWorld, spawnBlock, true);
    return PortalTransitionResult{
        targetWorld->dimensionId(),
        spawnPos,
        Vec3{},
        -entity.yaw,
        spawnBlock,
        false,
        0.0f,
        0.0f,
        showCredits,
    };
  }

  World *targetWorld = findWorld(defaultDimId);
  if (!targetWorld)
    return std::nullopt;
  WorldChunkManager *targetMgr =
      findChunkManager ? findChunkManager(defaultDimId) : nullptr;
  const Pos spawnBlock = targetWorld->worldSpawn;
  if (targetMgr) {
    PortalForcer(*targetWorld, targetMgr)
        .ensureAreaLoaded(spawnBlock, 1, targetMgr->chunkGenerationEnabled(),
                          targetBorder);
  }
  if (!targetWorld->isLoaded(spawnBlock))
    return std::nullopt;
  const Vec3 spawnPos = adjustWorldSpawnPos(*targetWorld, spawnBlock, false);
  // 26.1 EndPortalBlock.java:98-106: non-player exiting End uses
  // Relative.union(Relative.DELTA, Relative.ROTATION) with respawnData yaw/pitch (0, 0).
  const Vec3 exitVelocity =
      rotateDeltaMovementForPortal(entity.deltaMovement, 0.0f, entity.pitch);
  return PortalTransitionResult{
      targetWorld->dimensionId(),
      spawnPos,
      exitVelocity,
      0.0f,
      spawnBlock,
      false,
      std::nullopt,
      std::nullopt,
      false,
  };
}

std::optional<PortalTransitionResult> computeEndGatewayTransition(
    World &sourceWorld, const Entity &entity, Pos portalEntryPos,
    const WorldBorderBounds &targetBorder,
    const std::function<WorldChunkManager *(std::string_view)>
        &findChunkManager) {
  WorldChunkManager *sourceChunkManager =
      findChunkManager ? findChunkManager(sourceWorld.dimensionId()) : nullptr;
  const std::optional<Vec3> teleportPos = getEndGatewayPortalPosition(
      sourceWorld, portalEntryPos, sourceChunkManager, targetBorder);
  if (!teleportPos.has_value())
    return std::nullopt;

  const Pos exitAnchor{static_cast<int>(std::floor(teleportPos->x)),
                       static_cast<int>(std::floor(teleportPos->y)),
                       static_cast<int>(std::floor(teleportPos->z))};
  const bool isEnderPearl = entity.typeName() == "minecraft:ender_pearl";
  if (isEnderPearl) {
    return PortalTransitionResult{
        sourceWorld.dimensionId(),
        *teleportPos,
        Vec3{},
        -entity.yaw,
        exitAnchor,
        false,
        0.0f,
        0.0f,
        false,
    };
  }
  return PortalTransitionResult{
      sourceWorld.dimensionId(),
      *teleportPos,
      entity.deltaMovement,
      0.0f,
      exitAnchor,
      false,
      std::nullopt,
      std::nullopt,
      false,
  };
}

std::optional<PortalTransitionResult> computePortalTransition(
    World &sourceWorld, const Entity &entity, Pos portalEntryPos,
    PortalKind kind,
    const std::function<World *(std::string_view)> &findWorld,
    const WorldBorderBounds &targetBorder,
    const std::function<WorldChunkManager *(std::string_view)>
        &findChunkManager) {
  switch (kind) {
  case PortalKind::NetherPortal:
    return computeNetherPortalTransition(sourceWorld, entity, portalEntryPos,
                                         findWorld, targetBorder,
                                         findChunkManager);
  case PortalKind::EndPortal:
    return computeEndPortalTransition(sourceWorld, entity, portalEntryPos,
                                      findWorld, targetBorder,
                                      findChunkManager);
  case PortalKind::EndGateway:
    return computeEndGatewayTransition(sourceWorld, entity, portalEntryPos,
                                        targetBorder, findChunkManager);
  }
  return std::nullopt;
}

bool teleportEntityThroughPortal(
    World &sourceWorld, const std::shared_ptr<Entity> &entity,
    Pos portalEntryPos,
    const std::function<World *(std::string_view)> &findWorld,
    const std::function<WorldChunkManager *(std::string_view)> &findChunkManager,
    const WorldBorderBounds &targetBorder,
    const PlayerPortalTransferHandler &playerTransferHandler,
    PortalKind kind) {
  if (!entity || entity->isRemoved() ||
      !isEntityRegisteredInWorld(sourceWorld, entity)) {
    return false;
  }
  const std::optional<PortalTransitionResult> transition =
      computePortalTransition(sourceWorld, *entity, portalEntryPos, kind,
                              findWorld, targetBorder, findChunkManager);
  if (!transition.has_value())
    return false;
  if (transition->targetDimensionId == "minecraft:the_nether" &&
      !sourceWorld.rules.allowEnteringNetherUsingPortals) {
    return false;
  }
  World *targetWorld = findWorld ? findWorld(transition->targetDimensionId)
                                 : (&sourceWorld);
  if (!targetWorld && transition->targetDimensionId == sourceWorld.dimensionId())
    targetWorld = &sourceWorld;
  if (!targetWorld)
    return false;

  WorldChunkManager *sourceChunkManager =
      findChunkManager ? findChunkManager(sourceWorld.dimensionId()) : nullptr;
  WorldChunkManager *targetChunkManager =
      findChunkManager ? findChunkManager(transition->targetDimensionId) : nullptr;
  if (!teleportEntityTreeThroughPortal(
          sourceWorld, entity, *targetWorld, sourceChunkManager,
          targetChunkManager, *transition, /*asPassenger=*/false,
          playerTransferHandler)) {
    return false;
  }

  if (targetChunkManager) {
    const Pos ticketBlockPos =
        transition->createdPortal
            ? Pos{static_cast<int>(std::floor(transition->position.x)),
                  static_cast<int>(std::floor(transition->position.y)),
                  static_cast<int>(std::floor(transition->position.z))}
            : transition->exitPortalPos;
    const ChunkTicketPos ticketPos{ticketBlockPos.x >> 4,
                                   ticketBlockPos.z >> 4};
    targetChunkManager->addPortalTicket(ticketPos, PortalForcer::kTicketRadius);
  }
  return true;
}

std::size_t processPendingPortalTransfers(
    ServerWorldSet &worlds, const WorldBorderBounds &targetBorder,
    const PlayerPortalTransferHandler &playerTransferHandler) {
  std::size_t transferred = 0;
  auto findWorld = [&worlds](std::string_view id) -> World * {
    auto *level = worlds.find(id);
    return level && level->world ? level->world.get() : nullptr;
  };
  auto findChunkManager = [&worlds](std::string_view id) -> WorldChunkManager * {
    auto *level = worlds.find(id);
    return level ? level->chunkManager.get() : nullptr;
  };
  for (const auto &level : worlds.levels()) {
    if (!level || !level->world)
      continue;
    auto pending = level->world->takePendingPortalTransfers();
    for (const auto &req : pending) {
      if (teleportEntityThroughPortal(*level->world, req.entity,
                                      req.portalEntryPos, findWorld,
                                      findChunkManager, targetBorder,
                                      playerTransferHandler, req.kind)) {
        ++transferred;
      }
    }
  }
  return transferred;
}

} // namespace tuff
