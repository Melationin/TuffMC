#include "tuff/world/entity/mob/bee.hpp"

#include "tuff/world/block/block.hpp"
#include "tuff/world/block/block_tags.hpp"
#include "tuff/world/block/entity/block_entity.hpp"
#include "tuff/world/block/entity/storage_entities.hpp"
#include "tuff/world/entity/ai/control/smooth_swimming_move_control.hpp"
#include "tuff/world/entity/ai/goal/animal_goals.hpp"
#include "tuff/world/entity/ai/goal/combat_goals.hpp"
#include "tuff/world/entity/ai/goal/common_goals.hpp"
#include "tuff/world/entity/ai/goal/target_goals.hpp"
#include "tuff/world/entity/ai/pathfinder/walk_node_evaluator.hpp"
#include "tuff/world/entity/ai/util/random_pos.hpp"
#include "tuff/world/entity/entity_codec.hpp"
#include "tuff/world/entity/player.hpp"
#include "tuff/world/item/enchantment.hpp"
#include "tuff/world/item/item.hpp"
#include "tuff/world/level/gameevent/game_event.hpp"
#include "tuff/world/level/level_effects.hpp"
#include "tuff/world/level/poi.hpp"
#include "tuff/world/level/world.hpp"
#include "world/entity/entity_nbt_helpers.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <numbers>
#include <set>
#include <string>
#include <utility>
#include <vector>

