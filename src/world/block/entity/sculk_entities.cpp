#include "tuff/world/entity/entity_section_manager.hpp"
#ifdef TUFF_CARPET
#include "mods/carpet/extra_rules.hpp"
#endif
#include "tuff/world/entity/mob/warden.hpp"
#include "tuff/world/block/entity/sculk_entities.hpp"
#include "world/block/entity/sculk_entities_detail.hpp"

#include "tuff/core/shapes.hpp"
#include "tuff/world/block/property.hpp"
#include "tuff/world/entity/entity_base.hpp"
#include "tuff/world/entity/item/item_entity.hpp"
#include "tuff/world/entity/living_entity.hpp"
#include "tuff/world/entity/mob_effects.hpp"
#include "tuff/world/entity/player.hpp"
#include "tuff/world/entity/projectiles.hpp"
#include "tuff/world/fluid/fluid.hpp"
#include "tuff/world/level/world.hpp"
#include "tuff/world/level/world_border.hpp"
#include "tuff/world/level/world_observers.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <limits>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace tuff {
namespace detail {
World *currentVibrationTickWorld() noexcept;
} // namespace detail

namespace {

constexpr std::array<Direction, 6> kAllDirections{
    Direction::Down, Direction::Up, Direction::North,
    Direction::South, Direction::West, Direction::East};

// Matches SculkSpreader.ChargeCursor.NON_CORNER_NEIGHBOURS
// (SculkSpreader.java:189-195, BlockPos.betweenClosed at BlockPos.java:406-428):
// X varies fastest, then Y, then Z, filtering out (0,0,0) and corners.
constexpr std::array<Pos, 18> kNonCornerNeighbourOffsets = [] {
  std::array<Pos, 18> out{};
  std::size_t idx = 0;
  for (int z = -1; z <= 1; ++z) {
    for (int y = -1; y <= 1; ++y) {
      for (int x = -1; x <= 1; ++x) {
        if ((x == 0 || y == 0 || z == 0) && !(x == 0 && y == 0 && z == 0))
          out[idx++] = Pos{x, y, z};
      }
    }
  }
  return out;
}();

std::string_view facePropertyName(Direction d) noexcept {
  switch (d) {
  case Direction::Down:
    return "down";
  case Direction::Up:
    return "up";
  case Direction::North:
    return "north";
  case Direction::South:
    return "south";
  case Direction::West:
    return "west";
  case Direction::East:
    return "east";
  }
  return "down";
}

std::optional<Direction> directionByLowerName(std::string_view name) noexcept {
  for (Direction d : kAllDirections) {
    if (facePropertyName(d) == name)
      return d;
  }
  return std::nullopt;
}

std::string_view digitView(int value) noexcept {
  static constexpr std::array<std::string_view, 16> kDigits{
      "0", "1", "2",  "3",  "4",  "5",  "6",  "7",
      "8", "9", "10", "11", "12", "13", "14", "15"};
  if (value < 0)
    return "0";
  if (value >= static_cast<int>(kDigits.size()))
    return "15";
  return kDigits[static_cast<std::size_t>(value)];
}

int distChessboard(Pos a, Pos b) noexcept {
  return std::max({std::abs(a.x - b.x), std::abs(a.y - b.y),
                   std::abs(a.z - b.z)});
}

int distManhattan(Pos a, Pos b) noexcept {
  return std::abs(a.x - b.x) + std::abs(a.y - b.y) + std::abs(a.z - b.z);
}

std::uint64_t sculkEffectHash(Pos pos, std::int64_t gameTime, int salt) noexcept {
  std::uint64_t x = static_cast<std::uint64_t>(static_cast<std::uint32_t>(pos.x)) |
                    (static_cast<std::uint64_t>(static_cast<std::uint32_t>(pos.y)) << 21) |
                    (static_cast<std::uint64_t>(static_cast<std::uint32_t>(pos.z)) << 42);
  x ^= static_cast<std::uint64_t>(gameTime) * 0x9E3779B97F4A7C15ULL;
  x ^= static_cast<std::uint64_t>(salt) * 0xBF58476D1CE4E5B9ULL;
  x = (x ^ (x >> 30)) * 0xBF58476D1CE4E5B9ULL;
  x = (x ^ (x >> 27)) * 0x94D049BB133111EBULL;
  return x ^ (x >> 31);
}

float sculkSoundUnit(Pos pos, std::int64_t gameTime, int salt) noexcept {
  const std::uint64_t h = sculkEffectHash(pos, gameTime, salt);
  return static_cast<float>((h >> 40) & 0xFFFFFFu) / static_cast<float>(1u << 24);
}

bool posCloserThan(Pos a, Pos b, int radius) noexcept {
  const double dx = static_cast<double>(a.x) - static_cast<double>(b.x);
  const double dy = static_cast<double>(a.y) - static_cast<double>(b.y);
  const double dz = static_cast<double>(a.z) - static_cast<double>(b.z);
  const double r = static_cast<double>(radius);
  return (dx * dx + dy * dy + dz * dz) < (r * r);
}

bool isBlockTickingAt(const World &world, Pos pos) {
  if (!world.isLoaded(pos))
    return false;
  if (const auto &ready = world.observers().blockTickPositionReady)
    return ready(pos);
  return true;
}

// ---------------------------------------------------------------------------
// SculkVein / Multiface spreader helpers
// ---------------------------------------------------------------------------

std::uint8_t sculkVeinFaceMask(const BlockState &state) noexcept {
  if (!state.is(Blocks::SCULK_VEIN))
    return 0;
  std::uint8_t mask = 0;
  for (Direction d : kAllDirections) {
    if (sculkVeinHasFace(state, d))
      mask |= static_cast<std::uint8_t>(1u << static_cast<int>(d));
  }
  return mask;
}

bool sculkVeinHasAnyFace(const BlockState &state) noexcept {
  return sculkVeinFaceMask(state) != 0;
}

struct FaceRect {
  double a = 0.0;
  double b = 0.0;
  double c = 0.0;
  double d = 0.0;
};

bool isShapeFaceFull(const VoxelShape &shape, Direction dir) {
  if (shape.empty())
    return false;
  if (shape.size() == 1) {
    const auto &b = shape.front();
    switch (dir) {
    case Direction::Down:
      return b.y0 <= 0.0 && b.y1 > 0.0 && b.x0 <= 0.0 && b.z0 <= 0.0 &&
             b.x1 >= 16.0 && b.z1 >= 16.0;
    case Direction::Up:
      return b.y0 < 16.0 && b.y1 >= 16.0 && b.x0 <= 0.0 && b.z0 <= 0.0 &&
             b.x1 >= 16.0 && b.z1 >= 16.0;
    case Direction::North:
      return b.z0 <= 0.0 && b.z1 > 0.0 && b.x0 <= 0.0 && b.y0 <= 0.0 &&
             b.x1 >= 16.0 && b.y1 >= 16.0;
    case Direction::South:
      return b.z0 < 16.0 && b.z1 >= 16.0 && b.x0 <= 0.0 && b.y0 <= 0.0 &&
             b.x1 >= 16.0 && b.y1 >= 16.0;
    case Direction::West:
      return b.x0 <= 0.0 && b.x1 > 0.0 && b.z0 <= 0.0 && b.y0 <= 0.0 &&
             b.z1 >= 16.0 && b.y1 >= 16.0;
    case Direction::East:
      return b.x0 < 16.0 && b.x1 >= 16.0 && b.z0 <= 0.0 && b.y0 <= 0.0 &&
             b.z1 >= 16.0 && b.y1 >= 16.0;
    }
    return false;
  }

  std::vector<FaceRect> rects;
  rects.reserve(shape.size());
  for (const auto &b : shape) {
    switch (dir) {
    case Direction::Down:
      if (b.y0 <= 0.0 && b.y1 > 0.0)
        rects.push_back({b.x0, b.z0, b.x1, b.z1});
      break;
    case Direction::Up:
      if (b.y0 < 16.0 && b.y1 >= 16.0)
        rects.push_back({b.x0, b.z0, b.x1, b.z1});
      break;
    case Direction::North:
      if (b.z0 <= 0.0 && b.z1 > 0.0)
        rects.push_back({b.x0, b.y0, b.x1, b.y1});
      break;
    case Direction::South:
      if (b.z0 < 16.0 && b.z1 >= 16.0)
        rects.push_back({b.x0, b.y0, b.x1, b.y1});
      break;
    case Direction::West:
      if (b.x0 <= 0.0 && b.x1 > 0.0)
        rects.push_back({b.z0, b.y0, b.z1, b.y1});
      break;
    case Direction::East:
      if (b.x0 < 16.0 && b.x1 >= 16.0)
        rects.push_back({b.z0, b.y0, b.z1, b.y1});
      break;
    }
  }
  if (rects.empty())
    return false;
  std::vector<double> xs{0.0, 16.0};
  std::vector<double> ys{0.0, 16.0};
  for (const auto &r : rects) {
    xs.push_back(std::clamp(r.a, 0.0, 16.0));
    xs.push_back(std::clamp(r.c, 0.0, 16.0));
    ys.push_back(std::clamp(r.b, 0.0, 16.0));
    ys.push_back(std::clamp(r.d, 0.0, 16.0));
  }
  std::sort(xs.begin(), xs.end());
  std::sort(ys.begin(), ys.end());
  for (std::size_t i = 1; i < xs.size(); ++i) {
    for (std::size_t j = 1; j < ys.size(); ++j) {
      if (xs[i] == xs[i - 1] || ys[j] == ys[j - 1])
        continue;
      const double x = (xs[i] + xs[i - 1]) * 0.5;
      const double y = (ys[j] + ys[j - 1]) * 0.5;
      bool covered = false;
      for (const auto &r : rects) {
        if (x >= r.a && x <= r.c && y >= r.b && y <= r.d) {
          covered = true;
          break;
        }
      }
      if (!covered)
        return false;
    }
  }
  return true;
}

void subtractShapeBox(std::vector<ShapeBox> &boxes, const ShapeBox &cut) {
  constexpr double kEps = 1.0e-7;
  std::vector<ShapeBox> next;
  next.reserve(boxes.size());
  for (ShapeBox a : boxes) {
    if (a.x1 <= cut.x0 + kEps || a.x0 >= cut.x1 - kEps ||
        a.y1 <= cut.y0 + kEps || a.y0 >= cut.y1 - kEps ||
        a.z1 <= cut.z0 + kEps || a.z0 >= cut.z1 - kEps) {
      next.push_back(a);
      continue;
    }
    if (a.x0 < cut.x0 - kEps) {
      next.push_back({a.x0, a.y0, a.z0, cut.x0, a.y1, a.z1});
      a.x0 = cut.x0;
    }
    if (a.x1 > cut.x1 + kEps) {
      next.push_back({cut.x1, a.y0, a.z0, a.x1, a.y1, a.z1});
      a.x1 = cut.x1;
    }
    if (a.y0 < cut.y0 - kEps) {
      next.push_back({a.x0, a.y0, a.z0, a.x1, cut.y0, a.z1});
      a.y0 = cut.y0;
    }
    if (a.y1 > cut.y1 + kEps) {
      next.push_back({a.x0, cut.y1, a.z0, a.x1, a.y1, a.z1});
      a.y1 = cut.y1;
    }
    if (a.z0 < cut.z0 - kEps) {
      next.push_back({a.x0, a.y0, a.z0, a.x1, a.y1, cut.z0});
      a.z0 = cut.z0;
    }
    if (a.z1 > cut.z1 + kEps) {
      next.push_back({a.x0, a.y0, cut.z1, a.x1, a.y1, a.z1});
    }
  }
  boxes = std::move(next);
}

// Matches Block.pushEntitiesUp (Block.java:153-165):
// computes offsetShape = (newShape \ oldShape) moved to pos, then displaces
// colliding non-spectator entities upward by 1.0 + collideY(bb.move(0,1,0), -1.0).
void pushEntitiesUp(const BlockState &oldState, const BlockState &newState,
                    World &world, Pos pos) {
  const VoxelShape oldShape = collisionShape(world, pos, oldState);
  const VoxelShape newShape = collisionShape(world, pos, newState);
  if (newShape.empty())
    return;

  std::vector<ShapeBox> diff(newShape.begin(), newShape.end());
  for (const ShapeBox &cut : oldShape)
    subtractShapeBox(diff, cut);
  if (diff.empty())
    return;

  std::vector<Aabb> offsetBoxes;
  offsetBoxes.reserve(diff.size());
  Aabb bounds{};
  bool first = true;
  for (const ShapeBox &b : diff) {
    const Aabb wb{static_cast<double>(pos.x) + b.x0 / 16.0,
                  static_cast<double>(pos.y) + b.y0 / 16.0,
                  static_cast<double>(pos.z) + b.z0 / 16.0,
                  static_cast<double>(pos.x) + b.x1 / 16.0,
                  static_cast<double>(pos.y) + b.y1 / 16.0,
                  static_cast<double>(pos.z) + b.z1 / 16.0};
    offsetBoxes.push_back(wb);
    if (first) {
      bounds = wb;
      first = false;
    } else {
      bounds.minX = std::min(bounds.minX, wb.minX);
      bounds.minY = std::min(bounds.minY, wb.minY);
      bounds.minZ = std::min(bounds.minZ, wb.minZ);
      bounds.maxX = std::max(bounds.maxX, wb.maxX);
      bounds.maxY = std::max(bounds.maxY, wb.maxY);
      bounds.maxZ = std::max(bounds.maxZ, wb.maxZ);
    }
  }

  constexpr double kEps = 1.0e-7;
  for (Entity *entity : world.entitiesIn(bounds)) {
    if (!entity || entity->isRemoved() || entity->isSpectator())
      continue;
    const Aabb entityBox = entity->boundingBox();
    if (!entityBox.intersects(bounds))
      continue;
    const Aabb moving = entityBox.move(0.0, 1.0, 0.0);
    double offset = -1.0;
    for (const Aabb &box : offsetBoxes) {
      if (moving.maxX - kEps > box.minX && moving.minX + kEps < box.maxX &&
          moving.maxZ - kEps > box.minZ && moving.minZ + kEps < box.maxZ &&
          box.maxY <= moving.minY + kEps) {
        const double newDist = box.maxY - moving.minY;
        if (newDist <= kEps)
          offset = std::max(offset, newDist);
      }
    }
    const double dy = 1.0 + offset;
    if (dy != 0.0) {
      const Vec3 prev = entity->position;
      entity->setPos(prev.x, prev.y + dy, prev.z);
      world.synchronizeEntityAfterMove(*entity, prev);
    }
  }
}

bool canAttachVeinTo(World &world, Direction dirToNeighbour, Pos neighbourPos,
                     const BlockState &neighbourState) {
  // Matches MultifaceBlock.canAttachTo (MultifaceBlock.java:259-264):
  // Block.isFaceFull(getBlockSupportShape) || Block.isFaceFull(getCollisionShape).
  const Direction face = opposite(dirToNeighbour);
  if (faceSturdy(world, neighbourPos, neighbourState, face, SupportType::Full))
    return true;
  return isShapeFaceFull(collisionShape(world, neighbourPos, neighbourState),
                         face);
}

enum class SpreadType : std::uint8_t {
  SamePosition = 0,
  SamePlane = 1,
  WrapAround = 2,
};

struct SpreadPos {
  Pos pos{};
  Direction face = Direction::Down;
};

SpreadPos computeSpreadPos(SpreadType type, Pos pos, Direction spreadDir,
                           Direction fromFace) noexcept {
  switch (type) {
  case SpreadType::SamePosition:
    return SpreadPos{pos, spreadDir};
  case SpreadType::SamePlane:
    return SpreadPos{pos.relative(spreadDir), fromFace};
  case SpreadType::WrapAround:
    return SpreadPos{pos.relative(spreadDir).relative(fromFace),
                     opposite(spreadDir)};
  }
  return SpreadPos{pos, spreadDir};
}

bool directionParallel(Direction a, Direction b) noexcept {
  return a == b || a == opposite(b);
}

bool sculkVeinStateCanBeReplaced(World &world, Pos sourcePos, Pos placementPos,
                                 Direction placementDir,
                                 const BlockState &existingState) {
  const Pos againstPos = placementPos.relative(placementDir);
  const BlockState againstState = world.getBlock(againstPos);
  if (againstState.is(Blocks::SCULK) ||
      againstState.is(Blocks::SCULK_CATALYST) ||
      againstState.is(Blocks::MOVING_PISTON)) {
    return false;
  }

  if (distManhattan(sourcePos, placementPos) == 2) {
    const Pos neighbourPos = sourcePos.relative(opposite(placementDir));
    if (faceSturdy(world, neighbourPos, world.getBlock(neighbourPos),
                   placementDir, SupportType::Full)) {
      return false;
    }
  }

  const FluidState fluid = fluidStateOf(existingState);
  if (!fluid.isEmpty() && !fluid.is(Fluids::water()))
    return false;

  if (world.hasBlockTag(existingState, "minecraft:fire").value_or(false))
    return false;

  if (existingState.is(Blocks::SCULK_VEIN))
    return true;

  return existingState.isAir() ||
         (existingState.is(Blocks::WATER) &&
          fluid.isSourceOfType(Fluids::water())) ||
         existingState.block().metadata().replaceable;
}

bool sculkVeinCanSpreadInto(World &world, Pos sourcePos,
                            const SpreadPos &spreadPos) {
  const BlockState existing = world.getBlock(spreadPos.pos);
  if (!sculkVeinStateCanBeReplaced(world, sourcePos, spreadPos.pos,
                                   spreadPos.face, existing)) {
    return false;
  }
  if (existing.is(Blocks::SCULK_VEIN) &&
      sculkVeinHasFace(existing, spreadPos.face)) {
    return false;
  }
  const Pos againstPos = spreadPos.pos.relative(spreadPos.face);
  return canAttachVeinTo(world, spreadPos.face, againstPos,
                         world.getBlock(againstPos));
}

bool sculkVeinPlaceAt(World &world, const SpreadPos &spreadPos) {
  const BlockState oldState = world.getBlock(spreadPos.pos);
  if (oldState.is(Blocks::SCULK_VEIN) &&
      sculkVeinHasFace(oldState, spreadPos.face)) {
    return false;
  }
  const Pos againstPos = spreadPos.pos.relative(spreadPos.face);
  if (!canAttachVeinTo(world, spreadPos.face, againstPos,
                       world.getBlock(againstPos))) {
    return false;
  }

  BlockState nextState = Blocks::SCULK_VEIN.defaultState();
  if (oldState.is(Blocks::SCULK_VEIN)) {
    nextState = oldState;
  } else {
    const FluidState fluid = fluidStateOf(oldState);
    if (fluid.isSourceOfType(Fluids::water()))
      nextState = nextState.with("waterlogged", "true");
  }
  nextState = nextState.with(facePropertyName(spreadPos.face), "true");
  return world.setBlock(spreadPos.pos, nextState, 2);
}

int spreadSculkVeinAll(World &world, Pos pos, const BlockState &state,
                       bool samePositionOnly) {
  static constexpr std::array<SpreadType, 3> kDefaultOrder{
      SpreadType::SamePosition, SpreadType::SamePlane,
      SpreadType::WrapAround};
  static constexpr std::array<SpreadType, 1> kSamePosOrder{
      SpreadType::SamePosition};

  const bool otherSource = !state.is(Blocks::SCULK_VEIN);
  int count = 0;

  for (Direction startFace : kAllDirections) {
    if (!otherSource && !sculkVeinHasFace(state, startFace))
      continue;
    for (Direction spreadDir : kAllDirections) {
      if (directionParallel(spreadDir, startFace))
        continue;
      if (!otherSource &&
          !(sculkVeinHasFace(state, startFace) &&
            !sculkVeinHasFace(state, spreadDir))) {
        continue;
      }

      const std::size_t orderCount =
          samePositionOnly ? kSamePosOrder.size() : kDefaultOrder.size();
      const SpreadType *order =
          samePositionOnly ? kSamePosOrder.data() : kDefaultOrder.data();
      for (std::size_t idx = 0; idx < orderCount; ++idx) {
        const SpreadPos candidate =
            computeSpreadPos(order[idx], pos, spreadDir, startFace);
        if (sculkVeinCanSpreadInto(world, pos, candidate)) {
          if (sculkVeinPlaceAt(world, candidate))
            ++count;
          break;
        }
      }
    }
  }
  return count;
}

bool sculkVeinRegrow(World &world, Pos pos, const BlockState &existing,
                     std::uint8_t facingsMask) {
  bool anyFace = false;
  BlockState nextState = Blocks::SCULK_VEIN.defaultState();
  for (Direction face : kAllDirections) {
    if ((facingsMask & static_cast<std::uint8_t>(1u << static_cast<int>(face))) !=
            0 &&
        sculkVeinCanAttachTo(world, pos, face)) {
      nextState = nextState.with(facePropertyName(face), "true");
      anyFace = true;
    }
  }
  if (!anyFace)
    return false;

  if (!fluidStateOf(existing).isEmpty())
    nextState = nextState.with("waterlogged", "true");
  world.setBlock(pos, nextState, 3);
  return true;
}

void sculkVeinOnDischarged(World &world, Pos pos, BlockState state) {
  if (!state.is(Blocks::SCULK_VEIN))
    return;
  for (Direction dir : kAllDirections) {
    if (sculkVeinHasFace(state, dir) &&
        world.getBlock(pos.relative(dir)).is(Blocks::SCULK)) {
      state = state.with(facePropertyName(dir), "false");
    }
  }
  if (!sculkVeinHasAnyFace(state)) {
    const FluidState fluid = fluidStateOf(state);
    state = (fluid.isEmpty() ? Blocks::AIR : Blocks::WATER).defaultState();
  }
  world.setBlock(pos, state, 3);
}

bool sculkVeinHasSubstrateAccess(const World &world, const BlockState &state,
                                 Pos pos, std::string_view replaceableTag) {
  if (!state.is(Blocks::SCULK_VEIN))
    return false;
  for (Direction dir : kAllDirections) {
    if (sculkVeinHasFace(state, dir) &&
        world.hasBlockTag(world.getBlock(pos.relative(dir)), replaceableTag)
            .value_or(false)) {
      return true;
    }
  }
  return false;
}

bool sculkVeinAttemptPlaceSculk(World &world, Pos pos, Random &random,
                                 const SculkSpreader &spreader) {
  const BlockState state = world.getBlock(pos);
  std::array<Direction, 6> dirs = kAllDirections;
  for (std::size_t i = dirs.size(); i > 1; --i) {
    const int pick = random.nextInt(static_cast<int>(i));
    std::swap(dirs[i - 1], dirs[static_cast<std::size_t>(pick)]);
  }

  for (Direction support : dirs) {
    if (!sculkVeinHasFace(state, support))
      continue;
    const Pos supportPos = pos.relative(support);
    const BlockState supportState = world.getBlock(supportPos);
    if (!world.hasBlockTag(supportState, spreader.replaceableBlocksTag)
             .value_or(false)) {
      continue;
    }

    const BlockState defaultSculk = Blocks::SCULK.defaultState();
    world.setBlock(supportPos, defaultSculk, 3);
    pushEntitiesUp(supportState, defaultSculk, world, supportPos);
    world.playSound("minecraft:block.sculk.spread", SoundSource::Blocks,
                    supportPos, 1.0f, 1.0f);
    spreadSculkVeinAll(world, supportPos, defaultSculk, false);

    const Direction skip = opposite(support);
    for (Direction dir : kAllDirections) {
      if (dir == skip)
        continue;
      const Pos veinPos = supportPos.relative(dir);
      const BlockState possibleVein = world.getBlock(veinPos);
      if (possibleVein.is(Blocks::SCULK_VEIN))
        sculkVeinOnDischarged(world, veinPos, possibleVein);
    }
    return true;
  }
  return false;
}

// ---------------------------------------------------------------------------
// SculkBlock charge consumption & growth
// ---------------------------------------------------------------------------

bool canPlaceSculkGrowth(const World &world, Pos pos) {
  const Pos above = pos.relative(Direction::Up);
  const BlockState aboveState = world.getBlock(above);
  const FluidState aboveFluid = fluidStateOf(aboveState);
  if (!aboveState.isAir() &&
      !(aboveState.is(Blocks::WATER) && aboveFluid.is(Fluids::water()))) {
    return false;
  }

  int growthCount = 0;
  for (int dx = -4; dx <= 4; ++dx) {
    for (int dy = 0; dy <= 2; ++dy) {
      for (int dz = -4; dz <= 4; ++dz) {
        const BlockState s = world.getBlock(Pos{pos.x + dx, pos.y + dy, pos.z + dz});
        if (s.is(Blocks::SCULK_SENSOR) || s.is(Blocks::SCULK_SHRIEKER)) {
          ++growthCount;
          if (growthCount > 2)
            return false;
        }
      }
    }
  }
  return true;
}

int sculkDecayPenalty(const SculkSpreader &spreader, Pos pos, Pos originPos,
                      int charge) {
  const int noGrowthRadius = spreader.noGrowthRadius;
  const double dx = static_cast<double>(pos.x) - static_cast<double>(originPos.x);
  const double dy = static_cast<double>(pos.y) - static_cast<double>(originPos.y);
  const double dz = static_cast<double>(pos.z) - static_cast<double>(originPos.z);
  const float outerDist =
      static_cast<float>(std::sqrt(dx * dx + dy * dy + dz * dz)) -
      static_cast<float>(noGrowthRadius);
  const float outerDistSq = outerDist * outerDist;
  const float maxReach = static_cast<float>(24 - noGrowthRadius);
  const float maxReachSq = maxReach * maxReach;
  const float factor =
      maxReachSq > 0.0f ? std::min(1.0f, outerDistSq / maxReachSq) : 1.0f;
  return std::max(1, static_cast<int>(charge * factor * 0.5f));
}

int sculkBlockAttemptUseCharge(SculkChargeCursor &cursor, World &world,
                               Pos originPos, Random &random,
                               const SculkSpreader &spreader) {
  const int charge = cursor.charge;
  if (charge != 0 && random.nextInt(spreader.chargeDecayRate) == 0) {
    const Pos chargePos = cursor.pos;
    const bool closeToCatalyst =
        posCloserThan(chargePos, originPos, spreader.noGrowthRadius);
    if (!closeToCatalyst && canPlaceSculkGrowth(world, chargePos)) {
      const int xpCost = spreader.growthSpawnCost;
      if (random.nextInt(xpCost) < charge) {
        const Pos growthPos = chargePos.relative(Direction::Up);
        const BlockState existing = world.getBlock(growthPos);
        BlockState growthState =
            (random.nextInt(SculkSpreader::kShriekerPlacementRate) == 0)
                ? Blocks::SCULK_SHRIEKER.defaultState().with(
                      "can_summon", spreader.isWorldGeneration ? "true" : "false")
                : Blocks::SCULK_SENSOR.defaultState();
        if (growthState.hasProperty("waterlogged") &&
            !fluidStateOf(existing).isEmpty()) {
          growthState = growthState.with("waterlogged", "true");
        }
        world.setBlock(growthPos, growthState, 3);
        world.playSound(growthState.is(Blocks::SCULK_SHRIEKER)
                            ? "minecraft:block.sculk_shrieker.place"
                            : "minecraft:block.sculk_sensor.place",
                        SoundSource::Blocks, chargePos, 1.0f, 1.0f);
      }
      return std::max(0, charge - xpCost);
    }
    if (random.nextInt(spreader.additionalDecayRate) != 0)
      return charge;
    return charge - (closeToCatalyst
                         ? 1
                         : sculkDecayPenalty(spreader, chargePos, originPos,
                                             charge));
  }
  return charge;
}

bool isMovementUnobstructed(World &world, Pos from, Pos to) {
  if (distManhattan(from, to) == 1)
    return true;
  const int dx = to.x - from.x;
  const int dy = to.y - from.y;
  const int dz = to.z - from.z;
  const Direction dirX = dx < 0 ? Direction::West : Direction::East;
  const Direction dirY = dy < 0 ? Direction::Down : Direction::Up;
  const Direction dirZ = dz < 0 ? Direction::North : Direction::South;
  const auto clear = [&](Direction dir) {
    const Pos testPos = from.relative(dir);
    return !faceSturdy(world, testPos, world.getBlock(testPos), opposite(dir),
                       SupportType::Full);
  };
  if (dx == 0)
    return clear(dirY) || clear(dirZ);
  if (dy == 0)
    return clear(dirX) || clear(dirZ);
  return clear(dirX) || clear(dirY);
}

std::optional<Pos> getValidMovementPos(World &world, Pos pos, Random &random,
                                       std::string_view replaceableTag) {
  std::array<Pos, 18> offsets = kNonCornerNeighbourOffsets;
  for (std::size_t i = offsets.size(); i > 1; --i) {
    const int pick = random.nextInt(static_cast<int>(i));
    std::swap(offsets[i - 1], offsets[static_cast<std::size_t>(pick)]);
  }

  std::optional<Pos> sculkPosition;
  for (const Pos &off : offsets) {
    const Pos neighbour{pos.x + off.x, pos.y + off.y, pos.z + off.z};
    const BlockState transferee = world.getBlock(neighbour);
    if ((transferee.is(Blocks::SCULK) || transferee.is(Blocks::SCULK_VEIN)) &&
        isMovementUnobstructed(world, pos, neighbour)) {
      sculkPosition = neighbour;
      if (sculkVeinHasSubstrateAccess(world, transferee, neighbour,
                                      replaceableTag)) {
        break;
      }
    }
  }
  return sculkPosition;
}

enum class SculkKind : std::uint8_t { Default = 0, SculkBlock, SculkVein };

SculkKind classifySculkKind(const BlockState &state) noexcept {
  if (state.is(Blocks::SCULK))
    return SculkKind::SculkBlock;
  if (state.is(Blocks::SCULK_VEIN))
    return SculkKind::SculkVein;
  return SculkKind::Default;
}

void updateCursorStep(SculkChargeCursor &cursor, World &world, Pos originPos,
                      Random &random, const SculkSpreader &spreader,
                      bool spreadVeins) {
  if (cursor.charge <= 0)
    return;
  if (!spreader.isWorldGeneration && !isBlockTickingAt(world, originPos))
    return;

  if (cursor.updateDelay > 0) {
    --cursor.updateDelay;
    return;
  }

  BlockState currentState = world.getBlock(cursor.pos);
  SculkKind kind = classifySculkKind(currentState);

  if (spreadVeins) {
    bool veinSpread = false;
    if (kind == SculkKind::Default) {
      if (!cursor.facingsMask.has_value()) {
        veinSpread = spreadSculkVeinAll(world, cursor.pos, currentState, true) > 0;
      } else if (*cursor.facingsMask != 0) {
        if (currentState.isAir() ||
            fluidStateOf(currentState).is(Fluids::water())) {
          veinSpread = sculkVeinRegrow(world, cursor.pos, currentState,
                                       *cursor.facingsMask);
        }
      } else {
        veinSpread =
            spreadSculkVeinAll(world, cursor.pos, currentState, false) > 0;
      }
      currentState = world.getBlock(cursor.pos);
      kind = classifySculkKind(currentState);
    } else if (kind == SculkKind::SculkVein) {
      veinSpread =
          spreadSculkVeinAll(world, cursor.pos, currentState, false) > 0;
      currentState = world.getBlock(cursor.pos);
      kind = classifySculkKind(currentState);
    } else {
      veinSpread =
          spreadSculkVeinAll(world, cursor.pos, currentState, false) > 0;
    }
    if (veinSpread) {
      world.playSound("minecraft:block.sculk.spread", SoundSource::Blocks,
                      cursor.pos, 1.0f, 1.0f);
    }
  }

  switch (kind) {
  case SculkKind::SculkBlock:
    cursor.charge =
        sculkBlockAttemptUseCharge(cursor, world, originPos, random, spreader);
    break;
  case SculkKind::SculkVein:
    if (spreadVeins &&
        sculkVeinAttemptPlaceSculk(world, cursor.pos, random, spreader)) {
      cursor.charge -= 1;
    } else if (random.nextInt(spreader.chargeDecayRate) == 0) {
      cursor.charge = static_cast<int>(std::floor(cursor.charge * 0.5f));
    }
    break;
  case SculkKind::Default:
    if (cursor.decayDelay <= 0)
      cursor.charge = 0;
    break;
  }

  if (cursor.charge <= 0) {
    if (kind == SculkKind::SculkVein)
      sculkVeinOnDischarged(world, cursor.pos, currentState);
    return;
  }

  if (const std::optional<Pos> transferPos = getValidMovementPos(
          world, cursor.pos, random, spreader.replaceableBlocksTag)) {
    if (kind == SculkKind::SculkVein)
      sculkVeinOnDischarged(world, cursor.pos, currentState);
    cursor.pos = *transferPos;
    if (spreader.isWorldGeneration) {
      const double dx =
          static_cast<double>(cursor.pos.x) - static_cast<double>(originPos.x);
      const double dz =
          static_cast<double>(cursor.pos.z) - static_cast<double>(originPos.z);
      if (dx * dx + dz * dz >= 15.0 * 15.0) {
        cursor.charge = 0;
        return;
      }
    }
    currentState = world.getBlock(cursor.pos);
  }

  // Matches SculkSpreader.ChargeCursor.update (SculkSpreader.java:287-295):
  // facings comes from the destination `currentState`, while decayDelay uses
  // `sculkBehaviour` (`kind`) from the source block the cursor left.
  if (classifySculkKind(currentState) != SculkKind::Default)
    cursor.facingsMask = sculkVeinFaceMask(currentState);

  cursor.decayDelay =
      (kind == SculkKind::Default) ? std::max(cursor.decayDelay - 1, 0) : 1;
  cursor.updateDelay = 1;
}

// ---------------------------------------------------------------------------
// Sensor / Shrieker / Catalyst callback adapters
// ---------------------------------------------------------------------------

bool sculkSensorCanReceive(World &world, Pos sourcePos, GameEventId event,
                           const GameEventContext &, void *ud) {
  const auto *be = static_cast<const SculkSensorBlockEntity *>(ud);
  if (be->isCalibrated()) {
    const BlockState state = world.getBlock(be->pos);
    const Direction facing = directionOf(state);
    const Direction backDir = opposite(facing);
    const int backSignal = world.getSignal(be->pos.relative(backDir), backDir);
    if (backSignal != 0 && gameEventFrequency(event) != backSignal)
      return false;
  }

  if (sourcePos == be->pos && (event == GameEventId::BlockDestroy ||
                               event == GameEventId::BlockPlace)) {
    return false;
  }
  if (gameEventFrequency(event) == 0)
    return false;
  return sculkSensorCanActivate(world.getBlock(be->pos));
}

void sculkSensorOnReceive(World &world, Pos, GameEventId event,
                          Entity *sourceEntity, Entity *projectileOwner,
                          float receivingDistance, void *ud) {
  auto *be = static_cast<SculkSensorBlockEntity *>(ud);
  const BlockState state = world.getBlock(be->pos);
  if (!sculkSensorCanActivate(state))
    return;

  const int freq = gameEventFrequency(event);
  be->lastVibrationFrequency = freq;
  const int radius = be->makeVibrationUser().radius;
  const int calculatedPower =
      vibrationRedstoneStrengthForDistance(receivingDistance, radius);
  // Preserve projectile owner attribution when a projectile (e.g., snowball)
  // was discarded before its vibration arrived at the sensor, so downstream
  // listeners (shrieker / amethyst resonator) still resolve the thrower.
  Entity *activationSource = sourceEntity ? sourceEntity : projectileOwner;
  activateSculkSensor(world, be->pos, state, activationSource, calculatedPower,
                      freq);
}

void sculkBlockEntitySetChanged(World &world, Pos pos) {
  if (world.observers().blockEntityMutationObserver)
    world.observers().blockEntityMutationObserver(pos);
  const BlockState state = world.getBlock(pos);
  if (!state.isAir())
    world.updateNeighbourForOutputSignal(pos, BlockRef(state.block()));
}

void sculkSensorOnDataChanged(void *ud) {
  World *world = detail::currentVibrationTickWorld();
  const auto *be = static_cast<const SculkSensorBlockEntity *>(ud);
  if (!world || !be || be->removed)
    return;
  sculkBlockEntitySetChanged(*world, be->pos);
}

void sculkShriekerOnDataChanged(void *ud) {
  World *world = detail::currentVibrationTickWorld();
  const auto *be = static_cast<const SculkShriekerBlockEntity *>(ud);
  if (!world || !be || be->removed)
    return;
  sculkBlockEntitySetChanged(*world, be->pos);
}

bool sculkSensorHandleGameEvent(World &world, GameEventId event,
                                const GameEventContext &ctx, Vec3 sourcePos,
                                void *ud) {
  auto *be = static_cast<SculkSensorBlockEntity *>(ud);
  const VibrationUserCallbacks user = be->makeVibrationUser();
  return handleVibrationGameEvent(world, be->vibrationData, user, event,
                                  sourcePos, ctx);
}

bool sculkShriekerCanReceive(World &world, Pos, GameEventId,
                             const GameEventContext &ctx, void *ud) {
  const auto *be = static_cast<const SculkShriekerBlockEntity *>(ud);
  const BlockState state = world.getBlock(be->pos);
  if (state.getView("shrieking", "false") == "true")
    return false;
  return SculkShriekerBlockEntity::tryGetPlayer(world, ctx.sourceEntity) !=
         nullptr;
}

void sculkShriekerOnReceive(World &world, Pos, GameEventId,
                            Entity *sourceEntity, Entity *projectileOwner,
                            float, void *ud) {
  auto *be = static_cast<SculkShriekerBlockEntity *>(ud);
  ServerPlayer *player = SculkShriekerBlockEntity::tryGetPlayer(
      world, projectileOwner ? projectileOwner : sourceEntity);
  be->tryShriek(world, player);
}

bool sculkShriekerHandleGameEvent(World &world, GameEventId event,
                                  const GameEventContext &ctx, Vec3 sourcePos,
                                  void *ud) {
  auto *be = static_cast<SculkShriekerBlockEntity *>(ud);
  const VibrationUserCallbacks user = be->makeVibrationUser();
  return handleVibrationGameEvent(world, be->vibrationData, user, event,
                                  sourcePos, ctx);
}

void sculkCatalystBloom(World &world, Pos pos, const BlockState &state) {
  world.setBlock(pos, state.with("bloom", "true"), 3);
  world.scheduleTick(pos, state.block(), SculkCatalystBlockEntity::kPulseTicks);
  world.sendParticles("minecraft:sculk_soul",
                      Vec3{pos.x + 0.5, pos.y + 1.15, pos.z + 0.5}, 2,
                      Vec3{0.2, 0.0, 0.2}, 0.0f);
  const float pitch = 0.6f + sculkSoundUnit(pos, world.gameTime(), 3) * 0.4f;
  world.playSound("minecraft:block.sculk_catalyst.bloom", SoundSource::Blocks,
                  pos, 2.0f, pitch);
}

bool sculkCatalystHandleGameEvent(World &world, GameEventId event,
                                  const GameEventContext &ctx, Vec3 sourcePos,
                                  void *ud) {
  if (event != GameEventId::EntityDie)
    return false;
  auto *mob = dynamic_cast<LivingEntity *>(ctx.sourceEntity);
  if (!mob)
    return false;

  auto *be = static_cast<SculkCatalystBlockEntity *>(ud);
  if (!mob->wasExperienceConsumed()) {
    const int xp = mob->getExperienceReward(world);
    if (mob->shouldDropExperience() && xp > 0) {
      const Vec3 upHalf = sourcePos + Vec3{0.0, 0.5, 0.0};
      be->spreader.addCursors(
          Pos{static_cast<int>(std::floor(upHalf.x)),
              static_cast<int>(std::floor(upHalf.y)),
              static_cast<int>(std::floor(upHalf.z))},
          xp);
      // TODO: CriteriaTriggers.KILL_MOB_NEAR_SCULK_CATALYST advancement trigger.
    }
    mob->skipDropExperience();
    sculkCatalystBloom(world, be->pos, world.getBlock(be->pos));
  }
  return true;
}

bool sculkShriekerCanRespond(const World &world, const BlockState &state) {
  return state.getView("can_summon", "false") == "true" &&
         world.difficulty != Difficulty::Peaceful &&
         world.rules.spawnWardens;
}

} // namespace

