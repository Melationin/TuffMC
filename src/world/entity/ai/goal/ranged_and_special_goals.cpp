#include "tuff/world/entity/ai/goal/ranged_and_special_goals.hpp"
#include "tuff/world/entity/entity_section_manager.hpp"
#include "tuff/world/entity/ai/navigation/ground_path_navigation.hpp"
#include "tuff/world/entity/ai/util/random_pos.hpp"
#include "tuff/world/entity/mob.hpp"
#include "tuff/world/entity/player.hpp"
#include "tuff/world/level/world.hpp"

#include <algorithm>
#include <cmath>
#include <limits>
#include <utility>

namespace tuff {

namespace {

bool isBrightDaytimeWithSkyLight(const World &world) noexcept {
  return world.dimension().hasSkyLight && !world.dimension().hasFixedTime &&
         world.skyDarken < 4;
}

void setLivingUsingFlag(Mob &mob, bool isUsing) {
  auto flags =
      mob.entityData().get<std::int8_t>(LivingEntity::kDataLivingFlagsId);
  if (isUsing) {
    flags = static_cast<std::int8_t>((flags | LivingEntity::kLivingFlagIsUsing) &
                                     ~LivingEntity::kLivingFlagOffHand);
  } else {
    flags = static_cast<std::int8_t>(flags & ~LivingEntity::kLivingFlagIsUsing);
  }
  mob.entityData().set(LivingEntity::kDataLivingFlagsId, flags);
}

} // namespace

// ===========================================================================
// RangedBowAttackGoal
// ===========================================================================

RangedBowAttackGoal::RangedBowAttackGoal(Mob &mob, RangedAttackMob &attacker,
                                         double speedModifier,
                                         int attackIntervalMin,
                                         float attackRadius)
    : mob_(mob), attacker_(attacker), speedModifier_(speedModifier),
      attackIntervalMin_(attackIntervalMin),
      attackRadiusSqr_(attackRadius * attackRadius) {
  setFlags(Goal::Flag::Move | Goal::Flag::Look);
}

float RangedBowAttackGoal::getPowerForTime(int ticks) noexcept {
  float f = static_cast<float>(ticks) / 20.0f;
  f = (f * f + f * 2.0f) / 3.0f;
  return std::clamp(f, 0.0f, 1.0f);
}

bool RangedBowAttackGoal::isHoldingBow() const {
  return mob_.getItemBySlot(EquipmentSlot::MainHand).is(Items::BOW);
}

void RangedBowAttackGoal::startUsingBow() {
  usingItem_ = true;
  usingItemTicks_ = 0;
  setLivingUsingFlag(mob_, true);
}

void RangedBowAttackGoal::stopUsingBow() {
  if (!usingItem_) {
    return;
  }
  usingItem_ = false;
  usingItemTicks_ = 0;
  setLivingUsingFlag(mob_, false);
}

bool RangedBowAttackGoal::canUse(World &world) {
  (void)world;
  return mob_.getTarget() != nullptr && isHoldingBow();
}

bool RangedBowAttackGoal::canContinueToUse(World &world) {
  return (canUse(world) || !mob_.navigation().isDone()) && isHoldingBow();
}

void RangedBowAttackGoal::start(World &world) {
  Goal::start(world);
  mob_.setAggressive(true);
}

void RangedBowAttackGoal::stop(World &world) {
  Goal::stop(world);
  mob_.setAggressive(false);
  seeTime_ = 0;
  attackTime_ = -1;
  stopUsingBow();
}

void RangedBowAttackGoal::tick(World &world) {
  const auto target = mob_.getTarget();
  if (!target) {
    return;
  }
  const double targetDistSqr = mob_.distanceToSqr(*target);
  const bool hasLineOfSight = mob_.sensing().hasLineOfSight(world, *target);
  const bool hadLineOfSight = seeTime_ > 0;
  if (hasLineOfSight != hadLineOfSight) {
    seeTime_ = 0;
  }
  if (hasLineOfSight) {
    ++seeTime_;
  } else {
    --seeTime_;
  }

  if (!(targetDistSqr > static_cast<double>(attackRadiusSqr_)) &&
      seeTime_ >= 20) {
    mob_.navigation().stop();
    ++strafingTime_;
  } else {
    mob_.navigation().moveTo(world, *target, speedModifier_);
    strafingTime_ = -1;
  }

  if (strafingTime_ >= 20) {
    if (world.random.nextFloat() < 0.3f) {
      strafingClockwise_ = !strafingClockwise_;
    }
    if (world.random.nextFloat() < 0.3f) {
      strafingBackwards_ = !strafingBackwards_;
    }
    strafingTime_ = 0;
  }

  if (strafingTime_ > -1) {
    if (targetDistSqr > static_cast<double>(attackRadiusSqr_) * 0.75) {
      strafingBackwards_ = false;
    } else if (targetDistSqr < static_cast<double>(attackRadiusSqr_) * 0.25) {
      strafingBackwards_ = true;
    }
    mob_.moveControl().strafe(strafingBackwards_ ? -0.5f : 0.5f,
                              strafingClockwise_ ? 0.5f : -0.5f);
    if (auto vehicle = std::dynamic_pointer_cast<Mob>(mob_.getVehicle())) {
      if (vehicle->getControllingPassenger().get() == &mob_) {
        vehicle->lookAt(*target, 30.0f, 30.0f);
      }
    }
    mob_.lookAt(*target, 30.0f, 30.0f);
  } else {
    mob_.lookControl().setLookAt(*target, 30.0f, 30.0f);
  }

  if (usingItem_) {
    ++usingItemTicks_;
    if (!hasLineOfSight && seeTime_ < -60) {
      stopUsingBow();
    } else if (hasLineOfSight) {
      const int pullTime = usingItemTicks_;
      if (pullTime >= 20) {
        stopUsingBow();
        attacker_.performRangedAttack(world, *target,
                                      getPowerForTime(pullTime));
        attackTime_ = attackIntervalMin_;
      }
    }
  } else if (--attackTime_ <= 0 && seeTime_ >= -60) {
    startUsingBow();
  }
}

// ===========================================================================
// RangedAttackGoal
// ===========================================================================

RangedAttackGoal::RangedAttackGoal(Mob &mob, RangedAttackMob &attacker,
                                   double speedModifier, int attackInterval,
                                   float attackRadius)
    : RangedAttackGoal(mob, attacker, speedModifier, attackInterval,
                       attackInterval, attackRadius) {}

RangedAttackGoal::RangedAttackGoal(Mob &mob, RangedAttackMob &attacker,
                                   double speedModifier, int attackIntervalMin,
                                   int attackIntervalMax, float attackRadius)
    : mob_(mob), attacker_(attacker), speedModifier_(speedModifier),
      attackIntervalMin_(attackIntervalMin),
      attackIntervalMax_(attackIntervalMax), attackRadius_(attackRadius),
      attackRadiusSqr_(attackRadius * attackRadius) {
  setFlags(Goal::Flag::Move | Goal::Flag::Look);
}

bool RangedAttackGoal::canUse(World &world) {
  (void)world;
  const auto bestTarget = mob_.getTarget();
  if (bestTarget != nullptr && bestTarget->isAlive()) {
    target_ = bestTarget;
    return true;
  }
  return false;
}

bool RangedAttackGoal::canContinueToUse(World &world) {
  if (canUse(world)) {
    return true;
  }
  const auto target = target_.lock();
  return target != nullptr && target->isAlive() && !mob_.navigation().isDone();
}

void RangedAttackGoal::stop(World &world) {
  (void)world;
  target_.reset();
  seeTime_ = 0;
  attackTime_ = -1;
}

void RangedAttackGoal::tick(World &world) {
  const auto target = target_.lock();
  if (!target) {
    return;
  }
  const double targetDistSqr = mob_.distanceToSqr(*target);
  const bool hasLineOfSight = mob_.sensing().hasLineOfSight(world, *target);
  if (hasLineOfSight) {
    ++seeTime_;
  } else {
    seeTime_ = 0;
  }

  if (!(targetDistSqr > static_cast<double>(attackRadiusSqr_)) &&
      seeTime_ >= 5) {
    mob_.navigation().stop();
  } else {
    mob_.navigation().moveTo(world, *target, speedModifier_);
  }

  mob_.lookControl().setLookAt(*target, 30.0f, 30.0f);
  const float safeRadius = attackRadius_ > 0.0f ? attackRadius_ : 1.0f;
  const float dist =
      static_cast<float>(std::sqrt(targetDistSqr)) / safeRadius;
  if (--attackTime_ == 0) {
    if (!hasLineOfSight) {
      return;
    }
    const float power = std::clamp(dist, 0.1f, 1.0f);
    attacker_.performRangedAttack(world, *target, power);
    attackTime_ = static_cast<int>(std::floor(
        dist * static_cast<float>(attackIntervalMax_ - attackIntervalMin_) +
        static_cast<float>(attackIntervalMin_)));
  } else if (attackTime_ < 0) {
    const double d = static_cast<double>(dist);
    const double lerped =
        static_cast<double>(attackIntervalMin_) +
        d * static_cast<double>(attackIntervalMax_ - attackIntervalMin_);
    attackTime_ = static_cast<int>(std::floor(lerped));
  }
}

// ===========================================================================
// LeapAtTargetGoal
// ===========================================================================

LeapAtTargetGoal::LeapAtTargetGoal(Mob &mob, float yd) : mob_(mob), yd_(yd) {
  setFlags(Goal::Flag::Jump | Goal::Flag::Move);
}

bool LeapAtTargetGoal::canUse(World &world) {
  if (mob_.getControllingPassenger() != nullptr) {
    return false;
  }
  const auto target = mob_.getTarget();
  if (!target) {
    return false;
  }
  target_ = target;
  const double distSqr = mob_.distanceToSqr(*target);
  if (distSqr < 4.0 || distSqr > 16.0) {
    return false;
  }
  if (!mob_.onGround) {
    return false;
  }
  const int delay = adjustedTickDelay(5);
  return delay <= 0 || world.random.nextInt(delay) == 0;
}

bool LeapAtTargetGoal::canContinueToUse(World &world) {
  (void)world;
  return !mob_.onGround;
}

void LeapAtTargetGoal::start(World &world) {
  (void)world;
  const auto target = target_.lock();
  if (!target) {
    return;
  }
  const Vec3 movement = mob_.deltaMovement;
  Vec3 delta{target->position.x - mob_.position.x, 0.0,
             target->position.z - mob_.position.z};
  if (delta.lengthSqr() > 1.0e-7) {
    delta = delta.normalize() * 0.4 + movement * 0.2;
  }
  mob_.setDeltaMovement(delta.x, static_cast<double>(yd_), delta.z);
}

void LeapAtTargetGoal::stop(World &world) {
  (void)world;
  target_.reset();
}

// ===========================================================================
// RestrictSunGoal
// ===========================================================================

RestrictSunGoal::RestrictSunGoal(PathfinderMob &mob) : mob_(mob) {}

bool RestrictSunGoal::canUse(World &world) {
  return isBrightDaytimeWithSkyLight(world) &&
         mob_.getItemBySlot(EquipmentSlot::Head).empty() &&
         GoalUtils::hasGroundPathNavigation(mob_) &&
         dynamic_cast<GroundPathNavigation *>(&mob_.navigation()) != nullptr;
}

void RestrictSunGoal::start(World &world) {
  (void)world;
  if (auto *nav = dynamic_cast<GroundPathNavigation *>(&mob_.navigation())) {
    nav->setAvoidSun(true);
  }
}

void RestrictSunGoal::stop(World &world) {
  (void)world;
  if (GoalUtils::hasGroundPathNavigation(mob_)) {
    if (auto *nav = dynamic_cast<GroundPathNavigation *>(&mob_.navigation())) {
      nav->setAvoidSun(false);
    }
  }
}

// ===========================================================================
// FleeSunGoal
// ===========================================================================

FleeSunGoal::FleeSunGoal(PathfinderMob &mob, double speedModifier)
    : mob_(mob), speedModifier_(speedModifier) {
  setFlags(Goal::Flag::Move);
}

bool FleeSunGoal::canUse(World &world) {
  if (mob_.getTarget() != nullptr) {
    return false;
  }
  if (!isBrightDaytimeWithSkyLight(world)) {
    return false;
  }
  if (!mob_.isOnFire()) {
    return false;
  }
  if (!world.canSeeSky(mob_.blockPosition())) {
    return false;
  }
  if (!mob_.getItemBySlot(EquipmentSlot::Head).empty()) {
    return false;
  }
  return setWantedPos(world);
}

bool FleeSunGoal::setWantedPos(World &world) {
  const auto pos = getHidePos(world);
  if (!pos.has_value()) {
    return false;
  }
  wantedX_ = pos->x;
  wantedY_ = pos->y;
  wantedZ_ = pos->z;
  return true;
}

bool FleeSunGoal::canContinueToUse(World &world) {
  (void)world;
  return !mob_.navigation().isDone();
}

void FleeSunGoal::start(World &world) {
  mob_.navigation().moveTo(world, wantedX_, wantedY_, wantedZ_, speedModifier_);
}

std::optional<Vec3> FleeSunGoal::getHidePos(World &world) const {
  const Pos pos = mob_.blockPosition();
  for (int i = 0; i < 10; ++i) {
    const Pos randomPos{
        pos.x + world.random.nextInt(20) - 10,
        pos.y + world.random.nextInt(6) - 3,
        pos.z + world.random.nextInt(20) - 10,
    };
    if (!world.canSeeSky(randomPos) &&
        mob_.getWalkTargetValue(world, randomPos) < 0.0f) {
      return Vec3{static_cast<double>(randomPos.x) + 0.5,
                  static_cast<double>(randomPos.y),
                  static_cast<double>(randomPos.z) + 0.5};
    }
  }
  return std::nullopt;
}

// ===========================================================================
// AvoidEntityGoal
// ===========================================================================

AvoidEntityGoal::AvoidEntityGoal(
    PathfinderMob &mob, std::function<bool(const LivingEntity &)> predicate,
    float maxDist, double walkSpeedModifier, double sprintSpeedModifier)
    : mob_(mob), predicate_(std::move(predicate)), maxDist_(maxDist),
      walkSpeedModifier_(walkSpeedModifier),
      sprintSpeedModifier_(sprintSpeedModifier) {
  setFlags(Goal::Flag::Move);
  avoidEntityTargeting_ = TargetingConditions::forCombat()
                              .setRange(static_cast<double>(maxDist_))
                              .setSelector([this](const LivingEntity &target,
                                                  World &) {
                                if (target.isPlayer()) {
                                  const auto *player =
                                      static_cast<const ServerPlayer *>(&target);
                                  if (player->creative || player->spectator) {
                                    return false;
                                  }
                                }
                                return !target.isSpectator() &&
                                       (!predicate_ || predicate_(target));
                              });
}

AvoidEntityGoal::AvoidEntityGoal(
    PathfinderMob &mob, std::initializer_list<EntityTypeId> targetTypes,
    float maxDist, double walkSpeedModifier, double sprintSpeedModifier,
    std::function<bool(const LivingEntity &)> extraPredicate)
    : AvoidEntityGoal(mob, std::move(extraPredicate), maxDist,
                      walkSpeedModifier, sprintSpeedModifier) {
  targetTypes_.reserve(targetTypes.size());
  for (EntityTypeId tid : targetTypes) {
    targetTypes_.push_back(static_cast<std::uint16_t>(tid));
  }
}

bool AvoidEntityGoal::canUse(World &world) {
  const Aabb searchBox = mob_.boundingBox().inflate(
      static_cast<double>(maxDist_), 3.0, static_cast<double>(maxDist_));
  double bestDistSqr = std::numeric_limits<double>::max();
  std::shared_ptr<LivingEntity> nearest;
  auto visitCandidate = [&](Entity &entity) {
    if (&entity == &mob_ || entity.isRemoved() || !entity.isLiving() ||
        !entity.isAlive() || entity.isSpectator()) {
      return;
    }
    auto *living = static_cast<LivingEntity *>(&entity);
    if (!avoidEntityTargeting_.test(world, &mob_, *living)) {
      return;
    }
    const double dSqr = mob_.distanceToSqr(*living);
    if (dSqr < bestDistSqr) {
      if (auto shared = std::dynamic_pointer_cast<LivingEntity>(
              living->weak_from_this().lock())) {
        bestDistSqr = dSqr;
        nearest = std::move(shared);
      }
    }
  };
  if (!targetTypes_.empty()) {
    world.forEachEntityOfTypes(searchBox, targetTypes_, visitCandidate);
  } else {
    world.forEachEntityInFlags(
        searchBox, static_cast<std::uint8_t>(EntitySectionFlag::Active),
        visitCandidate);
  }

  toAvoid_ = nearest;
  if (!nearest) {
    return false;
  }

  const auto pos =
      DefaultRandomPos::getPosAway(world, mob_, 16, 7, nearest->position);
  if (!pos.has_value()) {
    return false;
  }
  if (nearest->distanceToSqr(*pos) < nearest->distanceToSqr(mob_)) {
    return false;
  }

  path_ = mob_.navigation().createPath(world, pos->x, pos->y, pos->z, 0);
  return path_ != nullptr;
}

bool AvoidEntityGoal::canContinueToUse(World &world) {
  (void)world;
  return !mob_.navigation().isDone();
}

void AvoidEntityGoal::start(World &world) {
  mob_.navigation().moveTo(world, std::move(path_), walkSpeedModifier_);
}

void AvoidEntityGoal::stop(World &world) {
  (void)world;
  toAvoid_.reset();
}

void AvoidEntityGoal::tick(World &world) {
  (void)world;
  const auto avoid = toAvoid_.lock();
  if (!avoid) {
    return;
  }
  if (mob_.distanceToSqr(*avoid) < 49.0) {
    mob_.navigation().setSpeedModifier(sprintSpeedModifier_);
  } else {
    mob_.navigation().setSpeedModifier(walkSpeedModifier_);
  }
}

} // namespace tuff