namespace tuff {
namespace {

constexpr double kPi = std::numbers::pi;

bool isBeesStayInHiveWeatherOrNight(const World &world) {
  if (world.canHaveWeather() &&
      (world.isRaining() || world.weather().raining ||
       world.isThundering() || world.weather().thundering)) {
    return true;
  }
  if (!world.dimension().hasFixedTime && world.dimension().hasSkyLight) {
    const std::int64_t dayTicks = ((world.dayTime() % 24000) + 24000) % 24000;
    if (dayTicks >= 12542 && dayTicks < 23460) {
      return true;
    }
    if (!world.isRaining() && !world.isThundering() && world.skyDarken >= 4) {
      return true;
    }
  }
  return false;
}

std::optional<Vec3> findAirRandomPosTowards(World &world, PathfinderMob &mob,
                                            int horizontalDist,
                                            int verticalDist, int flyingHeight,
                                            Vec3 targetPos,
                                            double maxAngleRad) {
  const Vec3 dir = targetPos - mob.position;
  const bool restrict = GoalUtils::mobRestricted(mob, horizontalDist);
  return RandomPos::generateRandomPos(world, mob, [&]() -> std::optional<Pos> {
    const std::optional<Pos> direction =
        RandomPos::generateRandomDirectionWithinRadians(
            world.random, 0.0, static_cast<double>(horizontalDist),
            verticalDist, flyingHeight, dir.x, dir.z, maxAngleRad);
    if (!direction.has_value()) {
      return std::nullopt;
    }
    Pos pos = RandomPos::generateRandomPosTowardDirection(
        mob, static_cast<double>(horizontalDist), world.random, *direction);
    if (GoalUtils::isOutsideLimits(world, pos) ||
        GoalUtils::isRestricted(restrict, mob, pos)) {
      return std::nullopt;
    }
    pos = RandomPos::moveUpOutOfSolid(
        pos, world.maxY(), [&](Pos p) { return GoalUtils::isSolid(world, p); });
    if (GoalUtils::hasMalus(world, mob, pos)) {
      return std::nullopt;
    }
    return pos;
  });
}

std::optional<Vec3> findHoverRandomPos(World &world, PathfinderMob &mob,
                                       int horizontalDist, int verticalDist,
                                       double xDir, double zDir,
                                       double maxAngleRad, int maxAboveSolid,
                                       int minAboveSolid) {
  const bool restrict = GoalUtils::mobRestricted(mob, horizontalDist);
  return RandomPos::generateRandomPos(world, mob, [&]() -> std::optional<Pos> {
    const std::optional<Pos> direction =
        RandomPos::generateRandomDirectionWithinRadians(
            world.random, 0.0, static_cast<double>(horizontalDist),
            verticalDist, 0, xDir, zDir, maxAngleRad);
    if (!direction.has_value()) {
      return std::nullopt;
    }
    Pos pos = RandomPos::generateRandomPosTowardDirection(
        mob, static_cast<double>(horizontalDist), world.random, *direction);
    if (GoalUtils::isOutsideLimits(world, pos) ||
        GoalUtils::isRestricted(restrict, mob, pos)) {
      return std::nullopt;
    }
    const int span = std::max(1, maxAboveSolid - minAboveSolid + 1);
    const int aboveSolid = world.random.nextInt(span) + minAboveSolid;
    pos = RandomPos::moveUpToAboveSolid(
        pos, aboveSolid, world.maxY(),
        [&](Pos p) { return GoalUtils::isSolid(world, p); });
    if (GoalUtils::isWater(world, pos) || GoalUtils::hasMalus(world, mob, pos)) {
      return std::nullopt;
    }
    return pos;
  });
}

std::optional<Vec3> findAirAndWaterRandomPos(World &world, PathfinderMob &mob,
                                             int horizontalDist,
                                             int verticalDist, int yOffset,
                                             double xDir, double zDir,
                                             double maxAngleRad) {
  const bool restrict = GoalUtils::mobRestricted(mob, horizontalDist);
  return RandomPos::generateRandomPos(world, mob, [&]() -> std::optional<Pos> {
    const std::optional<Pos> direction =
        RandomPos::generateRandomDirectionWithinRadians(
            world.random, 0.0, static_cast<double>(horizontalDist),
            verticalDist, yOffset, xDir, zDir, maxAngleRad);
    if (!direction.has_value()) {
      return std::nullopt;
    }
    Pos pos = RandomPos::generateRandomPosTowardDirection(
        mob, static_cast<double>(horizontalDist), world.random, *direction);
    if (GoalUtils::isOutsideLimits(world, pos) ||
        GoalUtils::isRestricted(restrict, mob, pos)) {
      return std::nullopt;
    }
    if (GoalUtils::hasMalus(world, mob, pos)) {
      return std::nullopt;
    }
    return pos;
  });
}

std::vector<Pos> withinManhattanSorted(Pos center, int range) {
  std::vector<Pos> result;
  const int side = 2 * range + 1;
  result.reserve(static_cast<std::size_t>(side * side * side));
  for (int dx = -range; dx <= range; ++dx) {
    for (int dy = -range; dy <= range; ++dy) {
      for (int dz = -range; dz <= range; ++dz) {
        if (std::abs(dx) + std::abs(dy) + std::abs(dz) <= range * 3) {
          result.push_back(Pos{center.x + dx, center.y + dy, center.z + dz});
        }
      }
    }
  }
  std::stable_sort(result.begin(), result.end(), [&](const Pos &a, const Pos &b) {
    const int da = std::abs(a.x - center.x) + std::abs(a.y - center.y) +
                   std::abs(a.z - center.z);
    const int db = std::abs(b.x - center.x) + std::abs(b.y - center.y) +
                   std::abs(b.z - center.z);
    if (da != db) {
      return da < db;
    }
    if (a.y != b.y) {
      return a.y < b.y;
    }
    if (a.x != b.x) {
      return a.x < b.x;
    }
    return a.z < b.z;
  });
  return result;
}

void stripIgnoredBeeTag(nbt::Tag &tag, std::string_view key) {
  if (tag.compound.erase(std::string(key)) > 0) {
    auto &order = tag.compoundOrder;
    order.erase(std::remove(order.begin(), order.end(), key), order.end());
  }
}

void stripIgnoredBeeTags(nbt::Tag &entityData) {
  static constexpr std::array<std::string_view, 27> kIgnoredTags{{
      "Air",
      "drop_chances",
      "equipment",
      "Brain",
      "CanPickUpLoot",
      "DeathTime",
      "fall_distance",
      "FallFlying",
      "Fire",
      "HurtByTimestamp",
      "HurtTime",
      "LeftHanded",
      "Motion",
      "NoGravity",
      "OnGround",
      "PortalCooldown",
      "Pos",
      "Rotation",
      "sleeping_pos",
      "CannotEnterHiveTicks",
      "TicksSincePollination",
      "CropsGrownSincePollination",
      "hive_pos",
      "Passengers",
      "Leashed",
      "leash",
      "UUID",
  }};
  for (std::string_view key : kIgnoredTags) {
    stripIgnoredBeeTag(entityData, key);
  }
}

// ===========================================================================
// FlyNodeEvaluator & BeeFlyingPathNavigation
// ===========================================================================

class BeeFlyNodeEvaluator final : public WalkNodeEvaluator {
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
    if (blockPathType == PathType::OPEN &&
        y >= context.level().minY() + 1) {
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
    const PathType pt =
        getPathTypeOfMob(*currentContext_, x, y, z, *mob_);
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

class BeeFlyingPathNavigation final : public PathNavigation {
public:
  explicit BeeFlyingPathNavigation(Bee &bee) : PathNavigation(bee), bee_(bee) {
    ensurePathFinder();
  }

  bool isStableDestination(World &world, Pos pos) const override {
    return !world.getBlock(pos.relative(Direction::Down)).isAir();
  }

  bool canNavigateGround() const noexcept override { return false; }

  std::unique_ptr<Path> createPath(World &world, const Entity &target,
                                   int accuracy) override {
    return PathNavigation::createPath(world, target.blockPosition(), accuracy);
  }

  void tick(World &world) override {
    if (!bee_.isPollinating()) {
      PathNavigation::tick(world);
    }
  }

protected:
  std::unique_ptr<PathFinder> createPathFinder(int maxVisitedNodes) override {
    auto evaluator = std::make_unique<BeeFlyNodeEvaluator>();
    evaluator->setCanPassDoors(false);
    evaluator->setCanFloat(false);
    nodeEvaluator_ = evaluator.get();
    return std::make_unique<PathFinder>(std::move(evaluator), maxVisitedNodes);
  }

  bool canUpdatePath() const override {
    return (canFloat() && (mob_.isInWater() || mob_.isInLava())) ||
           !mob_.isPassenger();
  }

  Vec3 getTempMobPos(World &world) const override {
    (void)world;
    return mob_.position;
  }

  double getGroundY(World &world, const Vec3 &target) const override {
    (void)world;
    return target.y;
  }

private:
  Bee &bee_;
};

class BeeLookControl final : public LookControl {
public:
  explicit BeeLookControl(Bee &bee) : LookControl(bee), bee_(bee) {}

  void tick(World &world) override {
    if (!bee_.isAngry()) {
      LookControl::tick(world);
    }
  }

protected:
  bool resetXRotOnTick() const override { return !bee_.isPollinating(); }

private:
  Bee &bee_;
};

// ===========================================================================
// Bee AI Goals
// ===========================================================================

class BaseBeeGoal : public Goal {
public:
  explicit BaseBeeGoal(Bee &bee) : bee_(bee) {}

  virtual bool canBeeUse(World &world) = 0;
  virtual bool canBeeContinueToUse(World &world) = 0;

  bool canUse(World &world) override {
    return !bee_.isAngry() && canBeeUse(world);
  }

  bool canContinueToUse(World &world) override {
    return !bee_.isAngry() && canBeeContinueToUse(world);
  }

protected:
  Bee &bee_;
};

class BeeAttackGoal final : public MeleeAttackGoal {
public:
  BeeAttackGoal(Bee &bee, double speedModifier, bool followingTargetEvenIfNotSeen)
      : MeleeAttackGoal(bee, speedModifier, followingTargetEvenIfNotSeen),
        bee_(bee) {}

  bool canUse(World &world) override {
    return bee_.isAngry() && !bee_.hasStung() && MeleeAttackGoal::canUse(world);
  }

  bool canContinueToUse(World &world) override {
    return bee_.isAngry() && !bee_.hasStung() &&
           MeleeAttackGoal::canContinueToUse(world);
  }

private:
  Bee &bee_;
};

class BeeHurtByOtherGoal final : public HurtByTargetGoal {
public:
  explicit BeeHurtByOtherGoal(Bee &bee) : HurtByTargetGoal(bee), bee_(bee) {}

  bool canContinueToUse(World &world) override {
    return bee_.isAngry() && HurtByTargetGoal::canContinueToUse(world);
  }

  void start(World &world) override {
    HurtByTargetGoal::start(world);
    alertOthers(world);
  }

private:
  void alertOthers(World &world) {
    const auto attacker = mob_.lastHurtByMob();
    if (!attacker) {
      return;
    }
    const double followDist = getFollowDistance();
    const Aabb area = mob_.boundingBox().inflate(followDist, 10.0, followDist);
    for (Entity *ent : world.entitiesIn(area)) {
      if (!ent || ent == &bee_ || ent->isRemoved()) {
        continue;
      }
      auto *otherBee = dynamic_cast<Bee *>(ent);
      if (!otherBee || !otherBee->isAlive() || otherBee->getTarget() != nullptr) {
        continue;
      }
      if (otherBee->hasLineOfSight(world, *attacker)) {
        otherBee->setPersistentAngerTarget(attacker.get());
        otherBee->startPersistentAngerTimer(world);
      }
    }
  }

  Bee &bee_;
};

class BeeEnterHiveGoal final : public BaseBeeGoal {
public:
  explicit BeeEnterHiveGoal(Bee &bee) : BaseBeeGoal(bee) {}

  bool canBeeUse(World &world) override {
    if (bee_.hivePos().has_value() && bee_.wantsToEnterHive(world) &&
        bee_.closerToCenterThan(*bee_.hivePos(),
                                static_cast<double>(Bee::kHiveCloseEnoughDistance))) {
      if (auto hive = world.getBlockEntity<BeehiveBlockEntity>(*bee_.hivePos())) {
        if (hive->bees.size() < BeehiveBlockEntity::kMaxOccupants) {
          return true;
        }
        bee_.setHivePos(std::nullopt);
      }
    }
    return false;
  }

  bool canBeeContinueToUse(World &world) override {
    (void)world;
    return false;
  }

  void start(World &world) override { (void)bee_.enterHive(world); }
};

} // namespace

class BeeGoToHiveGoal final : public BaseBeeGoal {
public:
  static constexpr int kMaxTravellingTicks = 2400;
  static constexpr int kMaxBlacklistedTargets = 3;
  static constexpr int kTicksBeforeHiveDrop = 60;

  explicit BeeGoToHiveGoal(Bee &bee) : BaseBeeGoal(bee) {
    setFlags(Goal::Flag::Move);
  }

  bool canBeeUse(World &world) override {
    if (!bee_.hivePos_.has_value()) {
      return false;
    }
    const Pos target = *bee_.hivePos_;
    return !bee_.isTooFarAway(target) && !bee_.hasHome() &&
           bee_.wantsToEnterHive(world) && !hasReachedTarget(target) &&
           world.hasBlockTag(world.getBlock(target), "minecraft:beehives")
               .value_or(false);
  }

  bool canBeeContinueToUse(World &world) override { return canBeeUse(world); }

  void start(World &world) override {
    (void)world;
    bee_.goToHiveTravellingTicks_ = 0;
    ticksStuck_ = 0;
  }

  void stop(World &world) override {
    (void)world;
    bee_.goToHiveTravellingTicks_ = 0;
    ticksStuck_ = 0;
    bee_.navigation().stop();
    bee_.navigation().resetMaxVisitedNodesMultiplier();
    lastPath_.reset();
  }

