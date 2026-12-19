#include "tuff/world/entity/mob/ageable_mob.hpp"
#include "tuff/world/entity/mob/livestock.hpp"
#include "tuff/world/entity/ai/goal/animal_goals.hpp"
#include "tuff/world/block/block.hpp"
#include "tuff/world/entity/mob_base.hpp"
#include "tuff/world/entity/player.hpp"
#include "tuff/world/level/gameevent/game_event.hpp"
#include "tuff/world/level/world.hpp"

#include <algorithm>
#include <cmath>
#include <limits>

namespace tuff {

// ===========================================================================
// BreedGoal
// ===========================================================================

BreedGoal::BreedGoal(Animal &animal, double speedModifier)
    : animal_(animal), speedModifier_(speedModifier) {
  setFlags(Goal::Flag::Move | Goal::Flag::Look);
}

bool BreedGoal::canUse(World &world) {
  if (!animal_.isInLove()) {
    return false;
  }
  auto partner = getFreePartner(world);
  partner_ = partner;
  return partner != nullptr;
}

bool BreedGoal::canContinueToUse(World &world) {
  (void)world;
  const auto partner = partner_.lock();
  return partner != nullptr && partner->isAlive() && partner->isInLove() &&
         loveTime_ < 60 && !partner->isPanicking();
}

void BreedGoal::stop(World &world) {
  (void)world;
  partner_.reset();
  loveTime_ = 0;
}

void BreedGoal::tick(World &world) {
  const auto partner = partner_.lock();
  if (!partner || !partner->isAlive()) {
    return;
  }
  animal_.lookControl().setLookAt(*partner, 10.0f,
                                  static_cast<float>(animal_.getMaxHeadXRot()));
  animal_.navigation().moveTo(world, *partner, speedModifier_);
  ++loveTime_;
  if (loveTime_ >= adjustedTickDelay(60) &&
      animal_.distanceToSqr(*partner) < 9.0) {
    breed(world, *partner);
  }
}

void BreedGoal::breed(World &world, Animal &partner) {
  animal_.spawnChildFromBreeding(world, partner);
}

std::shared_ptr<Animal> BreedGoal::getFreePartner(World &world) const {
  const TargetingConditions partnerTargeting =
      TargetingConditions::forNonCombat().setRange(8.0).ignoreLineOfSight();
  const Aabb searchBox = animal_.boundingBox().inflate(8.0);
  double bestDistSqr = std::numeric_limits<double>::max();
  std::shared_ptr<Animal> bestPartner;

  for (Entity *e : world.entitiesIn(searchBox)) {
    if (!e || e == &animal_ || e->isRemoved()) {
      continue;
    }
    auto *candidate = dynamic_cast<Animal *>(e);
    if (!candidate) {
      continue;
    }
    if (!partnerTargeting.test(world, &animal_, *candidate)) {
      continue;
    }
    if (!animal_.canMate(*candidate) || candidate->isPanicking()) {
      continue;
    }
    const double distSqr = animal_.distanceToSqr(*candidate);
    if (distSqr < bestDistSqr) {
      if (auto shared = std::dynamic_pointer_cast<Animal>(
              candidate->weak_from_this().lock())) {
        bestDistSqr = distSqr;
        bestPartner = std::move(shared);
      }
    }
  }
  return bestPartner;
}

// ===========================================================================
// TemptGoal
// ===========================================================================

TemptGoal::TemptGoal(PathfinderMob &mob, double speedModifier,
                     std::function<bool(const ItemStack &)> items,
                     bool canScare, double stopDistance)
    : mob_(mob), speedModifier_(speedModifier), items_(std::move(items)),
      canScare_(canScare), stopDistance_(stopDistance) {
  setFlags(Goal::Flag::Move | Goal::Flag::Look);
  targetingConditions_ =
      TargetingConditions::forNonCombat()
          .ignoreLineOfSight()
          .setSelector([this](const LivingEntity &target, World &) {
            return shouldFollow(target);
          });
}

bool TemptGoal::shouldFollow(const LivingEntity &entity) const {
  if (!items_) {
    return false;
  }
  return items_(entity.getItemBySlot(EquipmentSlot::MainHand)) ||
         items_(entity.getItemBySlot(EquipmentSlot::OffHand));
}

bool TemptGoal::canUse(World &world) {
  if (calmDown_ > 0) {
    --calmDown_;
    return false;
  }
  const double temptRange =
      mob_.attributes().hasAttribute(AttributeId::TemptRange)
          ? mob_.attributeValue(AttributeId::TemptRange)
          : kTemptRange;
  targetingConditions_.setRange(temptRange);
  const double searchRadius =
      temptRange > 0.0
          ? std::max(temptRange,
                     TargetingConditions::kMinVisibilityDistanceForInvisibleTarget)
          : -1.0;
  double bestDistSqr = std::numeric_limits<double>::max();
  std::shared_ptr<ServerPlayer> bestPlayer;
  world.forEachNonSpectatorPlayerInRadius(
      mob_.position, searchRadius, [&](Entity &p) {
        auto *sp = dynamic_cast<ServerPlayer *>(&p);
        if (!sp || sp->isRemoved() || !sp->isAlive() || sp->isSpectator()) {
          return;
        }
        if (!targetingConditions_.test(world, &mob_, *sp)) {
          return;
        }
        const double distSqr = mob_.distanceToSqr(*sp);
        if (distSqr < bestDistSqr) {
          if (auto shared = std::dynamic_pointer_cast<ServerPlayer>(
                  sp->weak_from_this().lock())) {
            bestDistSqr = distSqr;
            bestPlayer = std::move(shared);
          }
        }
      });
  player_ = bestPlayer;
  return bestPlayer != nullptr;
}

bool TemptGoal::canContinueToUse(World &world) {
  if (canScare()) {
    const auto p = player_.lock();
    if (!p || !p->isAlive()) {
      return false;
    }
    if (mob_.distanceToSqr(*p) < 36.0) {
      if (p->distanceToSqr(px_, py_, pz_) > 0.010000000000000002) {
        return false;
      }
      if (std::abs(static_cast<double>(p->pitch) - pRotX_) > 5.0 ||
          std::abs(static_cast<double>(p->yaw) - pRotY_) > 5.0) {
        return false;
      }
    } else {
      px_ = p->position.x;
      py_ = p->position.y;
      pz_ = p->position.z;
    }
    pRotX_ = static_cast<double>(p->pitch);
    pRotY_ = static_cast<double>(p->yaw);
  }
  return canUse(world);
}

void TemptGoal::start(World &world) {
  (void)world;
  if (const auto p = player_.lock()) {
    px_ = p->position.x;
    py_ = p->position.y;
    pz_ = p->position.z;
    pRotX_ = static_cast<double>(p->pitch);
    pRotY_ = static_cast<double>(p->yaw);
  }
  isRunning_ = true;
}

void TemptGoal::stop(World &world) {
  (void)world;
  player_.reset();
  mob_.navigation().stop();
  calmDown_ = reducedTickDelay(100);
  isRunning_ = false;
}

void TemptGoal::tick(World &world) {
  const auto p = player_.lock();
  if (!p || !p->isAlive()) {
    return;
  }
  mob_.lookControl().setLookAt(*p,
                               static_cast<float>(mob_.getMaxHeadYRot() + 20),
                               static_cast<float>(mob_.getMaxHeadXRot()));
  if (mob_.distanceToSqr(*p) < stopDistance_ * stopDistance_) {
    mob_.navigation().stop();
  } else {
    mob_.navigation().moveTo(world, *p, speedModifier_);
  }
}

// ===========================================================================
// FollowParentGoal
// ===========================================================================

FollowParentGoal::FollowParentGoal(Animal &animal, double speedModifier)
    : animal_(animal), speedModifier_(speedModifier) {}

bool FollowParentGoal::canUse(World &world) {
  if (animal_.getAge() >= 0) {
    return false;
  }
  const Aabb searchBox = animal_.boundingBox().inflate(
      static_cast<double>(kHorizontalScanRange),
      static_cast<double>(kVerticalScanRange),
      static_cast<double>(kHorizontalScanRange));
  std::shared_ptr<Animal> closest;
  double closestDistSqr = std::numeric_limits<double>::max();

  for (Entity *e : world.entitiesIn(searchBox)) {
    if (!e || e == &animal_ || e->isRemoved()) {
      continue;
    }
    auto *candidate = dynamic_cast<Animal *>(e);
    if (!candidate || candidate->typeName() != animal_.typeName() ||
        !candidate->isAlive() || candidate->getAge() < 0) {
      continue;
    }
    const double distSqr = animal_.distanceToSqr(*candidate);
    if (distSqr <= closestDistSqr) {
      if (auto shared = std::dynamic_pointer_cast<Animal>(
              candidate->weak_from_this().lock())) {
        closestDistSqr = distSqr;
        closest = std::move(shared);
      }
    }
  }

  if (!closest || closestDistSqr < 9.0) {
    return false;
  }
  parent_ = closest;
  return true;
}

bool FollowParentGoal::canContinueToUse(World &world) {
  (void)world;
  if (animal_.getAge() >= 0) {
    return false;
  }
  const auto parent = parent_.lock();
  if (!parent || !parent->isAlive()) {
    return false;
  }
  const double distSqr = animal_.distanceToSqr(*parent);
  return distSqr >= 9.0 && distSqr <= 256.0;
}

void FollowParentGoal::start(World &world) {
  (void)world;
  timeToRecalcPath_ = 0;
}

void FollowParentGoal::stop(World &world) {
  (void)world;
  parent_.reset();
}

void FollowParentGoal::tick(World &world) {
  if (--timeToRecalcPath_ <= 0) {
    timeToRecalcPath_ = adjustedTickDelay(10);
    if (const auto parent = parent_.lock()) {
      animal_.navigation().moveTo(world, *parent, speedModifier_);
    }
  }
}

// ===========================================================================
// EatBlockGoal
// ===========================================================================

EatBlockGoal::EatBlockGoal(Mob &mob) : mob_(mob) {
  setFlags(Goal::Flag::Move | Goal::Flag::Look | Goal::Flag::Jump);
}

bool EatBlockGoal::isEdible(const World &world, const BlockState &state) {
  if (auto tagged = world.hasBlockTag(state, "minecraft:edible_for_sheep")) {
    return *tagged;
  }
  return state.is(Blocks::SHORT_GRASS) || state.is(Blocks::FERN) ||
         state.is(Blocks::SHORT_DRY_GRASS) ||
         state.is(Blocks::TALL_DRY_GRASS);
}

bool EatBlockGoal::canUse(World &world) {
  if (world.random.nextInt(adjustedTickDelay(mob_.isBaby() ? 50 : 1000)) !=
      0) {
    return false;
  }
  const Pos pos = mob_.blockPosition();
  if (isEdible(world, world.getBlock(pos))) {
    return true;
  }
  return world.getBlock(pos.relative(Direction::Down)).is(Blocks::GRASS_BLOCK);
}

void EatBlockGoal::start(World &world) {
  eatAnimationTick_ = adjustedTickDelay(kEatAnimationTicks);
  world.broadcastEntityEvent(mob_, EntityEvent::EatGrass);
  mob_.navigation().stop();
}

void EatBlockGoal::stop(World &world) {
  (void)world;
  eatAnimationTick_ = 0;
}

bool EatBlockGoal::canContinueToUse(World &world) {
  (void)world;
  return eatAnimationTick_ > 0;
}

void EatBlockGoal::tick(World &world) {
  eatAnimationTick_ = std::max(0, eatAnimationTick_ - 1);
  if (eatAnimationTick_ == adjustedTickDelay(4)) {
    const Pos pos = mob_.blockPosition();
    const BlockState currentState = world.getBlock(pos);
    if (isEdible(world, currentState)) {
      if (world.rules.mobGriefing) {
        world.levelEventBlockState(LevelEvents::PARTICLES_DESTROY_BLOCK, pos,
                                   currentState);
        if (world.removeBlock(pos, false)) {
          world.gameEvent(GameEventId::BlockDestroy, pos,
                          GameEventContext::of(currentState));
        }
      }
      mob_.ate(world);
    } else {
      const Pos below = pos.relative(Direction::Down);
      if (world.getBlock(below).is(Blocks::GRASS_BLOCK)) {
        if (world.rules.mobGriefing) {
          world.levelEventBlockState(LevelEvents::PARTICLES_DESTROY_BLOCK,
                                     below, Blocks::GRASS_BLOCK.defaultState());
          world.setBlock(below, Blocks::DIRT.defaultState(), 2);
        }
        mob_.ate(world);
      }
    }
  }
}

} // namespace tuff