// ---------------------------------------------------------------------------
// SculkChargeCursor / SculkSpreader implementation
// ---------------------------------------------------------------------------

namespace codec {

nbt::Tag NbtCodec<SculkChargeCursor>::encode(const SculkChargeCursor &value) {
  nbt::Tag root = nbt_util::compoundTag();
  nbt_util::putTag(root, "pos",
                   nbt::Tag::makeIntArray(
                       {value.pos.x, value.pos.y, value.pos.z}));
  nbt_util::putTag(root, "charge",
                   nbt_util::int32Tag(std::clamp(value.charge, 0,
                                                 SculkSpreader::kMaxCharge)));
  nbt_util::putTag(
      root, "decay_delay",
      nbt_util::int32Tag(
          std::clamp(value.decayDelay, 0, SculkChargeCursor::kMaxCursorDecayDelay)));
  nbt_util::putTag(root, "update_delay",
                   nbt_util::int32Tag(std::max(0, value.updateDelay)));

  if (value.facingsMask.has_value()) {
    nbt::Tag list = nbt::Tag::makeList(8);
    auto &elems = list.asList();
    for (Direction d : kAllDirections) {
      if ((*value.facingsMask &
           static_cast<std::uint8_t>(1u << static_cast<int>(d))) != 0) {
        elems.push_back(nbt_util::strTag(facePropertyName(d)));
      }
    }
    nbt_util::putTag(root, "facings", std::move(list));
  }
  return root;
}

CodecResult<SculkChargeCursor>
NbtCodec<SculkChargeCursor>::decode(const nbt::Tag &tag) {
  if (!tag.isCompound()) {
    return CodecResult<SculkChargeCursor>::fail(
        CodecErrorCode::InvalidType, "SculkChargeCursor must be compound");
  }

  const nbt::Tag *posTag = nbt_util::getField(tag, "pos");
  if (!posTag || !posTag->isIntArray() || posTag->asInts().size() != 3) {
    return CodecResult<SculkChargeCursor>::fail(
        CodecErrorCode::InvalidType, "pos must be 3-int array");
  }

  auto readBoundedInt = [&](std::string_view key, int minVal, int maxVal,
                            int fallback) -> CodecResult<int> {
    const nbt::Tag *f = nbt_util::getField(tag, key);
    if (!f)
      return CodecResult<int>::ok(fallback);
    if (!f->isInteger() || f->asNumber() < minVal ||
        f->asNumber() > maxVal) {
      return CodecResult<int>::fail(CodecErrorCode::InvalidValue,
                                    std::string(key) + " out of range");
    }
    return CodecResult<int>::ok(static_cast<int>(f->asNumber()));
  };

  auto charge =
      readBoundedInt("charge", 0, SculkSpreader::kMaxCharge, 0);
  if (!charge)
    return CodecResult<SculkChargeCursor>::fail(charge.code(),
                                                charge.error().message);
  auto decayDelay = readBoundedInt(
      "decay_delay", 0, SculkChargeCursor::kMaxCursorDecayDelay, 1);
  if (!decayDelay)
    return CodecResult<SculkChargeCursor>::fail(decayDelay.code(),
                                                decayDelay.error().message);
  auto updateDelay = readBoundedInt("update_delay", 0,
                                    std::numeric_limits<int>::max(), 0);
  if (!updateDelay)
    return CodecResult<SculkChargeCursor>::fail(updateDelay.code(),
                                                updateDelay.error().message);

  SculkChargeCursor cursor;
  const auto &ints = posTag->asInts();
  cursor.pos = Pos{ints[0], ints[1], ints[2]};
  cursor.charge = charge.value();
  cursor.decayDelay = decayDelay.value();
  cursor.updateDelay = updateDelay.value();

  if (const nbt::Tag *facingsTag = nbt_util::getField(tag, "facings")) {
    if (!facingsTag->isList()) {
      return CodecResult<SculkChargeCursor>::fail(
          CodecErrorCode::InvalidType, "facings must be list");
    }
    std::uint8_t mask = 0;
    for (const nbt::Tag &elem : facingsTag->asList()) {
      if (!elem.isString()) {
        return CodecResult<SculkChargeCursor>::fail(
            CodecErrorCode::InvalidType, "facings element must be string");
      }
      const auto dir = directionByLowerName(elem.asStringView());
      if (!dir) {
        return CodecResult<SculkChargeCursor>::fail(
            CodecErrorCode::InvalidValue,
            "invalid direction in facings: " + elem.asString());
      }
      mask |= static_cast<std::uint8_t>(1u << static_cast<int>(*dir));
    }
    cursor.facingsMask = mask;
  }

  return CodecResult<SculkChargeCursor>::ok(std::move(cursor));
}

} // namespace codec

