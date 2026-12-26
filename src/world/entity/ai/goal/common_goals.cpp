#include "tuff/world/entity/mob/pathfinder_mob.hpp"
#include "tuff/world/entity/ai/goal/common_goals.hpp"
#include "tuff/core/shapes.hpp"
#include "tuff/world/entity/ai/goal/target_goals.hpp"
#include "tuff/world/entity/ai/util/random_pos.hpp"
#include "tuff/world/entity/mob_base.hpp"
#include "tuff/world/fluid/fluid.hpp"
#include "tuff/world/level/world.hpp"

#include <algorithm>
#include <cmath>
#include <limits>
#include <numbers>

namespace tuff {

// ===========================================================================
// FloatGoal
// ===========================================================================

FloatGoal::FloatGoal(Mob &mob) : mob_(mob) {
  setFlags(Goal::Flag::Jump);
  mob.navigation().setCanFloat(true);
}

bool FloatGoal::canUse(World &world) {
  (void)world;
  return (mob_.isInWater() &&
          mob_.fluidHeight(false) > mob_.getFluidJumpThreshold()) ||
         mob_.isInLava();
}

void FloatGoal::tick(World &world) {
  if (world.random.nextFloat() < 0.8f) {
    mob_.jumpControl().jump();
  }
}

// ===========================================================================
// PanicGoal
// ===========================================================================

PanicGoal::PanicGoal(PathfinderMob &mob, double speedModifier)
    : mob_(mob), speedModifier_(speedModifier) {
  setFlags(Goal::Flag::Move);
}

bool PanicGoal::canUse(World &world) {
  const DamageSource *source = mob_.getLastDamageSource(world);
  return source && source->isPanicCause() && shouldPanic() &&
         findRandomPosition(world);
}

bool PanicGoal::shouldPanic() const {
  // The virtual hook lets specialized goals narrow the damage-based trigger.
  return true;
}

bool PanicGoal::findRandomPosition(World &world) {
  if (mob_.isOnFire()) {
    if (const auto waterPos = lookForWater(world, 5)) {
      posX_ = static_cast<double>(waterPos->x);
      posY_ = static_cast<double>(waterPos->y);
      posZ_ = static_cast<double>(waterPos->z);
      return true;
    }
  }
  const auto pos = DefaultRandomPos::getPos(world, mob_, 5, 4);
  if (!pos.has_value()) {
    return false;
  }
  posX_ = pos->x;
  posY_ = pos->y;
  posZ_ = pos->z;
  return true;
}

void PanicGoal::start(World &world) {
  mob_.navigation().moveTo(world, posX_, posY_, posZ_, speedModifier_);
  isRunning_ = true;
}

void PanicGoal::stop(World &world) {
  (void)world;
  isRunning_ = false;
}

bool PanicGoal::canContinueToUse(World &world) {
  (void)world;
  return !mob_.navigation().isDone();
}

std::optional<Pos> PanicGoal::lookForWater(World &world, int xzDist) const {
  const Pos mobPos = mob_.blockPosition();
  const BlockState centerState = world.getBlock(mobPos);
  const VoxelShape shape = centerState.is(Blocks::MOVING_PISTON)
                               ? collisionShape(world, mobPos, centerState)
                               : collisionShape(centerState);
  if (!shape.empty()) {
    return std::nullopt;
  }

  std::optional<Pos> best;
  double bestDistSqr = std::numeric_limits<double>::max();
  for (int dy = -kWaterCheckDistanceVertical; dy <= kWaterCheckDistanceVertical;
       ++dy) {
    for (int dx = -xzDist; dx <= xzDist; ++dx) {
      for (int dz = -xzDist; dz <= xzDist; ++dz) {
        const Pos probe{mobPos.x + dx, mobPos.y + dy, mobPos.z + dz};
        if (fluidHasTag(fluidStateOf(world.getBlock(probe)).getType(),
                        FluidTag::Water)) {
          const double dSqr = static_cast<double>(dx * dx + dy * dy + dz * dz);
          if (dSqr < bestDistSqr) {
            bestDistSqr = dSqr;
            best = probe;
          }
        }
      }
    }
  }
  return best;
}

// ===========================================================================
// RandomStrollGoal
// ===========================================================================

RandomStrollGoal::RandomStrollGoal(PathfinderMob &mob, double speedModifier,
                                   int interval, bool checkNoActionTime)
    : mob_(mob), speedModifier_(speedModifier), interval_(interval),
      checkNoActionTime_(checkNoActionTime) {
  setFlags(Goal::Flag::Move);
}

bool RandomStrollGoal::canUse(World &world) {
  if (mob_.getControllingPassenger() != nullptr) {
    return false;
  }
  if (!forceTrigger_) {
    if (checkNoActionTime_ && mob_.noActionTime >= 100) {
      return false;
    }
    const int delay = reducedTickDelay(interval_);
    if (delay > 0 && mob_.getRandom().nextInt(delay) != 0) {
      return false;
    }
  }
  const auto pos = getPosition(world);
  if (!pos.has_value()) {
    return false;
  }
  wantedX_ = pos->x;
  wantedY_ = pos->y;
  wantedZ_ = pos->z;
  forceTrigger_ = false;
  return true;
}

std::optional<Vec3> RandomStrollGoal::getPosition(World &world) {
  return DefaultRandomPos::getPos(world, mob_, 10, 7);
}

bool RandomStrollGoal::canContinueToUse(World &world) {
  (void)world;
  return !mob_.navigation().isDone() &&
         mob_.getControllingPassenger() == nullptr;
}

void RandomStrollGoal::start(World &world) {
  mob_.navigation().moveTo(world, wantedX_, wantedY_, wantedZ_, speedModifier_);
}

void RandomStrollGoal::stop(World &world) {
  (void)world;
  mob_.navigation().stop();
}

// ===========================================================================
// WaterAvoidingRandomStrollGoal
// ===========================================================================

WaterAvoidingRandomStrollGoal::WaterAvoidingRandomStrollGoal(
    PathfinderMob &mob, double speedModifier, float probability)
    : RandomStrollGoal(mob, speedModifier), probability_(probability) {}

std::optional<Vec3> WaterAvoidingRandomStrollGoal::getPosition(World &world) {
  if (mob_.isInWater()) {
    const auto pos = LandRandomPos::getPos(world, mob_, 15, 7);
    return pos.has_value() ? pos : RandomStrollGoal::getPosition(world);
  }
  return world.random.nextFloat() >= probability_
             ? LandRandomPos::getPos(world, mob_, 10, 7)
             : RandomStrollGoal::getPosition(world);
}

// ===========================================================================
// LookAtPlayerGoal
// ===========================================================================

LookAtPlayerGoal::LookAtPlayerGoal(Mob &mob, float lookDistance,
                                   float probability, bool onlyHorizontal,
                                   bool targetPlayersOnly,
                                   bool (*matchesType)(const LivingEntity &))
    : mob_(mob), lookDistance_(lookDistance), probability_(probability),
      onlyHorizontal_(onlyHorizontal), targetPlayersOnly_(targetPlayersOnly),
      matchesType_(matchesType) {
  setFlags(Goal::Flag::Look);
}

bool LookAtPlayerGoal::canUse(World &world) {
  if (world.random.nextFloat() >= probability_) {
    return false;
  }
  const auto conditions =
      TargetingConditions::forNonCombat().setRange(lookDistance_);
  const Vec3 eye = mob_.eyePosition();
  double bestDistSqr = std::numeric_limits<double>::infinity();
  std::shared_ptr<LivingEntity> best;
  const auto consider = [&](Entity &entity) {
    if (entity.isRemoved() || !entity.isLiving()) {
      return;
    }
    auto &living = static_cast<LivingEntity &>(entity);
    if (matchesType_ && !matchesType_(living))
      return;
    const double distSqr = (living.position - eye).lengthSqr();
    if (distSqr < bestDistSqr && conditions.test(world, &mob_, living)) {
      if (auto candidate = std::static_pointer_cast<LivingEntity>(
              living.weak_from_this().lock())) {
        bestDistSqr = distSqr;
        best = std::move(candidate);
      }
    }
  };

  if (targetPlayersOnly_) {
    const double searchRadius =
        lookDistance_ > 0.0f
            ? std::max(static_cast<double>(lookDistance_),
                       TargetingConditions::kMinVisibilityDistanceForInvisibleTarget)
            : -1.0;
    world.forEachNonSpectatorPlayerInRadius(
        mob_.position, searchRadius, [&](Entity &player) {
          if (!mob_.hasIndirectPassenger(player)) {
            consider(player);
          }
        });
  } else {
    const Aabb box =
        mob_.boundingBox().inflate(lookDistance_, 3.0, lookDistance_);
    for (Entity *entity : world.entitiesIn(box)) {
      if (entity) {
        consider(*entity);
      }
    }
  }

  lookAt_ = best;
  return best != nullptr;
}

bool LookAtPlayerGoal::canContinueToUse(World &world) {
  (void)world;
  const auto target = lookAt_.lock();
  if (!target || !target->isAlive()) {
    return false;
  }
  if (mob_.distanceToSqr(*target) >
      static_cast<double>(lookDistance_ * lookDistance_)) {
    return false;
  }
  return lookTime_ > 0;
}

void LookAtPlayerGoal::start(World &world) {
  lookTime_ = adjustedTickDelay(40 + world.random.nextInt(40));
}

void LookAtPlayerGoal::stop(World &world) {
  (void)world;
  lookAt_.reset();
}

void LookAtPlayerGoal::tick(World &world) {
  (void)world;
  if (const auto target = lookAt_.lock(); target && target->isAlive()) {
    const double targetY =
        onlyHorizontal_ ? mob_.eyePosition().y : target->eyePosition().y;
    mob_.lookControl().setLookAt(target->position.x, targetY,
                                 target->position.z);
    --lookTime_;
  }
}

// ===========================================================================
// RandomLookAroundGoal
// ===========================================================================

RandomLookAroundGoal::RandomLookAroundGoal(Mob &mob) : mob_(mob) {
  setFlags(Goal::Flag::Move | Goal::Flag::Look);
}

bool RandomLookAroundGoal::canUse(World &world) {
  return world.random.nextFloat() < 0.02f;
}

bool RandomLookAroundGoal::canContinueToUse(World &world) {
  (void)world;
  return lookTime_ >= 0;
}

void RandomLookAroundGoal::start(World &world) {
  const double rnd = 2.0 * std::numbers::pi * world.random.nextDouble();
  relX_ = std::cos(rnd);
  relZ_ = std::sin(rnd);
  lookTime_ = 20 + world.random.nextInt(20);
}

void RandomLookAroundGoal::tick(World &world) {
  (void)world;
  --lookTime_;
  mob_.lookControl().setLookAt(mob_.position.x + relX_, mob_.eyePosition().y,
                               mob_.position.z + relZ_);
}

} // namespace tuff
