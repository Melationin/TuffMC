#include "world/entity/internal.hpp"
#include "world/entity/entity_nbt_helpers.hpp"
#include "redstone/world/entity/decorative_entities.hpp"

#include <algorithm>
#include <cmath>

namespace redstone {

ExperienceOrb::ExperienceOrb(World &world, Vec3 pos, int xp)
    : Entity("minecraft:experience_orb"), xpValue(xp) {
  entityData_.define(kDataValueId, EntityDataSerializer::Int, xpValue);
  setPos(pos);
  oldPosition = pos;
  yaw = world.random.nextFloat() * 360.0f;
  deltaMovement = {(world.random.nextDouble() * 0.2 - 0.1) * 2.0,
                   world.random.nextDouble() * 0.2 * 2.0,
                   (world.random.nextDouble() * 0.2 - 0.1) * 2.0};
}

void ExperienceOrb::syncDataFields() {
  entityData_.set(kDataValueId, xpValue);
}

bool ExperienceOrb::hurt(World &, DamageKind kind, float amount) {
  if (kind == DamageKind::Fire || kind == DamageKind::Lava)
    return false;
  health -= static_cast<int>(amount);
  if (health <= 0)
    discard();
  return true;
}

void ExperienceOrb::mergeOrb(ExperienceOrb &other) {
  if (&other == this || other.isRemoved() || other.xpValue != xpValue)
    return;
  count += other.count;
  age = std::min(age, other.age);
  other.discard();
}

void ExperienceOrb::scanForEntities(World &world) {
  const Aabb box = boundingBox().inflate(0.5);
  for (Entity *e : world.entitiesIn(box)) {
    if (auto *orb = dynamic_cast<ExperienceOrb *>(e)) {
      if (orb != this && !orb->isRemoved() && orb->xpValue == xpValue &&
          orb->id > id) {
        mergeOrb(*orb);
      }
    }
  }
}

void ExperienceOrb::tick(World &world) {
  baseTick(world);
  updateFluidInteraction(world);
  if (isEyeInWater()) {
    deltaMovement = {deltaMovement.x * 0.99,
                     std::min(deltaMovement.y + 5.0e-4, 0.06),
                     deltaMovement.z * 0.99};
  } else if (world.noCollision(this, boundingBox())) {
    deltaMovement.y -= 0.03;
  }
  if (isInLava()) {
    deltaMovement = {
        (world.random.nextFloat() - world.random.nextFloat()) * 0.2, 0.2,
        (world.random.nextFloat() - world.random.nextFloat()) * 0.2};
  }
  Entity *nearestPlayer = nullptr;
  double nearestDistSqr = 64.0;
  for (const auto &e : world.entities) {
    if (!e || e->isRemoved() || !e->isPlayer())
      continue;
    const double d = distanceToSqr(e->position);
    if (d < nearestDistSqr) {
      nearestDistSqr = d;
      nearestPlayer = e.get();
    }
  }
  if (nearestPlayer) {
    const Vec3 diff = nearestPlayer->eyePosition() - position;
    const double d = diff.length();
    if (d > 1.0e-7) {
      const double factor = 1.0 - d / 8.0;
      deltaMovement += (diff * (1.0 / d)) * (factor * factor * 0.1);
    }
  }
  move(world, MoverType::Self, deltaMovement);
  applyEffectsFromBlocks(world);
  float friction = 0.98f;
  if (onGround) {
    const Pos below = getBlockPosBelowThatAffectsMyMovement(world);
    friction = world.getBlock(below).block().metadata().friction * 0.98f;
  }
  deltaMovement = deltaMovement.multiply(friction, 0.98, friction);
  if (onGround)
    deltaMovement.y *= -0.9;
  if (tickCount % 20 == 0)
    scanForEntities(world);
  ++age;
  if (age >= 6000)
    discard();
}

void ExperienceOrb::playerTouch(World &world, ServerPlayer &player) {
  if (player.takeXpDelay > 0 || xpValue <= 0)
    return;
  player.takeXpDelay = 2;
  player.totalExperience += xpValue;
  if (world.entityTakenObserver)
    world.entityTakenObserver(player.id, id, 1);
  discard();
}

void ExperienceOrb::addAdditionalSaveData(nbt::Tag &compound) const {
  using namespace entity_nbt;
  addTag(compound, "Age", intTag(2, age));
  addTag(compound, "Health", intTag(2, health));
  addTag(compound, "Value", intTag(2, xpValue));
  addTag(compound, "Count", intTag(3, count));
}

void ExperienceOrb::readAdditionalSaveData(const nbt::Tag &compound) {
  using namespace entity_nbt;
  if (auto v = integerField(compound, "Value"))
    xpValue = static_cast<int>(*v);
  if (auto ag = integerField(compound, "Age"))
    age = static_cast<int>(*ag);
  if (auto h = integerField(compound, "Health"))
    health = static_cast<int>(*h);
  if (auto cnt = integerField(compound, "Count"))
    count = std::max(1, static_cast<int>(*cnt));
}

} // namespace redstone