SculkSpreader SculkSpreader::createLevelSpreader() {
  return SculkSpreader{false, "minecraft:sculk_replaceable", 10, 4, 10, 5, {}};
}

SculkSpreader SculkSpreader::createWorldGenSpreader() {
  return SculkSpreader{true, "minecraft:sculk_replaceable_world_gen", 50, 1, 5,
                       10,   {}};
}

void SculkSpreader::addCursors(Pos startPos, int charge) {
  while (charge > 0) {
    const int currentCharge = std::min(charge, kMaxCharge);
    addCursor(SculkChargeCursor(startPos, currentCharge));
    charge -= currentCharge;
  }
}

void SculkSpreader::addCursor(SculkChargeCursor cursor) {
  if (static_cast<int>(cursors.size()) < kMaxCursors)
    cursors.push_back(std::move(cursor));
}

void SculkSpreader::load(const nbt::Tag &compound) {
  cursors.clear();
  const nbt::Tag *list = nbt_util::getField(compound, "cursors");
  if (!list || !list->isList())
    return;
  if (list->asList().size() > static_cast<std::size_t>(kMaxCursors))
    return;
  for (const nbt::Tag &elem : list->asList()) {
    if (auto decoded = codec::decodeNbt<SculkChargeCursor>(elem);
        decoded.hasValue()) {
      addCursor(std::move(decoded.value()));
    }
  }
}