  bool requiresUpdateEveryTick() const override { return true; }

  void tick(World &world) override {
    if (!bee_.hivePos_.has_value()) {
      return;
    }
    const Pos target = *bee_.hivePos_;
    ++bee_.goToHiveTravellingTicks_;
    if (bee_.goToHiveTravellingTicks_ > adjustedTickDelay(kMaxTravellingTicks)) {
      dropAndBlacklistHive();
      return;
    }
    if (!bee_.navigation().isInProgress()) {
      if (!bee_.closerThan(target, 16)) {
        if (bee_.isTooFarAway(target)) {
          bee_.dropHive();
        } else {
          bee_.pathfindRandomlyTowards(world, target);
        }
      } else {
        const bool canReach = pathfindDirectlyTowards(world, target);
        if (!canReach) {
          dropAndBlacklistHive();
        } else if (const Path *curPath = bee_.navigation().getPath()) {
          if (lastPath_ && curPath->sameAs(lastPath_.get())) {
            ++ticksStuck_;
            if (ticksStuck_ > kTicksBeforeHiveDrop) {
              bee_.dropHive();
              ticksStuck_ = 0;
            }
          } else {
            lastPath_ = std::make_unique<Path>(curPath->copy());
          }
        }
      }
    }
  }

private:
  bool pathfindDirectlyTowards(World &world, Pos targetPos) {
    const int closeEnough = bee_.closerThan(targetPos, 3) ? 1 : 2;
    bee_.navigation().setMaxVisitedNodesMultiplier(10.0f);
    bee_.navigation().moveTo(world, static_cast<double>(targetPos.x),
                             static_cast<double>(targetPos.y),
                             static_cast<double>(targetPos.z), closeEnough, 1.0);
    const Path *path = bee_.navigation().getPath();
    return path != nullptr && path->canReach();
  }

  void blacklistTarget(Pos targetPos) {
    bee_.blacklistedHives_.push_back(targetPos);
    while (bee_.blacklistedHives_.size() > kMaxBlacklistedTargets) {
      bee_.blacklistedHives_.erase(bee_.blacklistedHives_.begin());
    }
  }

  void dropAndBlacklistHive() {
    if (bee_.hivePos_.has_value()) {
      blacklistTarget(*bee_.hivePos_);
    }
    bee_.dropHive();
  }

  bool hasReachedTarget(Pos targetPos) const {
    if (bee_.closerThan(targetPos, 2)) {
      return true;
    }
    const Path *path = bee_.navigation().getPath();
    return path != nullptr && path->getTarget() == targetPos &&
           path->canReach() && path->isDone();
  }

  std::unique_ptr<Path> lastPath_;
  int ticksStuck_ = 0;
};

class BeeGoToKnownFlowerGoal final : public BaseBeeGoal {
public:
  static constexpr int kMaxTravellingTicks = 2400;

  explicit BeeGoToKnownFlowerGoal(Bee &bee) : BaseBeeGoal(bee) {
    setFlags(Goal::Flag::Move);
  }

  bool canBeeUse(World &world) override {
    (void)world;
    return bee_.savedFlowerPos_.has_value() && !bee_.hasHome() &&
           wantsToGoToKnownFlower() &&
           !bee_.closerThan(*bee_.savedFlowerPos_, 2);
  }

  bool canBeeContinueToUse(World &world) override { return canBeeUse(world); }

  void start(World &world) override {
    (void)world;
    bee_.goToKnownFlowerTravellingTicks_ = 0;
  }

  void stop(World &world) override {
    (void)world;
    bee_.goToKnownFlowerTravellingTicks_ = 0;
    bee_.navigation().stop();
    bee_.navigation().resetMaxVisitedNodesMultiplier();
  }

  bool requiresUpdateEveryTick() const override { return true; }

  void tick(World &world) override {
    if (!bee_.savedFlowerPos_.has_value()) {
      return;
    }
    ++bee_.goToKnownFlowerTravellingTicks_;
    if (bee_.goToKnownFlowerTravellingTicks_ >
        adjustedTickDelay(kMaxTravellingTicks)) {
      bee_.dropFlower(world);
    } else if (!bee_.navigation().isInProgress()) {
      if (bee_.isTooFarAway(*bee_.savedFlowerPos_)) {
        bee_.dropFlower(world);
      } else {
        bee_.pathfindRandomlyTowards(world, *bee_.savedFlowerPos_);
      }
    }
  }

private:
  bool wantsToGoToKnownFlower() const noexcept {
    return bee_.ticksWithoutNectarSinceExitingHive_ >
           Bee::kTicksBeforeGoingToKnownFlower;
  }
};

namespace {

class BeeLocateHiveGoal final : public BaseBeeGoal {
public:
  BeeLocateHiveGoal(Bee &bee, const std::vector<Pos> &blacklist,
                    std::vector<Pos> &mutableBlacklist)
      : BaseBeeGoal(bee), blacklist_(blacklist),
        mutableBlacklist_(mutableBlacklist) {}

  bool canBeeUse(World &world) override {
    return bee_.remainingCooldownBeforeLocatingNewHive() == 0 &&
           !bee_.hasHive() && bee_.wantsToEnterHive(world);
  }

  bool canBeeContinueToUse(World &world) override {
    (void)world;
    return false;
  }

  void start(World &world) override {
    bee_.setRemainingCooldownBeforeLocatingNewHive(
        Bee::kCooldownBeforeLocatingNewHive);
    std::vector<PoiMatch> matches;
    const Pos bp = bee_.blockPosition();
    world.pois().collectInRange(PoiPos{bp.x, bp.y, bp.z},
                                Bee::kHiveSearchDistance, kBeeHomePoiMask,
                                PoiOccupancy::Any, matches);
    std::vector<Pos> hivesWithSpace;
    hivesWithSpace.reserve(matches.size());
    for (const PoiMatch &m : matches) {
      const Pos p{m.pos.x, m.pos.y, m.pos.z};
      if (bee_.doesHiveHaveSpace(world, p)) {
        hivesWithSpace.push_back(p);
      }
    }
    if (hivesWithSpace.empty()) {
      return;
    }
    std::sort(hivesWithSpace.begin(), hivesWithSpace.end(),
              [&](const Pos &a, const Pos &b) {
                const double da =
                    static_cast<double>((a.x - bp.x) * (a.x - bp.x) +
                                        (a.y - bp.y) * (a.y - bp.y) +
                                        (a.z - bp.z) * (a.z - bp.z));
                const double db =
                    static_cast<double>((b.x - bp.x) * (b.x - bp.x) +
                                        (b.y - bp.y) * (b.y - bp.y) +
                                        (b.z - bp.z) * (b.z - bp.z));
                return da < db;
              });

    for (const Pos &cand : hivesWithSpace) {
      if (std::find(blacklist_.begin(), blacklist_.end(), cand) ==
          blacklist_.end()) {
        bee_.setHivePos(cand);
        return;
      }
    }
    mutableBlacklist_.clear();
    bee_.setHivePos(hivesWithSpace.front());
  }

private:
  const std::vector<Pos> &blacklist_;
  std::vector<Pos> &mutableBlacklist_;
};

class BeePollinateGoal final : public BaseBeeGoal {
public:
  static constexpr int kMinPollinationTicks = 400;
  static constexpr int kMaxPollinatingTicks = 600;
  static constexpr int kFlowerSearchRadius = 5;

  explicit BeePollinateGoal(Bee &bee) : BaseBeeGoal(bee) {
    setFlags(Goal::Flag::Move);
  }

