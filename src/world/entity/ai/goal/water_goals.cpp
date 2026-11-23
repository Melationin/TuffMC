#include "redstone/world/entity/ai/goal/water_goals.hpp"

#include "redstone/world/block/block.hpp"
#include "redstone/world/entity/ai/util/random_pos.hpp"
#include "redstone/world/entity/mob.hpp"
#include "redstone/world/fluid/fluid.hpp"
#include "redstone/world/level/engine.hpp"

#include <cmath>
#include <limits>
#include <numbers>

namespace redstone {

namespace {

bool isSwimmableWaterPos(const World &world, Pos pos) {
  const BlockState state = world.getBlock(pos);
  const Block &block = state.block();
  if (block.isDoor() || block.isMovingPiston()) {
    return false;
  }
  return fluidHasTag(fluidStateOf(state).getType(), FluidTag::Water) &&
         stateCollisionKindId(state.id()) != BlockCollisionKind::FullCube;
}

bool isSwimmableWaterVec(const World &world, const Vec3 &vec) {
  const Pos pos{static_cast<int>(std::floor(vec.x)),
                static_cast<int>(std::floor(vec.y)),
                static_cast<int>(std::floor(vec.z))};
  return isSwimmableWaterPos(world, pos);
}

void applyRelativeMovement(Mob &mob, float amount, Vec3 input) {
  const double lenSqr = input.lengthSqr();
  if (lenSqr < 1.0e-7) {
    return;
  }
  const Vec3 normalized =
      lenSqr > 1.0 ? input * (1.0 / std::sqrt(lenSqr)) : input;
  const Vec3 scaled = normalized * static_cast<double>(amount);
  const double rad = static_cast<double>(mob.yaw) * (std::numbers::pi / 180.0);
  const double sinYaw = std::sin(rad);
  const double cosYaw = std::cos(rad);
  mob.deltaMovement.x += scaled.x * cosYaw - scaled.z * sinYaw;
  mob.deltaMovement.y += scaled.y;
  mob.deltaMovement.z += scaled.z * cosYaw + scaled.x * sinYaw;
}

} // namespace

// ===========================================================================
// RandomSwimmingGoal
// ===========================================================================

RandomSwimmingGoal::RandomSwimmingGoal(PathfinderMob &mob,
                                       double speedModifier, int interval)
    : RandomStrollGoal(mob, speedModifier, interval) {}

std::optional<Vec3> RandomSwimmingGoal::getPosition(World &world) {
  std::optional<Vec3> targetPos = DefaultRandomPos::getPos(world, mob_, 10, 7);
  int count = 0;
  while (targetPos.has_value() && !isSwimmableWaterVec(world, *targetPos) &&
         count++ < 10) {
    targetPos = DefaultRandomPos::getPos(world, mob_, 10, 7);
  }
  if (targetPos.has_value() && isSwimmableWaterVec(world, *targetPos)) {
    return targetPos;
  }

  // 若 `DefaultRandomPos` 因水体惩罚或局部地形未命中，回退到随机水下偏移采样。
  const bool restrict = GoalUtils::mobRestricted(mob_, 10);
  const std::optional<Vec3> fallback = RandomPos::generateRandomPos(
      world, mob_, [&]() -> std::optional<Pos> {
        const Pos dir = RandomPos::generateRandomDirection(world.random, 10, 7);
        const Pos candidate = RandomPos::generateRandomPosTowardDirection(
            mob_, 10.0, world.random, dir);
        if (GoalUtils::isOutsideLimits(world, candidate) ||
            GoalUtils::isRestricted(restrict, mob_, candidate) ||
            GoalUtils::isNotStable(world, mob_.navigation(), candidate) ||
            !isSwimmableWaterPos(world, candidate)) {
          return std::nullopt;
        }
        return candidate;
      });
  return fallback.has_value() ? fallback : targetPos;
}

// ===========================================================================
// TryFindWaterGoal
// ===========================================================================

TryFindWaterGoal::TryFindWaterGoal(PathfinderMob &mob) : mob_(mob) {
  setFlags(Goal::Flag::Move);
}

bool TryFindWaterGoal::canUse(World &world) {
  return mob_.onGround && !mob_.isInWater() &&
         !fluidHasTag(fluidStateOf(world.getBlock(mob_.blockPosition())).getType(),
                      FluidTag::Water);
}

void TryFindWaterGoal::start(World &world) {
  const Pos center = mob_.blockPosition();
  std::optional<Pos> bestWaterPos;
  double bestDistSqr = std::numeric_limits<double>::max();

  for (int dy = -2; dy <= 2; ++dy) {
    for (int dx = -2; dx <= 2; ++dx) {
      for (int dz = -2; dz <= 2; ++dz) {
        const Pos probe{center.x + dx, center.y + dy, center.z + dz};
        if (fluidHasTag(fluidStateOf(world.getBlock(probe)).getType(),
                        FluidTag::Water)) {
          const double dSqr = static_cast<double>(dx * dx + dy * dy + dz * dz);
          if (dSqr < bestDistSqr) {
            bestDistSqr = dSqr;
            bestWaterPos = probe;
          }
        }
      }
    }
  }

  if (bestWaterPos.has_value()) {
    mob_.moveControl().setWantedPosition(static_cast<double>(bestWaterPos->x),
                                         static_cast<double>(bestWaterPos->y),
                                         static_cast<double>(bestWaterPos->z),
                                         1.0);
  }
}

// ===========================================================================
// BreathAirGoal
// ===========================================================================

BreathAirGoal::BreathAirGoal(PathfinderMob &mob) : mob_(mob) {
  setFlags(Goal::Flag::Move | Goal::Flag::Look);
}

bool BreathAirGoal::canUse(World &world) {
  (void)world;
  return mob_.airSupply() < kBreathAirThreshold;
}

bool BreathAirGoal::canContinueToUse(World &world) { return canUse(world); }

void BreathAirGoal::start(World &world) {
  findAirPosition(world);
  mob_.navigation().stop();
}

void BreathAirGoal::tick(World &world) {
  findAirPosition(world);
  applyRelativeMovement(mob_, 0.02f, Vec3{mob_.xxa, mob_.yya, mob_.zza});
  mob_.move(world, MoverType::Self, mob_.deltaMovement);
}

void BreathAirGoal::findAirPosition(World &world) {
  const int minX = static_cast<int>(std::floor(mob_.position.x - 1.0));
  const int maxX = static_cast<int>(std::floor(mob_.position.x + 1.0));
  const int minY = mob_.blockPosition().y;
  const int maxY = static_cast<int>(std::floor(mob_.position.y + 8.0));
  const int minZ = static_cast<int>(std::floor(mob_.position.z - 1.0));
  const int maxZ = static_cast<int>(std::floor(mob_.position.z + 1.0));

  std::optional<Pos> destinationPos;
  double bestDistSqr = std::numeric_limits<double>::max();
  for (int y = minY; y <= maxY; ++y) {
    for (int x = minX; x <= maxX; ++x) {
      for (int z = minZ; z <= maxZ; ++z) {
        const Pos probe{x, y, z};
        if (givesAir(world, probe)) {
          const double dx = static_cast<double>(x) + 0.5 - mob_.position.x;
          const double dy = static_cast<double>(y) - mob_.position.y;
          const double dz = static_cast<double>(z) + 0.5 - mob_.position.z;
          const double dSqr = dx * dx + dy * dy + dz * dz;
          if (dSqr < bestDistSqr) {
            bestDistSqr = dSqr;
            destinationPos = probe;
          }
        }
      }
    }
  }

  if (!destinationPos.has_value()) {
    destinationPos = Pos{static_cast<int>(std::floor(mob_.position.x)),
                         static_cast<int>(std::floor(mob_.position.y + 8.0)),
                         static_cast<int>(std::floor(mob_.position.z))};
  }

  mob_.navigation().moveTo(world, static_cast<double>(destinationPos->x),
                           static_cast<double>(destinationPos->y + 1),
                           static_cast<double>(destinationPos->z), 1.0);
}

bool BreathAirGoal::givesAir(const World &world, Pos pos) {
  const BlockState state = world.getBlock(pos);
  const FluidState fluid = fluidStateOf(state);
  const bool airOrBubble = fluid.isEmpty() || state.is(Blocks::BUBBLE_COLUMN);
  const bool pathfindableLand =
      !blocksMotion(state) &&
      stateCollisionKindId(state.id()) != BlockCollisionKind::FullCube;
  return airOrBubble && pathfindableLand;
}

} // namespace redstone