void SculkSpreader::save(nbt::Tag &compound) const {
  nbt::Tag list = nbt::Tag::makeList(10);
  auto &elems = list.asList();
  for (const auto &cursor : cursors) {
    elems.push_back(codec::encodeNbt(cursor));
  }
  nbt_util::putTag(compound, "cursors", std::move(list));
}

void SculkSpreader::updateCursors(World &world, Pos originPos, Random &random,
                                  bool spreadVeins) {
  if (cursors.empty())
    return;

  std::vector<SculkChargeCursor> processed;
  processed.reserve(cursors.size());
  PosMap<std::size_t> mergeIndex;
  mergeIndex.reserve(cursors.size());
  PosMap<int> chargeMap;
  chargeMap.reserve(cursors.size());

  for (SculkChargeCursor &cursor : cursors) {
    if (distChessboard(cursor.pos, originPos) > kMaxCursorDistance)
      continue;

    updateCursorStep(cursor, world, originPos, random, *this, spreadVeins);
    if (cursor.charge <= 0) {
      world.levelEvent(LevelEvents::PARTICLES_SCULK_CHARGE, cursor.pos, 0);
      continue;
    }

    const Pos cPos = cursor.pos;
    chargeMap[cPos] += cursor.charge;
    auto it = mergeIndex.find(cPos);
    if (it == mergeIndex.end()) {
      mergeIndex.emplace(cPos, processed.size());
      processed.push_back(std::move(cursor));
    } else {
      SculkChargeCursor &existing = processed[it->second];
      if (!isWorldGeneration && existing.charge + cursor.charge <= kMaxCharge) {
        existing.charge += cursor.charge;
        existing.updateDelay =
            std::min(existing.updateDelay, cursor.updateDelay);
        cursor.charge = 0;
      } else {
        const std::size_t newIdx = processed.size();
        const bool replaceMergeTarget = cursor.charge < existing.charge;
        processed.push_back(std::move(cursor));
        if (replaceMergeTarget)
          it->second = newIdx;
      }
    }
  }

  for (const auto &[pos, totalCharge] : chargeMap) {
    if (totalCharge <= 0)
      continue;
    const auto it = mergeIndex.find(pos);
    if (it == mergeIndex.end())
      continue;
    const SculkChargeCursor &rep = processed[it->second];
    if (!rep.facingsMask.has_value())
      continue;
    const int numParticles =
        static_cast<int>(std::log1p(static_cast<float>(totalCharge)) / 2.3f) +
        1;
    const int data =
        (numParticles << 6) + static_cast<int>(*rep.facingsMask);
    world.levelEvent(LevelEvents::PARTICLES_SCULK_CHARGE, pos, data);
  }

  cursors = std::move(processed);
}