  bool canBeeUse(World &world) override {
    if (bee_.remainingCooldownBeforeLocatingNewFlower() > 0) {
      return false;
    }
    if (bee_.hasNectar()) {
      return false;
    }
    if (world.isRaining()) {
      return false;
    }
    const std::optional<Pos> nearby = findNearbyFlower(world);
    if (nearby.has_value()) {
      bee_.setSavedFlowerPos(nearby);
      bee_.navigation().moveTo(world, static_cast<double>(nearby->x) + 0.5,
                               static_cast<double>(nearby->y) + 0.5,
                               static_cast<double>(nearby->z) + 0.5, 1.2);
      return true;
    }
    bee_.setRemainingCooldownBeforeLocatingNewFlower(
        20 + world.random.nextInt(41));
    return false;
  }

  bool canBeeContinueToUse(World &world) override {
    if (!bee_.isPollinating()) {
      return false;
    }
    if (!bee_.hasSavedFlowerPos()) {
      return false;
    }
    if (world.isRaining()) {
      return false;
    }
    if (hasPollinatedLongEnough()) {
      return world.random.nextFloat() < 0.2f;
    }
    return true;
  }

  void start(World &world) override {
    (void)world;
    successfulPollinatingTicks_ = 0;
    pollinatingTicks_ = 0;
    lastSoundPlayedTick_ = 0;
    hoverPos_.reset();
    bee_.setPollinating(true);
    bee_.resetTicksWithoutNectarSinceExitingHive();
  }

  void stop(World &world) override {
    (void)world;
    if (hasPollinatedLongEnough()) {
      bee_.setHasNectar(true);
    }
    bee_.setPollinating(false);
    bee_.navigation().stop();
    bee_.setRemainingCooldownBeforeLocatingNewFlower(
        Bee::kCooldownBeforeLocatingNewFlower);
  }

  bool requiresUpdateEveryTick() const override { return true; }

  void tick(World &world) override {
    if (!bee_.hasSavedFlowerPos()) {
      return;
    }
    ++pollinatingTicks_;
    if (pollinatingTicks_ > kMaxPollinatingTicks) {
      bee_.dropFlower(world);
      bee_.setPollinating(false);
      bee_.setRemainingCooldownBeforeLocatingNewFlower(
          Bee::kCooldownBeforeLocatingNewFlower);
      return;
    }
    const Pos fp = *bee_.savedFlowerPos();
    const Vec3 flowerPos{static_cast<double>(fp.x) + 0.5,
                         static_cast<double>(fp.y) + 0.6,
                         static_cast<double>(fp.z) + 0.5};
    if ((flowerPos - bee_.position).length() > 1.0) {
      hoverPos_ = flowerPos;
      setWantedPos();
      return;
    }
    if (!hoverPos_.has_value()) {
      hoverPos_ = flowerPos;
    }
    const bool arrived = (bee_.position - *hoverPos_).length() <= 0.1;
    bool shouldSetWantedPos = true;
    if (!arrived && pollinatingTicks_ > kMaxPollinatingTicks) {
      bee_.dropFlower(world);
      return;
    }
    if (arrived) {
      if (world.random.nextInt(25) == 0) {
        hoverPos_ = Vec3{flowerPos.x + getOffset(world), flowerPos.y,
                         flowerPos.z + getOffset(world)};
        bee_.navigation().stop();
      } else {
        shouldSetWantedPos = false;
      }
      bee_.lookControl().setLookAt(flowerPos.x, flowerPos.y, flowerPos.z);
    }
    if (shouldSetWantedPos) {
      setWantedPos();
    }
    ++successfulPollinatingTicks_;
    if (world.random.nextFloat() < 0.05f &&
        successfulPollinatingTicks_ > lastSoundPlayedTick_ + 60) {
      lastSoundPlayedTick_ = successfulPollinatingTicks_;
      if (!bee_.isSilent()) {
        world.playSound("minecraft:entity.bee.pollinate", SoundSource::Neutral,
                        bee_.position, 1.0f, 1.0f);
      }
    }
  }

private:
  bool hasPollinatedLongEnough() const noexcept {
    return successfulPollinatingTicks_ > kMinPollinationTicks;
  }

  void setWantedPos() {
    if (hoverPos_.has_value()) {
      bee_.moveControl().setWantedPosition(hoverPos_->x, hoverPos_->y,
                                           hoverPos_->z, 0.35);
    }
  }

  double getOffset(World &world) const {
    return (static_cast<double>(world.random.nextFloat()) * 2.0 - 1.0) *
           0.33333334;
  }

  std::optional<Pos> findNearbyFlower(World &world) {
    const std::vector<Pos> candidates =
        withinManhattanSorted(bee_.blockPosition(), kFlowerSearchRadius);
    FlatHashMap<std::uint64_t, std::int64_t> tempCache;
    const std::int64_t now = world.gameTime();

    for (const Pos &pos : candidates) {
      const std::uint64_t packed = packPathPos(pos.x, pos.y, pos.z);
      if (auto it = unreachableFlowerCache_.find(packed);
          it != unreachableFlowerCache_.end() && now < it->second) {
        tempCache.emplace(packed, it->second);
        continue;
      }
      if (Bee::attractsBees(world, pos)) {
        auto path = bee_.navigation().createPath(world, pos, 1);
        if (path && path->canReach()) {
          return pos;
        }
        tempCache.emplace(packed, now + 600);
      }
    }
    unreachableFlowerCache_ = std::move(tempCache);
    return std::nullopt;
  }

  int successfulPollinatingTicks_ = 0;
  int lastSoundPlayedTick_ = 0;
  int pollinatingTicks_ = 0;
  std::optional<Vec3> hoverPos_;
  FlatHashMap<std::uint64_t, std::int64_t> unreachableFlowerCache_;
};

class BeeGrowCropGoal final : public BaseBeeGoal {
public:
  static constexpr int kGrowChance = 30;

  explicit BeeGrowCropGoal(Bee &bee) : BaseBeeGoal(bee) {}

  bool canBeeUse(World &world) override {
    if (bee_.numCropsGrownSincePollination() >= Bee::kMaxCropsGrowable) {
      return false;
    }
    if (world.random.nextFloat() < 0.3f) {
      return false;
    }
    return bee_.hasNectar() && bee_.isHiveValid(world);
  }

  bool canBeeContinueToUse(World &world) override { return canBeeUse(world); }

  bool requiresUpdateEveryTick() const override { return true; }

  void tick(World &world) override {
    if (world.random.nextInt(adjustedTickDelay(kGrowChance)) != 0) {
      return;
    }
    for (int i = 1; i <= 2; ++i) {
      const Pos bp = bee_.blockPosition();
      const Pos belowPos{bp.x, bp.y - i, bp.z};
      const BlockState belowState = world.getBlock(belowPos);
      if (!world.hasBlockTag(belowState, "minecraft:bee_growables")
               .value_or(false)) {
        continue;
      }

      std::optional<BlockState> growState;
      if (belowState.is(Blocks::CAVE_VINES) ||
          belowState.is(Blocks::CAVE_VINES_PLANT)) {
        if (belowState.block().isValidBonemealTarget(world, belowPos,
                                                     belowState)) {
          if (belowState.block().performBonemeal(world, belowPos, belowState)) {
            growState = world.getBlock(belowPos);
          }
        }
      } else if (belowState.is(Blocks::SWEET_BERRY_BUSH)) {
        const int curAge =
            static_cast<int>(propertyValue(belowState, PropertyKind::Age, 0));
        if (curAge < 3) {
          growState = belowState.with(PropertyKind::Age, curAge + 1);
        }
      } else if (belowState.is(Blocks::MELON_STEM) ||
                 belowState.is(Blocks::PUMPKIN_STEM)) {
        const int curAge =
            static_cast<int>(propertyValue(belowState, PropertyKind::Age, 0));
        if (curAge < 7) {
          growState = belowState.with(PropertyKind::Age, curAge + 1);
        }
      } else if (belowState.is(Blocks::BEETROOTS)) {
        const int curAge =
            static_cast<int>(propertyValue(belowState, PropertyKind::Age, 0));
        if (curAge < 3) {
          growState = belowState.with(PropertyKind::Age, curAge + 1);
        }
      } else if (belowState.is(Blocks::TORCHFLOWER_CROP)) {
        const int curAge =
            static_cast<int>(propertyValue(belowState, PropertyKind::Age, 0));
        if (curAge < 2) {
          growState = (curAge + 1 == 2)
                          ? Blocks::TORCHFLOWER.defaultState()
                          : belowState.with(PropertyKind::Age, curAge + 1);
        }
      } else if (belowState.is(Blocks::PITCHER_CROP)) {
        if (belowState.block().isValidBonemealTarget(world, belowPos,
                                                     belowState)) {
          if (belowState.block().performBonemeal(world, belowPos, belowState)) {
            growState = world.getBlock(belowPos);
          }
        }
      } else if (belowState.is(Blocks::WHEAT) ||
                 belowState.is(Blocks::CARROTS) ||
                 belowState.is(Blocks::POTATOES)) {
        const int curAge =
            static_cast<int>(propertyValue(belowState, PropertyKind::Age, 0));
        if (curAge < 7) {
          growState = belowState.with(PropertyKind::Age, curAge + 1);
        }
      }

      if (growState.has_value()) {
        world.levelEvent(LevelEvents::PARTICLES_BEE_GROWTH, belowPos, 15);
        world.setBlock(belowPos, *growState);
        bee_.incrementNumCropsGrownSincePollination();
      }
    }
  }
};

class BeeWanderGoal final : public Goal {
public:
  explicit BeeWanderGoal(Bee &bee) : bee_(bee) {
    setFlags(Goal::Flag::Move);
  }

