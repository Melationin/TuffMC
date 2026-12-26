#include "world/entity/team_check.hpp"
#include "tuff/world/entity/mob/pathfinder_mob.hpp"
#include "tuff/world/entity/mob/monster.hpp"
#include "tuff/world/entity/mob/illagers.hpp"
#include "tuff/world/entity/mob/tamable_and_pets.hpp"
#include "tuff/world/entity/ai/goal/target_goals.hpp"
#include "tuff/world/entity/mob_base.hpp"
#include "tuff/world/entity/player.hpp"
#include "tuff/world/level/world.hpp"

#include <algorithm>
#include <cmath>
#include <limits>

namespace tuff {

// ===========================================================================
// TargetingConditions
// ===========================================================================

bool TargetingConditions::test(World &world, Mob *targeter,
                               const LivingEntity &target) const {
  if (static_cast<const Entity *>(targeter) ==
      static_cast<const Entity *>(&target)) {
    return false;
  }
  if (!target.canBeSeenByAnyone()) {
    return false;
  }
  if (selector && !selector(target, world)) {
    return false;
  }
  if (targeter == nullptr) {
    if (isCombat && (!target.canBeSeenAsEnemy() ||
                     world.difficulty == Difficulty::Peaceful)) {
      return false;
    }
  } else {
    if (isCombat &&
        (!targeter->canAttack(world, target) || targeter->isAlliedTo(&target))) {
      return false;
    }
    if (range > 0.0) {
      const double modifier =
          testInvisible ? target.getVisibilityPercent(targeter) : 1.0;
      const double visibilityDistance =
          std::max(range * modifier, kMinVisibilityDistanceForInvisibleTarget);
      const double distSqr = targeter->distanceToSqr(target);
      if (distSqr > visibilityDistance * visibilityDistance) {
        return false;
      }
    }
    if (checkLineOfSight && !targeter->sensing().hasLineOfSight(world, target)) {
      return false;
    }
  }
  return true;
}

// ===========================================================================
// TargetGoal
// ===========================================================================

TargetGoal::TargetGoal(Mob &mob, bool mustSee, bool mustReach)
    : mob_(mob), mustSee_(mustSee), mustReach_(mustReach) {}

bool TargetGoal::canContinueToUse(World &world) {
  auto target = mob_.getTarget();
  if (!target) {
    target = targetMob_.lock();
  }
  if (!target) {
    return false;
  }
  if (!mob_.canAttack(world, *target) ||
      sameScoreboardTeam(world, mob_, *target)) {
    return false;
  }

  const double within = getFollowDistance();
  if (mob_.distanceToSqr(*target) > within * within) {
    return false;
  }
  if (mustSee_) {
    if (mob_.sensing().hasLineOfSight(world, *target)) {
      unseenTicks_ = 0;
    } else if (++unseenTicks_ > reducedTickDelay(unseenMemoryTicks_)) {
      return false;
    }
  }
  mob_.setTarget(target);
  return true;
}

double TargetGoal::getFollowDistance() const {
  return mob_.attributeValue(AttributeId::FollowRange);
}

void TargetGoal::start(World &world) {
  (void)world;
  reachCache_ = kEmptyReachCache;
  reachCacheTime_ = 0;
  unseenTicks_ = 0;
}

void TargetGoal::stop(World &world) {
  (void)world;
  mob_.setTarget(nullptr);
  targetMob_.reset();
}

bool TargetGoal::canAttack(World &world, const LivingEntity *target,
                           const TargetingConditions &conditions) {
  if (target == nullptr) {
    return false;
  }
  if (!conditions.test(world, &mob_, *target)) {
    return false;
  }
  if (!mob_.isWithinHome(target->blockPosition())) {
    return false;
  }
  if (mustReach_) {
    if (--reachCacheTime_ <= 0) {
      reachCache_ = kEmptyReachCache;
    }
    if (reachCache_ == kEmptyReachCache) {
      reachCache_ = canReach(world, *target) ? kCanReachCache : kCantReachCache;
    }
    if (reachCache_ == kCantReachCache) {
      return false;
    }
  }
  return true;
}

bool TargetGoal::canReach(World &world, const LivingEntity &target) {
  reachCacheTime_ = reducedTickDelay(10 + world.random.nextInt(5));
  const auto path = mob_.navigation().createPath(world, target, 0);
  if (!path) {
    return false;
  }
  const Node *last = path->getEndNode();
  if (last == nullptr) {
    return false;
  }
  const Pos targetBlock = target.blockPosition();
  const int xx = last->x - targetBlock.x;
  const int zz = last->z - targetBlock.z;
  return static_cast<double>(xx * xx + zz * zz) <= 2.25;
}

// ===========================================================================
// HurtByTargetGoal
// ===========================================================================

HurtByTargetGoal::HurtByTargetGoal(PathfinderMob &mob, bool alertOthers)
    : TargetGoal(mob, true), alertOthers_(alertOthers) {
  setFlags(Goal::Flag::Target);
}

bool HurtByTargetGoal::canUse(World &world) {
  const int ts = mob_.lastHurtByMobTimestamp();
  const auto lastHurt = mob_.lastHurtByMob();
  if (ts == timestamp_ || !lastHurt) {
    return false;
  }
  if (lastHurt->typeName() == "minecraft:player" &&
      world.rules.universalAnger) {
    return false;
  }
  if ((dynamic_cast<Raider *>(&mob_) || mob_.typeName() == "minecraft:vex") &&
      dynamic_cast<Raider *>(lastHurt.get()))
    return false;
  if ((mob_.typeName() == "minecraft:drowned" ||
       mob_.typeName() == "minecraft:shulker") &&
      mob_.typeName() == lastHurt->typeName())
    return false;
  const TargetingConditions hurtByTargeting =
      TargetingConditions::forCombat()
          .ignoreLineOfSight()
          .ignoreInvisibilityTesting();
  return canAttack(world, lastHurt.get(), hurtByTargeting);
}

void HurtByTargetGoal::start(World &world) {
  auto attacker = mob_.lastHurtByMob();
  mob_.setTarget(attacker);
  targetMob_ = mob_.getTarget();
  timestamp_ = mob_.lastHurtByMobTimestamp();
  unseenMemoryTicks_ = 300;
  if (alertOthers_ && attacker) {
    const Vec3 p = mob_.position;
    const double range = getFollowDistance();
    const auto box = Aabb{p.x, p.y, p.z, p.x + 1, p.y + 1, p.z + 1}.inflate(
        range, 10, range);
    for (auto *entity : world.entitiesIn(box)) {
      auto *other = dynamic_cast<Mob *>(entity);
      if (!other || other == &mob_ || !other->isAlive() || other->isSpectator())
        continue;
      // Zombie.class includes variants, but excludes ZombifiedPiglin from
      // alerts.
      if (mob_.typeName() == "minecraft:zombie") {
        if (!dynamic_cast<Zombie *>(other) ||
            other->typeName() == "minecraft:zombified_piglin")
          continue;
      } else if (mob_.typeName() != other->typeName()) {
        continue;
      }
      if (!other->getTarget() && !other->isAlliedTo(*attacker))
        other->setTarget(attacker);
    }
  }
  TargetGoal::start(world);
}

// ===========================================================================
// NearestAttackableTargetGoal
// ===========================================================================

NearestAttackableTargetGoal::NearestAttackableTargetGoal(
    Mob &mob, TargetClass targetClass, bool mustSee, bool mustReach)
    : NearestAttackableTargetGoal(mob, targetClass, kDefaultRandomInterval,
                                  mustSee, mustReach, {}) {}

NearestAttackableTargetGoal::NearestAttackableTargetGoal(
    Mob &mob, TargetClass targetClass, int randomInterval, bool mustSee,
    bool mustReach, TargetingConditions::Selector selector)
    : TargetGoal(mob, mustSee, mustReach), targetClass_(targetClass),
      randomInterval_(reducedTickDelay(randomInterval)) {
  setFlags(Goal::Flag::Target);
  targetConditions_ = TargetingConditions::forCombat()
                          .setRange(getFollowDistance())
                          .setSelector(std::move(selector));
}

bool NearestAttackableTargetGoal::canUse(World &world) {
  if (randomInterval_ > 0 && world.random.nextInt(randomInterval_) != 0) {
    return false;
  }
  findTarget(world);
  return !target_.expired();
}

Aabb NearestAttackableTargetGoal::getTargetSearchArea(
    double followDistance) const {
  return mob_.boundingBox().inflate(followDistance, followDistance,
                                    followDistance);
}

void NearestAttackableTargetGoal::findTarget(World &world) {
  target_.reset();
  const Vec3 eye = mob_.eyePosition();
  TargetingConditions conditions = targetConditions_;
  conditions.setRange(getFollowDistance());

  if (targetClass_ == TargetClass::Player) {
    if (!world.hasNonSpectatorPlayers()) {
      return;
    }
    const double followDistance = getFollowDistance();
    const double searchRadius =
        followDistance > 0.0
            ? std::max(
                  followDistance,
                  TargetingConditions::kMinVisibilityDistanceForInvisibleTarget)
            : -1.0;
    double bestDistSqr = std::numeric_limits<double>::max();
    std::shared_ptr<LivingEntity> bestPlayer;
    world.forEachNonSpectatorPlayerInRadius(
        mob_.position, searchRadius, [&](Entity &p) {
          auto *sp = dynamic_cast<ServerPlayer *>(&p);
          if (!sp || sp->isRemoved() || sp->creative || sp->spectator) {
            return;
          }
          if (!conditions.test(world, &mob_, *sp)) {
            return;
          }
          const double dSqr = sp->distanceToSqr(eye);
          if (dSqr < bestDistSqr) {
            if (auto shared = std::dynamic_pointer_cast<LivingEntity>(
                    sp->weak_from_this().lock())) {
              bestDistSqr = dSqr;
              bestPlayer = std::move(shared);
            }
          }
        });
    target_ = bestPlayer;
    return;
  }

  const Aabb searchBox = getTargetSearchArea(getFollowDistance());
  double bestDistSqr = std::numeric_limits<double>::max();
  std::shared_ptr<LivingEntity> bestEntity;
  for (Entity *e : world.entitiesIn(searchBox)) {
    if (!e || e == &mob_ || e->isRemoved() || !e->isLiving()) {
      continue;
    }
    auto *living = static_cast<LivingEntity *>(e);
    if (!conditions.test(world, &mob_, *living)) {
      continue;
    }
    const double dSqr = living->distanceToSqr(eye);
    if (dSqr < bestDistSqr) {
      if (auto shared = std::dynamic_pointer_cast<LivingEntity>(
              living->weak_from_this().lock())) {
        bestDistSqr = dSqr;
        bestEntity = std::move(shared);
      }
    }
  }
  target_ = bestEntity;
}

void NearestAttackableTargetGoal::start(World &world) {
  mob_.setTarget(target_.lock());
  TargetGoal::start(world);
}

} // namespace tuff