// ---------------------------------------------------------------------------
// BlockEntity vibration users & shared block helpers
// ---------------------------------------------------------------------------

VibrationUserCallbacks SculkSensorBlockEntity::makeVibrationUser() {
  VibrationUserCallbacks user;
  user.radius = isCalibrated() ? 16 : 8;
#ifdef TUFF_CARPET
  if (!isCalibrated())
    user.radius = carpet::sculkSensorRange;
#endif
  user.pos = pos;
  user.listenableTag = GameEventTag::Vibrations;
  user.requiresAdjacentChunksToBeTicking = true;
  user.canReceiveVibration = &sculkSensorCanReceive;
  user.onReceiveVibration = &sculkSensorOnReceive;
  user.onDataChanged = &sculkSensorOnDataChanged;
  user.userData = this;
  return user;
}

VibrationUserCallbacks SculkShriekerBlockEntity::makeVibrationUser() {
  VibrationUserCallbacks user;
  user.radius = 8;
  user.pos = pos;
  user.listenableTag = GameEventTag::ShriekerCanListen;
  user.requiresAdjacentChunksToBeTicking = true;
  user.canReceiveVibration = &sculkShriekerCanReceive;
  user.onReceiveVibration = &sculkShriekerOnReceive;
  user.onDataChanged = &sculkShriekerOnDataChanged;
  user.userData = this;
  return user;
}

