#include "tuff/world/entity/mob/pathfinder_mob.hpp"
#include "tuff/world/entity/ai/goal/water_goals.hpp"

#include "tuff/world/block/block.hpp"
#include "tuff/world/entity/ai/util/random_pos.hpp"
#include "tuff/world/entity/mob_base.hpp"
#include "tuff/world/fluid/fluid.hpp"
#include "tuff/world/level/world.hpp"

#include <cmath>
#include <numbers>

namespace tuff {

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
  return targetPos;
}

// ===========================================================================
// TryFindWaterGoal
// ===========================================================================

TryFindWaterGoal::TryFindWaterGoal(PathfinderMob &mob) : mob_(mob) {}

bool TryFindWaterGoal::canUse(World &world) {
  return mob_.onGround &&
         !fluidHasTag(fluidStateOf(world.getBlock(mob_.blockPosition())).getType(),
                      FluidTag::Water);
}

void TryFindWaterGoal::start(World &world) {
  const Vec3 &position = mob_.position;
  const int minX = static_cast<int>(std::floor(position.x - 2.0));
  const int maxX = static_cast<int>(std::floor(position.x + 2.0));
  const int minY = static_cast<int>(std::floor(position.y - 2.0));
  const int maxY = mob_.blockPosition().y;
  const int minZ = static_cast<int>(std::floor(position.z - 2.0));
  const int maxZ = static_cast<int>(std::floor(position.z + 2.0));
  // BlockPos.betweenClosed visits X first, then Y, then Z.
  for (int z = minZ; z <= maxZ; ++z) {
    for (int y = minY; y <= maxY; ++y) {
      for (int x = minX; x <= maxX; ++x) {
        const Pos probe{x, y, z};
        if (fluidHasTag(fluidStateOf(world.getBlock(probe)).getType(),
                        FluidTag::Water)) {
          mob_.moveControl().setWantedPosition(static_cast<double>(x),
                                              static_cast<double>(y),
                                              static_cast<double>(z), 1.0);
          return;
        }
      }
    }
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

  // BlockPos.betweenClosed advances X first, then Y, then Z.
  for (int z = minZ; z <= maxZ; ++z) {
    for (int y = minY; y <= maxY; ++y) {
      for (int x = minX; x <= maxX; ++x) {
        if (givesAir(world, Pos{x, y, z})) {
          mob_.navigation().moveTo(world, x, y + 1, z, 1.0);
          return;
        }
      }
    }
  }

  const Pos mobPos = mob_.blockPosition();
  mob_.navigation().moveTo(world, mobPos.x, maxY + 1, mobPos.z, 1.0);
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

} // namespace tuff
