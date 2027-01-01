#include "world/entity/internal.hpp"
#ifdef TUFF_PLUGIN_LOADER
#include "mods/plugin_loader/bridge/combust.hpp"
#endif
#include "tuff/world/entity/entity_section_manager.hpp"
#include "tuff/world/chunk/local_section_cache.hpp"
#include "tuff/world/fluid/fluid_flow.hpp"
#include "tuff/world/block/redstone.hpp"
#include <array>
#include <cmath>

namespace tuff {
namespace {

void applyBuiltinEffect(InsideBlockEffectType type, Entity &entity,
                        World &world) {
  switch (type) {
  case InsideBlockEffectType::Freeze:
    entity.isInPowderSnow = true;
    if (entity.canFreeze())
      entity.setTicksFrozen(
          std::min(entity.ticksRequiredToFreeze(), entity.ticksFrozen() + 1));
    break;
  case InsideBlockEffectType::ClearFreeze:
    entity.clearFreeze();
    break;
  case InsideBlockEffectType::FireIgnite:
    if (!entity.fireImmune()) {
      if (entity.remainingFireTicks < 0) {
        ++entity.remainingFireTicks;
      } else if (entity.isPlayer()) {
#ifdef TUFF_PLUGIN_LOADER
        plugin::FireContact contact(entity, 1 + world.random.nextInt(2));
        entity.igniteForSeconds(8.0f);
        break;
#else
        entity.remainingFireTicks += 1 + world.random.nextInt(2);
#endif
      }
      if (entity.remainingFireTicks >= 0)
        entity.igniteForSeconds(8.0f);
    }
    break;
  case InsideBlockEffectType::LavaIgnite:
    entity.lavaIgnite(world);
    break;
  case InsideBlockEffectType::Extinguish:
    entity.clearFire();
    break;
  }
}

// Matches Direction.axisStepOrder(Vec3) (Direction.java:48-49, 381-383):
// always Y first, then Z -> X when |x| < |z|, otherwise X -> Z.
std::array<int, 3> axisStepOrder(Vec3 movement) {
  return std::abs(movement.x) < std::abs(movement.z)
             ? std::array<int, 3>{1, 2, 0}
             : std::array<int, 3>{1, 0, 2};
}

template <class F>
void forEachBetweenCornersInDirection(int firstX, int firstY, int firstZ,
                                      int secondX, int secondY, int secondZ,
                                      Vec3 direction, F &&visit) {
  const int minX = std::min(firstX, secondX), minY = std::min(firstY, secondY),
            minZ = std::min(firstZ, secondZ);
  const int maxX = std::max(firstX, secondX), maxY = std::max(firstY, secondY),
            maxZ = std::max(firstZ, secondZ);
  const int diff[3] = {maxX - minX, maxY - minY, maxZ - minZ};
  const int start[3] = {direction.x >= 0.0 ? minX : maxX,
                        direction.y >= 0.0 ? minY : maxY,
                        direction.z >= 0.0 ? minZ : maxZ};
  const auto order = axisStepOrder(direction);
  const double d[3] = {direction.x, direction.y, direction.z};
  const int stepSign[3] = {d[order[0]] >= 0.0 ? 1 : -1,
                           d[order[1]] >= 0.0 ? 1 : -1,
                           d[order[2]] >= 0.0 ? 1 : -1};
  const int maxI0 = diff[order[0]], maxI1 = diff[order[1]],
            maxI2 = diff[order[2]];
  for (int i0 = 0; i0 <= maxI0; ++i0) {
    for (int i1 = 0; i1 <= maxI1; ++i1) {
      for (int i2 = 0; i2 <= maxI2; ++i2) {
        int coord[3] = {start[0], start[1], start[2]};
        coord[order[0]] += i0 * stepSign[0];
        coord[order[1]] += i1 * stepSign[1];
        coord[order[2]] += i2 * stepSign[2];
        if (!visit(Pos{coord[0], coord[1], coord[2]}))
          return;
      }
    }
  }
}

template <class F>
void forEachBetweenCornersInDirection(const Aabb &aabb, Vec3 direction,
                                      F &&visit) {
  forEachBetweenCornersInDirection(
      floorToInt(aabb.minX), floorToInt(aabb.minY), floorToInt(aabb.minZ),
      floorToInt(aabb.maxX), floorToInt(aabb.maxY), floorToInt(aabb.maxZ),
      direction, std::forward<F>(visit));
}

bool clipUnitBox(int bx, int by, int bz, Vec3 from, Vec3 to, Vec3 &hitOut) {
  double tmin = 0.0, tmax = 1.0;
  const double lo[3] = {double(bx), double(by), double(bz)};
  const double hi[3] = {double(bx + 1), double(by + 1), double(bz + 1)};
  const double s[3] = {from.x, from.y, from.z};
  const double d[3] = {to.x - from.x, to.y - from.y, to.z - from.z};
  for (int axis = 0; axis < 3; ++axis) {
    if (std::abs(d[axis]) < 1.0e-7) {
      if (s[axis] < lo[axis] || s[axis] > hi[axis])
        return false;
      continue;
    }
    double a = (lo[axis] - s[axis]) / d[axis];
    double b = (hi[axis] - s[axis]) / d[axis];
    if (a > b)
      std::swap(a, b);
    tmin = std::max(tmin, a);
    tmax = std::min(tmax, b);
    if (tmin > tmax)
      return false;
  }
  hitOut = from + (to - from) * tmin;
  return true;
}

std::array<int, 3> furthestCorner(Vec3 direction) {
  const double xDot = std::abs(direction.x);
  const double yDot = std::abs(direction.y);
  const double zDot = std::abs(direction.z);
  const int xSign = direction.x >= 0.0 ? 1 : -1;
  const int ySign = direction.y >= 0.0 ? 1 : -1;
  const int zSign = direction.z >= 0.0 ? 1 : -1;
  if (xDot <= yDot && xDot <= zDot)
    return {-xSign, -zSign, ySign};
  return yDot <= zDot ? std::array<int, 3>{zSign, -ySign, -xSign}
                      : std::array<int, 3>{-ySign, xSign, -zSign};
}

double frac(double v) { return v - std::floor(v); }
int signOf(double v) { return v == 0.0 ? 0 : (v > 0.0 ? 1 : -1); }

std::uint64_t packBlockPos(Pos p) {
  return (static_cast<std::uint64_t>(p.x) & 0x3FFFFFFull) << 38 |
         (static_cast<std::uint64_t>(p.z) & 0x3FFFFFFull) << 12 |
         (static_cast<std::uint64_t>(p.y) & 0xFFFull);
}

template <class Visitor>
bool forEachBlockIntersectedBetween(Vec3 from, Vec3 to, const Aabb &aabbAtTarget,
                                    Visitor &&visitor) {
  const Vec3 travel = to - from;
  if (travel.lengthSqr() < 1.0e-10) {
    const int x0 = floorToInt(aabbAtTarget.minX),
              y0 = floorToInt(aabbAtTarget.minY),
              z0 = floorToInt(aabbAtTarget.minZ);
    const int x1 = floorToInt(aabbAtTarget.maxX),
              y1 = floorToInt(aabbAtTarget.maxY),
              z1 = floorToInt(aabbAtTarget.maxZ);
    for (int x = x0; x <= x1; ++x)
      for (int y = y0; y <= y1; ++y)
        for (int z = z0; z <= z1; ++z)
          if (!visitor(Pos{x, y, z}, 0))
            return false;
    return true;
  }

  phmap::flat_hash_set<std::uint64_t> sweptVisited;
  bool stopped = false;
  forEachBetweenCornersInDirection(
      aabbAtTarget.move(-travel.x, -travel.y, -travel.z), travel,
      [&](Pos p) {
        if (!visitor(p, 0)) {
          stopped = true;
          return false;
        }
        sweptVisited.insert(packBlockPos(p));
        return true;
      });
  if (stopped)
    return false;

  const double sizeX = aabbAtTarget.getXsize();
  const double sizeY = aabbAtTarget.getYsize();
  const double sizeZ = aabbAtTarget.getZsize();
  const auto cornerDir = furthestCorner(travel);
  const Vec3 toCenter = aabbAtTarget.getCenter();
  const Vec3 toCorner{toCenter.x + sizeX * 0.5 * cornerDir[0],
                      toCenter.y + sizeY * 0.5 * cornerDir[1],
                      toCenter.z + sizeZ * 0.5 * cornerDir[2]};
  const Vec3 fromCorner = toCorner - travel;
  int cx = floorToInt(fromCorner.x), cy = floorToInt(fromCorner.y),
      cz = floorToInt(fromCorner.z);
  const int sx = signOf(travel.x), sy = signOf(travel.y),
            sz = signOf(travel.z);
  const double inf = std::numeric_limits<double>::max();
  const double tdX = sx == 0 ? inf : sx / travel.x;
  const double tdY = sy == 0 ? inf : sy / travel.y;
  const double tdZ = sz == 0 ? inf : sz / travel.z;
  double tX = tdX * (sx > 0 ? 1.0 - frac(fromCorner.x) : frac(fromCorner.x));
  double tY = tdY * (sy > 0 ? 1.0 - frac(fromCorner.y) : frac(fromCorner.y));
  double tZ = tdZ * (sz > 0 ? 1.0 - frac(fromCorner.z) : frac(fromCorner.z));

  int iterations = 0;
  while (tX <= 1.0 || tY <= 1.0 || tZ <= 1.0) {
    if (tX < tY) {
      if (tX < tZ) {
        cx += sx;
        tX += tdX;
      } else {
        cz += sz;
        tZ += tdZ;
      }
    } else if (tY < tZ) {
      cy += sy;
      tY += tdY;
    } else {
      cz += sz;
      tZ += tdZ;
    }

    Vec3 hitPoint;
    if (clipUnitBox(cx, cy, cz, fromCorner, toCorner, hitPoint)) {
      ++iterations;
      const double chx = std::clamp(hitPoint.x, cx + 1.0e-5, cx + 1.0 - 1.0e-5);
      const double chy = std::clamp(hitPoint.y, cy + 1.0e-5, cy + 1.0 - 1.0e-5);
      const double chz = std::clamp(hitPoint.z, cz + 1.0e-5, cz + 1.0 - 1.0e-5);
      const int ox = floorToInt(chx - sizeX * cornerDir[0]);
      const int oy = floorToInt(chy - sizeY * cornerDir[1]);
      const int oz = floorToInt(chz - sizeZ * cornerDir[2]);
      const int curIter = iterations;
      forEachBetweenCornersInDirection(
          cx, cy, cz, ox, oy, oz, travel, [&](Pos p) {
            if (sweptVisited.insert(packBlockPos(p)).second) {
              if (!visitor(p, curIter)) {
                stopped = true;
                return false;
              }
            }
            return true;
          });
      if (stopped)
        return false;
    }
  }

  forEachBetweenCornersInDirection(aabbAtTarget, travel, [&](Pos p) {
    if (sweptVisited.insert(packBlockPos(p)).second) {
      if (!visitor(p, iterations + 1)) {
        stopped = true;
        return false;
      }
    }
    return true;
  });
  return !stopped;
}

bool collidedAlongVector(const Aabb &fromBox, Vec3 vector,
                         const Aabb &shapePart) {
  const Vec3 from = fromBox.getCenter();
  const Vec3 to = from + vector;
  const Aabb inflated = shapePart.inflate(fromBox.getXsize() * 0.5 - 1.0e-7,
                                          fromBox.getYsize() * 0.5 - 1.0e-7,
                                          fromBox.getZsize() * 0.5 - 1.0e-7);
  if (inflated.contains(to) || inflated.contains(from))
    return true;
  return rayBox(from, to,
                {inflated.minX, inflated.minY, inflated.minZ, inflated.maxX,
                 inflated.maxY, inflated.maxZ});
}

// Matches BlockBehaviour.getEntityInsideCollisionShape (26.1) and all 5 vanilla
// block overrides:
// - EndPortalBlock (EndPortalBlock.java:34, 56-58): state.getShape (y in [6,12]/16)
// - TripWireBlock (TripWireBlock.java:43-44, 145-147): state.getShape
// - LavaCauldronBlock (LavaCauldronBlock.java:19-20, 42-44): cauldron + column(12, 4, 15)
// - LayeredCauldronBlock (LayeredCauldronBlock.java:42-44, 80-82): cauldron + column(12, 4, 6 + 3*level)
// - PowderSnowBlock (PowderSnowBlock.java:110-113): collisionShape(entity), else full cube
bool hasCustomEntityInsideShape(const BlockState &state) noexcept {
  const Block &b = state.block();
  return &b == &Blocks::END_PORTAL || &b == &Blocks::TRIPWIRE ||
         &b == &Blocks::LAVA_CAULDRON || &b == &Blocks::WATER_CAULDRON ||
         &b == &Blocks::POWDER_SNOW_CAULDRON || &b == &Blocks::POWDER_SNOW;
}

bool collidedWithEntityInsideShape(World &world, Pos pos,
                                   const BlockState &state,
                                   const Entity &entity, const Aabb &fromBox,
                                   Vec3 travel) {
  if (state.isAir())
    return false;
  if (!hasCustomEntityInsideShape(state)) {
    const Aabb cellBox{double(pos.x),     double(pos.y),     double(pos.z),
                       double(pos.x + 1), double(pos.y + 1), double(pos.z + 1)};
    return collidedAlongVector(fromBox, travel, cellBox);
  }
  const Block &b = state.block();
  VoxelShape shape;
  if (&b == &Blocks::END_PORTAL || &b == &Blocks::TRIPWIRE) {
    shape = outlineShape(state);
  } else if (&b == &Blocks::LAVA_CAULDRON) {
    shape = outlineShape(state);
    shape.push_back(ShapeBox{2.0, 4.0, 2.0, 14.0, 15.0, 14.0});
  } else if (&b == &Blocks::WATER_CAULDRON ||
             &b == &Blocks::POWDER_SNOW_CAULDRON) {
    shape = outlineShape(state);
    const int level =
        std::clamp(static_cast<int>(propertyValue(state, PropertyKind::Level, 1)),
                   1, 3);
    shape.push_back(ShapeBox{2.0, 4.0, 2.0, 14.0, 6.0 + 3.0 * level, 14.0});
  } else if (&b == &Blocks::POWDER_SNOW) {
    shape = collisionShape(world, pos, state, CollisionContext::of(&entity));
    if (shape.empty()) {
      const Aabb cellBox{double(pos.x),     double(pos.y),
                         double(pos.z),     double(pos.x + 1),
                         double(pos.y + 1), double(pos.z + 1)};
      return collidedAlongVector(fromBox, travel, cellBox);
    }
  }
  for (const ShapeBox &part : shape) {
    const Aabb partBox{double(pos.x) + part.x0 / 16.0,
                       double(pos.y) + part.y0 / 16.0,
                       double(pos.z) + part.z0 / 16.0,
                       double(pos.x) + part.x1 / 16.0,
                       double(pos.y) + part.y1 / 16.0,
                       double(pos.z) + part.z1 / 16.0};
    if (collidedAlongVector(fromBox, travel, partBox))
      return true;
  }
  return false;
}

void applyFluidEntityInside(const FluidState &fs,
                            InsideBlockEffectApplier &collector) {
  if (fs.isEmpty())
    return;
  if (fluidHasTag(fs.getType(), FluidTag::Lava)) {
    // Matches LavaFluid.entityInside (LavaFluid.java:117-121).
    collector.apply(InsideBlockEffectType::ClearFreeze);
    collector.apply(InsideBlockEffectType::LavaIgnite);
    collector.runAfter(InsideBlockEffectType::LavaIgnite,
                       [](Entity &e, World &w) { e.lavaHurt(w); });
  } else if (fluidHasTag(fs.getType(), FluidTag::Water)) {
    // Matches WaterFluid.entityInside (WaterFluid.java:87-90): only queues
    // Extinguish; fallDistance is cleared by updateFluidInteraction and the
    // fast-fall clipFallDamageResetting probe.
    collector.apply(InsideBlockEffectType::Extinguish);
  }
}

} // namespace

void StepBasedInsideBlockEffectApplier::advanceStep(int step) {
  if (lastStep_ != step) {
    lastStep_ = step;
    flushStep();
  }
}

void StepBasedInsideBlockEffectApplier::applyAndClear(Entity &entity,
                                                      World &world) {
  if (!hasAnyPending_) {
    lastStep_ = -1;
    return;
  }
  flushStep();
  hasAnyPending_ = false;
  for (const auto &pending : finalEffects_) {
    if (!entity.isAlive())
      break;
    if (pending.isBuiltin)
      applyBuiltinEffect(pending.builtin, entity, world);
    else if (pending.callback)
      pending.callback(entity, world);
  }
  finalEffects_.clear();
  lastStep_ = -1;
}

void StepBasedInsideBlockEffectApplier::apply(InsideBlockEffectType type) {
  hasAnyPending_ = true;
  effectsInStep_[static_cast<std::size_t>(type)] = true;
}

void StepBasedInsideBlockEffectApplier::runBefore(InsideBlockEffectType type,
                                                  Callback effect) {
  hasAnyPending_ = true;
  beforeEffectsInStep_[static_cast<std::size_t>(type)].push_back(
      std::move(effect));
}

void StepBasedInsideBlockEffectApplier::runAfter(InsideBlockEffectType type,
                                                 Callback effect) {
  hasAnyPending_ = true;
  afterEffectsInStep_[static_cast<std::size_t>(type)].push_back(
      std::move(effect));
}

void StepBasedInsideBlockEffectApplier::flushStep() {
  for (std::size_t i = 0; i < kTypeCount; ++i) {
    const auto type = static_cast<InsideBlockEffectType>(i);
    for (auto &cb : beforeEffectsInStep_[i])
      finalEffects_.push_back({false, type, std::move(cb)});
    beforeEffectsInStep_[i].clear();
    if (effectsInStep_[i]) {
      effectsInStep_[i] = false;
      finalEffects_.push_back({true, type, {}});
    }
    for (auto &cb : afterEffectsInStep_[i])
      finalEffects_.push_back({false, type, std::move(cb)});
    afterEffectsInStep_[i].clear();
  }
}

int Entity::checkInsideBlocksSegment(
    World &world, Vec3 from, Vec3 to, StepBasedInsideBlockEffectApplier &collector,
    phmap::flat_hash_set<std::uint64_t> &visitedBlocks, int maxIterations,
    const LocalSectionCache<2, 2, 2> &cache) {
  const Aabb deflated = dimensions_.makeBoundingBox(to).deflate(1.0e-5);
  const bool movedFar =
      (to - from).lengthSqr() > 0.9999900000002526 * 0.9999900000002526;
  int maxSeenIteration = 0;
  forEachBlockIntersectedBetween(
      from, to, deflated, [&](Pos pos, int iteration) -> bool {
        if (!isAlive() || iteration >= maxIterations)
          return false;
        maxSeenIteration = iteration;
        const BlockSection *sec = cache.sectionAt(pos.x, pos.y, pos.z);
        if (!sec || sec->hasOnlyAir())
          return true;
        const BlockState state = BlockState::fromId(
            sec->get(((pos.y & 15) << 8) | ((pos.z & 15) << 4) | (pos.x & 15)));
        const FluidState fs = resolveEntityFluidState(state);
        if (state.isAir() && fs.isEmpty())
          return true;

        const Aabb fromBox = dimensions_.makeBoundingBox(from);
        const Vec3 travel = to - from;

        const bool insideBlock = collidedWithEntityInsideShape(
            world, pos, state, *this, fromBox, travel);
        bool insideFluid = false;
        if (!fs.isEmpty()) {
          const float fh = tuff::fluidHeight(world, pos, fs);
          if (fh > 0.0f) {
            const Aabb fluidBox{double(pos.x),     double(pos.y),
                                double(pos.z),     double(pos.x + 1),
                                double(pos.y) + fh, double(pos.z + 1)};
            insideFluid = collidedAlongVector(fromBox, travel, fluidBox);
          }
        }
        if ((insideBlock || insideFluid) &&
            visitedBlocks.insert(packBlockPos(pos)).second) {
          if (insideBlock) {
            const bool isPrecise = movedFar || deflated.intersects(pos);
            collector.advanceStep(iteration);
            state.block().entityInside(world, pos, state, *this, collector,
                                       isPrecise);
          }
          if (insideFluid) {
            collector.advanceStep(iteration);
            applyFluidEntityInside(fs, collector);
          }
        }
        return true;
      });
  return maxSeenIteration + 1;
}

void Entity::applyEffectsFromBlocksList(
    World &world, const std::vector<Movement> &movements) {
  if (isRemoved() || noPhysics)
    return;
  const int posBlockX = floorToInt(position.x);
  const int posBlockZ = floorToInt(position.z);
  const int posCx = blockToSection(posBlockX);
  const int posCz = blockToSection(posBlockZ);
  const WorldChunk *posChunk = nullptr;
  if (!world.isLoaded(Pos{posBlockX, world.minY(), posBlockZ}, posChunk))
    return;
  if (onGround) {
    const Pos effectPos = getOnPosLegacy(world);
    const BlockState effectState =
        (blockToSection(effectPos.x) == posCx &&
         blockToSection(effectPos.z) == posCz)
            ? posChunk->getBlock(effectPos)
            : world.getBlock(effectPos);
    effectState.block().stepOn(world, effectPos, effectState, *this);
  }
  const int prevFireTicks = remainingFireTicks;
  if (movements.size() == 1 &&
      (movements[0].to - movements[0].from).lengthSqr() == 0.0) {
    const Vec3 posVec = movements[0].from;
    const Aabb fromBox = dimensions_.makeBoundingBox(posVec);
    const Aabb deflated = fromBox.deflate(1.0e-5);
    const int x0 = floorToInt(deflated.minX);
    const int y0 = floorToInt(deflated.minY);
    const int z0 = floorToInt(deflated.minZ);
    const int x1 = floorToInt(deflated.maxX);
    const int y1 = floorToInt(deflated.maxY);
    const int z1 = floorToInt(deflated.maxZ);
    const int yClamped0 = std::max(y0, world.minY());
    const int yClamped1 = std::min(y1, world.maxY() - 1);
    if (x0 <= x1 && yClamped0 <= yClamped1 && z0 <= z1) {
      auto processStationaryCell = [&](int x, int y, int z,
                                       const BlockState &state) {
        const FluidState fs = resolveEntityFluidState(state);
        const Pos pos{x, y, z};
        const bool insideBlock = collidedWithEntityInsideShape(
            world, pos, state, *this, fromBox, Vec3{});
        bool insideFluid = false;
        if (!fs.isEmpty()) {
          const float fh = tuff::fluidHeight(world, pos, fs);
          if (fh > 0.0f) {
            const Aabb fluidBox{double(x),      double(y),
                                double(z),      double(x + 1),
                                double(y) + fh, double(z + 1)};
            insideFluid = collidedAlongVector(fromBox, Vec3{}, fluidBox);
          }
        }
        if (insideBlock) {
          const bool isPrecise = deflated.intersects(pos);
          insideEffectCollector_.advanceStep(0);
          state.block().entityInside(world, pos, state, *this,
                                     insideEffectCollector_, isPrecise);
        }
        if (insideFluid) {
          insideEffectCollector_.advanceStep(0);
          applyFluidEntityInside(fs, insideEffectCollector_);
        }
      };

      if (x0 == x1 && yClamped0 == yClamped1 && z0 == z1 && isAlive()) {
        const int cx0 = blockToSection(x0);
        const int cz0 = blockToSection(z0);
        const WorldChunk *chunk =
            (cx0 == posCx && cz0 == posCz) ? posChunk : nullptr;
        if (!chunk)
          world.isLoaded(Pos{x0, yClamped0, z0}, chunk);
        if (chunk) {
          const BlockSection &sec =
              chunk->sections[static_cast<std::size_t>(
                  chunk->sectionIndex(yClamped0))];
          if (!sec.hasOnlyAir()) {
            const int cell =
                ((yClamped0 & 15) << 8) | ((z0 & 15) << 4) | (x0 & 15);
            const BlockState::Id stateId = sec.get(cell);
            if (stateId != 0) {
              const BlockState state = BlockState::fromId(stateId);
              if (!state.isAir())
                processStationaryCell(x0, yClamped0, z0, state);
            }
          }
        }
      } else {
        const int cx0 = blockToSection(x0);
        const int cz0 = blockToSection(z0);
        const int cx1 = blockToSection(x1);
        const int cz1 = blockToSection(z1);
        const bool smallSpan = (cx1 - cx0 <= 1) && (cz1 - cz0 <= 1);
        const WorldChunk *chunks[2][2]{};
        if (smallSpan) {
          for (int cx = cx0; cx <= cx1; ++cx) {
            for (int cz = cz0; cz <= cz1; ++cz) {
              const WorldChunk *c = nullptr;
              if (cx == posCx && cz == posCz)
                c = posChunk;
              else
                world.isLoaded(Pos{cx * 16, yClamped0, cz * 16}, c);
              chunks[cx - cx0][cz - cz0] = c;
            }
          }
        }
        int cachedCx = 0;
        int cachedCz = 0;
        bool hasCachedChunk = false;
        const WorldChunk *cachedChunk = nullptr;
        for (int x = x0; x <= x1 && isAlive(); ++x) {
          const int cx = blockToSection(x);
          for (int y = yClamped0; y <= yClamped1 && isAlive(); ++y) {
            for (int z = z0; z <= z1 && isAlive(); ++z) {
              const int cz = blockToSection(z);
              const WorldChunk *chunk = nullptr;
              if (smallSpan) {
                chunk = chunks[cx - cx0][cz - cz0];
              } else {
                if (!hasCachedChunk || cx != cachedCx || cz != cachedCz) {
                  cachedCx = cx;
                  cachedCz = cz;
                  hasCachedChunk = true;
                  if (cx == posCx && cz == posCz)
                    cachedChunk = posChunk;
                  else
                    world.isLoaded(Pos{x, y, z}, cachedChunk);
                }
                chunk = cachedChunk;
              }
              if (!chunk)
                continue;
              const BlockState state = chunk->getBlock(x, y, z);
              if (state.isAir())
                continue;
              processStationaryCell(x, y, z, state);
            }
          }
        }
      }
    }
  } else if (!movements.empty()) {
    const Aabb curBox = boundingBox();
    const double offMinX = curBox.minX - position.x;
    const double offMinY = curBox.minY - position.y;
    const double offMinZ = curBox.minZ - position.z;
    const double offMaxX = curBox.maxX - position.x;
    const double offMaxY = curBox.maxY - position.y;
    const double offMaxZ = curBox.maxZ - position.z;
    double minX = movements[0].from.x, maxX = minX;
    double minY = movements[0].from.y, maxY = minY;
    double minZ = movements[0].from.z, maxZ = minZ;
    for (const auto &mv : movements) {
      minX = std::min({minX, mv.from.x, mv.to.x});
      minY = std::min({minY, mv.from.y, mv.to.y});
      minZ = std::min({minZ, mv.from.z, mv.to.z});
      maxX = std::max({maxX, mv.from.x, mv.to.x});
      maxY = std::max({maxY, mv.from.y, mv.to.y});
      maxZ = std::max({maxZ, mv.from.z, mv.to.z});
    }
    const int x0 = floorToInt(minX + offMinX + 1.0e-5);
    const int y0 = floorToInt(minY + offMinY + 1.0e-5);
    const int z0 = floorToInt(minZ + offMinZ + 1.0e-5);
    const int x1 = floorToInt(maxX + offMaxX - 1.0e-5);
    const int y1 = floorToInt(maxY + offMaxY - 1.0e-5);
    const int z1 = floorToInt(maxZ + offMaxZ - 1.0e-5);
    const LocalSectionCache<2, 2, 2> cache(world, x0, y0, z0);
    if (!cache.isAllAirInBox(x0, y0, z0, x1, y1, z1)) {
      phmap::flat_hash_set<std::uint64_t> visitedBlocks;
      for (const auto &mv : movements) {
        Vec3 cur = mv.from;
        const Vec3 delta = mv.to - mv.from;
        int maxIter = 16;
        if (mv.axisDependentOriginalMovement.has_value() &&
            delta.lengthSqr() > 0.0) {
          const double dc[3] = {delta.x, delta.y, delta.z};
          for (int axis : axisStepOrder(*mv.axisDependentOriginalMovement)) {
            if (dc[axis] != 0.0) {
              Vec3 next = cur;
              if (axis == 0)
                next.x += dc[0];
              else if (axis == 1)
                next.y += dc[1];
              else
                next.z += dc[2];
              maxIter -= checkInsideBlocksSegment(world, cur, next,
                                                  insideEffectCollector_,
                                                  visitedBlocks, maxIter,
                                                  cache);
              cur = next;
            }
          }
        } else {
          maxIter -= checkInsideBlocksSegment(world, mv.from, mv.to,
                                              insideEffectCollector_,
                                              visitedBlocks, 16, cache);
        }
        if (maxIter <= 0) {
          checkInsideBlocksSegment(world, mv.to, mv.to, insideEffectCollector_,
                                   visitedBlocks, 1, cache);
        }
      }
    }
  }
  insideEffectCollector_.applyAndClear(*this, world);
  if (isInRain(world))
    clearFire();
  const bool wasIgnitedThisTick = remainingFireTicks > prevFireTicks;
  if (!isOnFire() && !wasIgnitedThisTick)
    remainingFireTicks = -getFireImmuneTicks();
}

void Entity::applyEffectsFromBlocks(World &world) {
  finalMovementsThisTick_.swap(movementThisTick_);
  movementThisTick_.clear();
  if (finalMovementsThisTick_.empty()) {
    finalMovementsThisTick_.push_back(Movement{oldPosition, position, std::nullopt});
  } else if ((finalMovementsThisTick_.back().to - position).lengthSqr() >
             9.9999994e-11) {
    finalMovementsThisTick_.push_back(
        Movement{finalMovementsThisTick_.back().to, position, std::nullopt});
  }
  applyEffectsFromBlocksList(world, finalMovementsThisTick_);
}

void Entity::applyEffectsFromBlocks(World &world, Vec3 from, Vec3 to) {
  applyEffectsFromBlocksList(world, {Movement{from, to, std::nullopt}});
}

void Entity::applyEffectsFromBlocksForLastMovements(World &world) {
  applyEffectsFromBlocksList(world, finalMovementsThisTick_);
}

} // namespace tuff