ServerPlayer *SculkShriekerBlockEntity::tryGetPlayer(World &world,
                                                     Entity *sourceEntity) {
  if (!sourceEntity)
    return nullptr;
  if (auto *p = dynamic_cast<ServerPlayer *>(sourceEntity))
    return p;
  if (auto passenger = sourceEntity->getControllingPassenger()) {
    if (auto *p = dynamic_cast<ServerPlayer *>(passenger.get()))
      return p;
  }
  if (const auto *proj = dynamic_cast<const Projectile *>(sourceEntity)) {
    if (auto *p = dynamic_cast<ServerPlayer *>(proj->getOwner(world)))
      return p;
  }
  if (const auto *item = dynamic_cast<const ItemEntity *>(sourceEntity)) {
    if (item->thrower) {
      auto entity = world.entitySectionManager().findByUuid(*item->thrower);
      return dynamic_cast<ServerPlayer *>(entity.get());
    }
  }
  return nullptr;
}

void SculkShriekerBlockEntity::tryShriek(World &world, ServerPlayer *player) {
  if (!player)
    return;
  const BlockState state = world.getBlock(pos);
  if (state.getView("shrieking", "false") == "true")
    return;

  warningLevel = 0;
  bool shouldShriek = !sculkShriekerCanRespond(world, state);
  if (!shouldShriek) {
    if (const auto warned = WardenSpawnTracker::tryWarn(world, pos, *player)) {
      warningLevel = *warned;
      shouldShriek = true;
    }
  }
  if (shouldShriek) {
    world.setBlock(pos, state.with("shrieking", "true"), 2);
    world.scheduleTick(pos, state.block(), kShriekingTicks);
    world.levelEvent(LevelEvents::PARTICLES_SCULK_SHRIEK, pos, 0);
    world.gameEvent(GameEventId::Shriek, pos, GameEventContext::of(player));
  }
}

