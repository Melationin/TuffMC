#include "tuff/world/entity/mob/pathfinder_mob.hpp"
#include "tuff/world/entity/ai/util/random_pos.hpp"
#include "tuff/world/block/block.hpp"
#include "tuff/world/entity/ai/navigation/path_navigation.hpp"
#include "tuff/world/entity/ai/pathfinder/walk_node_evaluator.hpp"
#include "tuff/world/entity/mob_base.hpp"
#include "tuff/world/fluid/fluid.hpp"
#include "tuff/world/level/world.hpp"

#include <cmath>
#include <limits>
#include <numbers>

namespace tuff {

namespace {

double lerpDouble(double t, double a, double b) noexcept {
  return a + t * (b - a);
}

std::optional<Pos>
generateDefaultRandomPosTowardDirection(World &world, PathfinderMob &mob,
                                          int horizontalDist, bool restrict,
                                          Pos direction) {
  const Pos pos = RandomPos::generateRandomPosTowardDirection(
      mob, horizontalDist, mob.getRandom(), direction);
  if (!GoalUtils::isOutsideLimits(world, pos) &&
      !GoalUtils::isRestricted(restrict, mob, pos) &&
      !GoalUtils::isNotStable(world, mob.navigation(), pos) &&
      !GoalUtils::hasMalus(world, mob, pos)) {
    return pos;
  }
  return std::nullopt;
}

std::optional<Pos> generateLandRandomPosTowardDirection(
    World &world, PathfinderMob &mob, double horizontalDist, bool restrict,
    Pos direction) {
  const Pos pos = RandomPos::generateRandomPosTowardDirection(
      mob, horizontalDist, mob.getRandom(), direction);
  if (!GoalUtils::isOutsideLimits(world, pos) &&
      !GoalUtils::isRestricted(restrict, mob, pos) &&
      !GoalUtils::isNotStable(world, mob.navigation(), pos)) {
    return pos;
  }
  return std::nullopt;
}

std::optional<Vec3> getLandPosInDirection(World &world, PathfinderMob &mob,
                                          double minHorizontalDist,
                                          double maxHorizontalDist,
                                          int verticalDist, Vec3 dir,
                                          bool restrict) {
  return RandomPos::generateRandomPos(world, mob, [&]() -> std::optional<Pos> {
    const auto direction = RandomPos::generateRandomDirectionWithinRadians(
        mob.getRandom(), minHorizontalDist, maxHorizontalDist, verticalDist, 0,
        dir.x, dir.z, std::numbers::pi / 2.0);
    if (!direction) {
      return std::nullopt;
    }
    const auto pos = generateLandRandomPosTowardDirection(
        world, mob, maxHorizontalDist, restrict, *direction);
    return pos ? LandRandomPos::movePosUpOutOfSolid(world, mob, *pos)
               : std::nullopt;
  });
}

} // namespace

bool GoalUtils::hasGroundPathNavigation(const Mob &mob) {
  return mob.navigation().canNavigateGround();
}

bool GoalUtils::mobRestricted(const PathfinderMob &mob,
                              double horizontalDist) {
  if (!mob.hasHome()) {
    return false;
  }
  const Pos home = mob.homePosition();
  const Vec3 center{static_cast<double>(home.x) + 0.5,
                    static_cast<double>(home.y) + 0.5,
                    static_cast<double>(home.z) + 0.5};
  const double limit =
      static_cast<double>(mob.homeRadius()) + horizontalDist + 1.0;
  return (center - mob.position).lengthSqr() < limit * limit;
}

bool GoalUtils::isOutsideLimits(const World &world, Pos pos) {
  return pos.y < world.minY() || pos.y >= world.maxY();
}

bool GoalUtils::isRestricted(bool restrict, const PathfinderMob &mob, Pos pos) {
  return restrict && !mob.isWithinHome(pos);
}

bool GoalUtils::isRestricted(bool restrict, const PathfinderMob &mob,
                             Vec3 pos) {
  return restrict && !mob.isWithinHome(pos);
}

bool GoalUtils::isNotStable(World &world, const PathNavigation &navigation,
                            Pos pos) {
  return !navigation.isStableDestination(world, pos);
}

bool GoalUtils::isWater(const World &world, Pos pos) {
  return fluidHasTag(fluidStateOf(world.getBlock(pos)).getType(),
                     FluidTag::Water);
}

bool GoalUtils::hasMalus(World &world, const PathfinderMob &mob, Pos pos) {
  return mob.getPathfindingMalus(
             WalkNodeEvaluator::getPathTypeStatic(world, mob, pos)) != 0.0f;
}

bool GoalUtils::isSolid(const World &world, Pos pos) {
  return blocksMotion(world.getBlock(pos));
}

Pos RandomPos::generateRandomDirection(Random &random, int horizontalDist,
                                       int verticalDist) {
  const int xt = random.nextInt(2 * horizontalDist + 1) - horizontalDist;
  const int yt = random.nextInt(2 * verticalDist + 1) - verticalDist;
  const int zt = random.nextInt(2 * horizontalDist + 1) - horizontalDist;
  return Pos{xt, yt, zt};
}

std::optional<Pos> RandomPos::generateRandomDirectionWithinRadians(
    Random &random, double minHorizontalDist, double maxHorizontalDist,
    int verticalDist, int flyingHeight, double xDir, double zDir,
    double maxXzRadiansFromDir) {
  const double yRadiansCenter =
      std::atan2(zDir, xDir) - (std::numbers::pi / 2.0);
  const double yRadians =
      yRadiansCenter +
      (2.0 * static_cast<double>(random.nextFloat()) - 1.0) *
          maxXzRadiansFromDir;
  const double dist =
      lerpDouble(std::sqrt(random.nextDouble()), minHorizontalDist,
                 maxHorizontalDist) *
      std::numbers::sqrt2;
  const double xt = -dist * std::sin(yRadians);
  const double zt = dist * std::cos(yRadians);
  if (std::abs(xt) > maxHorizontalDist || std::abs(zt) > maxHorizontalDist) {
    return std::nullopt;
  }
  const int yt = random.nextInt(2 * verticalDist + 1) - verticalDist + flyingHeight;
  return Pos{static_cast<int>(std::floor(xt)), yt,
             static_cast<int>(std::floor(zt))};
}

Pos RandomPos::moveUpOutOfSolid(
    Pos pos, int maxY, const std::function<bool(Pos)> &solidityTester) {
  if (!solidityTester(pos)) {
    return pos;
  }
  Pos onGroundPos{pos.x, pos.y + 1, pos.z};
  while (onGroundPos.y <= maxY && solidityTester(onGroundPos)) {
    ++onGroundPos.y;
  }
  return onGroundPos;
}

Pos RandomPos::moveUpToAboveSolid(
    Pos pos, int aboveSolidAmount, int maxY,
    const std::function<bool(Pos)> &solidityTester) {
  if (!solidityTester(pos)) {
    return pos;
  }
  Pos mutablePos{pos.x, pos.y + 1, pos.z};
  while (mutablePos.y <= maxY && solidityTester(mutablePos)) {
    ++mutablePos.y;
  }
  const int firstNonSolidY = mutablePos.y;
  while (mutablePos.y <= maxY &&
         mutablePos.y - firstNonSolidY < aboveSolidAmount) {
    ++mutablePos.y;
    if (solidityTester(mutablePos)) {
      --mutablePos.y;
      break;
    }
  }
  return mutablePos;
}

std::optional<Vec3> RandomPos::generateRandomPos(
    World &world, PathfinderMob &mob,
    const std::function<std::optional<Pos>()> &posSupplier) {
  return generateRandomPos(posSupplier, [&world, &mob](Pos pos) -> double {
    return static_cast<double>(mob.getWalkTargetValue(world, pos));
  });
}

std::optional<Vec3> RandomPos::generateRandomPos(
    const std::function<std::optional<Pos>()> &posSupplier,
    const std::function<double(Pos)> &positionWeightFunction) {
  double bestWeight = -std::numeric_limits<double>::infinity();
  std::optional<Pos> bestPos;
  for (int i = 0; i < kRandomPosAttempts; ++i) {
    const std::optional<Pos> pos = posSupplier();
    if (pos.has_value()) {
      const double value = positionWeightFunction(*pos);
      if (value > bestWeight) {
        bestWeight = value;
        bestPos = pos;
      }
    }
  }
  if (!bestPos.has_value()) {
    return std::nullopt;
  }
  return Vec3{static_cast<double>(bestPos->x) + 0.5,
              static_cast<double>(bestPos->y),
              static_cast<double>(bestPos->z) + 0.5};
}

Pos RandomPos::generateRandomPosTowardDirection(const PathfinderMob &mob,
                                                double xzDist, Random &random,
                                                Pos direction) {
  double xt = static_cast<double>(direction.x);
  double zt = static_cast<double>(direction.z);
  if (mob.hasHome() && xzDist > 1.0) {
    const Pos center = mob.homePosition();
    if (mob.position.x > static_cast<double>(center.x)) {
      xt -= random.nextDouble() * xzDist / 2.0;
    } else {
      xt += random.nextDouble() * xzDist / 2.0;
    }
    if (mob.position.z > static_cast<double>(center.z)) {
      zt -= random.nextDouble() * xzDist / 2.0;
    } else {
      zt += random.nextDouble() * xzDist / 2.0;
    }
  }
  return Pos{static_cast<int>(std::floor(xt + mob.position.x)),
             static_cast<int>(std::floor(static_cast<double>(direction.y) +
                                         mob.position.y)),
             static_cast<int>(std::floor(zt + mob.position.z))};
}

std::optional<Vec3> DefaultRandomPos::getPos(World &world, PathfinderMob &mob,
                                             int horizontalDist,
                                             int verticalDist) {
  const bool restrict = GoalUtils::mobRestricted(mob, horizontalDist);
  return RandomPos::generateRandomPos(world, mob, [&]() -> std::optional<Pos> {
    const Pos direction = RandomPos::generateRandomDirection(
        mob.getRandom(), horizontalDist, verticalDist);
    return generateDefaultRandomPosTowardDirection(world, mob, horizontalDist,
                                                   restrict, direction);
  });
}

std::optional<Vec3> DefaultRandomPos::getPosTowards(World &world,
                                                    PathfinderMob &mob,
                                                    int horizontalDist,
                                                    int verticalDist,
                                                    Vec3 towardsPos,
                                                    double maxXzRadiansFromDir) {
  const Vec3 dir = towardsPos - mob.position;
  const bool restrict = GoalUtils::mobRestricted(mob, horizontalDist);
  return RandomPos::generateRandomPos(world, mob, [&]() -> std::optional<Pos> {
    const auto direction = RandomPos::generateRandomDirectionWithinRadians(
        mob.getRandom(), 0.0, horizontalDist, verticalDist, 0, dir.x, dir.z,
        maxXzRadiansFromDir);
    return direction
               ? generateDefaultRandomPosTowardDirection(
                     world, mob, horizontalDist, restrict, *direction)
               : std::nullopt;
  });
}

std::optional<Vec3> DefaultRandomPos::getPosAway(World &world,
                                                 PathfinderMob &mob,
                                                 int horizontalDist,
                                                 int verticalDist,
                                                 Vec3 avoidPos) {
  const Vec3 dirAway = mob.position - avoidPos;
  const bool restrict = GoalUtils::mobRestricted(mob, horizontalDist);
  return RandomPos::generateRandomPos(world, mob, [&]() -> std::optional<Pos> {
    const auto direction = RandomPos::generateRandomDirectionWithinRadians(
        mob.getRandom(), 0.0, horizontalDist, verticalDist, 0, dirAway.x,
        dirAway.z, std::numbers::pi / 2.0);
    return direction
               ? generateDefaultRandomPosTowardDirection(
                     world, mob, horizontalDist, restrict, *direction)
               : std::nullopt;
  });
}

std::optional<Vec3> LandRandomPos::getPos(World &world, PathfinderMob &mob,
                                          int horizontalDist,
                                          int verticalDist) {
  return getPos(world, mob, horizontalDist, verticalDist,
                [&world, &mob](Pos pos) -> double {
                  return static_cast<double>(
                      mob.getWalkTargetValue(world, pos));
                });
}

std::optional<Vec3> LandRandomPos::getPos(
    World &world, PathfinderMob &mob, int horizontalDist, int verticalDist,
    const std::function<double(Pos)> &positionWeight) {
  const bool restrict = GoalUtils::mobRestricted(mob, horizontalDist);
  return RandomPos::generateRandomPos(
      [&]() -> std::optional<Pos> {
        const Pos direction = RandomPos::generateRandomDirection(
            mob.getRandom(), horizontalDist, verticalDist);
        const auto pos = generateLandRandomPosTowardDirection(
            world, mob, horizontalDist, restrict, direction);
        return pos ? movePosUpOutOfSolid(world, mob, *pos) : std::nullopt;
      },
      positionWeight);
}

std::optional<Vec3> LandRandomPos::getPosTowards(World &world,
                                                 PathfinderMob &mob,
                                                 int horizontalDist,
                                                 int verticalDist,
                                                 Vec3 towardsPos) {
  const Vec3 dir = towardsPos - mob.position;
  const bool restrict = GoalUtils::mobRestricted(mob, horizontalDist);
  return getLandPosInDirection(world, mob, 0.0, horizontalDist, verticalDist,
                               dir, restrict);
}

std::optional<Vec3> LandRandomPos::getPosAway(World &world, PathfinderMob &mob,
                                              int horizontalDist,
                                              int verticalDist, Vec3 avoidPos) {
  return getPosAway(world, mob, 0.0, horizontalDist, verticalDist, avoidPos);
}

std::optional<Vec3> LandRandomPos::getPosAway(
    World &world, PathfinderMob &mob, double minHorizontalDist,
    double maxHorizontalDist, int verticalDist, Vec3 avoidPos) {
  Vec3 dirAway = mob.position - avoidPos;
  if (dirAway.lengthSqr() == 0.0) {
    dirAway = Vec3{mob.getRandom().nextDouble() - 0.5, 0.0,
                   mob.getRandom().nextDouble() - 0.5};
  }
  const bool restrict = GoalUtils::mobRestricted(mob, maxHorizontalDist);
  return getLandPosInDirection(world, mob, minHorizontalDist, maxHorizontalDist,
                               verticalDist, dirAway, restrict);
}

std::optional<Pos> LandRandomPos::movePosUpOutOfSolid(World &world,
                                                      PathfinderMob &mob,
                                                      Pos pos) {
  pos = RandomPos::moveUpOutOfSolid(pos, world.maxY() - 1, [&world](Pos p) {
    return GoalUtils::isSolid(world, p);
  });
  return !GoalUtils::isWater(world, pos) && !GoalUtils::hasMalus(world, mob, pos)
             ? std::optional<Pos>{pos}
             : std::nullopt;
}

} // namespace tuff