  bool canUse(World &world) override {
    return bee_.navigation().isDone() && world.random.nextInt(10) == 0;
  }

  bool canContinueToUse(World &world) override {
    (void)world;
    return bee_.navigation().isInProgress();
  }

  void start(World &world) override {
    const std::optional<Vec3> targetPos = findPos(world);
    if (targetPos.has_value()) {
      const Pos blockTarget{static_cast<int>(std::floor(targetPos->x)),
                            static_cast<int>(std::floor(targetPos->y)),
                            static_cast<int>(std::floor(targetPos->z))};
      auto path = bee_.navigation().createPath(world, blockTarget, 1);
      bee_.navigation().moveTo(world, std::move(path), 1.0);
    }
  }

private:
  std::optional<Vec3> findPos(World &world) {
    Vec3 wanderDirection{};
    if (bee_.isHiveValid(world) &&
        !bee_.closerThan(*bee_.hivePos(), getWanderThreshold())) {
      const Pos hp = *bee_.hivePos();
      const Vec3 hiveVec{static_cast<double>(hp.x) + 0.5,
                         static_cast<double>(hp.y) + 0.5,
                         static_cast<double>(hp.z) + 0.5};
      wanderDirection = (hiveVec - bee_.position).normalize();
    } else {
      const double pitchRad = static_cast<double>(bee_.pitch) * (kPi / 180.0);
      const double yawRad = -static_cast<double>(bee_.yaw) * (kPi / 180.0);
      const double cosPitch = std::cos(pitchRad);
      wanderDirection = Vec3{std::sin(yawRad) * cosPitch, -std::sin(pitchRad),
                             std::cos(yawRad) * cosPitch};
    }

    auto groundBased = findHoverRandomPos(
        world, bee_, 8, 7, wanderDirection.x, wanderDirection.z, kPi * 0.5, 3,
        1);
    if (groundBased.has_value()) {
      return groundBased;
    }
    return findAirAndWaterRandomPos(world, bee_, 8, 4, -2, wanderDirection.x,
                                    wanderDirection.z, kPi * 0.5);
  }

  int getWanderThreshold() const noexcept {
    const int reduction =
        (!bee_.hasHive() && !bee_.hasSavedFlowerPos()) ? 16 : 24;
    return 48 - reduction;
  }

  Bee &bee_;
};

class ValidateFlowerGoal final : public BaseBeeGoal {
public:
  explicit ValidateFlowerGoal(Bee &bee) : BaseBeeGoal(bee) {
    validateCooldown_ = 20 + bee.getRandom().nextInt(21);
  }

  bool canBeeUse(World &world) override {
    return world.gameTime() > lastValidateTick_ + validateCooldown_;
  }

  bool canBeeContinueToUse(World &world) override {
    (void)world;
    return false;
  }

  void start(World &world) override {
    if (bee_.savedFlowerPos().has_value() &&
        world.isLoaded(*bee_.savedFlowerPos()) &&
        !Bee::attractsBees(world, *bee_.savedFlowerPos())) {
      bee_.dropFlower(world);
    }
    lastValidateTick_ = world.gameTime();
  }

private:
  int validateCooldown_ = 20;
  std::int64_t lastValidateTick_ = -1;
};

class ValidateHiveGoal final : public BaseBeeGoal {
public:
  explicit ValidateHiveGoal(Bee &bee) : BaseBeeGoal(bee) {
    validateCooldown_ = 20 + bee.getRandom().nextInt(21);
  }

  bool canBeeUse(World &world) override {
    return world.gameTime() > lastValidateTick_ + validateCooldown_;
  }

  bool canBeeContinueToUse(World &world) override {
    (void)world;
    return false;
  }

