#include "tuff/world/entity/mob/neutral_mob.hpp"
#include "tuff/world/entity/mob.hpp"
#include "tuff/world/entity/player.hpp"
#include "tuff/world/level/world.hpp"
#include "world/entity/entity_nbt_helpers.hpp"

#include <algorithm>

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
  addTag(compound, "AngerTime", intTag(3, remainingPersistentAngerTime));
  if (persistentAngerTarget.has_value()) {
    const auto &u = *persistentAngerTarget;
    addTag(compound, "AngryAt", makeIntArray({u[0], u[1], u[2], u[3]}));
  }
}

void NeutralMobState::readPersistentAngerSaveData(World *world,
                                                  const nbt::Tag &compound) {
  using namespace entity_nbt;
  remainingPersistentAngerTime = 0;
  persistentAngerTarget.reset();
  cachedAngerTarget_.reset();

  if (const auto anger = integerField(compound, "AngerTime")) {
    remainingPersistentAngerTime = static_cast<int>(*anger);
  }
  const nbt::Tag *angryAt = field(compound, "AngryAt");
  if (!angryAt) {
    angryAt = field(compound, "angry_at");
  }
  if (angryAt && angryAt->isIntArray() && angryAt->asInts().size() == 4) {
    const auto &ints = angryAt->asInts();
    persistentAngerTarget =
        std::array<std::int32_t, 4>{ints[0], ints[1], ints[2], ints[3]};
  }
  if (world != nullptr && persistentAngerTarget.has_value()) {
    cachedAngerTarget_ = findLivingByUuid(*world, *persistentAngerTarget);
  }
}

void NeutralMobState::updatePersistentAnger(Mob &mob, World &world,
                                            bool stayAngryIfTargetInRange) {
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
  if (!target && persistentAngerTarget.has_value() && isAngry()) {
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
      startPersistentAngerTimer(world.random, 400, 780);
    }
  }

  const bool keepAngryForTarget =
      stayAngryIfTargetInRange && target != nullptr &&
      isValidPlayerTarget(*target, world);
  if (remainingPersistentAngerTime > 0 && !keepAngryForTarget) {
    --remainingPersistentAngerTime;
  }

  if (hadPersistentTarget && !isAngry() && !keepAngryForTarget) {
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
    if (world.rules.universalAnger && isAngry() &&
        !persistentAngerTarget.has_value()) {
      return true;
    }
  }
  return persistentAngerTarget.has_value() &&
         *persistentAngerTarget == entity.uuid;
}

void NeutralMobState::stopBeingAngry(Mob &mob) {
  mob.setLastHurtByMob(nullptr);
  persistentAngerTarget.reset();
  cachedAngerTarget_.reset();
  mob.setTarget(nullptr);
  remainingPersistentAngerTime = 0;
}

void NeutralMobState::startPersistentAngerTimer(Random &random, int minTicks,
                                                int maxTicks) {
  if (maxTicks <= minTicks) {
    remainingPersistentAngerTime = std::max(0, minTicks);
    return;
  }
  remainingPersistentAngerTime =
      minTicks + random.nextInt(maxTicks - minTicks + 1);
}

} // namespace tuff