void SculkShriekerBlockEntity::tryRespond(World &world) {
  tryRespond(world, world.getBlock(pos));
}

bool trySummonWarden(World &world, Pos start) {
  static constexpr int kSpawnAttempts = 20;
  static constexpr int kSpawnRangeXZ = 5;
  static constexpr int kSpawnRangeY = 6;
  for (int attempt = 0; attempt < kSpawnAttempts; ++attempt) {
    const int dx = world.random.nextInt(kSpawnRangeXZ * 2 + 1) - kSpawnRangeXZ;
    const int dz = world.random.nextInt(kSpawnRangeXZ * 2 + 1) - kSpawnRangeXZ;
    Pos searchPos{start.x + dx, start.y + kSpawnRangeY, start.z + dz};
    // Matches SpawnUtil.trySpawnMob (SpawnUtil.java:37-39): check world border
    // bounds on the sampled column before scanning downward for a floor.
    if (!world.worldBorder().isWithinBounds(searchPos))
      continue;
    Pos abovePos = searchPos;
    BlockState aboveState = world.getBlock(abovePos);
    bool foundFloor = false;
    for (int y = kSpawnRangeY; y >= -kSpawnRangeY; --y) {
      --searchPos.y;
      abovePos = searchPos.relative(Direction::Up);
      const BlockState currentState = world.getBlock(searchPos);
      if (collisionShape(world, abovePos, aboveState).empty() &&
          faceSturdy(world, searchPos, currentState, Direction::Up)) {
        searchPos = abovePos;
        foundFloor = true;
        break;
      }
      aboveState = currentState;
    }
    if (!foundFloor)
      continue;

    auto warden = std::make_shared<Warden>();
    warden->setPos(static_cast<double>(searchPos.x) + 0.5,
                   static_cast<double>(searchPos.y),
                   static_cast<double>(searchPos.z) + 0.5);
    warden->yaw = world.random.nextFloat() * 360.0f;
    warden->oldYaw = warden->yaw;
    warden->yHeadRot = warden->yaw;
    warden->yHeadRotO = warden->yaw;
    warden->yBodyRot = warden->yaw;
    warden->yBodyRotO = warden->yaw;
    if (warden->checkSpawnRules(world, EntitySpawnReason::Triggered) &&
        warden->checkSpawnObstruction(world)) {
      warden->finalizeSpawn(world, SpawnGroupData{},
                            EntitySpawnReason::Triggered);
      world.addEntity(warden);
      world.playEntitySound("minecraft:entity.warden.ambient",
                            SoundSource::Hostile, *warden, 4.0f, 1.0f);
      return true;
    }
    warden->discard();
  }
  return false;
}

void SculkShriekerBlockEntity::tryRespond(World &world,
                                          const BlockState &state) {
  if (sculkShriekerCanRespond(world, state) && warningLevel > 0) {
    const bool spawned = warningLevel >= 4 && trySummonWarden(world, pos);
    if (!spawned) {
      static constexpr std::array<std::string_view, 4> kReplySounds{
          "minecraft:entity.warden.nearby_close",
          "minecraft:entity.warden.nearby_closer",
          "minecraft:entity.warden.nearby_closest",
          "minecraft:entity.warden.listening_angry",
      };
      const std::size_t idx =
          static_cast<std::size_t>(std::clamp(warningLevel, 1, 4) - 1);
      const std::uint64_t h = sculkEffectHash(pos, world.gameTime(), warningLevel);
      const int dx = static_cast<int>(h % 21) - 10;
      const int dy = static_cast<int>((h >> 8) % 21) - 10;
      const int dz = static_cast<int>((h >> 16) % 21) - 10;
      world.playSound(kReplySounds[idx], SoundSource::Hostile,
                      Vec3{static_cast<double>(pos.x + dx),
                           static_cast<double>(pos.y + dy),
                           static_cast<double>(pos.z + dz)},
                      5.0f, 1.0f);
    }
    Warden::applyDarknessAround(world, Vec3{pos.x + 0.5, pos.y + 0.5, pos.z + 0.5},
                                nullptr, kDarknessRadius);
  }
}

bool sculkSensorCanActivate(const BlockState &state) noexcept {
  return state.getView("sculk_sensor_phase", "inactive") == "inactive";
}

void activateSculkSensor(World &world, Pos pos, const BlockState &state,
                         Entity *sourceEntity, int calculatedPower,
                         int vibrationFrequency) {
  const int activeTicks =
      state.is(Blocks::CALIBRATED_SCULK_SENSOR) ? 10 : 30;
  world.setBlock(pos,
                 state.with("sculk_sensor_phase", "active")
                     .with("power", digitView(calculatedPower)),
                 3);
  world.scheduleTick(pos, state.block(), activeTicks);
  world.updateNeighborsAt(pos, state.block());
  world.updateNeighborsAt(pos.relative(Direction::Down), state.block());

  for (Direction d : kAllDirections) {
    const Pos relPos = pos.relative(d);
    const BlockState relState = world.getBlock(relPos);
    if (world.hasBlockTag(relState, "minecraft:vibration_resonators")
            .value_or(false)) {
      if (const auto res = resonanceEventForFrequency(vibrationFrequency)) {
        world.gameEvent(*res, relPos,
                        GameEventContext::of(sourceEntity, relState));
        static constexpr std::array<int, 16> kToneMap{
            0, 0, 2, 4, 6, 7, 9, 10, 12, 14, 15, 18, 19, 21, 22, 24};
        const int freqIdx = std::clamp(vibrationFrequency, 0, 15);
        const float pitch = static_cast<float>(std::pow(
            2.0, (kToneMap[static_cast<std::size_t>(freqIdx)] - 12) / 12.0));
        world.playSound("minecraft:block.amethyst_block.resonate",
                        SoundSource::Blocks, relPos, 1.0f, pitch);
      }
    }
  }

  world.gameEvent(GameEventId::SculkSensorTendrilsClicking, pos,
                  GameEventContext::of(sourceEntity));
  if (state.getView("waterlogged", "false") != "true") {
    const float pitch = 0.8f + sculkSoundUnit(pos, world.gameTime(), 1) * 0.2f;
    world.playSound("minecraft:block.sculk_sensor.clicking",
                    SoundSource::Blocks, pos, 1.0f, pitch);
  }
}

void sculkSensorStepOn(World &world, Pos pos, const BlockState &onState,
                       Entity &entity) {
  if (!sculkSensorCanActivate(onState) ||
      entity.typeName() == "minecraft:warden") {
    return;
  }
  auto be = world.getBlockEntity<SculkSensorBlockEntity>(pos);
  if (!be)
    return;
  const VibrationUserCallbacks user = be->makeVibrationUser();
  if (user.canReceiveVibration &&
      user.canReceiveVibration(world, pos, GameEventId::Step,
                               GameEventContext::of(onState), user.userData)) {
    forceScheduleVibration(world, be->vibrationData, user, GameEventId::Step,
                           entity.position, GameEventContext::of(&entity));
  }
}

void sculkShriekerStepOn(World &world, Pos pos, const BlockState &,
                         Entity &entity) {
  if (ServerPlayer *player =
          SculkShriekerBlockEntity::tryGetPlayer(world, &entity)) {
    if (auto be = world.getBlockEntity<SculkShriekerBlockEntity>(pos))
      be->tryShriek(world, player);
  }
}

bool sculkVeinCanAttachTo(World &world, Pos pos, Direction dirToNeighbour) {
  const Pos neighbourPos = pos.relative(dirToNeighbour);
  return canAttachVeinTo(world, dirToNeighbour, neighbourPos,
                         world.getBlock(neighbourPos));
}