  void start(World &world) override {
    if (bee_.hivePos().has_value() && world.isLoaded(*bee_.hivePos()) &&
        !bee_.isHiveValid(world)) {
      bee_.dropHive();
    }
    lastValidateTick_ = world.gameTime();
  }

private:
  int validateCooldown_ = 20;
  std::int64_t lastValidateTick_ = -1;
};

} // namespace

// ===========================================================================
// Bee Implementation
// ===========================================================================

Bee::Bee(std::string_view typeId) : Animal(typeId) {
  attributes_.ensure(AttributeId::FlyingSpeed);
  attributes_.setBaseValue(AttributeId::MaxHealth, 10.0);
  attributes_.setBaseValue(AttributeId::FlyingSpeed, 0.6);
  attributes_.setBaseValue(AttributeId::MovementSpeed, 0.3);
  attributes_.setBaseValue(AttributeId::AttackDamage, 2.0);
  setHealth(10.0f);
  setNoGravity(true);

  entityData_.define(kDataFlagsId, EntityDataSerializer::Byte, std::int8_t{0});
  entityData_.define(kDataAngerEndTimeId, EntityDataSerializer::Long,
                     std::int64_t{-1});

  setPathfindingMalus(PathType::FIRE_IN_NEIGHBOR, -1.0f);
  setPathfindingMalus(PathType::WATER, -1.0f);
  setPathfindingMalus(PathType::WATER_BORDER, 16.0f);
  setPathfindingMalus(PathType::COCOA, -1.0f);
  setPathfindingMalus(PathType::FENCE, -1.0f);

  remainingCooldownBeforeLocatingNewFlower_ = 20 + random_.nextInt(41);
}

std::unique_ptr<PathNavigation> Bee::createNavigation() {
  auto nav = std::make_unique<BeeFlyingPathNavigation>(*this);
  nav->setCanOpenDoors(false);
  nav->setCanFloat(false);
  nav->setRequiredPathLength(48.0f);
  return nav;
}

std::unique_ptr<MoveControl> Bee::createMoveControl() {
  return std::make_unique<FlyingMoveControl>(*this, 20, true);
}

std::unique_ptr<LookControl> Bee::createLookControl() {
  return std::make_unique<BeeLookControl>(*this);
}

void Bee::registerGoals() {
  goalSelector().addGoal(0, std::make_unique<BeeAttackGoal>(*this, 1.4, true));
  goalSelector().addGoal(1, std::make_unique<BeeEnterHiveGoal>(*this));
  goalSelector().addGoal(2, std::make_unique<BreedGoal>(*this, 1.0));
  goalSelector().addGoal(
      3, std::make_unique<TemptGoal>(
             *this, 1.25, [this](const ItemStack &stack) { return isFood(stack); },
             false));
  goalSelector().addGoal(3, std::make_unique<ValidateHiveGoal>(*this));
  goalSelector().addGoal(3, std::make_unique<ValidateFlowerGoal>(*this));
  goalSelector().addGoal(4, std::make_unique<BeePollinateGoal>(*this));
  goalSelector().addGoal(5, std::make_unique<FollowParentGoal>(*this, 1.25));
  goalSelector().addGoal(5, std::make_unique<BeeLocateHiveGoal>(
                                *this, blacklistedHives_, blacklistedHives_));
  goalSelector().addGoal(5, std::make_unique<BeeGoToHiveGoal>(*this));
  goalSelector().addGoal(6, std::make_unique<BeeGoToKnownFlowerGoal>(*this));
  goalSelector().addGoal(7, std::make_unique<BeeGrowCropGoal>(*this));
  goalSelector().addGoal(8, std::make_unique<BeeWanderGoal>(*this));
  goalSelector().addGoal(9, std::make_unique<FloatGoal>(*this));

  targetSelector().addGoal(1, std::make_unique<BeeHurtByOtherGoal>(*this));
  targetSelector().addGoal(
      2, std::make_unique<NearestAttackableTargetGoal>(
             *this, NearestAttackableTargetGoal::TargetClass::Player, 10, true,
             false, [this](const LivingEntity &target, World &world) {
               return isAngryAt(target, world);
             }));
}

bool Bee::hasNectar() const { return getFlag(kFlagHasNectar); }

void Bee::setHasNectar(bool value) {
  if (value) {
    resetTicksWithoutNectarSinceExitingHive();
  }
  setFlag(kFlagHasNectar, value);
}

bool Bee::hasStung() const { return getFlag(kFlagHasStung); }

void Bee::setHasStung(bool value) { setFlag(kFlagHasStung, value); }

bool Bee::isRolling() const { return getFlag(kFlagRolling); }

void Bee::setRolling(bool value) { setFlag(kFlagRolling, value); }

float Bee::getRollAmount(float partialTick) const noexcept {
  return rollAmountO_ + partialTick * (rollAmount_ - rollAmountO_);
}

void Bee::setFlag(std::int8_t flag, bool value) {
  const std::int8_t cur = entityData_.get<std::int8_t>(kDataFlagsId);
  const std::int8_t next =
      value ? static_cast<std::int8_t>(cur | flag)
            : static_cast<std::int8_t>(cur & ~flag);
  entityData_.set(kDataFlagsId, next);
}

bool Bee::getFlag(std::int8_t flag) const {
  return (entityData_.get<std::int8_t>(kDataFlagsId) & flag) != 0;
}

void Bee::dropOffNectar() {
  setHasNectar(false);
  resetTicksWithoutNectarSinceExitingHive();
  resetNumCropsGrownSincePollination();
}

void Bee::setRemainingPersistentAngerTime(int ticks) noexcept {
  anger_.remainingPersistentAngerTime = std::max(0, ticks);
  syncAngerEndTime(lastWorld_);
}

void Bee::startPersistentAngerTimer(World &world) {
  anger_.startPersistentAngerTimer(world.random, 400, 780);
  syncAngerEndTime(&world);
}

void Bee::setPersistentAngerTarget(const LivingEntity *target) {
  if (target == nullptr) {
    anger_.persistentAngerTarget.reset();
    anger_.cachedAngerTarget_.reset();
    setTarget(nullptr);
    return;
  }
  anger_.persistentAngerTarget = target->uuid;
  if (auto shared = std::dynamic_pointer_cast<LivingEntity>(
          const_cast<LivingEntity *>(target)->weak_from_this().lock())) {
    anger_.cachedAngerTarget_ = shared;
    setTarget(std::move(shared));
  } else {
    anger_.cachedAngerTarget_.reset();
  }
}

void Bee::stopBeingAngry() {
  anger_.stopBeingAngry(*this);
  syncAngerEndTime(lastWorld_);
}

bool Bee::isAngryAt(const LivingEntity &entity, const World &world) const {
  return canAttack(entity) && anger_.isAngryAt(entity, world);
}

void Bee::syncAngerEndTime(const World *world) {
  const std::int64_t endTime =
      anger_.isAngry()
          ? (world != nullptr ? world->gameTime() : 0) +
                static_cast<std::int64_t>(anger_.remainingPersistentAngerTime)
          : std::int64_t{-1};
  entityData_.set(kDataAngerEndTimeId, endTime);
}

bool Bee::closerThan(Pos targetPos, int distance) const noexcept {
  const Pos bp = blockPosition();
  const double dx = static_cast<double>(targetPos.x - bp.x);
  const double dy = static_cast<double>(targetPos.y - bp.y);
  const double dz = static_cast<double>(targetPos.z - bp.z);
  return dx * dx + dy * dy + dz * dz <
         static_cast<double>(distance) * static_cast<double>(distance);
}

bool Bee::closerToCenterThan(Pos targetPos, double distance) const noexcept {
  const double dx = static_cast<double>(targetPos.x) + 0.5 - position.x;
  const double dy = static_cast<double>(targetPos.y) + 0.5 - position.y;
  const double dz = static_cast<double>(targetPos.z) + 0.5 - position.z;
  return dx * dx + dy * dy + dz * dz < distance * distance;
}

bool Bee::isTooFarAway(Pos targetPos) const {
  return !closerThan(targetPos, kTooFarDistance);
}

bool Bee::wantsToEnterHive(const World &world) const {
  if (stayOutOfHiveCountdown_ > 0 || pollinating_ || hasStung() ||
      isAngry() || getTarget() != nullptr) {
    return false;
  }
  const bool tired =
      ticksWithoutNectarSinceExitingHive_ > kTicksWithoutNectarBeforeGoingHome;
  const bool want =
      hasNectar() || tired || isBeesStayInHiveWeatherOrNight(world);
  return want && !isHiveNearFire(world);
}

bool Bee::isHiveNearFire(const World &world) const {
  if (!hivePos_.has_value() || isTooFarAway(*hivePos_)) {
    return false;
  }
  if (!world.getBlockEntity<BeehiveBlockEntity>(*hivePos_)) {
    return false;
  }
  for (int dx = -1; dx <= 1; ++dx) {
    for (int dy = -1; dy <= 1; ++dy) {
      for (int dz = -1; dz <= 1; ++dz) {
        const Pos check{hivePos_->x + dx, hivePos_->y + dy, hivePos_->z + dz};
        const BlockState st = world.getBlock(check);
        if (st.is(Blocks::FIRE) || st.is(Blocks::SOUL_FIRE)) {
          return true;
        }
      }
    }
  }
  return false;
}

bool Bee::isHiveValid(const World &world) const {
  if (!hivePos_.has_value() || isTooFarAway(*hivePos_)) {
    return false;
  }
  return world.getBlockEntity<BeehiveBlockEntity>(*hivePos_) != nullptr;
}

bool Bee::doesHiveHaveSpace(const World &world, Pos pos) const {
  auto hive = world.getBlockEntity<BeehiveBlockEntity>(pos);
  return hive != nullptr && hive->bees.size() < BeehiveBlockEntity::kMaxOccupants;
}

void Bee::dropHive() noexcept {
  hivePos_.reset();
  remainingCooldownBeforeLocatingNewHive_ = kCooldownBeforeLocatingNewHive;
}

void Bee::dropFlower(World &world) noexcept {
  savedFlowerPos_.reset();
  remainingCooldownBeforeLocatingNewFlower_ = 20 + world.random.nextInt(41);
}

bool Bee::attractsBees(const World &world, Pos pos) {
  const BlockState state = world.getBlock(pos);
  if (!world.hasBlockTag(state, "minecraft:bee_attractive").value_or(false)) {
    return false;
  }
  if (waterloggedOf(state)) {
    return false;
  }
  if (state.is(Blocks::SUNFLOWER)) {
    return state.getView("half") == "upper";
  }
  return true;
}

void Bee::pathfindRandomlyTowards(World &world, Pos targetPos) {
  const Vec3 targetVec{static_cast<double>(targetPos.x) + 0.5,
                       static_cast<double>(targetPos.y),
                       static_cast<double>(targetPos.z) + 0.5};
  int yAdjust = 0;
  const Pos beePos = blockPosition();
  const int yDelta = static_cast<int>(targetVec.y) - beePos.y;
  if (yDelta > 2) {
    yAdjust = 4;
  } else if (yDelta < -2) {
    yAdjust = -4;
  }

  int xzDist = 6;
  int yDist = 8;
  const int manhattan = std::abs(beePos.x - targetPos.x) +
                        std::abs(beePos.y - targetPos.y) +
                        std::abs(beePos.z - targetPos.z);
  if (manhattan < 15) {
    xzDist = manhattan / 2;
    yDist = manhattan / 2;
  }

  const std::optional<Vec3> nextPos = findAirRandomPosTowards(
      world, *this, xzDist, yDist, yAdjust, targetVec, kPi / 10.0);
  if (nextPos.has_value()) {
    navigation().setMaxVisitedNodesMultiplier(0.5f);
    navigation().moveTo(world, nextPos->x, nextPos->y, nextPos->z, 1.0);
  }
}

bool Bee::enterHive(World &world) {
  if (!hivePos_.has_value()) {
    return false;
  }
  const Pos pos = *hivePos_;
  auto hive = world.getBlockEntity<BeehiveBlockEntity>(pos);
  if (!hive) {
    return false;
  }
  if (hive->bees.size() >= BeehiveBlockEntity::kMaxOccupants) {
    hivePos_.reset();
    return false;
  }

  stopRiding();
  ejectPassengers();
  setLeashed(false);

  std::string err;
  nbt::Tag entityData = entity_codec::encodeEntityNbt(*this, err);
  if (entityData.type != 10) {
    return false;
  }
  stripIgnoredBeeTags(entityData);

  nbt::Tag occupant;
  occupant.type = 10;
  occupant.compoundOrder = {"entity_data", "ticks_in_hive",
                            "min_ticks_in_hive"};
  occupant.compound.emplace("entity_data", std::move(entityData));
  occupant.compound.emplace("ticks_in_hive", entity_nbt::intTag(3, 0));
  occupant.compound.emplace(
      "min_ticks_in_hive",
      entity_nbt::intTag(3, hasNectar() ? 2400 : 600));
  hive->bees.push_back(std::move(occupant));

  if (savedFlowerPos_.has_value() &&
      (!hive->flowerPos.has_value() || world.random.nextInt(2) == 0)) {
    hive->flowerPos = std::array<int, 3>{
        savedFlowerPos_->x, savedFlowerPos_->y, savedFlowerPos_->z};
  }

  const BlockState hiveState = world.getBlock(pos);
  const auto &desc = blockEntityTypeDesc(hive->type);
  if (desc.notifyMutation) {
    desc.notifyMutation(world, pos);
  }
  world.notifyBlockEntityUpdate(pos);
  if (!isSilent()) {
    world.playSound("minecraft:block.beehive.enter", SoundSource::Blocks,
                    Vec3{static_cast<double>(pos.x) + 0.5,
                         static_cast<double>(pos.y) + 0.5,
                         static_cast<double>(pos.z) + 0.5},
                    1.0f, 1.0f);
  }
  world.gameEvent(GameEventId::BlockChange, pos,
                  GameEventContext::of(this, hiveState));
  discard();
  return true;
}

float Bee::getWalkTargetValue(World &world, Pos pos) const {
  return world.getBlock(pos).isAir() ? 10.0f : 0.0f;
}

void Bee::travel(World &world, Vec3 input) {
  if (isInWater() || isInLava()) {
    Animal::travel(world, input);
    return;
  }
  const Pos posBelow = getBlockPosBelowThatAffectsMyMovement(world);
  const float blockFriction =
      onGround ? world.getBlock(posBelow).block().metadata().friction : 1.0f;
  const float friction = blockFriction * 0.91f;

  const float speed =
      onGround ? speed_ * (0.21600002f /
                           (blockFriction * blockFriction * blockFriction))
               : 0.02f;
  moveRelative(speed, input);
  deltaMovement = handleOnClimbable(world, deltaMovement);
  move(world, MoverType::Self, deltaMovement);

  Vec3 moved = deltaMovement;
  if ((horizontalCollision || jumping) &&
      (onClimbable(world) || isInPowderSnow || wasInPowderSnow)) {
    moved = {moved.x, 0.2, moved.z};
  }

  double my = moved.y;
  if (const auto *levitation = getEffect(MobEffectId::Levitation)) {
    my += (0.05 * static_cast<double>(levitation->amplifier + 1) - my) * 0.2;
  } else {
    my -= getEffectiveGravity();
  }
  deltaMovement = {moved.x * friction, my * friction, moved.z * friction};
}

void Bee::updateRollAmount() {
  rollAmountO_ = rollAmount_;
  if (isRolling()) {
    rollAmount_ = std::min(1.0f, rollAmount_ + 0.2f);
  } else {
    rollAmount_ = std::max(0.0f, rollAmount_ - 0.24f);
  }
}

void Bee::tick(World &world) {
  lastWorld_ = &world;
  Animal::tick(world);
  if (hasNectar() && numCropsGrownSincePollination_ < kMaxCropsGrowable &&
      world.random.nextFloat() < 0.05f) {
    const int count = world.random.nextInt(2) + 1;
    for (int i = 0; i < count; ++i) {
      const double px =
          position.x - 0.3 + world.random.nextDouble() * 0.6;
      const double pz =
          position.z - 0.3 + world.random.nextDouble() * 0.6;
      const double py =
          position.y + static_cast<double>(dimensions().height) * 0.5;
      world.sendParticles("minecraft:falling_nectar", Vec3{px, py, pz}, 1,
                          Vec3{0.0, 0.0, 0.0}, 0.0f);
    }
  }
  updateRollAmount();
}

void Bee::aiStep(World &world) {
  Animal::aiStep(world);
  if (stayOutOfHiveCountdown_ > 0) {
    --stayOutOfHiveCountdown_;
  }
  if (remainingCooldownBeforeLocatingNewHive_ > 0) {
    --remainingCooldownBeforeLocatingNewHive_;
  }
  if (remainingCooldownBeforeLocatingNewFlower_ > 0) {
    --remainingCooldownBeforeLocatingNewFlower_;
  }

  const auto target = getTarget();
  const bool shouldRoll = isAngry() && !hasStung() && target != nullptr &&
                          distanceToSqr(*target) < 4.0;
  setRolling(shouldRoll);
  if (tickCount % 20 == 0 && !isHiveValid(world)) {
    hivePos_.reset();
  }
}

void Bee::customServerAiStep(World &world) {
  if (isInWater()) {
    ++underWaterTicks_;
  } else {
    underWaterTicks_ = 0;
  }
  if (underWaterTicks_ > 20) {
    hurtServer(world, DamageSource::fromKind(DamageKind::Drown), 1.0f);
  }

  if (hasStung()) {
    ++timeSinceSting_;
    const int bound = std::clamp(kStingDeathCountdown - timeSinceSting_, 1,
                                 kStingDeathCountdown);
    if ((timeSinceSting_ % 5 == 0 && world.random.nextInt(bound) == 0) ||
        timeSinceSting_ >= kStingDeathCountdown) {
      hurtServer(world, DamageSource::fromKind(DamageKind::Generic),
                 std::max(health(), maxHealth()));
    }
  }

  if (!hasNectar()) {
    ++ticksWithoutNectarSinceExitingHive_;
  }

  anger_.updatePersistentAnger(*this, world, false);
  syncAngerEndTime(&world);
}

bool Bee::hurtServer(World &world, const DamageSource &source, float amount) {
  if (isDeadOrDying()) {
    return false;
  }
  stopPollinating();
  const bool hurt = Animal::hurtServer(world, source, amount);
  if (hurt && isAlive()) {
    if (auto *attacker = dynamic_cast<LivingEntity *>(source.causingEntity);
        attacker != nullptr && attacker != this) {
      bool ignoreAttacker = false;
      if (const auto *player = dynamic_cast<const ServerPlayer *>(attacker)) {
        ignoreAttacker = player->creative || player->spectator ||
                         world.difficulty == Difficulty::Peaceful;
      }
      if (!ignoreAttacker) {
        setStayOutOfHiveCountdown(0);
        setPersistentAngerTarget(attacker);
        startPersistentAngerTimer(world);
      }
    }
  }
  return hurt;
}

bool Bee::doHurtTarget(World &world, Entity &target) {
  const DamageSource damageSource =
      DamageSource::fromKind(DamageKind::MobAttack, this, this);
  const float dmg = static_cast<float>(
      static_cast<int>(attributeValue(AttributeId::AttackDamage)));
  const bool wasHurt = target.hurtServer(world, damageSource, dmg);
  if (wasHurt) {
    if (auto *livingTarget = dynamic_cast<LivingEntity *>(&target)) {
      EnchantmentHelper::doPostAttackEffects(world, *livingTarget,
                                             damageSource);
      const int curStingers =
          livingTarget->entityData().get<int>(LivingEntity::kDataStingerCountId);
      livingTarget->entityData().set(LivingEntity::kDataStingerCountId,
                                     curStingers + 1);
      int poisonSeconds = 0;
      if (world.difficulty == Difficulty::Normal) {
        poisonSeconds = kPoisonSecondsNormal;
      } else if (world.difficulty == Difficulty::Hard) {
        poisonSeconds = kPoisonSecondsHard;
      }
      if (poisonSeconds > 0) {
        livingTarget->addEffect(
            MobEffectInstance{MobEffectId::Poison, poisonSeconds * 20, 0},
            this);
      }
    }
    setHasStung(true);
    stopBeingAngry();
    if (!isSilent()) {
      world.playSound("minecraft:entity.bee.sting", SoundSource::Neutral,
                      position, 1.0f, 1.0f);
    }
  }
  return wasHurt;
}

bool Bee::interact(World &world, ServerPlayer &player) {
  const ItemStack &held = player.getItemBySlot(EquipmentSlot::MainHand);
  if (isFood(held)) {
    std::optional<MobEffectInstance> flowerEffect;
    if (held.id() == "minecraft:wither_rose") {
      flowerEffect = MobEffectInstance{MobEffectId::Wither, 40, 0};
    } else if (held.id() == "minecraft:open_eyeblossom") {
      flowerEffect = MobEffectInstance{MobEffectId::Poison, 25, 0};
    }
    if (flowerEffect.has_value()) {
      if (!player.creative) {
        ItemStack updated = held;
        --updated.count;
        player.setItemSlot(EquipmentSlot::MainHand,
                           updated.count > 0 ? std::move(updated)
                                             : ItemStack{});
      }
      addEffect(*flowerEffect, &player);
      return true;
    }
  }
  return Animal::interact(world, player);
}

bool Bee::isFood(const ItemStack &stack) const {
  if (stack.empty()) {
    return false;
  }
  const Item *item = stack.item();
  if (item == nullptr) {
    return false;
  }
  return item->hasTag("minecraft:bee_food") ||
         item->hasTag("minecraft:flowers");
}

std::shared_ptr<AgeableMob>
Bee::getBreedOffspring(World &world, const AgeableMob &partner) {
  (void)partner;
  auto offspring = std::dynamic_pointer_cast<Bee>(
      createEntityById(world, "minecraft:bee", position));
  if (!offspring) {
    offspring = std::make_shared<Bee>();
    offspring->setPos(position);
    offspring->oldPosition = position;
    offspring->ensureAiInitialized();
  }
  offspring->setSpawnReason(EntitySpawnReason::Breeding);
  return offspring;
}

void Bee::syncDataFields() {
  Animal::syncDataFields();
  syncAngerEndTime(lastWorld_);
}

bool Bee::isAllowedAdditionalSaveField(std::string_view name) const {
  return name == "HasNectar" || name == "HasStung" ||
         name == "TicksSincePollination" || name == "CannotEnterHiveTicks" ||
         name == "CropsGrownSincePollination" || name == "hive_pos" ||
         name == "flower_pos" || name == "AngerTime" || name == "AngryAt" ||
         name == "anger_end_time" || name == "angry_at" ||
         Animal::isAllowedAdditionalSaveField(name);
}

void Bee::addAdditionalSaveData(nbt::Tag &compound) const {
  using namespace entity_nbt;
  Animal::addAdditionalSaveData(compound);
  if (hivePos_.has_value()) {
    addTag(compound, "hive_pos",
           makeIntArray({hivePos_->x, hivePos_->y, hivePos_->z}));
  }
  if (savedFlowerPos_.has_value()) {
    addTag(compound, "flower_pos",
           makeIntArray({savedFlowerPos_->x, savedFlowerPos_->y,
                         savedFlowerPos_->z}));
  }
  addTag(compound, "HasNectar", intTag(1, hasNectar() ? 1 : 0));
  addTag(compound, "HasStung", intTag(1, hasStung() ? 1 : 0));
  addTag(compound, "TicksSincePollination",
         intTag(3, ticksWithoutNectarSinceExitingHive_));
  addTag(compound, "CannotEnterHiveTicks", intTag(3, stayOutOfHiveCountdown_));
  addTag(compound, "CropsGrownSincePollination",
         intTag(3, numCropsGrownSincePollination_));
  anger_.addPersistentAngerSaveData(compound);
}

void Bee::readAdditionalSaveData(const nbt::Tag &compound) {
  using namespace entity_nbt;
  setHasNectar(integerField(compound, "HasNectar").value_or(0) != 0);
  setHasStung(integerField(compound, "HasStung").value_or(0) != 0);
  ticksWithoutNectarSinceExitingHive_ =
      static_cast<int>(integerField(compound, "TicksSincePollination").value_or(0));
  stayOutOfHiveCountdown_ =
      static_cast<int>(integerField(compound, "CannotEnterHiveTicks").value_or(0));
  numCropsGrownSincePollination_ = static_cast<int>(
      integerField(compound, "CropsGrownSincePollination").value_or(0));

  hivePos_.reset();
  if (const nbt::Tag *hp = field(compound, "hive_pos");
      hp && hp->type == 11 && hp->ints.size() == 3) {
    hivePos_ = Pos{hp->ints[0], hp->ints[1], hp->ints[2]};
  }

  savedFlowerPos_.reset();
  if (const nbt::Tag *fp = field(compound, "flower_pos");
      fp && fp->type == 11 && fp->ints.size() == 3) {
    savedFlowerPos_ = Pos{fp->ints[0], fp->ints[1], fp->ints[2]};
  }

  anger_.readPersistentAngerSaveData(nullptr, compound);
  if (!field(compound, "AngerTime")) {
    if (const auto endTime = integerField(compound, "anger_end_time")) {
      if (*endTime > 0) {
        anger_.remainingPersistentAngerTime = static_cast<int>(*endTime);
      }
    }
  }
  syncAngerEndTime(lastWorld_);
  Animal::readAdditionalSaveData(compound);
}

} // namespace tuff
