#include "redstone/world/entity/projectile/fireballs.hpp"

#include "redstone/world/block/block.hpp"
#include "redstone/world/block/random_tick.hpp"
#include "redstone/world/entity/living_entity.hpp"
#include "redstone/world/entity/mob.hpp"
#include "world/entity/entity_nbt_helpers.hpp"

#include <algorithm>
#include <cmath>
#include <numbers>
#include <utility>

namespace redstone {
namespace {

constexpr double kMaxDistanceFromLoadedChunks = 200.0;

Vec3 entityLookVector(const Entity &entity) {
  constexpr double kDegToRad = std::numbers::pi / 180.0;
  const double pitchRad = static_cast<double>(entity.pitch) * kDegToRad;
  const double yawRad = static_cast<double>(-entity.yaw) * kDegToRad;
  const double cosPitch = std::cos(pitchRad);
  return Vec3{std::sin(yawRad) * cosPitch, -std::sin(pitchRad),
              std::cos(yawRad) * cosPitch};
}

bool isTooFarFromLoadedChunks(const World &world, Vec3 pos) {
  const Pos blockPos{static_cast<int>(std::floor(pos.x)),
                     static_cast<int>(std::floor(pos.y)),
                     static_cast<int>(std::floor(pos.z))};
  if (world.isChunkLoaded(blockPos.x >> 4, blockPos.z >> 4)) {
    return false;
  }
  const auto &loaded = world.chunkMap().worldIndex();
  if (loaded.empty()) {
    return false;
  }
  const double maxSqr =
      kMaxDistanceFromLoadedChunks * kMaxDistanceFromLoadedChunks;
  for (const auto &[key, chunk] : loaded) {
    (void)chunk;
    const ChunkTicketPos cp = unpackChunkKey(key);
    const double minX = static_cast<double>(cp.x * 16);
    const double maxX = minX + 16.0;
    const double minZ = static_cast<double>(cp.z * 16);
    const double maxZ = minZ + 16.0;
    const double dx = pos.x < minX ? minX - pos.x
                                   : (pos.x > maxX ? pos.x - maxX : 0.0);
    const double dz = pos.z < minZ ? minZ - pos.z
                                   : (pos.z > maxZ ? pos.z - maxZ : 0.0);
    if (dx * dx + dz * dz <= maxSqr) {
      return false;
    }
  }
  return true;
}

DamageSource makeFireballDamageSource(Entity *fireball, Entity *owner) {
  DamageSource src =
      DamageSource::fromKind(DamageKind::Projectile, owner, fireball);
  src.isFire = true;
  return src;
}

} // namespace

// ===========================================================================
// AbstractHurtingProjectile
// ===========================================================================

AbstractHurtingProjectile::AbstractHurtingProjectile(std::string typeName)
    : Projectile(std::move(typeName)) {}

void AbstractHurtingProjectile::assignDirectionalMovement(
    Vec3 dir, double accelerationPower) {
  accelerationPower_ = accelerationPower;
  const double lenSqr = dir.lengthSqr();
  const Vec3 normalized = lenSqr > 1.0e-12 ? dir.normalize() : Vec3{};
  setDeltaMovement(normalized * accelerationPower);
  ++motionRevision;
}

bool AbstractHurtingProjectile::hurtServer(World &world,
                                           const DamageSource &source,
                                           float damage) {
  (void)world;
  (void)damage;
  if (!isDeflectable() || isRemoved()) {
    return false;
  }
  Entity *attacker =
      source.causingEntity ? source.causingEntity : source.directEntity;
  if (attacker == nullptr) {
    return false;
  }
  const Vec3 look = entityLookVector(*attacker);
  const double lenSqr = look.lengthSqr();
  setDeltaMovement(lenSqr > 1.0e-12 ? look.normalize() : Vec3{0.0, 0.0, 1.0});
  ++motionRevision;
  accelerationPower_ = kInitialAccelerationPower;
  setOwner(attacker);
  leftOwner_ = false;
  return true;
}

void AbstractHurtingProjectile::tick(World &world) {
  if (isRemoved()) {
    return;
  }
  if (isTooFarFromLoadedChunks(world, position)) {
    discard();
    return;
  }

  // Apply inertia and acceleration along the current flight vector.
  const Vec3 movement = deltaMovement;
  const double lenSqr = movement.lengthSqr();
  const Vec3 dir = lenSqr > 1.0e-12 ? movement.normalize() : Vec3{};
  const double inertia =
      isInWater(world) ? getLiquidInertia() : getInertia();
  setDeltaMovement((movement + dir * accelerationPower_) * inertia);

  const Vec3 currentPos = position;
  Vec3 nextPos = currentPos + deltaMovement;
  const BlockHitResult blockHit = world.clipBlock(currentPos, nextPos, false);
  if (blockHit.hit) {
    nextPos = blockHit.location;
  }

  const Aabb searchBox =
      boundingBox().expandTowards(nextPos - currentPos).inflate(1.0);
  const auto entityHit = world.clipEntity(
      this, currentPos, nextPos, searchBox, [&](const Entity &candidate) {
        return canHitEntity(candidate) && !candidate.noPhysics;
      });

  if (entityHit.has_value()) {
    nextPos = entityHit->location;
  }

  setPos(nextPos);
  updateRotation();
  applyEffectsFromBlocks(world, currentPos, position);
  Projectile::tick(world);
  if (isRemoved()) {
    return;
  }

  if (shouldBurn()) {
    igniteForSeconds(1.0f);
  }

  if (entityHit.has_value()) {
    onHitEntity(world, *entityHit);
  } else if (blockHit.hit) {
    onHitBlock(world, blockHit);
  }
}

void AbstractHurtingProjectile::addAdditionalSaveData(
    nbt::Tag &compound) const {
  Projectile::addAdditionalSaveData(compound);
  entity_nbt::addTag(compound, "acceleration_power",
                     entity_nbt::realTag(6, accelerationPower_));
}

void AbstractHurtingProjectile::readAdditionalSaveData(
    const nbt::Tag &compound) {
  Projectile::readAdditionalSaveData(compound);
  if (const auto accel =
          entity_nbt::realField(compound, "acceleration_power")) {
    accelerationPower_ = *accel;
  } else {
    accelerationPower_ = kInitialAccelerationPower;
  }
}

// ===========================================================================
// Fireball
// ===========================================================================

Fireball::Fireball(std::string typeName)
    : AbstractHurtingProjectile(std::move(typeName)) {
  entityData_.define(kDataItemStackId, EntityDataSerializer::ItemStack,
                     defaultFireballItem());
}

ItemStack Fireball::defaultFireballItem() {
  return itemStack("minecraft:fire_charge", 1);
}

void Fireball::setItem(const ItemStack &stack) {
  if (stack.empty()) {
    entityData_.set(kDataItemStackId, defaultFireballItem());
  } else {
    ItemStack copy = stack;
    copy.count = 1;
    entityData_.set(kDataItemStackId, std::move(copy));
  }
}

ItemStack Fireball::getItem() const {
  return entityData_.get<ItemStack>(kDataItemStackId);
}

void Fireball::syncDataFields() {
  if (getItem().empty()) {
    entityData_.set(kDataItemStackId, defaultFireballItem());
  }
}

void Fireball::addAdditionalSaveData(nbt::Tag &compound) const {
  AbstractHurtingProjectile::addAdditionalSaveData(compound);
  const ItemStack current = getItem();
  if (!current.empty()) {
    entity_nbt::addTag(compound, "Item",
                       entity_nbt::encodeItemStackTag(current));
  }
}

void Fireball::readAdditionalSaveData(const nbt::Tag &compound) {
  AbstractHurtingProjectile::readAdditionalSaveData(compound);
  if (const nbt::Tag *it = entity_nbt::field(compound, "Item")) {
    ItemStack stack;
    if (entity_nbt::decodeItemStackTag(*it, stack)) {
      setItem(stack);
      return;
    }
  }
  setItem(defaultFireballItem());
}

// ===========================================================================
// SmallFireball
// ===========================================================================

SmallFireball::SmallFireball() : Fireball("minecraft:small_fireball") {}

void SmallFireball::onHitEntity(World &world, const EntityHitResult &hit) {
  Projectile::onHitEntity(world, hit);
  if (hit.entity && !hit.entity->isRemoved()) {
    Entity *target = hit.entity;
    Entity *owner = getOwner(world);
    const int prevFireTicks = target->remainingFireTicks;
    if (!target->fireImmune()) {
      target->igniteForSeconds(5.0f);
    }
    const DamageSource src = makeFireballDamageSource(this, owner);
    if (!target->hurtServer(world, src, 5.0f)) {
      target->remainingFireTicks = prevFireTicks;
      if (prevFireTicks <= 0) {
        target->setSharedFlagOnFire(false);
      }
    }
  }
  discard();
}

void SmallFireball::onHitBlock(World &world, const BlockHitResult &hit) {
  AbstractHurtingProjectile::onHitBlock(world, hit);
  Entity *owner = getOwner(world);
  const bool isMobOwner = dynamic_cast<Mob *>(owner) != nullptr;
  if (!isMobOwner || world.rules.mobGriefing) {
    const Pos firePos = hit.pos.relative(hit.direction);
    if (world.isLoaded(firePos) && isAirState(world.getBlock(firePos))) {
      const BlockState state = firePlacementState(world, firePos);
      world.setBlock(firePos, state, 3);
    }
  }
  discard();
}

// ===========================================================================
// LargeFireball
// ===========================================================================

LargeFireball::LargeFireball() : Fireball("minecraft:fireball") {}

LargeFireball::LargeFireball(int explosionPower)
    : Fireball("minecraft:fireball"), explosionPower_(explosionPower) {}

bool LargeFireball::shouldBlockExplode(const World &world, Pos pos,
                                       const BlockState &state,
                                       float power) const {
  (void)pos;
  (void)state;
  (void)power;
  return world.rules.mobGriefing;
}

void LargeFireball::explodeAndDiscard(World &world) {
  world.explode(this, position, static_cast<float>(explosionPower_),
                world.rules.mobGriefing);
  discard();
}

void LargeFireball::onHitEntity(World &world, const EntityHitResult &hit) {
  Projectile::onHitEntity(world, hit);
  if (hit.entity && !hit.entity->isRemoved()) {
    Entity *owner = getOwner(world);
    const DamageSource src = makeFireballDamageSource(this, owner);
    hit.entity->hurtServer(world, src, 6.0f);
  }
  explodeAndDiscard(world);
}

void LargeFireball::onHitBlock(World &world, const BlockHitResult &hit) {
  AbstractHurtingProjectile::onHitBlock(world, hit);
  explodeAndDiscard(world);
}

void LargeFireball::addAdditionalSaveData(nbt::Tag &compound) const {
  Fireball::addAdditionalSaveData(compound);
  entity_nbt::addTag(
      compound, "ExplosionPower",
      entity_nbt::intTag(1, std::clamp(explosionPower_, -128, 127)));
}

void LargeFireball::readAdditionalSaveData(const nbt::Tag &compound) {
  Fireball::readAdditionalSaveData(compound);
  if (const auto power = entity_nbt::integerField(compound, "ExplosionPower")) {
    explosionPower_ = static_cast<int>(*power);
  } else {
    explosionPower_ = 1;
  }
}

} // namespace redstone