bool sculkVeinHasFace(const BlockState &state, Direction dir) noexcept {
  return state.getView(facePropertyName(dir), "false") == "true";
}

// ---------------------------------------------------------------------------
// sculk_detail descriptor hooks
// ---------------------------------------------------------------------------

namespace sculk_detail {

std::shared_ptr<BlockEntity> createSculkSensor(Pos pos,
                                               const BlockState &state) {
  return std::make_shared<SculkSensorBlockEntity>(pos, state);
}

std::shared_ptr<BlockEntity>
createCalibratedSculkSensor(Pos pos, const BlockState &state) {
  return std::make_shared<CalibratedSculkSensorBlockEntity>(pos, state);
}

void sculkSensorSave(const BlockEntity &be, nbt::Tag &out) {
  const auto &sensor = static_cast<const SculkSensorBlockEntity &>(be);
  nbt_util::putTag(out, "last_vibration_frequency",
                   nbt_util::int32Tag(sensor.lastVibrationFrequency));
  nbt_util::putTag(out, kVibrationDataNbtKey.data(),
                   codec::encodeNbt(sensor.vibrationData));
}

void sculkSensorLoad(BlockEntity &be, const nbt::Tag &in) {
  auto &sensor = static_cast<SculkSensorBlockEntity &>(be);
  sensor.lastVibrationFrequency = static_cast<int>(
      nbt_util::getInt(in, "last_vibration_frequency").value_or(0));
  if (const nbt::Tag *listenerTag =
          nbt_util::getField(in, kVibrationDataNbtKey)) {
    if (auto decoded = codec::decodeNbt<VibrationData>(*listenerTag);
        decoded.hasValue()) {
      sensor.vibrationData = std::move(decoded.value());
      return;
    }
  }
  sensor.vibrationData = VibrationData{};
}

void sculkSensorTickServer(World &world, Pos, const BlockState &,
                           BlockEntity &be) {
  auto &sensor = static_cast<SculkSensorBlockEntity &>(be);
  const VibrationUserCallbacks user = sensor.makeVibrationUser();
  tickVibrationSystem(world, sensor.vibrationData, user);
}

void sculkSensorOnAttach(World &world, BlockEntity &be) {
  auto &sensor = static_cast<SculkSensorBlockEntity &>(be);
  auto &dispatcher = world.gameEventDispatcher();
  if (sensor.listenerHandle) {
    dispatcher.unregisterListener(sensor.listenerHandle);
    sensor.listenerHandle = {};
  }
  GameEventListener listener;
  listener.blockPos = sensor.pos;
  listener.radius = sensor.isCalibrated() ? 16 : 8;
#ifdef TUFF_CARPET
  // Negative radius identifies a live, uncalibrated sensor in the dispatcher.
  if (!sensor.isCalibrated())
    listener.radius = -1;
#endif
  listener.deliveryMode = GameEventDeliveryMode::Unspecified;
  listener.handleEvent = &sculkSensorHandleGameEvent;
  listener.userData = &sensor;
  sensor.listenerHandle = dispatcher.registerListener(sensor.pos, listener);
}

void sculkSensorOnDetach(World &world, BlockEntity &be) {
  auto &sensor = static_cast<SculkSensorBlockEntity &>(be);
  if (sensor.listenerHandle) {
    world.gameEventDispatcher().unregisterListener(sensor.listenerHandle);
    sensor.listenerHandle = {};
  }
}

int sculkSensorAnalogOutput(World &, Pos, const BlockState &state,
                            const BlockEntity &be) {
  const auto &sensor = static_cast<const SculkSensorBlockEntity &>(be);
  return state.getView("sculk_sensor_phase", "inactive") == "active"
             ? sensor.lastVibrationFrequency
             : 0;
}

std::shared_ptr<BlockEntity> createSculkShrieker(Pos pos,
                                                 const BlockState &state) {
  return std::make_shared<SculkShriekerBlockEntity>(pos, state);
}

void sculkShriekerSave(const BlockEntity &be, nbt::Tag &out) {
  const auto &shrieker = static_cast<const SculkShriekerBlockEntity &>(be);
  nbt_util::putTag(out, "warning_level",
                   nbt_util::int32Tag(shrieker.warningLevel));
  nbt_util::putTag(out, kVibrationDataNbtKey.data(),
                   codec::encodeNbt(shrieker.vibrationData));
}

void sculkShriekerLoad(BlockEntity &be, const nbt::Tag &in) {
  auto &shrieker = static_cast<SculkShriekerBlockEntity &>(be);
  shrieker.warningLevel =
      static_cast<int>(nbt_util::getInt(in, "warning_level").value_or(0));
  if (const nbt::Tag *listenerTag =
          nbt_util::getField(in, kVibrationDataNbtKey)) {
    if (auto decoded = codec::decodeNbt<VibrationData>(*listenerTag);
        decoded.hasValue()) {
      shrieker.vibrationData = std::move(decoded.value());
      return;
    }
  }
  shrieker.vibrationData = VibrationData{};
}

void sculkShriekerPreRemove(World &world, Pos, const BlockState &state,
                            BlockEntity &be, bool allowSideEffects) {
  if (allowSideEffects && state.getView("shrieking", "false") == "true") {
    static_cast<SculkShriekerBlockEntity &>(be).tryRespond(world, state);
  }
}

void sculkShriekerTickServer(World &world, Pos, const BlockState &,
                             BlockEntity &be) {
  auto &shrieker = static_cast<SculkShriekerBlockEntity &>(be);
  const VibrationUserCallbacks user = shrieker.makeVibrationUser();
  tickVibrationSystem(world, shrieker.vibrationData, user);
}

void sculkShriekerOnAttach(World &world, BlockEntity &be) {
  auto &shrieker = static_cast<SculkShriekerBlockEntity &>(be);
  auto &dispatcher = world.gameEventDispatcher();
  if (shrieker.listenerHandle) {
    dispatcher.unregisterListener(shrieker.listenerHandle);
    shrieker.listenerHandle = {};
  }
  GameEventListener listener;
  listener.blockPos = shrieker.pos;
  listener.radius = 8;
  listener.deliveryMode = GameEventDeliveryMode::Unspecified;
  listener.handleEvent = &sculkShriekerHandleGameEvent;
  listener.userData = &shrieker;
  shrieker.listenerHandle =
      dispatcher.registerListener(shrieker.pos, listener);
}

void sculkShriekerOnDetach(World &world, BlockEntity &be) {
  auto &shrieker = static_cast<SculkShriekerBlockEntity &>(be);
  if (shrieker.listenerHandle) {
    world.gameEventDispatcher().unregisterListener(shrieker.listenerHandle);
    shrieker.listenerHandle = {};
  }
}

std::shared_ptr<BlockEntity> createSculkCatalyst(Pos pos,
                                                 const BlockState &state) {
  return std::make_shared<SculkCatalystBlockEntity>(pos, state);
}

void sculkCatalystSave(const BlockEntity &be, nbt::Tag &out) {
  const auto &catalyst = static_cast<const SculkCatalystBlockEntity &>(be);
  catalyst.spreader.save(out);
}

void sculkCatalystLoad(BlockEntity &be, const nbt::Tag &in) {
  auto &catalyst = static_cast<SculkCatalystBlockEntity &>(be);
  catalyst.spreader.load(in);
}

void sculkCatalystTickServer(World &world, Pos pos, const BlockState &,
                             BlockEntity &be) {
  auto &catalyst = static_cast<SculkCatalystBlockEntity &>(be);
  catalyst.spreader.updateCursors(world, pos, world.random, true);
}

void sculkCatalystOnAttach(World &world, BlockEntity &be) {
  auto &catalyst = static_cast<SculkCatalystBlockEntity &>(be);
  auto &dispatcher = world.gameEventDispatcher();
  if (catalyst.listenerHandle) {
    dispatcher.unregisterListener(catalyst.listenerHandle);
    catalyst.listenerHandle = {};
  }
  GameEventListener listener;
  listener.blockPos = catalyst.pos;
  listener.radius = 8;
  listener.deliveryMode = GameEventDeliveryMode::ByDistance;
  listener.handleEvent = &sculkCatalystHandleGameEvent;
  listener.userData = &catalyst;
  catalyst.listenerHandle =
      dispatcher.registerListener(catalyst.pos, listener);
}

void sculkCatalystOnDetach(World &world, BlockEntity &be) {
  auto &catalyst = static_cast<SculkCatalystBlockEntity &>(be);
  if (catalyst.listenerHandle) {
    world.gameEventDispatcher().unregisterListener(catalyst.listenerHandle);
    catalyst.listenerHandle = {};
  }
}

} // namespace sculk_detail

} // namespace tuff
