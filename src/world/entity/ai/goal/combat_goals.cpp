#include "tuff/world/entity/mob/overworld_monsters.hpp"
#include "tuff/world/entity/mob/pathfinder_mob.hpp"
#include "tuff/world/entity/ai/goal/combat_goals.hpp"
#include "tuff/world/entity/mob_base.hpp"
#include "tuff/world/entity/player.hpp"
#include "tuff/world/level/world.hpp"

#include <algorithm>

namespace tuff {

namespace {

bool isNoCreativeOrSpectator(const Entity *entity) noexcept {
  if (!entity) {
    return false;
  }
  if (const auto *player = dynamic_cast<const ServerPlayer *>(entity)) {
    return !player->creative && !player->spectator;
  }
  return !entity->isSpectator();
}

bool isTargetInWorld(const World &world, const Entity &target) noexcept {
  if (target.isRemoved()) {
    return false;
  }
  if (const World *targetWorld = target.lastWorldPtr(); targetWorld != nullptr) {
    return targetWorld == &world;
  }
  return target.id <= 0 || world.hasEntityUuid(target.uuid);
}

} // namespace

// ===========================================================================
// MeleeAttackGoal
// ===========================================================================

MeleeAttackGoal::MeleeAttackGoal(PathfinderMob &mob, double speedModifier,
                                 bool followingTargetEvenIfNotSeen)
    : mob_(mob), speedModifier_(speedModifier),
      followingTargetEvenIfNotSeen_(followingTargetEvenIfNotSeen) {
  setFlags(Goal::Flag::Move | Goal::Flag::Look);
}

bool MeleeAttackGoal::canUse(World &world) {
  const std::int64_t time = world.gameTime();
  if (time - lastCanUseCheck_ < kCooldownBetweenCanUseChecks) {
    return false;
  }
  lastCanUseCheck_ = time;
  const auto target = mob_.getTarget();
  if (!target || !target->isAlive() || !isTargetInWorld(world, *target)) {
    return false;
  }
  path_ = mob_.navigation().createPath(world, *target, 0);
  return path_ != nullptr || mob_.isWithinMeleeAttackRange(*target);
}

bool MeleeAttackGoal::canContinueToUse(World &world) {
  const auto target = mob_.getTarget();
  if (!target || !target->isAlive() || !isTargetInWorld(world, *target)) {
    return false;
  }
  if (!followingTargetEvenIfNotSeen_) {
    return !mob_.navigation().isDone();
  }
  if (!mob_.isWithinHome(target->blockPosition())) {
    return false;
  }
  return isNoCreativeOrSpectator(target.get());
}

void MeleeAttackGoal::start(World &world) {
  mob_.navigation().moveTo(world, std::move(path_), speedModifier_);
  mob_.setAggressive(true);
  ticksUntilNextPathRecalculation_ = 0;
  ticksUntilNextAttack_ = 0;
}

void MeleeAttackGoal::stop(World &world) {
  (void)world;
  const auto target = mob_.getTarget();
  if (!isNoCreativeOrSpectator(target.get())) {
    mob_.setTarget(nullptr);
  }
  mob_.setAggressive(false);
  mob_.navigation().stop();
}

void MeleeAttackGoal::tick(World &world) {
  const auto target = mob_.getTarget();
  if (!target || !isTargetInWorld(world, *target)) {
    mob_.setTarget(nullptr);
    return;
  }
  mob_.lookControl().setLookAt(*target, 30.0f, 30.0f);
  ticksUntilNextPathRecalculation_ =
      std::max(ticksUntilNextPathRecalculation_ - 1, 0);

  if ((followingTargetEvenIfNotSeen_ ||
       mob_.sensing().hasLineOfSight(world, *target)) &&
      ticksUntilNextPathRecalculation_ <= 0 &&
      ((pathedTargetX_ == 0.0 && pathedTargetY_ == 0.0 &&
        pathedTargetZ_ == 0.0) ||
       target->distanceToSqr(pathedTargetX_, pathedTargetY_, pathedTargetZ_) >=
           1.0 ||
       world.random.nextFloat() < 0.05f)) {
    pathedTargetX_ = target->position.x;
    pathedTargetY_ = target->position.y;
    pathedTargetZ_ = target->position.z;
    ticksUntilNextPathRecalculation_ = 4 + world.random.nextInt(7);
    const double targetDistanceSqr = mob_.distanceToSqr(*target);
    if (targetDistanceSqr > 1024.0) {
      ticksUntilNextPathRecalculation_ += 10;
    } else if (targetDistanceSqr > 256.0) {
      ticksUntilNextPathRecalculation_ += 5;
    }
    if (!mob_.navigation().moveTo(world, *target, speedModifier_)) {
      ticksUntilNextPathRecalculation_ += 15;
    }
    ticksUntilNextPathRecalculation_ =
        effectiveTickDelay(ticksUntilNextPathRecalculation_);
  }

  ticksUntilNextAttack_ = std::max(ticksUntilNextAttack_ - 1, 0);
  checkAndPerformAttack(world, *target);
}

void MeleeAttackGoal::checkAndPerformAttack(World &world,
                                            LivingEntity &target) {
  if (canPerformAttack(world, target)) {
    resetAttackCooldown();
    mob_.doHurtTarget(world, target);
  }
}

bool MeleeAttackGoal::canPerformAttack(World &world,
                                       const LivingEntity &target) {
  return isTargetInWorld(world, target) && isTimeToAttack() &&
         mob_.isWithinMeleeAttackRange(target) &&
         mob_.sensing().hasLineOfSight(world, target);
}

// ===========================================================================
// SwellGoal
// ===========================================================================

SwellGoal::SwellGoal(Creeper &creeper) : creeper_(creeper) {
  setFlags(Goal::Flag::Move);
}

bool SwellGoal::canUse(World &world) {
  const auto target = creeper_.getTarget();
  return creeper_.getSwellDir() > 0 ||
         (target != nullptr && !target->isDeadOrDying() &&
          isTargetInWorld(world, *target) &&
          creeper_.distanceToSqr(*target) < 9.0);
}

void SwellGoal::start(World &world) {
  (void)world;
  creeper_.navigation().stop();
  target_ = creeper_.getTarget();
}

void SwellGoal::stop(World &world) {
  (void)world;
  target_.reset();
}

void SwellGoal::tick(World &world) {
  const auto target = target_.lock();
  if (!target || target->isDeadOrDying() || !isTargetInWorld(world, *target)) {
    creeper_.setSwellDir(-1);
    return;
  }
  if (creeper_.distanceToSqr(*target) > 49.0 ||
      !creeper_.sensing().hasLineOfSight(world, *target)) {
    creeper_.setSwellDir(-1);
  } else {
    creeper_.setSwellDir(1);
  }
}

} // namespace tuff
