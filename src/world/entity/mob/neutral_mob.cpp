#include "tuff/world/entity/mob/neutral_mob.hpp"
#include "tuff/world/entity/mob/neutral_mob.hpp"
#include "tuff/world/entity/player.hpp"
#include "tuff/world/level/world.hpp"
#include "world/entity/entity_nbt_helpers.hpp"

#include <algorithm>
#include <limits>

namespace tuff {

namespace {

std::shared_ptr<LivingEntity>
findLivingByUuid(World &world, const std::array<std::int32_t, 4> &uuid) {
  for (const auto &entity : world.entities) {
    if (!entity || entity->isRemoved() || !entity->isLiving()) {
      continue;
    }
    if (entity->uuid == uuid) {
      return std::dynamic_pointer_cast<LivingEntity>(entity);
    }
  }
  return nullptr;
}

bool isValidPlayerTarget(const LivingEntity &target, const World &world) {
  if (const auto *player = dynamic_cast<const ServerPlayer *>(&target)) {
    return !player->creative && !player->spectator &&
           world.difficulty != Difficulty::Peaceful;
  }
  return false;
}

} // namespace

void NeutralMobState::addPersistentAngerSaveData(nbt::Tag &compound) const {
  using namespace entity_nbt;
  if (compound.isEnd()) {
    compound = nbt::Tag::makeCompound();
  }
  const bool awaitingClock =
      hasRelativeOverride() || pendingLegacyTicks_.has_value();
  if (!awaitingClock)
    addTag(compound, "anger_end_time", intTag(4, angerEndTime_));
  if (awaitingClock || legacyTimerCaller_)
    addTag(compound, "AngerTime", intTag(3, remainingTime()));
  if (persistentAngerTarget.has_value()) {
    const auto &u = *persistentAngerTarget;
    auto uuid = makeIntArray({u[0], u[1], u[2], u[3]});
    if (awaitingClock || legacyTimerCaller_)
      addTag(compound, "AngryAt", uuid);
    addTag(compound, "angry_at", std::move(uuid));
  }
}

void NeutralMobState::readPersistentAngerSaveData(World *world,
                                                  const nbt::Tag &compound) {
  using namespace entity_nbt;
  angerEndTime_ = -1;
  lastGameTime_ = world ? world->gameTime() : 0;
  remainingPersistentAngerTime = lastPublishedRemaining_ = 0;
  pendingLegacyTicks_.reset();
  legacyTimerCaller_ = false;
  persistentAngerTarget.reset();
  cachedAngerTarget_.reset();

  if (const auto deadline = integerField(compound, "anger_end_time")) {
    angerEndTime_ = *deadline;
  } else if (const auto ticks = integerField(compound, "AngerTime")) {
    setRemainingTime(
        world,
        static_cast<int>(std::clamp(
            *ticks, std::int64_t{0},
            static_cast<std::int64_t>(std::numeric_limits<int>::max()))));
  }
  if (world)
    resolveClock(*world);
  publishRemaining();
  const nbt::Tag *angryAt = field(compound, "angry_at");
  if (!angryAt)
    angryAt = field(compound, "AngryAt");
  if (angryAt && angryAt->isIntArray() && angryAt->asInts().size() == 4) {
    const auto &ints = angryAt->asInts();
    persistentAngerTarget =
        std::array<std::int32_t, 4>{ints[0], ints[1], ints[2], ints[3]};
  }
  // NBT decoding may precede attachment to a world. Resolve the attack
  // target once at the first AI update, never when a goal later drops it.
  restoreTargetOnLoad_ = persistentAngerTarget.has_value();
  if (world != nullptr && persistentAngerTarget.has_value()) {
    cachedAngerTarget_ = findLivingByUuid(*world, *persistentAngerTarget);
  }
}

void NeutralMobState::updatePersistentAnger(Mob &mob, World &world,
                                            bool stayAngryIfTargetInRange,
                                            int minTicks, int maxTicks) {
  resolveClock(world);
  auto shouldForgiveDead = [&](const LivingEntity &dead) {
    return dead.isDeadOrDying() &&
           (dynamic_cast<const Mob *>(&dead) != nullptr ||
            (dead.isPlayer() && world.rules.forgiveDeadPlayers));
  };

  if (const auto prev = cachedAngerTarget_.lock()) {
    if (persistentAngerTarget.has_value() &&
        prev->uuid == *persistentAngerTarget && shouldForgiveDead(*prev)) {
      stopBeingAngry(mob);
      return;
    }
  }

  auto target = mob.getTarget();
  const bool restore = restoreTargetOnLoad_;
  restoreTargetOnLoad_ = false;
  if (restore && !target && persistentAngerTarget && isAngry(world)) {
    auto resolved = cachedAngerTarget_.lock();
    if (!resolved || resolved->isRemoved() ||
        resolved->uuid != *persistentAngerTarget) {
      resolved = findLivingByUuid(world, *persistentAngerTarget);
    }
    if (resolved && shouldForgiveDead(*resolved)) {
      stopBeingAngry(mob);
      return;
    }
    if (resolved && resolved->isAlive() && mob.canAttack(world, *resolved)) {
      cachedAngerTarget_ = resolved;
      mob.setTarget(resolved);
      target = mob.getTarget();
    }
  }

  std::shared_ptr<LivingEntity> angerEntity = target;
  if (!angerEntity && persistentAngerTarget.has_value()) {
    angerEntity = cachedAngerTarget_.lock();
    if (!angerEntity || angerEntity->uuid != *persistentAngerTarget) {
      angerEntity = findLivingByUuid(world, *persistentAngerTarget);
    }
  }
  if (angerEntity && persistentAngerTarget.has_value() &&
      angerEntity->uuid == *persistentAngerTarget &&
      shouldForgiveDead(*angerEntity)) {
    stopBeingAngry(mob);
    return;
  }
  if (const auto *player =
          dynamic_cast<const ServerPlayer *>(angerEntity.get())) {
    if (player->creative || player->spectator ||
        world.difficulty == Difficulty::Peaceful) {
      stopBeingAngry(mob);
      return;
    }
  }

  const bool hadPersistentTarget = persistentAngerTarget.has_value();
  if (target != nullptr) {
    const bool isNewTarget = !persistentAngerTarget.has_value() ||
                             *persistentAngerTarget != target->uuid;
    if (isNewTarget) {
      persistentAngerTarget = target->uuid;
      cachedAngerTarget_ = target;
    }
    if (isNewTarget || stayAngryIfTargetInRange) {
      startPersistentAngerTimer(world, minTicks, maxTicks);
    }
  }

  const bool keepAngryForTarget =
      stayAngryIfTargetInRange && target != nullptr &&
      isValidPlayerTarget(*target, world);
  if (hadPersistentTarget && !isAngry(world) && !keepAngryForTarget) {
    stopBeingAngry(mob);
  }
}

bool NeutralMobState::isAngryAt(const LivingEntity &entity,
                                const World &world) const {
  if (!entity.isAlive() || !entity.canBeSeenAsEnemy()) {
    return false;
  }
  if (entity.isPlayer() && world.difficulty == Difficulty::Peaceful) {
    return false;
  }
  if (const auto *player = dynamic_cast<const ServerPlayer *>(&entity)) {
    if (player->creative || player->spectator) {
      return false;
    }
    if (world.rules.universalAnger && isAngry(world) &&
        !persistentAngerTarget.has_value()) {
      return true;
    }
  }
  return isAngry(world) && persistentAngerTarget.has_value() &&
         *persistentAngerTarget == entity.uuid;
}

void NeutralMobState::stopBeingAngry(Mob &mob) {
  restoreTargetOnLoad_ = false;
  mob.setLastHurtByMob(nullptr);
  persistentAngerTarget.reset();
  cachedAngerTarget_.reset();
  mob.setTarget(nullptr);
  angerEndTime_ = -1;
  pendingLegacyTicks_.reset();
  remainingPersistentAngerTime = lastPublishedRemaining_ = 0;
}

bool NeutralMobState::isAngry(const World &world) const noexcept {
  if (hasRelativeOverride())
    return remainingPersistentAngerTime > 0;
  return pendingLegacyTicks_.value_or(0) > 0 ||
         (angerEndTime_ > 0 && angerEndTime_ > world.gameTime());
}

int NeutralMobState::remainingTime() const noexcept {
  if (hasRelativeOverride())
    return std::max(0, remainingPersistentAngerTime);
  if (pendingLegacyTicks_)
    return *pendingLegacyTicks_;
  if (angerEndTime_ <= 0 || angerEndTime_ <= lastGameTime_)
    return 0;
  return static_cast<int>(
      std::min(static_cast<std::uint64_t>(angerEndTime_) -
                   static_cast<std::uint64_t>(lastGameTime_),
               static_cast<std::uint64_t>(std::numeric_limits<int>::max())));
}

void NeutralMobState::publishRemaining() noexcept {
  remainingPersistentAngerTime = lastPublishedRemaining_ = remainingTime();
}

void NeutralMobState::setRemainingTime(const World *world, int ticks) {
  remainingPersistentAngerTime = lastPublishedRemaining_ = 0;
  angerEndTime_ = -1;
  pendingLegacyTicks_.reset();
  if (!world) {
    if (ticks > 0)
      pendingLegacyTicks_ = ticks;
    publishRemaining();
    return;
  }
  lastGameTime_ = world->gameTime();
  if (ticks > 0) {
    angerEndTime_ = std::min(lastGameTime_,
                             std::numeric_limits<std::int64_t>::max() - ticks) +
                    ticks;
  }
  publishRemaining();
}

void NeutralMobState::resolveClock(const World &world) {
  lastGameTime_ = world.gameTime();
  if (hasRelativeOverride() || pendingLegacyTicks_)
    setRemainingTime(&world, remainingTime());
  else
    publishRemaining();
}

void NeutralMobState::startPersistentAngerTimer(World &world, int minTicks,
                                                int maxTicks) {
  const int duration =
      maxTicks > minTicks
          ? minTicks + world.random.nextInt(maxTicks - minTicks + 1)
          : minTicks;
  setRemainingTime(&world, duration);
}

void NeutralMobState::startPersistentAngerTimer(Random &random, int minTicks,
                                                int maxTicks) {
  const int duration = maxTicks > minTicks
                           ? minTicks + random.nextInt(maxTicks - minTicks + 1)
                           : minTicks;
  legacyTimerCaller_ = true;
  setRemainingTime(nullptr, duration);
}

} // namespace tuff
