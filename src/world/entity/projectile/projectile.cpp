#ifdef TUFF_PLUGIN_LOADER
#include "mods/plugin_loader/bridge/projectile.hpp"
#endif
#ifdef TUFF_CARPET
#include "mods/carpet/events.hpp"
#endif
#include "tuff/world/entity/entity_base.hpp"
#include "tuff/world/entity/entity_section_manager.hpp"
#include "tuff/world/entity/item/item_entity.hpp"
#include "tuff/world/entity/mob_base.hpp"
#include "tuff/world/entity/projectiles.hpp"
#include "world/entity/entity_nbt_helpers.hpp"
#include "tuff/world/entity/decorative_entities.hpp"
#include "tuff/world/entity/attributes.hpp"
#include "tuff/world/item/enchantment.hpp"
#include "tuff/world/item/item_nbt_codec.hpp"
#include "tuff/world/item/item_use.hpp"
#include "tuff/world/item/potion.hpp"
#include "tuff/world/block/copper_family.hpp"
#include "tuff/world/block/redstone.hpp"
#include "tuff/world/fluid/fluid_flow.hpp"
#include "tuff/world/levelgen/value_providers.hpp"
#include "tuff/world/loot/loot_table.hpp"
#include "tuff/world/loot/loot_table_registry.hpp"
#include "tuff/core/shapes.hpp"
#include "tuff/world/level/gameevent/game_event.hpp"
#include "tuff/world/level/world_border.hpp"
#include "tuff/world/level/world_observers.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <numbers>

namespace tuff {
namespace {
float wrapDeg(float deg) {
  float r = std::fmod(deg, 360.0f);
  if (r >= 180.0f)
    r -= 360.0f;
  if (r < -180.0f)
    r += 360.0f;
  return r;
}

float rotlerp(float current, float target, float factor) {
  return current + factor * wrapDeg(target - current);
}

template <typename Pred>
bool anyInVehicleTree(const Entity &root, const Pred &pred) {
  if (pred(root))
    return true;
  for (const auto &passenger : root.getPassengers()) {
    if (passenger && anyInVehicleTree(*passenger, pred))
      return true;
  }
  return false;
}

// Matches AABB.clip (AABB.java:293-398): tests only entry faces along (0, 1).
std::optional<Vec3> clipAabbEntryFace(const Aabb &bb, Vec3 from, Vec3 to) {
  double scale = 1.0;
  bool hit = false;
  const double dx = to.x - from.x;
  const double dy = to.y - from.y;
  const double dz = to.z - from.z;
  auto clipPoint = [&](double da, double db, double dc, double plane,
                       double minB, double maxB, double minC, double maxC,
                       double fromA, double fromB, double fromC) {
    const double s = (plane - fromA) / da;
    const double pb = fromB + s * db;
    const double pc = fromC + s * dc;
    if (0.0 < s && s < scale && minB - 1.0e-7 < pb && pb < maxB + 1.0e-7 &&
        minC - 1.0e-7 < pc && pc < maxC + 1.0e-7) {
      scale = s;
      hit = true;
    }
  };
  if (dx > 1.0e-7) {
    clipPoint(dx, dy, dz, bb.minX, bb.minY, bb.maxY, bb.minZ, bb.maxZ, from.x,
              from.y, from.z);
  } else if (dx < -1.0e-7) {
    clipPoint(dx, dy, dz, bb.maxX, bb.minY, bb.maxY, bb.minZ, bb.maxZ, from.x,
              from.y, from.z);
  }
  if (dy > 1.0e-7) {
    clipPoint(dy, dz, dx, bb.minY, bb.minZ, bb.maxZ, bb.minX, bb.maxX, from.y,
              from.z, from.x);
  } else if (dy < -1.0e-7) {
    clipPoint(dy, dz, dx, bb.maxY, bb.minZ, bb.maxZ, bb.minX, bb.maxX, from.y,
              from.z, from.x);
  }
  if (dz > 1.0e-7) {
    clipPoint(dz, dx, dy, bb.minZ, bb.minX, bb.maxX, bb.minY, bb.maxY, from.z,
              from.x, from.y);
  } else if (dz < -1.0e-7) {
    clipPoint(dz, dx, dy, bb.maxZ, bb.minX, bb.maxX, bb.minY, bb.maxY, from.z,
              from.x, from.y);
  }
  if (!hit)
    return std::nullopt;
  return Vec3{from.x + scale * dx, from.y + scale * dy, from.z + scale * dz};
}

bool hasPotionContentsData(const ItemStack &stack) noexcept {
  if (stack.empty() ||
      itemIsComponentRemoved(stack, "minecraft:potion_contents") ||
      !stack.components) {
    return false;
  }
  const auto *pc = stack.components->get<ComponentId::PotionContents>();
  return pc && !pc->empty();
}

MobEffectInstance scaleArrowEffectDuration(const MobEffectInstance &eff,
                                           float scale) noexcept {
  MobEffectInstance scaled = eff;
  if (!eff.isInfiniteDuration() && eff.duration != 0) {
    const double raw =
        static_cast<double>(eff.duration) * static_cast<double>(scale);
    if (!std::isfinite(raw) || raw <= 0.0) {
      scaled.duration = 1;
    } else if (raw >= static_cast<double>(std::numeric_limits<int>::max())) {
      scaled.duration = std::numeric_limits<int>::max();
    } else {
      scaled.duration = std::max(1, static_cast<int>(std::floor(raw)));
    }
  }
  return scaled;
}

bool mobEffectInstancesEqual(const MobEffectInstance &a,
                             const MobEffectInstance &b) noexcept {
  return a.effect == b.effect && a.duration == b.duration &&
         a.amplifier == b.amplifier && a.ambient == b.ambient &&
         a.visible == b.visible && a.showIcon == b.showIcon;
}

std::optional<std::string> chickenVariantFromEggStack(const ItemStack &stack) {
  if (stack.empty() ||
      itemIsComponentRemoved(stack, "minecraft:chicken/variant")) {
    return std::nullopt;
  }
  if (stack.components) {
    const nbt::Tag *tag =
        stack.components->getExtra(ComponentId::ChickenVariant);
    if (tag) {
      if (tag->isString()) {
        std::string v(tag->asStringView());
        if (!v.empty()) {
          if (v.find(':') == std::string::npos)
            v.insert(0, "minecraft:");
          return v;
        }
      } else if (tag->isInteger()) {
        switch (tag->asNumber()) {
        case 0:
          return std::string("minecraft:cold");
        case 1:
          return std::string("minecraft:temperate");
        case 2:
          return std::string("minecraft:warm");
        default:
          break;
        }
      }
    }
  }
  const std::string_view id = stack.id();
  if (id == "minecraft:brown_egg")
    return std::string("minecraft:warm");
  if (id == "minecraft:blue_egg")
    return std::string("minecraft:cold");
  if (id == "minecraft:egg")
    return std::string("minecraft:temperate");
  return std::nullopt;
}
} // namespace

Projectile::Projectile(std::string typeName) : Entity(std::move(typeName)) {}

void Projectile::setOwner(const Entity *owner) {
  ownerCache_ = owner ? std::const_pointer_cast<Entity>(owner->weak_from_this().lock())
                      : nullptr;
  ownerId_ = owner ? owner->id : 0;
  ownerUuid_ = owner ? owner->uuid : std::array<std::int32_t, 4>{};
}

Entity *Projectile::getOwner(World &world) const {
  if (auto cached = ownerCache_.lock(); cached && !cached->isRemoved() &&
      cached->uuid == ownerUuid_ && cached->isRegisteredInWorld() &&
      cached->lastWorldPtr() == &world)
    return cached.get();

  ownerId_ = 0;
  if (ownerUuid_ == std::array<std::int32_t, 4>{})
    return nullptr;
  auto owner = world.entitySectionManager().findByUuid(ownerUuid_);
  if (!owner && world.observers().findEntityInOtherDimensions)
    owner = world.observers().findEntityInOtherDimensions(ownerUuid_);
  if (!owner || owner->isRemoved())
    return nullptr;
  ownerCache_ = owner;
  ownerId_ = owner->id;
  return owner.get();
}

Entity *Projectile::getEffectSource(World &world) {
  Entity *owner = getOwner(world);
  return owner ? owner : this;
}

void Projectile::onAboveBubbleColumn(World &world, bool dragDown, Pos pos) {
  (void)world;
  (void)pos;
  const double yd = dragDown ? -0.03 : 0.1;
  deltaMovement.y += yd;
}

void Projectile::onInsideBubbleColumn(World &, bool dragDown) {
  const double yd = dragDown ? -0.03 : 0.06;
  deltaMovement.y += yd;
  resetFallDistance();
}

void Projectile::shoot(World &, double dx, double dy, double dz,
                       float velocity, float inaccuracy) {
  // Projectile.getMovementToShoot (26.1) samples each axis independently.
  const auto triangleNoise = [&]() {
    const double first = random_.nextDouble();
    return (first - random_.nextDouble()) * (0.0172275 * inaccuracy);
  };
  const double len = std::sqrt(dx * dx + dy * dy + dz * dz);
  Vec3 dir = len > 1.0e-7 ? Vec3{dx / len, dy / len, dz / len} : Vec3{};
  dir = dir + Vec3{triangleNoise(), triangleNoise(), triangleNoise()};
  dir = dir * static_cast<double>(velocity);
  setDeltaMovement(dir);
  const double horiz = std::sqrt(dir.x * dir.x + dir.z * dir.z);
  yaw = static_cast<float>(std::atan2(dir.x, dir.z) * 180.0 /
                           std::numbers::pi);
  pitch = static_cast<float>(std::atan2(dir.y, horiz) * 180.0 /
                             std::numbers::pi);
  oldYaw = yaw;
  oldPitch = pitch;
}

void Projectile::shootFromRotation(World &world, float p, float y, float roll,
                                   float velocity, float inaccuracy) {
  constexpr double degToRad = std::numbers::pi / 180.0;
  const double x = -std::sin(y * degToRad) * std::cos(p * degToRad);
  const double yy = -std::sin((p + roll) * degToRad);
  const double z = std::cos(y * degToRad) * std::cos(p * degToRad);
  shoot(world, x, yy, z, velocity, inaccuracy);
  if (auto *source = getOwner(world)) {
    const auto *player = dynamic_cast<const ServerPlayer *>(source);
    const Vec3 motion = player ? player->knownMovement() : source->deltaMovement;
    setDeltaMovement(deltaMovement + Vec3{motion.x, source->onGround ? 0.0 : motion.y,
                                          motion.z});
  }
}

void Projectile::updateRotation() {
  const double horiz = std::sqrt(deltaMovement.x * deltaMovement.x +
                                 deltaMovement.z * deltaMovement.z);
  if (horiz > 1.0e-7 || std::abs(deltaMovement.y) > 1.0e-7) {
    pitch = rotlerp(
        oldPitch,
        static_cast<float>(std::atan2(deltaMovement.y, horiz) * 180.0 /
                           std::numbers::pi),
        0.2f);
    yaw = rotlerp(oldYaw,
                  static_cast<float>(std::atan2(deltaMovement.x,
                                                deltaMovement.z) *
                                     180.0 / std::numbers::pi),
                  0.2f);
  }
}

std::optional<std::pair<double, double>>
Projectile::calculateHorizontalHurtKnockbackDirection(
    const LivingEntity &, const DamageSource &) const {
  // Matches Projectile.java:380-384: always return (deltaMovement.x, deltaMovement.z),
  // preserving (0, 0) on vertical shots so LivingEntity::hurtServer takes the
  // near-zero random-direction branch instead of falling back to impact offset.
  return std::pair<double, double>{deltaMovement.x, deltaMovement.z};
}

bool Projectile::canHitEntity(const Entity &target) const {
  if (target.isRemoved() || !target.isPickable() ||
      dynamic_cast<const InteractionEntity *>(&target) != nullptr)
    return false;
  if (!leftOwner_ &&
      (ownerId_ != 0 || ownerUuid_ != std::array<std::int32_t, 4>{})) {
    // Matches Projectile.java:317-324: reject any target sharing the owner's
    // root vehicle tree until the projectile has left the vehicle tree.
    const Entity &root = target.getRootVehicle();
    const bool sameVehicleTree = anyInVehicleTree(root, [&](const Entity &e) {
      return e.uuid == ownerUuid_;
    });
    if (sameVehicleTree)
      return false;
  }
  return true;
}

void Projectile::checkLeftOwner(World &world) {
  if (!leftOwner_ && !leftOwnerChecked_) {
    Entity *owner = getOwner(world);
    if (!owner) {
      leftOwner_ = true;
    } else {
      // Matches Projectile.java:122-130: test the projectile's swept expanded
      // box against every pickable entity in owner.getRootVehicle()'s passenger tree.
      const Aabb check =
          boundingBox().expandTowards(deltaMovement).inflate(1.0);
      const Entity &root = owner->getRootVehicle();
      const bool intersectsTree =
          anyInVehicleTree(root, [&](const Entity &entity) {
            return entity.isPickable() && entity.boundingBox().intersects(check);
          });
      leftOwner_ = !intersectsTree;
    }
    leftOwnerChecked_ = true;
  }
}

void Projectile::tick(World &world) {
  if (!hasBeenShot_) {
    world.gameEvent(GameEventId::ProjectileShoot, position,
                    GameEventContext::of(getOwner(world)));
    hasBeenShot_ = true;
  }
  checkLeftOwner(world);
  baseTick(world);
  leftOwnerChecked_ = false;
}

void Projectile::onHitBlock(World &world, const BlockHitResult &hit) {
  const BlockState state = world.getBlock(hit.pos);
  state.block().onProjectileHit(world, state, hit, *this);
}

void Projectile::onHitEntity(World &, const EntityHitResult &) {}

bool Projectile::deflect(World &world, ProjectileDeflection deflection,
                         const Entity *deflectingEntity, const Entity *newOwner,
                         bool byAttack) {
  if (deflection == ProjectileDeflection::None)
    return false;
  if (deflectingEntity &&
      world.hasTag(deflectingEntity->typeName(),
                   EntityTypeTag::DeflectsProjectiles)) {
    world.playEntitySound("minecraft:entity.breeze.deflect",
                          SoundSource::Hostile, *deflectingEntity, 1.0f, 1.0f);
  }
  switch (deflection) {
  case ProjectileDeflection::Reverse: {
    const float rotation = 170.0f + world.random.nextFloat() * 20.0f;
    deltaMovement = deltaMovement * -0.5;
    yaw += rotation;
    oldYaw += rotation;
    ++motionRevision;
    break;
  }
  case ProjectileDeflection::AimDeflect: {
    if (deflectingEntity) {
      constexpr double kDegToRad = std::numbers::pi / 180.0;
      const double f = static_cast<double>(deflectingEntity->pitch) * kDegToRad;
      const double g = static_cast<double>(-deflectingEntity->yaw) * kDegToRad;
      deltaMovement = Vec3{std::sin(g) * std::cos(f), -std::sin(f),
                           std::cos(g) * std::cos(f)};
      ++motionRevision;
    }
    break;
  }
  case ProjectileDeflection::MomentumDeflect: {
    if (deflectingEntity) {
      const double len = std::sqrt(deflectingEntity->deltaMovement.lengthSqr());
      if (len > 1.0e-7) {
        deltaMovement = deflectingEntity->deltaMovement * (1.0 / len);
        ++motionRevision;
      }
    }
    break;
  }
  case ProjectileDeflection::None:
    return false;
  }
  // Matches Projectile.java:272-282: active deflection (byAttack) always
  // assigns setOwner(newOwner) (including nullptr to clear prior shooter);
  // passive deflection (!byAttack) preserves existing ownership.
  if (byAttack) {
    setOwner(newOwner);
    leftOwner_ = false;
  }
  onDeflection(byAttack);
  return true;
}

bool Projectile::tryDeflectEntityHit(World &world,
                                     const EntityHitResult &hit) {
  if (!hit.entity)
    return false;
  const ProjectileDeflection defl = hit.entity->deflection(*this);
  if (defl == ProjectileDeflection::None)
    return false;
  if (hit.entity->id != lastDeflectedById_ &&
      deflect(world, defl, hit.entity, getOwner(world), false)) {
    lastDeflectedById_ = hit.entity->id;
  }
  return true;
}

ProjectileDeflection
Projectile::hitTargetOrDeflectSelf(World &world, const EntityHitResult &hit) {
  if (hit.entity) {
    const ProjectileDeflection defl = hit.entity->deflection(*this);
    if (defl != ProjectileDeflection::None) {
      if (hit.entity->id != lastDeflectedById_ &&
          deflect(world, defl, hit.entity, getOwner(world), false)) {
        lastDeflectedById_ = hit.entity->id;
      }
      return defl;
    }
  }
#ifdef TUFF_PLUGIN_LOADER
  plugin::Action impact(world, getOwner(world), TP_PROJECTILE_HIT);
  const bool notify = impact && hit.entity && !hit.entity->isRemoved() && !isRemoved();
  if (notify) {
    plugin::describeImpact(impact, *this, hit.location, hit.entity->blockPosition(),
                           hit.entity->typeName(), hit.entity->id);
    if (!impact.allow())
      return plugin::cancelImpact(world, *this);
  }
#endif
  if (hit.entity &&
      world.hasTag(hit.entity->typeName(), EntityTypeTag::RedirectableProjectile)) {
    if (auto *proj = dynamic_cast<Projectile *>(hit.entity)) {
      Entity *owner = getOwner(world);
      proj->deflect(world, ProjectileDeflection::AimDeflect, owner, owner, true);
    }
  }
  onHitEntity(world, hit);
  world.gameEvent(GameEventId::ProjectileLand, hit.location,
                  GameEventContext::of(this));
  afterHit(world, {hit.location, hit.entity, nullptr});
#ifdef TUFF_PLUGIN_LOADER
  if (notify) impact.finish(true);
#endif
  return ProjectileDeflection::None;
}

ProjectileDeflection
Projectile::hitTargetOrDeflectSelf(World &world, const BlockHitResult &hit,
                                   bool isWorldBorderHit) {
  // Matches Projectile.java:256-265 & AbstractArrow.java:749-750.
  if (shouldBounceOnWorldBorder() && isWorldBorderHit) {
    constexpr ProjectileDeflection defl = ProjectileDeflection::Reverse;
    if (deflect(world, defl, nullptr, getOwner(world), false)) {
      setDeltaMovement(deltaMovement * 0.2);
      return defl;
    }
  }
#ifdef TUFF_PLUGIN_LOADER
  plugin::Action impact(world, getOwner(world), TP_PROJECTILE_HIT);
  const bool notify = impact && hit.hit && !isWorldBorderHit && !isRemoved();
  if (notify) {
    plugin::describeImpact(impact, *this, hit.location, hit.pos,
                           world.getBlock(hit.pos).block().name());
    if (!impact.allow())
      return plugin::cancelImpact(world, *this);
  }
#endif
  onHitBlock(world, hit);
  world.gameEvent(GameEventId::ProjectileLand, hit.pos,
                  GameEventContext::of(this, world.getBlock(hit.pos)));
  afterHit(world, {hit.location, nullptr, &hit});
#ifdef TUFF_PLUGIN_LOADER
  if (notify) impact.finish(true);
#endif
  return ProjectileDeflection::None;
}

bool Projectile::isWorldBorderClipHit(World &world, Vec3 from, Vec3 to,
                                      const BlockHitResult &hit) {
  if (!hit.hit)
    return false;
  const WorldBorder &border = world.worldBorder();
  if (!border.isWithinBounds(from) || border.isWithinBounds(to))
    return false;
  const BlockHitResult blockOnly = world.clipBlock(from, to, false);
  const Vec3 rawEnd = blockOnly.hit ? blockOnly.location : to;
  return !border.isWithinBounds(rawEnd);
}

AbstractArrow::AbstractArrow(std::string typeName)
    : Projectile(std::move(typeName)) {
  entityData_.define(kDataFlagsId, EntityDataSerializer::Byte,
                     std::int8_t{0});
  entityData_.define(kDataPierceLevelId, EntityDataSerializer::Byte,
                     std::int8_t{0});
  entityData_.define(kDataInGroundId, EntityDataSerializer::Boolean, false);
}

void AbstractArrow::setCritArrow(bool value) {
  crit_ = value;
  syncDataFields();
}

void AbstractArrow::setNoPhysics(bool value) {
  noPhysics = value;
  syncDataFields();
}

void AbstractArrow::syncDataFields() {
  std::uint8_t flags = 0;
  if (crit_)
    flags |= kFlagCrit;
  if (noPhysics)
    flags |= kFlagNoPhysics;
  entityData_.set(kDataFlagsId, static_cast<std::int8_t>(flags));
  entityData_.set(kDataPierceLevelId, static_cast<std::int8_t>(pierceLevel_));
  entityData_.set(kDataInGroundId, inGround_);
}

void AbstractArrow::onAboveBubbleColumn(World &world, bool dragDown, Pos pos) {
  if (!inGround_)
    Projectile::onAboveBubbleColumn(world, dragDown, pos);
}

void AbstractArrow::onInsideBubbleColumn(World &world, bool dragDown) {
  if (!inGround_)
    Projectile::onInsideBubbleColumn(world, dragDown);
}

bool AbstractArrow::shouldFall(const World &world) const {
  if (!inGround_)
    return false;
  // Matches AbstractArrow.shouldFall (AbstractArrow.java:343-345):
  // probe 0.06-inflated box around embedded position for any remaining collision.
  const Aabb probe =
      Aabb{position.x, position.y, position.z, position.x, position.y, position.z}
          .inflate(0.06);
  return !world.hasBlockCollision(probe) &&
         !world.hasEntityCollision(nullptr, probe);
}

void AbstractArrow::startFalling(World &world) {
  setInGround(false);
  deltaMovement = deltaMovement.multiply(
      static_cast<double>(world.random.nextFloat() * 0.2f),
      static_cast<double>(world.random.nextFloat() * 0.2f),
      static_cast<double>(world.random.nextFloat() * 0.2f));
  inBlockPos_.reset();
  inBlockState_.reset();
  inGroundTime_ = 0;
  life_ = 0;
}

void AbstractArrow::onHitBlock(World &world, const BlockHitResult &hit) {
  const BlockState state = world.getBlock(hit.pos);
  inBlockPos_ = hit.pos;
  inBlockState_ = state;
  Projectile::onHitBlock(world, hit);
  const auto signum = [](double v) noexcept -> double {
    return v > 0.0 ? 1.0 : (v < 0.0 ? -1.0 : 0.0);
  };
  const Vec3 offsetDir{signum(deltaMovement.x), signum(deltaMovement.y),
                       signum(deltaMovement.z)};
  const Vec3 scaledOffset = offsetDir * static_cast<double>(0.05f);
  setPos(hit.location - scaledOffset);
  setDeltaMovement(0.0, 0.0, 0.0);
  setInGround(true);
  shakeTime = 7;
  setCritArrow(false);
  setPierceLevel(0);
  piercingIgnoreIds_.clear();
}

void AbstractArrow::doKnockback(World &, LivingEntity &mob,
                                const DamageSource &source) {
  // Matches AbstractArrow.doKnockback (AbstractArrow.java:514-525):
  // gate the entire mob.push(x, 0.1, z) call on resistance-adjusted horizontal
  // movement having lengthSqr() > 0.0 so knockback-immune targets get no lift.
  const ItemStack *weapon = EnchantmentHelper::damageSourceWeapon(source);
  const float knockback = weapon
                              ? EnchantmentHelper::modifyKnockback(*weapon, 0.0f, source)
                              : 0.0f;
  if (knockback <= 0.0f)
    return;
  const double resistance = std::max(
      0.0, 1.0 - mob.attributeValue(AttributeId::KnockbackResistance));
  const Vec3 horiz{deltaMovement.x, 0.0, deltaMovement.z};
  const double horizLen = horiz.length();
  const Vec3 horizDir = horizLen < static_cast<double>(1.0e-5f)
                            ? Vec3{}
                            : horiz * (1.0 / horizLen);
  const Vec3 pushVec =
      horizDir * (static_cast<double>(knockback) * 0.6 * resistance);
  if (pushVec.lengthSqr() > 0.0) {
    mob.push(pushVec.x, 0.1, pushVec.z);
  }
}

bool AbstractArrow::canHitEntity(const Entity &target) const {
  return Projectile::canHitEntity(target) &&
         !piercingIgnoreIds_.contains(target.id);
}

std::vector<EntityHitResult>
AbstractArrow::findHitEntities(World &world, Vec3 from, Vec3 to) const {
  // Matches AbstractArrow.findHitEntities + ProjectileUtil.getManyEntityHitResult
  // (AbstractArrow.java:588-592, ProjectileUtil.java:190-243).
  std::vector<EntityHitResult> collector;
  const double margin = static_cast<double>(
      std::clamp(static_cast<float>(tickCount - 2) / 20.0f, 0.0f, 0.3f));
  const Aabb searchArea = boundingBox().expandTowards(to - from).inflate(1.0);
  for (Entity *entity : world.entitiesIn(searchArea)) {
    if (!entity || entity == this || entity->isRemoved())
      continue;
    if (!canHitEntity(*entity))
      continue;
    const Aabb entityBB = entity->boundingBox();
    if (auto exactHit = clipAabbEntryFace(entityBB, from, to)) {
      collector.push_back(EntityHitResult{entity, *exactHit});
    } else if (margin > 0.0) {
      if (auto outsideHit =
              clipAabbEntryFace(entityBB.inflate(margin), from, to)) {
        Vec3 towardsTarget = entityBB.getCenter();
        const BlockHitResult wall = world.clipBlockIncludingBorder(
            *outsideHit, towardsTarget, false, this);
        if (wall.hit)
          towardsTarget = wall.location;
        if (auto surfaceHit =
                clipAabbEntryFace(entityBB, *outsideHit, towardsTarget)) {
          collector.push_back(EntityHitResult{entity, *surfaceHit});
        }
      }
    }
  }
  return collector;
}

ProjectileDeflection AbstractArrow::hitTargetsOrDeflectSelf(
    World &world, const std::vector<EntityHitResult> &hits) {
  // Matches AbstractArrow.hitTargetsOrDeflectSelf (AbstractArrow.java:310-319).
  for (const EntityHitResult &e : hits) {
    const ProjectileDeflection defl = hitTargetOrDeflectSelf(world, e);
    if (!isAlive() || defl != ProjectileDeflection::None) {
      return defl;
    }
  }
  return ProjectileDeflection::None;
}

void AbstractArrow::onHitEntity(World &world, const EntityHitResult &hit) {
  if (!hit.entity || hit.entity->isRemoved())
    return;
  if (piercingIgnoreIds_.contains(hit.entity->id))
    return;
  Projectile::onHitEntity(world, hit);
  Entity *owner = getOwner(world);
  const DamageSource src =
      DamageSource::fromKind(DamageKind::Projectile, owner ? owner : this, this);
  double arrowDamage = baseDamage_;
  if (const ItemStack *weapon = weaponItem()) {
    arrowDamage = EnchantmentHelper::modifyDamage(
        *weapon, *hit.entity, src, static_cast<float>(arrowDamage));
  }
  const float speed = static_cast<float>(std::sqrt(deltaMovement.lengthSqr()));
  std::int64_t dmg = static_cast<std::int64_t>(
      std::ceil(std::clamp(static_cast<double>(speed) * arrowDamage, 0.0,
                           2.147483647e9)));
  if (pierceLevel_ > 0) {
    // Matches AbstractArrow.java:431-446: check capacity BEFORE applying damage
    // and keep arrow alive after its final allowed target so it can still embed
    // in a wall behind it.
    if (piercingIgnoreIds_.size() >=
        static_cast<std::size_t>(pierceLevel_) + 1) {
      discard();
      return;
    }
    piercingIgnoreIds_.insert(hit.entity->id);
  }
  if (crit_) {
    // Matches AbstractArrow.java:448-450: compute crit bonus in 64-bit and
    // saturate to INT32_MAX to avoid signed int overflow UB on custom damage.
    const std::int64_t bonus = static_cast<std::int64_t>(
        world.random.nextInt(static_cast<int>(dmg / 2 + 2)));
    dmg = std::min<std::int64_t>(dmg + bonus,
                                 std::numeric_limits<std::int32_t>::max());
  }
  if (auto *livingOwner = dynamic_cast<LivingEntity *>(owner))
    livingOwner->setLastHurtMob(*hit.entity);
  const bool isEnderman = hit.entity->typeName() == "minecraft:enderman";
  const int prevFireTicks = hit.entity->remainingFireTicks;
  if (isOnFire() && !isEnderman)
    hit.entity->igniteForSeconds(5.0f);
  const bool wasHurt =
      hit.entity->hurtServer(world, src, static_cast<float>(dmg));
  if (wasHurt) {
    if (isEnderman)
      return;
    if (auto *living = dynamic_cast<LivingEntity *>(hit.entity)) {
      doKnockback(world, *living, src);
      doPostHurtEffects(world, *living);
    }
    if (pierceLevel_ <= 0) {
      discard();
    }
  } else {
    // Matches AbstractArrow.java:500-511: restore fire timer, reverse/slow
    // arrow via passive deflection + 0.2x scale (net -0.1x), only discarding
    // if nearly stationary.
    hit.entity->remainingFireTicks = prevFireTicks;
    if (prevFireTicks <= 0)
      hit.entity->setSharedFlagOnFire(false);
    deflect(world, ProjectileDeflection::Reverse, hit.entity, owner, false);
    setDeltaMovement(deltaMovement * 0.2);
    if (deltaMovement.lengthSqr() < 1.0e-7) {
      if (pickup == Pickup::Allowed) {
        ItemStack dropItem =
            !pickupItemStack_.empty() ? pickupItemStack_ : defaultPickupItem();
        dropItem.count = 1;
        spawnAtLocation(world, dropItem);
      }
      discard();
    }
  }
}

void AbstractArrow::tick(World &world) {
  const bool physicsEnabled = !noPhysics;
  const Vec3 movement = deltaMovement;
  const Pos blockPos = blockPosition();
  const BlockState blockState = world.getBlock(blockPos);
  if (!blockState.isAir() && physicsEnabled) {
    const VoxelShape &shape = collisionShape(blockState);
    if (!shape.empty()) {
      for (const ShapeBox &b : shape) {
        const Aabb box{b.x0 / 16.0 + blockPos.x, b.y0 / 16.0 + blockPos.y,
                       b.z0 / 16.0 + blockPos.z, b.x1 / 16.0 + blockPos.x,
                       b.y1 / 16.0 + blockPos.y, b.z1 / 16.0 + blockPos.z};
        if (box.contains(position)) {
          setDeltaMovement(0.0, 0.0, 0.0);
          setInGround(true);
          break;
        }
      }
    }
  }

  if (shakeTime > 0)
    --shakeTime;

  if (isInWater(world) ||
      (world.isRainingAt(blockPos) && world.canSeeSky(blockPos))) {
    clearFire();
  }

  if (inGround_ && physicsEnabled) {
    if ((!inBlockState_.has_value() || *inBlockState_ != blockState) &&
        shouldFall(world)) {
      startFalling(world);
    } else {
      ++life_;
      if (shouldDespawnOnLife() && life_ >= 1200)
        discard();
    }
    ++inGroundTime_;
    if (isAlive()) {
      applyEffectsFromBlocks(world, position, position);
    }
    setSharedFlagOnFire(remainingFireTicks > 0);
    return;
  }

  inGroundTime_ = 0;
  const Vec3 originalPosition = position;
  // Matches AbstractArrow.java:181-182, 228-231, 268-274: capture sweep vector
  // first, scale current deltaMovement in water BEFORE hit processing so water
  // damage reflects submerged speed, then apply air inertia + gravity after.
  const bool startedInWater = isInWater(world);
  if (startedInWater) {
    deltaMovement =
        deltaMovement * static_cast<double>(static_cast<float>(waterInertia()));
  }

  const double horiz = movement.horizontalDistance();
  if (horiz > 1.0e-7 || std::abs(movement.y) > 1.0e-7) {
    const float targetYaw =
        physicsEnabled
            ? static_cast<float>(std::atan2(movement.x, movement.z) * 180.0 /
                                 std::numbers::pi)
            : static_cast<float>(std::atan2(-movement.x, -movement.z) * 180.0 /
                                 std::numbers::pi);
    const float targetPitch =
        static_cast<float>(std::atan2(movement.y, horiz) * 180.0 /
                           std::numbers::pi);
    pitch = rotlerp(pitch, targetPitch, 0.2f);
    yaw = rotlerp(yaw, targetYaw, 0.2f);
  }

  checkLeftOwner(world);
  bool portalHandledInStep = false;
  if (physicsEnabled) {
    const Vec3 rawEnd = originalPosition + movement;
    const BlockHitResult blockHit =
        world.clipBlockIncludingBorder(originalPosition, rawEnd, false, this);
    const bool borderHit =
        isWorldBorderClipHit(world, originalPosition, rawEnd, blockHit);
    const Vec3 blockEnd = blockHit.hit ? blockHit.location : rawEnd;
    // Matches AbstractArrow.stepMoveAndHit (AbstractArrow.java:280-308).
    while (isAlive()) {
      const Vec3 initialPos = position;
      std::vector<EntityHitResult> entitiesHit =
          findHitEntities(world, initialPos, blockEnd);
      std::stable_sort(
          entitiesHit.begin(), entitiesHit.end(),
          [&](const EntityHitResult &a, const EntityHitResult &b) {
            return (a.entity->position - initialPos).lengthSqr() <
                   (b.entity->position - initialPos).lengthSqr();
          });
      const Vec3 nextLocation =
          !entitiesHit.empty() ? entitiesHit.front().location : blockEnd;
      setPos(nextLocation);
      applyEffectsFromBlocks(world, initialPos, nextLocation);
      if (portalProcess().active && portalProcess().insidePortalThisTick) {
        portalHandledInStep = true;
        handlePortal(world);
      }
      // Portal requests are queued before destination validation. Break only
      // when the entity was actually removed or queued for transfer; a mere
      // cooldown update without a transfer keeps collisions eligible.
      if (isRemoved() || world.hasPendingPortalTransfer(id)) {
        break;
      }
      if (entitiesHit.empty()) {
        if (isAlive() && blockHit.hit) {
          hitTargetOrDeflectSelf(world, blockHit, borderHit);
        }
        break;
      }
      if (isAlive() && !noPhysics) {
        const ProjectileDeflection defl =
            hitTargetsOrDeflectSelf(world, entitiesHit);
        if (pierceLevel_ > 0 && defl == ProjectileDeflection::None) {
          continue;
        }
        break;
      }
      break;
    }
  } else {
    setPos(originalPosition + movement);
    applyEffectsFromBlocks(world, originalPosition, position);
  }

  if (!startedInWater) {
    deltaMovement = deltaMovement * static_cast<double>(0.99f);
  }
  if (physicsEnabled && !inGround_) {
    if (!isNoGravity())
      deltaMovement.y -= 0.05;
  }

  const int savedPortalCooldown = portalCooldown;
  Projectile::tick(world);
  if (portalHandledInStep) {
    portalCooldown = savedPortalCooldown;
  }
}

Arrow::Arrow() : AbstractArrow("minecraft:arrow") {
  entityData_.define(kDataEffectColorId, EntityDataSerializer::Int, -1);
}

float Arrow::potionDurationScale() const noexcept {
  // Matches Arrow.getPotionDurationScale (Arrow.java:44-46) +
  // Items.TIPPED_ARROW default component (Items.java:1891: 0.125F).
  const ItemStack &stack = pickupItemStack();
  if (itemIsComponentRemoved(stack, "minecraft:potion_duration_scale"))
    return 1.0f;
  if (stack.components) {
    const nbt::Tag *tag =
        stack.components->getExtra(ComponentId::PotionDurationScale);
    if (tag && tag->isNumeric()) {
      const double v = tag->isInteger()
                           ? static_cast<double>(tag->asNumber())
                           : tag->asReal();
      if (std::isfinite(v) && v >= 0.0)
        return static_cast<float>(v);
    }
  }
  return stack.is(Items::TIPPED_ARROW) ? 0.125f : 1.0f;
}

void Arrow::refreshPotionStateFromPickupStack(bool recordMirror) {
  const ItemStack &stack = pickupItemStack();
  if (hasPotionContentsData(stack)) {
    effectColor = potionContentsColor(stack);
  } else {
    effectColor = -1;
  }
  entityData_.set(kDataEffectColorId, effectColor);

  customEffects.clear();
  if (hasPotionContentsData(stack)) {
    const float scale = potionDurationScale();
    for (const MobEffectInstance &eff : collectPotionEffects(stack)) {
      customEffects.push_back(scaleArrowEffectDuration(eff, scale));
    }
  }
  if (recordMirror) {
    mirroredFromPickup_ = customEffects;
  } else {
    mirroredFromPickup_.clear();
  }
}

void Arrow::setPickupItemStack(ItemStack item) {
  AbstractArrow::setPickupItemStack(std::move(item));
  refreshPotionStateFromPickupStack(true);
}

void Arrow::addEffect(MobEffectInstance effect) {
  // Deduplicate callers replaying scaled effects already in the pickup stack.
  if (!mirroredFromPickup_.empty() &&
      mobEffectInstancesEqual(mirroredFromPickup_.front(), effect)) {
    mirroredFromPickup_.erase(mirroredFromPickup_.begin());
    return;
  }
  mirroredFromPickup_.clear();

  ItemStack updated = pickupItemStack();
  ItemComponentData comp =
      updated.components ? *updated.components : ItemComponentData{};
  if (updated.empty() || updated.is(Items::ARROW)) {
    updated = itemStack(Items::TIPPED_ARROW, 1);
    if (!comp.getExtra(ComponentId::PotionDurationScale)) {
      comp.setExtra(ComponentId::PotionDurationScale,
                    nbt::Tag::makeFloat(1.0f));
    }
  }
  comp.unmarkRemoved(ComponentId::PotionContents);
  comp.getOrEmplace<ComponentId::PotionContents>().customEffects.push_back(
      std::move(effect));
  updated = withItemComponents(std::move(updated), std::move(comp));
  AbstractArrow::setPickupItemStack(std::move(updated));
  refreshPotionStateFromPickupStack(false);
}

void Arrow::tick(World &world) {
  AbstractArrow::tick(world);
  const bool hasPotionData =
      hasPotionContentsData(pickupItemStack()) || effectColor != -1;
  if (isInGround() && inGroundTime() >= 600 && hasPotionData) {
    world.broadcastEntityEvent(*this, EntityEvent::ArrowTippedParticles);
    setPickupItemStack(defaultPickupItem());
  }
}

void Arrow::syncDataFields() {
  AbstractArrow::syncDataFields();
  entityData_.set(kDataEffectColorId, effectColor);
}

void Arrow::doPostHurtEffects(World &world, LivingEntity &target) {
  AbstractArrow::doPostHurtEffects(world, target);
  if (!hasPotionContentsData(pickupItemStack()))
    return;
  Entity *effectSource = getEffectSource(world);
  const float scale = potionDurationScale();
  for (const MobEffectInstance &effect :
       collectPotionEffects(pickupItemStack())) {
    target.addEffect(scaleArrowEffectDuration(effect, scale), effectSource);
  }
}

SpectralArrow::SpectralArrow() : AbstractArrow("minecraft:spectral_arrow") {}

void SpectralArrow::doPostHurtEffects(World &world, LivingEntity &target) {
  AbstractArrow::doPostHurtEffects(world, target);
  target.addEffect(MobEffectInstance{MobEffectId::Glowing, duration, 0},
                   getEffectSource(world));
}

ItemStack AbstractArrow::defaultPickupItem() const {
  return itemStack(Items::ARROW, 1);
}

ItemStack SpectralArrow::defaultPickupItem() const {
  return itemStack(Items::SPECTRAL_ARROW, 1);
}

ItemStack ThrownTrident::defaultPickupItem() const {
  return itemStack(Items::TRIDENT, 1);
}

bool AbstractArrow::tryPickup(ServerPlayer &player) {
  if (pickup == Pickup::Allowed) {
    // Matches AbstractArrow.getPickupItem (AbstractArrow.java:654-664):
    // return a copy of the ammunition stack, never the firing bow/crossbow.
    ItemStack pickupItem =
        !pickupItemStack_.empty() ? pickupItemStack_ : defaultPickupItem();
    pickupItem.count = 1;
    if (player.onItemPickup) {
      return player.onItemPickup(pickupItem) > 0;
    }
    return true;
  }
  if (pickup == Pickup::CreativeOnly) {
    return player.creative;
  }
  return false;
}

void AbstractArrow::playerTouch(World &world, ServerPlayer &player) {
  if (isRemoved() || (!inGround_ && !noPhysics) || shakeTime > 0)
    return;
  if (tryPickup(player)) {
    if (world.observers().entityTakenObserver)
      world.observers().entityTakenObserver(player.id, id, 1);
    discard();
  }
}

ThrownTrident::ThrownTrident() : AbstractArrow("minecraft:trident") {
  entityData_.define(kDataLoyaltyId, EntityDataSerializer::Byte,
                     std::int8_t{0});
  entityData_.define(kDataFoilId, EntityDataSerializer::Boolean, false);
  setBaseDamage(8.0);
}

void ThrownTrident::syncDataFields() {
  AbstractArrow::syncDataFields();
  entityData_.set(kDataLoyaltyId, static_cast<std::int8_t>(loyalty));
  entityData_.set(kDataFoilId, foil);
}

const ItemStack *ThrownTrident::weaponItem() const noexcept {
  // Matches ThrownTrident.getWeaponItem (ThrownTrident.java:166-169):
  // pickupItemStack_ is authoritative (fallback to firedFromWeapon_ only when
  // pickupItemStack_ was never populated by legacy callers).
  if (!pickupItemStack().empty())
    return &pickupItemStack();
  return AbstractArrow::weaponItem();
}

void ThrownTrident::refreshTridentEnchantState() {
  const ItemStack *src = weaponItem();
  if (src && !src->empty()) {
    loyalty = static_cast<std::uint8_t>(
        std::clamp(src->enchantmentLevel("minecraft:loyalty"), 0, 127));
    const auto *ench =
        src->components ? src->components->get<ComponentId::Enchantments>() : nullptr;
    foil = ench && !ench->empty();
  } else {
    loyalty = 0;
    foil = false;
  }
  syncDataFields();
}

void ThrownTrident::setPickupItemStack(ItemStack item) {
  AbstractArrow::setPickupItemStack(std::move(item));
  refreshTridentEnchantState();
}

bool ThrownTrident::canHitEntity(const Entity &target) const {
  return !dealtDamage_ && Projectile::canHitEntity(target);
}

std::vector<EntityHitResult>
ThrownTrident::findHitEntities(World &world, Vec3 from, Vec3 to) const {
  // Matches ThrownTrident.findHitEntities (ThrownTrident.java:108-118).
  if (dealtDamage_)
    return {};
  const Aabb searchArea = boundingBox().expandTowards(to - from).inflate(1.0);
  if (auto hit = world.clipEntity(
          this, from, to, searchArea,
          [&](const Entity &e) { return canHitEntity(e); })) {
    return {*hit};
  }
  return {};
}

bool ThrownTrident::shouldDespawnOnLife() const {
  return pickup != Pickup::Allowed || loyalty == 0;
}

bool ThrownTrident::tryPickup(ServerPlayer &player) {
  const bool owned =
      (ownerUuid_ != std::array<std::int32_t, 4>{} && player.uuid == ownerUuid_);
  ItemStack pickupItem =
      !pickupItemStack().empty()
          ? pickupItemStack()
          : ((firedFromWeapon() && !firedFromWeapon()->empty())
                 ? *firedFromWeapon()
                 : defaultPickupItem());
  pickupItem.count = 1;

  const auto addToInventory = [&] {
    return !player.onItemPickup || player.onItemPickup(pickupItem) > 0;
  };
  if (pickup == Pickup::Allowed && addToInventory())
    return true;
  if (pickup == Pickup::CreativeOnly && player.creative)
    return true;
  return noPhysics && owned && addToInventory();
}

void ThrownTrident::playerTouch(World &world, ServerPlayer &player) {
  const bool owned =
      ownerUuid_ != std::array<std::int32_t, 4>{} && player.uuid == ownerUuid_;
  if (owned || !getOwner(world))
    AbstractArrow::playerTouch(world, player);
}

void ThrownTrident::tick(World &world) {
  if (inGroundTime() > 4)
    dealtDamage_ = true;

  Entity *currentOwner = getOwner(world);
  if (loyalty > 0 && (dealtDamage_ || noPhysics) && currentOwner != nullptr) {
    const bool acceptableOwner =
        currentOwner->isAlive() &&
        (!dynamic_cast<ServerPlayer *>(currentOwner) || !currentOwner->isSpectator());
    if (!acceptableOwner) {
      if (pickup == Pickup::Allowed) {
        ItemStack dropItem =
            !pickupItemStack().empty()
                ? pickupItemStack()
                : ((firedFromWeapon() && !firedFromWeapon()->empty())
                       ? *firedFromWeapon()
                       : defaultPickupItem());
        dropItem.count = 1;
        world.spawnItemAt(position + Vec3{0, 0.1f, 0}, dropItem);
      }
      discard();
      AbstractArrow::tick(world);
      return;
    }

    if (!currentOwner->isPlayer()) {
      const double thresh =
          static_cast<double>(currentOwner->dimensions().width) + 1.0;
      if (distanceToSqr(currentOwner->eyePosition()) < thresh * thresh) {
        discard();
        return;
      }
    }

    // ThrownTrident.tick disables physics without clearing IN_GROUND.
    setNoPhysics(true);
    const Vec3 toOwner = currentOwner->eyePosition() - position;
    setPos(position.x,
           position.y + toOwner.y * 0.015 * static_cast<double>(loyalty),
           position.z);
    const double len = std::sqrt(toOwner.lengthSqr());
    const Vec3 dir = len < 1.0e-5f
                         ? Vec3{}
                         : Vec3{toOwner.x / len, toOwner.y / len, toOwner.z / len};
    const double accel = 0.05 * static_cast<double>(loyalty);
    setDeltaMovement(deltaMovement * 0.95 + dir * accel);
    if (clientSideReturnTridentTickCount == 0) {
      world.playSound("minecraft:item.trident.return", SoundSource::Players,
                      position, 10.0f, 1.0f);
    }
    ++clientSideReturnTridentTickCount;
  }

  AbstractArrow::tick(world);
}

void ThrownTrident::tryTriggerChanneling(World &world, Pos targetPos,
                                         bool isLightningRodBlock) {
  if (!world.canHaveWeather() ||
      (!world.isThundering() && !world.weather().thundering)) {
    return;
  }
  const ItemStack *weapon = weaponItem();
  if (!weapon || weapon->enchantmentLevel("minecraft:channeling") <= 0) {
    return;
  }
  const bool canSee =
      world.canSeeSky(targetPos) ||
      (isLightningRodBlock && world.canSeeSky(targetPos.relative(Direction::Up)));
  if (!canSee)
    return;

  auto bolt = std::make_shared<LightningBolt>();
  if (isLightningRodBlock) {
    bolt->setPos(static_cast<double>(targetPos.x) + 0.5,
                 static_cast<double>(targetPos.y + 1),
                 static_cast<double>(targetPos.z) + 0.5);
  } else {
    bolt->setPos(static_cast<double>(targetPos.x) + 0.5,
                 static_cast<double>(targetPos.y),
                 static_cast<double>(targetPos.z) + 0.5);
  }
  bolt->oldPosition = bolt->position;
  bolt->setCause(dynamic_cast<ServerPlayer *>(getOwner(world)));
  world.addEntity(std::move(bolt));
  world.playSound("minecraft:item.trident.thunder", SoundSource::Players,
                  position, 5.0f, 1.0f);
}

void ThrownTrident::onHitBlock(World &world, const BlockHitResult &hit) {
  const BlockState state = world.getBlock(hit.pos);
  AbstractArrow::onHitBlock(world, hit);
  world.playSound("minecraft:item.trident.hit_ground", SoundSource::Players,
                  position, 1.0f, 1.0f);
  if (world.hasTag(state, BlockTag::LightningRods)) {
    tryTriggerChanneling(world, hit.pos, true);
  }
}

void ThrownTrident::onHitEntity(World &world, const EntityHitResult &hit) {
  if (dealtDamage_ || !hit.entity || hit.entity->isRemoved())
    return;
  Projectile::onHitEntity(world, hit);
  float dmg = 8.0f;
  Entity *owner = getOwner(world);
  const DamageSource src = DamageSource::fromKind(
      DamageKind::Projectile, owner ? owner : this, this);
  if (const ItemStack *weapon = weaponItem()) {
    dmg = EnchantmentHelper::modifyDamage(*weapon, *hit.entity, src, dmg);
  }
  dealtDamage_ = true;
  const Pos targetPos = hit.entity->blockPosition();
  if (hit.entity->hurtServer(world, src, dmg)) {
    if (hit.entity->typeName() == "minecraft:enderman")
      return;
    tryTriggerChanneling(world, targetPos, false);
    if (auto *living = dynamic_cast<LivingEntity *>(hit.entity)) {
      doKnockback(world, *living, src);
      doPostHurtEffects(world, *living);
    }
  }
  deflect(world, ProjectileDeflection::Reverse, hit.entity, owner, false);
  setDeltaMovement(deltaMovement.x * 0.02, deltaMovement.y * 0.2,
                   deltaMovement.z * 0.02);
  world.playSound("minecraft:item.trident.hit", SoundSource::Players, position,
                  1.0f, 1.0f);
}

ThrowableItemProjectile::ThrowableItemProjectile(std::string typeName,
                                                 ItemStack stack)
    : Projectile(std::move(typeName)), item(std::move(stack)) {
  entityData_.define(kDataItemStackId, EntityDataSerializer::ItemStack,
                     ItemStack{});
  entityData_.set(kDataItemStackId, item);
}

void ThrowableItemProjectile::syncDataFields() {
  entityData_.set(kDataItemStackId, item);
}

void ThrowableItemProjectile::handleFirstTickBubbleColumn(World &world) {
  if (!firstTick_)
    return;
  struct NoopInsideBlockEffectApplier final : InsideBlockEffectApplier {
    void apply(InsideBlockEffectType) override {}
    void runBefore(InsideBlockEffectType, Callback) override {}
    void runAfter(InsideBlockEffectType, Callback) override {}
  } noop;
  const Aabb box = boundingBox();
  const int x0 = static_cast<int>(std::floor(box.minX));
  const int y0 = static_cast<int>(std::floor(box.minY));
  const int z0 = static_cast<int>(std::floor(box.minZ));
  const int x1 = static_cast<int>(std::floor(box.maxX));
  const int y1 = static_cast<int>(std::floor(box.maxY));
  const int z1 = static_cast<int>(std::floor(box.maxZ));
  for (int x = x0; x <= x1; ++x) {
    for (int y = y0; y <= y1; ++y) {
      for (int z = z0; z <= z1; ++z) {
        const Pos p{x, y, z};
        const BlockState state = world.getBlock(p);
        if (state.is(Blocks::BUBBLE_COLUMN)) {
          state.block().entityInside(world, p, state, *this, noop, true);
        }
      }
    }
  }
}

void ThrowableItemProjectile::applyInertia(World &world) {
  const float inertia = isInWater(world) ? 0.8f : 0.99f;
  deltaMovement = deltaMovement * static_cast<double>(inertia);
}

void ThrowableItemProjectile::tick(World &world) {
#ifdef TUFF_CARPET
  if (carpet::monitor::audience.projectiles)
    carpet::monitor::sampleTrajectory(*this, false);
#endif
  // Matches ThrowableProjectile.java:46-66: first-tick bubble column, pre-sweep
  // gravity & inertia, sweep move vector, setPos, rotate, block effects,
  // Projectile::tick, then hitTargetOrDeflectSelf.
  handleFirstTickBubbleColumn(world);
  if (!isNoGravity()) {
    deltaMovement.y -= getDefaultGravity();
  }
  applyInertia(world);

  const Vec3 currentPos = position;
  const Vec3 rawNextPos = currentPos + deltaMovement;
  Vec3 nextPos = rawNextPos;
  const BlockHitResult blockHit =
      world.clipBlockIncludingBorder(currentPos, rawNextPos, false, this);
  const bool borderHit =
      isWorldBorderClipHit(world, currentPos, rawNextPos, blockHit);
  if (blockHit.hit)
    nextPos = blockHit.location;
  const Aabb searchBox =
      boundingBox().expandTowards(deltaMovement).inflate(1.0);
  const auto entityHit =
      world.clipEntity(this, currentPos, nextPos, searchBox,
                       [&](const Entity &e) { return canHitEntity(e); });

  Vec3 newPosition = currentPos + deltaMovement;
  if (entityHit.has_value()) {
    newPosition = entityHit->location;
  } else if (blockHit.hit) {
    newPosition = blockHit.location;
  }

  setPos(newPosition);
  updateRotation();
  applyEffectsFromBlocks(world, currentPos, position);
  Projectile::tick(world);
  if (isAlive()) {
    if (entityHit.has_value()) {
      hitTargetOrDeflectSelf(world, *entityHit);
    } else if (blockHit.hit) {
      hitTargetOrDeflectSelf(world, blockHit, borderHit);
    }
  }
}

Snowball::Snowball()
    : ThrowableItemProjectile("minecraft:snowball",
                              itemStack("minecraft:snowball", 1)) {}

void Snowball::afterHit(World &world, const Impact &) {
  world.broadcastEntityEvent(*this, EntityEvent::Death);
  discard();
}

void Snowball::onHitEntity(World &world, const EntityHitResult &hit) {
  Projectile::onHitEntity(world, hit);
  if (hit.entity && !hit.entity->isRemoved()) {
    const float dmg = hit.entity->typeName() == "minecraft:blaze" ? 3.0f : 0.0f;
    const DamageSource src =
        DamageSource::fromKind(DamageKind::Projectile, getOwner(world), this);
    hit.entity->hurtServer(world, src, dmg);
  }
}

ThrownEgg::ThrownEgg()
    : ThrowableItemProjectile("minecraft:egg", itemStack("minecraft:egg", 1)) {}

void ThrownEgg::hatchAndDiscard(World &world, Vec3 hitPos) {
  // Matches ThrownEgg.java:65-92: resolve chicken variant from item/component,
  // nudge from zero-sized dimensions and require a collision-free fit (breaking
  // out of the hatch loop if the chick cannot fit).
  if (world.random.nextInt(8) == 0) {
    int count = 1;
    if (world.random.nextInt(32) == 0) {
      count = 4;
    }
    const std::optional<std::string> variant = chickenVariantFromEggStack(item);
    for (int i = 0; i < count; ++i) {
      auto chick = createEntityById(world, "minecraft:chicken", hitPos);
      if (auto *mob = dynamic_cast<Mob *>(chick.get())) {
        mob->setSpawnReason(EntitySpawnReason::Triggered);
        mob->setAge(Mob::kBabyStartAge);
        mob->setPos(hitPos);
        mob->yaw = yaw;
        mob->pitch = 0.0f;
        if (variant.has_value()) {
          if (!mob->extraNbt || !mob->extraNbt->isCompound()) {
            mob->extraNbt =
                std::make_unique<nbt::Tag>(nbt::Tag::makeCompound());
          }
          mob->extraNbt->put("variant", nbt::Tag::makeString(*variant));
        }
        // The size-change helper searches block shapes and includes the
        // vertical fallback used by ThrownEgg.java:80-84.
        if (!mob->fudgePositionAfterSizeChange(world, {0.0f, 0.0f, 0.0f, true})) {
          break;
        }
        mob->setOldPosAndRot();
        world.addEntity(std::move(chick));
      }
    }
  }
  world.broadcastEntityEvent(*this, EntityEvent::Death);
  discard();
}

void ThrownEgg::afterHit(World &world, const Impact &hit) {
  hatchAndDiscard(world, hit.location);
}

void ThrownEgg::onHitEntity(World &world, const EntityHitResult &hit) {
  Projectile::onHitEntity(world, hit);
  if (hit.entity && !hit.entity->isRemoved()) {
    const DamageSource src =
        DamageSource::fromKind(DamageKind::Projectile, getOwner(world), this);
    hit.entity->hurtServer(world, src, 0.0f);
  }
}

ThrownEnderpearl::ThrownEnderpearl()
    : ThrowableItemProjectile("minecraft:ender_pearl",
                              itemStack("minecraft:ender_pearl", 1)) {}

void ThrownEnderpearl::onAboveBubbleColumn(World &world, bool dragDown,
                                           Pos pos) {
  Entity::onAboveBubbleColumn(world, dragDown, pos);
}

void ThrownEnderpearl::onInsideBubbleColumn(World &world, bool dragDown) {
  Entity::onInsideBubbleColumn(world, dragDown);
}

void FishingHook::onAboveBubbleColumn(World &world, bool dragDown, Pos pos) {
  Entity::onAboveBubbleColumn(world, dragDown, pos);
}

void FishingHook::onInsideBubbleColumn(World &world, bool dragDown) {
  Entity::onInsideBubbleColumn(world, dragDown);
}

void ThrownEnderpearl::teleportOwnerOnHit(World &world) {
  // Matches ThrownEnderpearl.java:95-144 & ServerPlayer.java:1083-1102:
  // dismount riding owner, teleport to pre-tick oldPosition while preserving
  // relative momentum (Relative.DELTA + Vec3.ZERO), reset fall distance and
  // current impulse context, roll 5% Endermite, and apply 5.0f EnderPearl fall
  // damage for ServerPlayer owners.
  if (Entity *owner = getOwner(world);
      owner && !owner->isRemoved() && owner->isAlive()) {
    auto *living = dynamic_cast<LivingEntity *>(owner);
    const bool crossDimension = owner->lastWorldPtr() != &world;
    if (crossDimension ? owner->canUsePortal(true)
                       : (!living || !living->isSleeping())) {
      const Vec3 teleportPos = oldPosition;
      const Vec3 prev = owner->position;
#ifdef TUFF_PLUGIN_LOADER
      // Bind to the destination (pearl) world. Veto before the mite roll,
      // dismount, transfer, position packet and fall damage.
      plugin::Action teleport(world, owner, TP_TELEPORT);
      if (teleport) {
        teleport.text = "ender_pearl";
        teleport.destination = {teleportPos.x, teleportPos.y, teleportPos.z};
        teleport.flags = crossDimension ? 1u : 0u;
        teleport.pos = {static_cast<int>(std::floor(teleportPos.x)),
                        static_cast<int>(std::floor(teleportPos.y)),
                        static_cast<int>(std::floor(teleportPos.z))};
        if (!teleport.allow()) {
          ticketTimer_ = 0;
          hasTicketChunk_ = false;
          discard();
          return;
        }
      }
#endif
      auto *player = dynamic_cast<ServerPlayer *>(owner);
      if (player) {
        if (world.random.nextFloat() < 0.05f &&
            world.difficulty != Difficulty::Peaceful &&
            world.rules.spawnMobs && world.rules.spawnMonsters) {
          if (auto mite = createEntityById(world, "minecraft:endermite",
                                           owner->position)) {
            if (auto *mob = dynamic_cast<Mob *>(mite.get())) {
              mob->setSpawnReason(EntitySpawnReason::Triggered);
            }
            mite->yaw = owner->yaw;
            mite->pitch = owner->pitch;
            mite->setOldPosAndRot();
            world.addEntity(std::move(mite));
          }
        }
        if (isOnPortalCooldown()) {
          player->setPortalCooldown();
        }
      }
      if (owner->isPassenger())
        owner->stopRiding();
      if (crossDimension) {
        const auto &transfer = world.observers().transferPearlOwner;
        if (!transfer || !transfer(*owner, teleportPos)) {
#ifdef TUFF_PLUGIN_LOADER
          teleport.finish(false);
#endif
          discard();
          return;
        }
      } else {
        owner->setPos(teleportPos);
        if (player) {
          player->setOldPosAndRot();
          world.synchronizeEntityAfterMove(*player, prev);
          if (player->onPositionTeleport)
            player->onPositionTeleport(teleportPos);
        }
      }
      owner->resetFallDistance();
      if (living)
        living->resetCurrentImpulseContext();
      if (player)
        player->hurtServer(
            world, DamageSource::fromKind(DamageKind::EnderPearl, nullptr, this),
            5.0f);
      if (!crossDimension && !player)
        world.synchronizeEntityAfterMove(*owner, prev);
#ifdef TUFF_PLUGIN_LOADER
      teleport.finish(true);
#endif
      world.playSound("minecraft:entity.player.teleport", SoundSource::Players,
                      teleportPos, 1.0f, 1.0f);
    }
  }
  ticketTimer_ = 0;
  hasTicketChunk_ = false;
  discard();
}

void ThrownEnderpearl::afterHit(World &world, const Impact &) {
  teleportOwnerOnHit(world);
}

void ThrownEnderpearl::onHitEntity(World &world, const EntityHitResult &hit) {
  Projectile::onHitEntity(world, hit);
  if (hit.entity && !hit.entity->isRemoved()) {
    const DamageSource src =
        DamageSource::fromKind(DamageKind::Projectile, getOwner(world), this);
    hit.entity->hurtServer(world, src, 0.0f);
  }
}

void ThrownEnderpearl::tick(World &world) {
  const int prevCx = static_cast<int>(std::floor(position.x)) >> 4;
  const int prevCz = static_cast<int>(std::floor(position.z)) >> 4;
  // ThrownEnderpearl.java:159-177 also considers a retained dead player
  // for the death rule and ticket renewal, never for hit teleportation.
  auto *owner = getOwner(world);
  std::shared_ptr<Entity> retained;
  if (!owner && ownerUuid_ != std::array<std::int32_t, 4>{}) {
    const auto &connected = world.observers().findConnectedPlayer;
    if (connected) {
      retained = connected(ownerUuid_);
    } else {
      // Standalone simulations have no sessions or disconnect notifications.
      retained = ownerCache_.lock();
      if (retained && (retained->lastWorldPtr() != &world || retained->isAlive()))
        retained.reset();
    }
    owner = retained.get();
  }
  auto *player = dynamic_cast<ServerPlayer *>(owner);
  if (player && !player->isAlive() && !player->wonGame &&
      (player->lastWorldPtr() ? player->lastWorldPtr() : &world)
          ->rules.enderPearlsVanishOnDeath) {
    discard();
    return;
  }
  ThrowableItemProjectile::tick(world);
  if (!isAlive())
    return;
  // Matches ThrownEnderpearl.java:169-179 & ServerPlayer.java:2238-2251:
  // scope chunk ticket registration/renewal to a resolved ServerPlayer owner
  // with timeout - 1 (39 ticks) renewal cadence.
  const int cx = static_cast<int>(std::floor(position.x)) >> 4;
  const int cz = static_cast<int>(std::floor(position.z)) >> 4;
  const bool chunkChanged = cx != prevCx || cz != prevCz;
  if ((--ticketTimer_ <= 0 || chunkChanged) && player != nullptr) {
    lastTicketChunkX_ = cx;
    lastTicketChunkZ_ = cz;
    hasTicketChunk_ = true;
    world.resetEmptyTime();
    std::int64_t timeout = 40;
    if (world.observers().enderPearlTicketObserver)
      timeout = world.observers().enderPearlTicketObserver(cx, cz);
    ticketTimer_ = std::max<std::int64_t>(0, timeout - 1);
  }
}

ThrownExperienceBottle::ThrownExperienceBottle()
    : ThrowableItemProjectile("minecraft:experience_bottle",
                              itemStack("minecraft:experience_bottle", 1)) {}

void ThrownExperienceBottle::shatter(World &world, Vec3 hitLocation,
                                     Vec3 roughDirection) {
  world.levelEvent(2002, blockPosition(), -13083194);
  const int amount = 3 + world.random.nextInt(5) + world.random.nextInt(5);
  ExperienceOrb::awardWithDirection(world, hitLocation, roughDirection, amount);
  world.log.push_back(
      {"experience_bottle_shatter",
       {static_cast<int>(std::floor(hitLocation.x)),
        static_cast<int>(std::floor(hitLocation.y)),
        static_cast<int>(std::floor(hitLocation.z))},
       std::to_string(amount)});
  discard();
}

void ThrownExperienceBottle::afterHit(World &world, const Impact &hit) {
  if (!hit.block) {
    shatter(world, hit.location, deltaMovement * -1.0);
    return;
  }
  Vec3 normal{0.0, 0.0, 0.0};
  switch (hit.block->direction) {
  case Direction::Down:
    normal = {0.0, -1.0, 0.0};
    break;
  case Direction::Up:
    normal = {0.0, 1.0, 0.0};
    break;
  case Direction::North:
    normal = {0.0, 0.0, -1.0};
    break;
  case Direction::South:
    normal = {0.0, 0.0, 1.0};
    break;
  case Direction::West:
    normal = {-1.0, 0.0, 0.0};
    break;
  case Direction::East:
    normal = {1.0, 0.0, 0.0};
    break;
  }
  shatter(world, hit.location, normal);
}

AbstractWindCharge::AbstractWindCharge(std::string typeName)
    : Projectile(std::move(typeName)) {}

bool AbstractWindCharge::canHitEntity(const Entity &target) const {
  if (dynamic_cast<const AbstractWindCharge *>(&target) != nullptr)
    return false;
  if (target.typeName() == "minecraft:end_crystal")
    return false;
  return Projectile::canHitEntity(target);
}

void AbstractWindCharge::onHitBlock(World &world, const BlockHitResult &hit) {
  Projectile::onHitBlock(world, hit);
  Vec3 normal{0.0, 0.0, 0.0};
  switch (hit.direction) {
  case Direction::Down:
    normal = {0.0, -0.25, 0.0};
    break;
  case Direction::Up:
    normal = {0.0, 0.25, 0.0};
    break;
  case Direction::North:
    normal = {0.0, 0.0, -0.25};
    break;
  case Direction::South:
    normal = {0.0, 0.0, 0.25};
    break;
  case Direction::West:
    normal = {-0.25, 0.0, 0.0};
    break;
  case Direction::East:
    normal = {0.25, 0.0, 0.0};
    break;
  }
  explodeAt(world, hit.location + normal);
  discard();
}

void AbstractWindCharge::onHitEntity(World &world, const EntityHitResult &hit) {
  Projectile::onHitEntity(world, hit);
  if (hit.entity) {
    auto *owner = dynamic_cast<LivingEntity *>(getOwner(world));
    if (owner)
      owner->setLastHurtMob(*hit.entity);
    DamageSource src =
        DamageSource::fromKind(DamageKind::Projectile, owner, this);
    src.handlesPostAttackEffects = true;
    if (hit.entity->hurtServer(world, src, 1.0f)) {
      if (auto *living = dynamic_cast<LivingEntity *>(hit.entity)) {
        EnchantmentHelper::doPostAttackEffects(world, *living, src);
      }
    }
  }
  explodeAt(world, position);
}

void AbstractWindCharge::afterHit(World &, const Impact &) { discard(); }

void AbstractWindCharge::tick(World &world) {
  if (static_cast<int>(std::floor(position.y)) > world.maxY() + 30) {
    explodeAt(world, position);
    discard();
    return;
  }
  // Matches AbstractHurtingProjectile.java:76-94 & AbstractWindCharge.java:86-91:
  // move to resolved hit location and apply swept block effects BEFORE
  // dispatching entity/block hit so entity impacts explode at the contact point.
  const Vec3 currentPos = position;
  const Vec3 rawNextPos = currentPos + deltaMovement;
  Vec3 nextPos = rawNextPos;
  const BlockHitResult blockHit =
      world.clipBlockIncludingBorder(currentPos, rawNextPos, false, this);
  const bool borderHit =
      isWorldBorderClipHit(world, currentPos, rawNextPos, blockHit);
  if (blockHit.hit)
    nextPos = blockHit.location;
  const Aabb searchBox =
      boundingBox().expandTowards(deltaMovement).inflate(1.0);
  const auto entityHit =
      world.clipEntity(this, currentPos, nextPos, searchBox,
                       [&](const Entity &e) { return canHitEntity(e); });

  Vec3 newPosition = currentPos + deltaMovement;
  if (entityHit.has_value()) {
    newPosition = entityHit->location;
  } else if (blockHit.hit) {
    newPosition = blockHit.location;
  }

  updateRotation();
  setPos(newPosition);
  applyEffectsFromBlocks(world, currentPos, position);
  Projectile::tick(world);
  if (isAlive()) {
    if (entityHit.has_value()) {
      hitTargetOrDeflectSelf(world, *entityHit);
    } else if (blockHit.hit) {
      hitTargetOrDeflectSelf(world, blockHit, borderHit);
    }
  }
}

WindCharge::WindCharge() : AbstractWindCharge("minecraft:wind_charge") {}

void WindCharge::tick(World &world) {
  AbstractWindCharge::tick(world);
  if (noDeflectTicks_ > 0)
    --noDeflectTicks_;
}

bool WindCharge::deflect(World &world, ProjectileDeflection deflection,
                         const Entity *deflectingEntity, const Entity *newOwner,
                         bool byAttack) {
  if (noDeflectTicks_ > 0)
    return false;
  return AbstractWindCharge::deflect(world, deflection, deflectingEntity,
                                     newOwner, byAttack);
}

void WindCharge::explodeAt(World &world, Vec3 pos) {
  world.explodeTriggerBlock(this, pos, 1.2f, 1.22f);
  world.playSound("minecraft:entity.wind_charge.wind_burst",
                  SoundSource::Blocks, pos, 1.0f, 1.0f);
}

BreezeWindCharge::BreezeWindCharge()
    : AbstractWindCharge("minecraft:breeze_wind_charge") {}

void BreezeWindCharge::explodeAt(World &world, Vec3 pos) {
  world.explodeTriggerBlock(this, pos, kBurstRadius, 1.0f);
  world.playSound("minecraft:entity.breeze.wind_burst", SoundSource::Hostile,
                  pos, 1.0f, 1.0f);
}

void Projectile::addAdditionalSaveData(nbt::Tag &compound) const {
  using namespace entity_nbt;
  if (ownerUuid_ != std::array<std::int32_t, 4>{}) {
    addTag(compound, "Owner",
           makeIntArray(
               {ownerUuid_[0], ownerUuid_[1], ownerUuid_[2], ownerUuid_[3]}));
  }
  if (leftOwner_)
    addTag(compound, "LeftOwner", intTag(1, 1));
  addTag(compound, "HasBeenShot", intTag(1, hasBeenShot_ ? 1 : 0));
}

void Projectile::readAdditionalSaveData(const nbt::Tag &compound) {
  using namespace entity_nbt;
  leftOwner_ = integerField(compound, "LeftOwner").value_or(0) != 0;
  leftOwnerChecked_ = false;
  hasBeenShot_ = integerField(compound, "HasBeenShot").value_or(0) != 0;
  setOwnerUuid({});
  if (const nbt::Tag *ow = field(compound, "Owner")) {
    if (ow->isIntArray() && ow->asInts().size() == 4) {
      const auto &ints = ow->asInts();
      setOwnerUuid({ints[0], ints[1], ints[2], ints[3]});
    }
  }
}

void AbstractArrow::addAdditionalSaveData(nbt::Tag &compound) const {
  using namespace entity_nbt;
  Projectile::addAdditionalSaveData(compound);
  addTag(compound, "pickup", intTag(1, static_cast<int>(pickup)));
  addTag(compound, "shake", intTag(1, shakeTime));
  addTag(compound, "damage", realTag(6, baseDamage_));
  addTag(compound, "crit", intTag(1, crit_ ? 1 : 0));
  addTag(compound, "PierceLevel", intTag(1, pierceLevel_));
  addTag(compound, "inGround", intTag(1, inGround_ ? 1 : 0));
  addTag(compound, "life", intTag(2, life_));
  const auto *sound = extraNbt ? extraNbt->get("SoundEvent") : nullptr;
  addTag(compound, "SoundEvent",
         sound && sound->isString()
             ? *sound
             : strTag(typeName() == "minecraft:trident"
                          ? "minecraft:item.trident.hit_ground"
                          : "minecraft:entity.arrow.hit"));
  if (inBlockState_.has_value())
    addTag(compound, "inBlockState", encodeBlockStateTag(*inBlockState_));
  addTag(compound, "item", pickupItemStack_.empty()
                               ? encodeItemStackTag(defaultPickupItem())
                               : encodeItemStackTag(pickupItemStack_));
  if (firedFromWeapon_.has_value() && !firedFromWeapon_->empty())
    addTag(compound, "weapon", encodeItemStackTag(*firedFromWeapon_));
}

void AbstractArrow::readAdditionalSaveData(const nbt::Tag &compound) {
  using namespace entity_nbt;
  Projectile::readAdditionalSaveData(compound);
  // Keep custom hit sounds across saves even when no sound is played.
  if (const auto *sound = field(compound, "SoundEvent");
      sound && sound->isString()) {
    if (!extraNbt)
      extraNbt = std::make_unique<nbt::Tag>(nbt::Tag::makeCompound());
    extraNbt->put("SoundEvent", *sound);
  }
  if (auto pk = integerField(compound, "pickup"))
    pickup = static_cast<Pickup>(std::clamp<std::int64_t>(*pk, 0, 2));
  if (auto sh = integerField(compound, "shake"))
    shakeTime = static_cast<int>(*sh & 255);
  if (auto dmg = realField(compound, "damage"))
    setBaseDamage(*dmg);
  if (auto cr = integerField(compound, "crit"))
    setCritArrow(*cr != 0);
  if (auto pl = integerField(compound, "PierceLevel"))
    setPierceLevel(static_cast<std::uint8_t>(*pl));
  if (auto ig = integerField(compound, "inGround"))
    setInGround(*ig != 0);
  if (auto lf = integerField(compound, "life"))
    setLife(static_cast<int>(*lf));
  inBlockState_.reset();
  if (const nbt::Tag *ibs = field(compound, "inBlockState")) {
    BlockState decodedState;
    if (decodeBlockStateTag(*ibs, decodedState))
      inBlockState_ = decodedState;
  }
  if (const nbt::Tag *itemTag = field(compound, "item")) {
    if (auto decoded = decodeItemStackNbt(*itemTag);
        decoded && !decoded->empty()) {
      setPickupItemStack(std::move(*decoded));
    } else {
      setPickupItemStack(defaultPickupItem());
    }
  } else {
    setPickupItemStack(defaultPickupItem());
  }
  firedFromWeapon_.reset();
  if (const nbt::Tag *weaponTag = field(compound, "weapon")) {
    if (auto decoded = decodeItemStackNbt(*weaponTag);
        decoded && !decoded->empty()) {
      firedFromWeapon_ = std::move(*decoded);
    }
  }
}

void SpectralArrow::addAdditionalSaveData(nbt::Tag &compound) const {
  AbstractArrow::addAdditionalSaveData(compound);
  entity_nbt::addTag(compound, "Duration", entity_nbt::intTag(3, duration));
}

void SpectralArrow::readAdditionalSaveData(const nbt::Tag &compound) {
  AbstractArrow::readAdditionalSaveData(compound);
  if (auto dur = entity_nbt::integerField(compound, "Duration"))
    duration = static_cast<int>(*dur);
}

void ThrowableItemProjectile::addAdditionalSaveData(nbt::Tag &compound) const {
  using namespace entity_nbt;
  Projectile::addAdditionalSaveData(compound);
  if (!item.empty())
    addTag(compound, "Item", encodeItemStackTag(item));
}

void ThrowableItemProjectile::readAdditionalSaveData(const nbt::Tag &compound) {
  using namespace entity_nbt;
  Projectile::readAdditionalSaveData(compound);
  if (const nbt::Tag *it = field(compound, "Item")) {
    ItemStack stack;
    if (decodeItemStackTag(*it, stack)) {
      item = std::move(stack);
      syncDataFields();
    }
  }
}

void ThrownTrident::addAdditionalSaveData(nbt::Tag &compound) const {
  AbstractArrow::addAdditionalSaveData(compound);
  entity_nbt::addTag(compound, "DealtDamage",
                     entity_nbt::intTag(1, dealtDamage_ ? 1 : 0));
}

void ThrownTrident::readAdditionalSaveData(const nbt::Tag &compound) {
  AbstractArrow::readAdditionalSaveData(compound);
  if (auto dd = entity_nbt::integerField(compound, "DealtDamage"))
    dealtDamage_ = (*dd != 0);
  // Matches ThrownTrident.java:194-198: derive Loyalty & foil from
  // pickupItemStack_ (via weaponItem()), not firedFromWeapon_.
  refreshTridentEnchantState();
}

// ============================================================================
// LightningBolt (`minecraft:lightning_bolt`)
// ============================================================================

LightningBolt::LightningBolt() : Entity("minecraft:lightning_bolt") {
  life = 2;
  seed = random_.nextLong();
  flashes = 1 + random_.nextInt(3);
}

bool LightningBolt::hurtServer(World &, const DamageSource &, float) {
  return false;
}

void LightningBolt::powerLightningRod(World &world) {
  const Pos strikePos{static_cast<int>(std::floor(position.x)),
                      static_cast<int>(std::floor(position.y - 1.0e-6)),
                      static_cast<int>(std::floor(position.z))};
  if (!world.isLoaded(strikePos))
    return;
  const BlockState state = world.getBlock(strikePos);
  if (!world.hasTag(state, BlockTag::LightningRods))
    return;
  world.setBlock(strikePos, state.with(PropertyKind::Powered, std::uint8_t{1}),
                 3);
  const Direction facing = directionOf(state);
  const Direction front = opposite(facing);
  world.updateNeighborsAt(strikePos.relative(front), state.block());
  world.scheduleTick(strikePos, state.block(), 8);
  const int axisOrdinal =
      (facing == Direction::West || facing == Direction::East)   ? 0
      : (facing == Direction::Down || facing == Direction::Up)   ? 1
                                                                 : 2;
  world.levelEvent(LevelEvents::PARTICLES_ELECTRIC_SPARK, strikePos,
                   axisOrdinal);
}

void LightningBolt::clearCopperOnLightningStrike(World &world, Pos struckPos) {
  if (!world.isLoaded(struckPos))
    return;
  const BlockState struckState = world.getBlock(struckPos);
  const bool isWaxed = blockStateForCopperWaxOff(struckState).has_value();
  const bool isWeathering = isWeatheringCopper(struckState.block());
  if (!isWeathering && !isWaxed)
    return;

  if (isWeathering) {
    BlockState clean = world.getBlock(struckPos);
    while (auto prev = blockStateForCopperScrape(clean))
      clean = *prev;
    world.setBlock(struckPos, clean, 3);
  }

  const int strikesCount = 3 + world.random.nextInt(3);
  for (int strike = 0; strike < strikesCount; ++strike) {
    const int stepCount = 1 + world.random.nextInt(8);
    Pos workPos = struckPos;
    for (int step = 0; step < stepCount; ++step) {
      bool stepped = false;
      for (int attempt = 0; attempt < 10; ++attempt) {
        const Pos cand{workPos.x + world.random.nextInt(3) - 1,
                       workPos.y + world.random.nextInt(3) - 1,
                       workPos.z + world.random.nextInt(3) - 1};
        if (!world.isLoaded(cand))
          continue;
        const BlockState candState = world.getBlock(cand);
        if (isWeatheringCopper(candState.block())) {
          if (auto prev = blockStateForCopperScrape(candState))
            world.setBlock(cand, *prev, 3);
          world.levelEvent(LevelEvents::PARTICLES_ELECTRIC_SPARK, cand, -1);
          workPos = cand;
          stepped = true;
          break;
        }
      }
      if (!stepped)
        break;
    }
  }
}

void LightningBolt::spawnFire(World &world, int additionalSources) {
  if (visualOnly || !world.anyPlayerCloseEnoughForFireSpread(blockPosition()))
    return;
  auto tryPlaceFire = [&](Pos p) {
    if (!world.isLoaded(p) || !world.getBlock(p).isAir())
      return;
    const Pos below = p.relative(Direction::Down);
    const BlockState belowState = world.getBlock(below);
    const bool soulBase =
        world.hasBlockTag(belowState, "minecraft:soul_fire_base_blocks")
            .value_or(false);
    if (soulBase) {
      world.setBlock(p, Blocks::SOUL_FIRE.defaultState(), 3);
      ++blocksSetOnFire;
      return;
    }
    bool canSurvive = faceSturdy(world, below, belowState, Direction::Up);
    if (!canSurvive) {
      for (Direction d : {Direction::Down, Direction::Up, Direction::North,
                          Direction::South, Direction::West, Direction::East}) {
        if (world.getBlock(p.relative(d)).block().metadata().ignitedByLava) {
          canSurvive = true;
          break;
        }
      }
    }
    if (canSurvive) {
      world.setBlock(p, Blocks::FIRE.defaultState(), 3);
      ++blocksSetOnFire;
    }
  };

  const Pos basePos = blockPosition();
  tryPlaceFire(basePos);
  for (int i = 0; i < additionalSources; ++i) {
    const Pos nearby{
        basePos.x + world.random.nextInt(3) - 1,
        basePos.y + world.random.nextInt(3) - 1,
        basePos.z + world.random.nextInt(3) - 1,
    };
    tryPlaceFire(nearby);
  }
}

void LightningBolt::tick(World &world) {
  baseTick(world);
  if (life == 2) {
    world.playSound("minecraft:entity.lightning_bolt.thunder",
                    SoundSource::Weather, position, 10000.0f,
                    0.8f + world.random.nextFloat() * 0.2f);
    world.playSound("minecraft:entity.lightning_bolt.impact",
                    SoundSource::Weather, position, 2.0f,
                    0.5f + world.random.nextFloat() * 0.2f);
    if (world.difficulty >= Difficulty::Normal)
      spawnFire(world, 4);
    powerLightningRod(world);
    const Pos strikePos{static_cast<int>(std::floor(position.x)),
                        static_cast<int>(std::floor(position.y - 1.0e-6)),
                        static_cast<int>(std::floor(position.z))};
    clearCopperOnLightningStrike(world, strikePos);
    world.gameEvent(GameEventId::LightningStrike, position,
                    GameEventContext::of(this));
  }

  --life;
  if (life < 0) {
    if (flashes == 0) {
      discard();
      return;
    }
    if (life < -world.random.nextInt(10)) {
      --flashes;
      life = 1;
      seed = world.random.nextLong();
      if (world.difficulty >= Difficulty::Normal)
        spawnFire(world, 0);
    }
  }

  if (life >= 0 && !visualOnly) {
    const Aabb box{position.x - 3.0, position.y - 3.0, position.z - 3.0,
                   position.x + 3.0, position.y + 6.0 + 3.0, position.z + 3.0};
    const DamageSource src = DamageSource::fromKind(
        DamageKind::LightningBolt, this, this, position);
    for (Entity *entity : world.entitiesIn(box)) {
      if (!entity || entity == this || !entity->isAlive())
        continue;
      if (!entity->fireImmune())
        entity->igniteForSeconds(8.0f);
      entity->hurtServer(world, src, 5.0f);
    }
  }
}

// ============================================================================
// FishingHook (`minecraft:fishing_bobber`)
// ============================================================================

namespace {
Entity *findWorldEntityById(World &world, int entityId) {
  return world.entitySectionManager().findById(entityId).get();
}
} // namespace

FishingHook::FishingHook() : Projectile("minecraft:fishing_bobber") {
  entityData_.define(kDataHookedEntityId, EntityDataSerializer::Int, 0);
  entityData_.define(kDataBitingId, EntityDataSerializer::Boolean, false);
}

FishingHook::FishingHook(World &world, ServerPlayer &player, int luckValue,
                         int lureSpeedValue)
    : FishingHook() {
  luck = std::max(0, luckValue);
  lureSpeed = std::max(0, lureSpeedValue);
  setOwner(&player);

  const float xRot1 = player.pitch;
  const float yRot1 = player.yaw;
  constexpr double degToRad = std::numbers::pi / 180.0;
  const float yCos =
      std::cos(-yRot1 * static_cast<float>(degToRad) -
               static_cast<float>(std::numbers::pi));
  const float ySin =
      std::sin(-yRot1 * static_cast<float>(degToRad) -
               static_cast<float>(std::numbers::pi));
  const float xCos = -std::cos(-xRot1 * static_cast<float>(degToRad));
  const float xSin = std::sin(-xRot1 * static_cast<float>(degToRad));
  const double x1 = player.position.x - static_cast<double>(ySin) * 0.3;
  const double y1 = player.eyePosition().y;
  const double z1 = player.position.z - static_cast<double>(yCos) * 0.3;
  setPos(x1, y1, z1);
  yaw = yRot1;
  pitch = xRot1;
  setOldPosAndRot();

  const double safeXCos =
      std::abs(static_cast<double>(xCos)) < 1.0e-5 ? 1.0e-5 : xCos;
  Vec3 newMov{
      -static_cast<double>(ySin),
      std::clamp(-static_cast<double>(xSin) / safeXCos, -5.0, 5.0),
      -static_cast<double>(yCos),
  };
  const double dist = std::sqrt(newMov.lengthSqr());
  auto tri = [&]() {
    return 0.5 +
           (world.random.nextDouble() - world.random.nextDouble()) * 0.0103365;
  };
  if (dist > 1.0e-7) {
    newMov = {
        newMov.x * (0.6 / dist + tri()),
        newMov.y * (0.6 / dist + tri()),
        newMov.z * (0.6 / dist + tri()),
    };
  }
  setDeltaMovement(newMov);
  const double horiz = std::sqrt(newMov.x * newMov.x + newMov.z * newMov.z);
  yaw = static_cast<float>(std::atan2(newMov.x, newMov.z) * 180.0 /
                           std::numbers::pi);
  pitch = static_cast<float>(std::atan2(newMov.y, horiz) * 180.0 /
                             std::numbers::pi);
  oldYaw = yaw;
  oldPitch = pitch;
}

void FishingHook::syncDataFields() {
  entityData_.set(kDataHookedEntityId,
                  hookedInEntityId ? (*hookedInEntityId + 1) : 0);
  entityData_.set(kDataBitingId, biting);
}

bool FishingHook::canHitEntity(const Entity &target) const {
  return Projectile::canHitEntity(target) ||
         (!target.isRemoved() && target.isAlive() && target.isItemEntity());
}

void FishingHook::onHitEntity(World &world, const EntityHitResult &hit) {
  Projectile::onHitEntity(world, hit);
  if (hit.entity && !hit.entity->isRemoved()) {
    hookedInEntityId = hit.entity->id;
    syncDataFields();
  }
}

void FishingHook::onHitBlock(World &world, const BlockHitResult &hit) {
  Projectile::onHitBlock(world, hit);
  const Vec3 diff = hit.location - position;
  const double len = std::sqrt(deltaMovement.lengthSqr());
  if (len > 1.0e-7) {
    const double d = std::sqrt(diff.lengthSqr());
    setDeltaMovement(deltaMovement * (d / len));
  } else {
    setDeltaMovement(0.0, 0.0, 0.0);
  }
}

void FishingHook::clearOwnerHook(World &world) {
  if (auto *owner = dynamic_cast<ServerPlayer *>(getOwner(world))) {
    if (owner->fishingHookId == id)
      owner->fishingHookId.reset();
  }
}

bool FishingHook::shouldStopFishing(World &, ServerPlayer &owner) {
  if (!owner.isRemoved() && owner.isAlive() && !owner.isSpectator()) {
    const bool mainRod =
        owner.getItemBySlot(EquipmentSlot::MainHand).is(Items::FISHING_ROD);
    const bool offRod =
        owner.getItemBySlot(EquipmentSlot::OffHand).is(Items::FISHING_ROD);
    if ((mainRod || offRod) && distanceToSqr(owner) <= 1024.0)
      return false;
  }
  if (owner.fishingHookId == id)
    owner.fishingHookId.reset();
  discard();
  return true;
}

bool FishingHook::calculateOpenWater(const World &world, Pos blockPos) const {
  // 26.1 FishingHook.calculateOpenWater: check 5x4x5 layers y in [-1..2].
  enum class LayerType { AboveWater, InsideWater, Invalid };
  auto classifyBlock = [&](Pos p) -> LayerType {
    if (!world.isLoaded(p))
      return LayerType::Invalid;
    const BlockState s = world.getBlock(p);
    if (s.isAir() || s.is(Blocks::LILY_PAD))
      return LayerType::AboveWater;
    const FluidState fs = fluidStateOf(s);
    if (fluidHasTag(fs.getType(), FluidTag::Water) && fs.isSource() &&
        collisionShape(s).empty()) {
      return LayerType::InsideWater;
    }
    return LayerType::Invalid;
  };

  std::optional<LayerType> previousLayer;
  for (int y = -1; y <= 2; ++y) {
    std::optional<LayerType> layer;
    for (int dx = -2; dx <= 2; ++dx) {
      for (int dz = -2; dz <= 2; ++dz) {
        const LayerType t =
            classifyBlock({blockPos.x + dx, blockPos.y + y, blockPos.z + dz});
        if (!layer.has_value())
          layer = t;
        else if (*layer != t)
          layer = LayerType::Invalid;
        if (*layer == LayerType::Invalid)
          return false;
      }
    }
    if (!layer.has_value() || *layer == LayerType::Invalid)
      return false;
    if (*layer == LayerType::AboveWater &&
        (!previousLayer.has_value() || *previousLayer == LayerType::Invalid)) {
      return false;
    }
    if (*layer == LayerType::InsideWater && previousLayer.has_value() &&
        *previousLayer == LayerType::AboveWater) {
      return false;
    }
    previousLayer = *layer;
  }
  return true;
}

void FishingHook::catchingFish(World &world, Pos blockPos) {
  int fishingSpeed = 1;
  const Pos above = blockPos.relative(Direction::Up);
  if (world.random.nextFloat() < 0.25f && world.isRainingAt(above))
    ++fishingSpeed;
  if (world.random.nextFloat() < 0.5f && !world.canSeeSky(above))
    --fishingSpeed;

  if (nibble > 0) {
    --nibble;
    if (nibble <= 0) {
      timeUntilLured = 0;
      timeUntilHooked = 0;
      biting = false;
      entityData_.set(kDataBitingId, false);
    }
  } else if (timeUntilHooked > 0) {
    timeUntilHooked -= fishingSpeed;
    if (timeUntilHooked > 0) {
      const double tri =
          (world.random.nextDouble() - world.random.nextDouble()) * 9.188;
      fishAngle_ += static_cast<float>(tri);
      const float rad = fishAngle_ * static_cast<float>(std::numbers::pi / 180.0);
      const float sinA = std::sin(rad);
      const float cosA = std::cos(rad);
      const double fishX = position.x + static_cast<double>(sinA) *
                                            static_cast<double>(timeUntilHooked) *
                                            0.1;
      const double fishY = std::floor(position.y) + 1.0;
      const double fishZ = position.z + static_cast<double>(cosA) *
                                            static_cast<double>(timeUntilHooked) *
                                            0.1;
      const Pos splashPos{static_cast<int>(std::floor(fishX)),
                          static_cast<int>(std::floor(fishY - 1.0)),
                          static_cast<int>(std::floor(fishZ))};
      if (world.isLoaded(splashPos) &&
          world.getBlock(splashPos).is(Blocks::WATER)) {
        if (world.random.nextFloat() < 0.15f) {
          world.sendParticles("minecraft:bubble", {fishX, fishY - 0.1, fishZ},
                              1, {sinA, 0.1, cosA}, 0.0f);
        }
        const float xOffset = sinA * 0.04f;
        const float zOffset = cosA * 0.04f;
        world.sendParticles("minecraft:fishing", {fishX, fishY, fishZ}, 0,
                            {zOffset, 0.01, -xOffset}, 1.0f);
        world.sendParticles("minecraft:fishing", {fishX, fishY, fishZ}, 0,
                            {-zOffset, 0.01, xOffset}, 1.0f);
      }
    } else {
      world.playSound("minecraft:entity.fishing_bobber.splash",
                      SoundSource::Neutral, position, 0.25f,
                      1.0f + (world.random.nextFloat() -
                              world.random.nextFloat()) *
                                 0.4f);
      const double y = std::floor(position.y) + 0.5;
      const double w = static_cast<double>(dimensions().width);
      const int count = static_cast<int>(1.0 + w * 20.0);
      world.sendParticles("minecraft:bubble", {position.x, y, position.z},
                          count, {w, 0.0, w}, 0.2f);
      world.sendParticles("minecraft:fishing", {position.x, y, position.z},
                          count, {w, 0.0, w}, 0.2f);
      nibble = 20 + world.random.nextInt(21);
      biting = true;
      entityData_.set(kDataBitingId, true);
    }
  } else if (timeUntilLured > 0) {
    timeUntilLured -= fishingSpeed;
    float teaseChance = 0.15f;
    if (timeUntilLured < 20)
      teaseChance += static_cast<float>(20 - timeUntilLured) * 0.05f;
    else if (timeUntilLured < 40)
      teaseChance += static_cast<float>(40 - timeUntilLured) * 0.02f;
    else if (timeUntilLured < 60)
      teaseChance += static_cast<float>(60 - timeUntilLured) * 0.01f;

    if (world.random.nextFloat() < teaseChance) {
      const float angle = (world.random.nextFloat() * 360.0f) *
                          static_cast<float>(std::numbers::pi / 180.0);
      const float dist = 25.0f + world.random.nextFloat() * 35.0f;
      const double fishX = position.x + std::sin(angle) * dist * 0.1;
      const double fishY = std::floor(position.y) + 1.0;
      const double fishZ = position.z + std::cos(angle) * dist * 0.1;
      const Pos splashPos{static_cast<int>(std::floor(fishX)),
                          static_cast<int>(std::floor(fishY - 1.0)),
                          static_cast<int>(std::floor(fishZ))};
      if (world.isLoaded(splashPos) &&
          world.getBlock(splashPos).is(Blocks::WATER)) {
        world.sendParticles("minecraft:splash", {fishX, fishY, fishZ},
                            2 + world.random.nextInt(2), {0.1, 0.0, 0.1}, 0.0f);
      }
    }

    if (timeUntilLured <= 0) {
      fishAngle_ = world.random.nextFloat() * 360.0f;
      timeUntilHooked = 20 + world.random.nextInt(61);
    }
  } else {
    timeUntilLured = 100 + world.random.nextInt(501) - lureSpeed;
  }
}

void FishingHook::tick(World &world) {
  Projectile::tick(world);
  auto *owner = dynamic_cast<ServerPlayer *>(getOwner(world));
  if (!owner) {
    discard();
    return;
  }
  if (shouldStopFishing(world, *owner))
    return;

  if (onGround) {
    ++life;
    if (life >= 1200) {
      clearOwnerHook(world);
      discard();
      return;
    }
  } else {
    life = 0;
  }

  float liquidH = 0.0f;
  const Pos bpos = blockPosition();
  const BlockState bstate = world.getBlock(bpos);
  const FluidState fstate = fluidStateOf(bstate);
  if (fluidHasTag(fstate.getType(), FluidTag::Water)) {
    liquidH = tuff::fluidHeight(world, bpos, fstate);
  }
  const bool inWater = liquidH > 0.0f;

  if (currentState == State::Flying) {
    if (hookedInEntityId.has_value()) {
      setDeltaMovement(0.0, 0.0, 0.0);
      currentState = State::HookedInEntity;
      return;
    }
    if (inWater) {
      setDeltaMovement(deltaMovement.x * 0.3, deltaMovement.y * 0.2,
                       deltaMovement.z * 0.3);
      currentState = State::Bobbing;
      return;
    }

    const Vec3 cur = position;
    const Vec3 rawNext = cur + deltaMovement;
    Vec3 next = rawNext;
    const BlockHitResult blockHit =
        world.clipBlockIncludingBorder(cur, rawNext, false, this);
    const bool borderHit =
        isWorldBorderClipHit(world, cur, rawNext, blockHit);
    if (blockHit.hit)
      next = blockHit.location;
    const Aabb searchBox = boundingBox().expandTowards(next - cur).inflate(1.0);
    const auto entityHit =
        world.clipEntity(this, cur, next, searchBox,
                         [&](const Entity &e) { return canHitEntity(e); });
    if (entityHit.has_value()) {
      hitTargetOrDeflectSelf(world, *entityHit);
    } else if (blockHit.hit) {
      hitTargetOrDeflectSelf(world, blockHit, borderHit);
    }
#ifdef TUFF_PLUGIN_LOADER
    if (isRemoved()) {
      clearOwnerHook(world);
      return;
    }
#endif
  } else if (currentState == State::HookedInEntity) {
    if (hookedInEntityId.has_value()) {
      Entity *target = findWorldEntityById(world, *hookedInEntityId);
      if (target && !target->isRemoved() && target->isAlive()) {
        setPos(target->position.x,
               target->position.y +
                   static_cast<double>(target->dimensions().height) * 0.8,
               target->position.z);
      } else {
        hookedInEntityId.reset();
        syncDataFields();
        currentState = State::Flying;
      }
    }
    return;
  } else if (currentState == State::Bobbing) {
    const Vec3 mov = deltaMovement;
    double force = position.y + mov.y - static_cast<double>(bpos.y) -
                   static_cast<double>(liquidH);
    if (std::abs(force) < 0.01) {
      const double sign = force > 0.0 ? 1.0 : (force < 0.0 ? -1.0 : 0.0);
      force += sign * 0.1;
    }
    setDeltaMovement(
        mov.x * 0.9,
        mov.y - force * static_cast<double>(world.random.nextFloat()) * 0.2,
        mov.z * 0.9);
    if (nibble <= 0 && timeUntilHooked <= 0) {
      openWater_ = true;
    } else {
      openWater_ = openWater_ && outOfWaterTime_ < 10 &&
                   calculateOpenWater(world, bpos);
    }

    if (inWater) {
      outOfWaterTime_ = std::max(0, outOfWaterTime_ - 1);
      if (biting) {
        deltaMovement.y += -0.1 * static_cast<double>(world.random.nextFloat()) *
                           static_cast<double>(world.random.nextFloat());
      }
      catchingFish(world, bpos);
    } else {
      outOfWaterTime_ = std::min(10, outOfWaterTime_ + 1);
    }
  }

  if (!inWater && !onGround && !hookedInEntityId.has_value()) {
    deltaMovement.y -= 0.03;
  }

  move(world, MoverType::Self, deltaMovement);
  applyEffectsFromBlocks(world);
  updateRotation();
  if (currentState == State::Flying && (onGround || horizontalCollision)) {
    setDeltaMovement(0.0, 0.0, 0.0);
  }
  deltaMovement = deltaMovement * 0.92;
  reapplyPosition();
}

int FishingHook::retrieve(World &world, ItemStack &rodStack) {
  auto *owner = dynamic_cast<ServerPlayer *>(getOwner(world));
  if (!owner || shouldStopFishing(world, *owner))
    return 0;

  int dmg = 0;
  if (hookedInEntityId.has_value()) {
    if (Entity *target = findWorldEntityById(world, *hookedInEntityId)) {
      const Vec3 delta = (owner->position - position) * 0.1;
      target->addDeltaMovement(delta);
      if (owner->onFishingRodHooked)
        owner->onFishingRodHooked(rodStack, *target, {});
      world.broadcastEntityEvent(*this, EntityEvent::FishingRodReelIn);
      dmg = target->isItemEntity() ? 3 : 5;
    }
  } else if (nibble > 0) {
    std::vector<ItemStack> items;
    if (const LootTable *table =
            world.lootTables().find("minecraft:gameplay/fishing")) {
      LootParams params;
      params.world = &world;
      params.origin = position;
      params.thisEntity = this;
      params.tool = &rodStack;
      params.luck = static_cast<float>(luck) +
                    static_cast<float>(
                        owner->attributes().getValue(AttributeId::Luck));
      items = table->getRandomItems(params);
    }
    // FishingHook.retrieve triggers once with the whole roll, even if empty.
    if (owner->onFishingRodHooked)
      owner->onFishingRodHooked(rodStack, *this, items);
    for (const ItemStack &caught : items) {
      if (caught.empty())
        continue;
      auto itemEnt = std::make_shared<ItemEntity>(world, position, caught);
      const double xa = owner->position.x - position.x;
      const double ya = owner->position.y - position.y;
      const double za = owner->position.z - position.z;
      const double dist = std::sqrt(xa * xa + ya * ya + za * za);
      itemEnt->setDeltaMovement(xa * 0.1,
                                ya * 0.1 + std::sqrt(dist) * 0.08,
                                za * 0.1);
      world.addEntity(std::move(itemEnt));
      const int xp = 1 + world.random.nextInt(6);
      world.addEntity(std::make_shared<ExperienceOrb>(
          world,
          Vec3{owner->position.x, owner->position.y + 0.5,
               owner->position.z + 0.5},
          xp));
      // FISH_CAUGHT increments once per matching stack, not per unit.
      if (owner->onFishCaught && world.hasTag(*caught.item(), ItemTag::Fishes))
        owner->onFishCaught();
    }
    dmg = 1;
  }

  if (onGround)
    dmg = 2;

  clearOwnerHook(world);
  discard();
  return dmg;
}

// ============================================================================
// FireworkRocketEntity (`minecraft:firework_rocket`)
// ============================================================================

FireworkRocketEntity::FireworkRocketEntity()
    : Projectile("minecraft:firework_rocket"),
      item(itemStack(Items::FIREWORK_ROCKET, 1)) {
  entityData_.define(kDataFireworksItemId, EntityDataSerializer::ItemStack,
                     item);
  entityData_.define(kDataAttachedToTargetId,
                     EntityDataSerializer::OptionalUnsignedInt,
                     std::optional<std::uint32_t>{});
  entityData_.define(kDataShotAtAngleId, EntityDataSerializer::Boolean, false);
}

void FireworkRocketEntity::initFromStack(World &world, const ItemStack &stack) {
  item = stack.empty() ? itemStack(Items::FIREWORK_ROCKET, 1) : stack;
  item.count = 1;
  int flightCount = 1;
  if (!itemIsComponentRemoved(item, "minecraft:fireworks")) {
    if (const auto *fw = item.components ? item.components->get<ComponentId::Fireworks>() : nullptr)
      flightCount += fw->flightDuration;
    else if (item.is(Items::FIREWORK_ROCKET))
      flightCount += FireworksData{}.flightDuration;
  }
  auto tri = [&]() {
    return (world.random.nextDouble() - world.random.nextDouble()) * 0.002297;
  };
  setDeltaMovement(tri(), 0.05, tri());
  lifetime = 10 * flightCount + world.random.nextInt(6);
  lifetime += world.random.nextInt(7);
  syncDataFields();
}

FireworkRocketEntity::FireworkRocketEntity(World &world, Vec3 pos,
                                           ItemStack stack)
    : FireworkRocketEntity() {
  life = 0;
  setPos(pos);
  oldPosition = pos;
  initFromStack(world, stack);
}

FireworkRocketEntity::FireworkRocketEntity(World &world, Vec3 pos,
                                           ItemStack stack, const Entity *owner,
                                           bool shotAtAngleValue)
    : FireworkRocketEntity(world, pos, std::move(stack)) {
  setOwner(owner);
  shotAtAngle = shotAtAngleValue;
  syncDataFields();
}

FireworkRocketEntity::FireworkRocketEntity(World &world, ItemStack stack,
                                           LivingEntity &attached)
    : FireworkRocketEntity(world, attached.position, std::move(stack),
                           &attached, false) {
  attachedToEntityId = attached.id;
  syncDataFields();
}

void FireworkRocketEntity::syncDataFields() {
  entityData_.set(kDataFireworksItemId, item);
  if (attachedToEntityId.has_value() && *attachedToEntityId >= 0) {
    entityData_.set(
        kDataAttachedToTargetId,
        std::optional<std::uint32_t>{static_cast<std::uint32_t>(*attachedToEntityId)});
  } else {
    entityData_.set(kDataAttachedToTargetId, std::optional<std::uint32_t>{});
  }
  entityData_.set(kDataShotAtAngleId, shotAtAngle);
}

void FireworkRocketEntity::onHitEntity(World &world, const EntityHitResult &hit) {
  Projectile::onHitEntity(world, hit);
  explode(world);
}

void FireworkRocketEntity::onHitBlock(World &world, const BlockHitResult &hit) {
  struct Noop final : InsideBlockEffectApplier {
    void apply(InsideBlockEffectType) override {}
    void runBefore(InsideBlockEffectType, Callback) override {}
    void runAfter(InsideBlockEffectType, Callback) override {}
  } noop;
  const BlockState state = world.getBlock(hit.pos);
  state.block().entityInside(world, hit.pos, state, *this, noop, true);
  if (const auto *fw = item.components ? item.components->get<ComponentId::Fireworks>() : nullptr;
      fw && !fw->explosions.empty()) {
    explode(world);
  }
  Projectile::onHitBlock(world, hit);
}

void FireworkRocketEntity::dealExplosionDamage(World &world) {
  const auto *fw = item.components ? item.components->get<ComponentId::Fireworks>() : nullptr;
  if (!fw || fw->explosions.empty()) {
    return;
  }
  const float damageAmount =
      5.0f + static_cast<float>(fw->explosions.size()) * 2.0f;
  DamageSource src = DamageSource::fromKind(DamageKind::Explosion,
                                            getOwner(world), this, position);
  // Matches DamageTypeTagsProvider.java:81,95-99: DamageTypes.FIREWORKS is
  // IS_EXPLOSION but NOT in NO_KNOCKBACK, so FireworkRocketEntity's radial
  // calculateHorizontalHurtKnockbackDirection applies knockback.
  src.noKnockback = false;
  src.canBreakArmorStand = true;

  if (attachedToEntityId.has_value()) {
    if (Entity *e = findWorldEntityById(world, *attachedToEntityId);
        e && e->isLiving() && e->isAlive()) {
      e->hurtServer(world, src, damageAmount);
    }
  }

  const Aabb aoe = boundingBox().inflate(5.0);
  for (Entity *target : world.entitiesIn(aoe)) {
    if (!target || !target->isLiving() || !target->isAlive())
      continue;
    if (attachedToEntityId.has_value() && target->id == *attachedToEntityId)
      continue;
    const double distSq = distanceToSqr(*target);
    if (distSq > 25.0)
      continue;
    bool canSee = false;
    for (int testStep = 0; testStep < 2; ++testStep) {
      const Vec3 to{
          target->position.x,
          target->position.y +
              0.5 * static_cast<double>(testStep) *
                  static_cast<double>(target->dimensions().height),
          target->position.z,
      };
      if (!world.clipBlock(position, to, false).hit) {
        canSee = true;
        break;
      }
    }
    if (canSee) {
      const double dist = std::sqrt(distSq);
      const float scaledDamage =
          damageAmount *
          static_cast<float>(std::sqrt(std::max(0.0, (5.0 - dist) / 5.0)));
      target->hurtServer(world, src, scaledDamage);
    }
  }
}

void FireworkRocketEntity::explode(World &world) {
  world.broadcastEntityEvent(*this, EntityEvent::FireworksExplode);
  world.playSound("minecraft:entity.firework_rocket.blast", SoundSource::Ambient,
                  position, 3.0f, 1.0f);
  world.gameEvent(GameEventId::Explode, position,
                  GameEventContext::of(getOwner(world)));
  dealExplosionDamage(world);
  discard();
}

std::optional<std::pair<double, double>>
FireworkRocketEntity::calculateHorizontalHurtKnockbackDirection(
    const LivingEntity &victim, const DamageSource &) const {
  // Matches FireworkRocketEntity.java:318-322: radial horizontal push away from
  // the firework position.
  return std::pair<double, double>{victim.position.x - position.x,
                                   victim.position.z - position.z};
}

void FireworkRocketEntity::tick(World &world) {
  Projectile::tick(world);
  std::optional<EntityHitResult> entityHit;
  BlockHitResult blockHit;
  bool borderHit = false;

  if (attachedToEntityId.has_value()) {
    Entity *raw = findWorldEntityById(world, *attachedToEntityId);
    auto *target = dynamic_cast<LivingEntity *>(raw);
    if (target) {
      Vec3 handAngle{};
      if (target->isFallFlying()) {
        // Entity.calculateViewVector (26.1): float angles and products, Mth table.
        const auto view = [](float pitchDegrees, float yawDegrees) {
          using namespace worldgen::worldgen_math;
          constexpr float radians = static_cast<float>(std::numbers::pi / 180.0);
          const float x = pitchDegrees * radians;
          const float y = -yawDegrees * radians;
          const float cosX = minecraftCos(x);
          return Vec3{minecraftSin(y) * cosX, -minecraftSin(x),
                      minecraftCos(y) * cosX};
        };
        const Vec3 look = view(target->pitch, target->yaw);
        const Vec3 mov = target->deltaMovement;
        target->setDeltaMovement(
            mov + Vec3{look.x * 0.1 + (look.x * 1.5 - mov.x) * 0.5,
                       look.y * 0.1 + (look.y * 1.5 - mov.y) * 0.5,
                       look.z * 0.1 + (look.z * 1.5 - mov.z) * 0.5});
        ++target->motionRevision;
        // The held stacks can change between use and any subsequent tick.
        if (auto *player = dynamic_cast<ServerPlayer *>(target)) {
          const bool offOnly =
              player->getItemBySlot(EquipmentSlot::OffHand).is(Items::FIREWORK_ROCKET) &&
              !player->getItemBySlot(EquipmentSlot::MainHand).is(Items::FIREWORK_ROCKET);
          const bool rightMain =
              player->entityData().get<int>(ServerPlayer::kDataPlayerMainHandId) == 1;
          const float offset = rightMain != offOnly ? 80.0f : -80.0f;
          handAngle = view(0.0f, player->yaw + offset) * 0.5;
        }
      }
      setPos(target->position + handAngle);
      setDeltaMovement(target->deltaMovement);
    }
    const Vec3 cur = position;
    const Vec3 next = cur + deltaMovement;
    blockHit = world.clipBlockIncludingBorder(cur, next, false, this);
    borderHit = isWorldBorderClipHit(world, cur, next, blockHit);
    const Vec3 clipEnd = blockHit.hit ? blockHit.location : next;
    const Aabb searchBox =
        boundingBox().expandTowards(clipEnd - cur).inflate(1.0);
    entityHit = world.clipEntity(
        this, cur, clipEnd, searchBox,
        [&](const Entity &e) { return canHitEntity(e); });
  } else {
    if (!shotAtAngle) {
      const double horizAccel = horizontalCollision ? 1.0 : 1.15;
      deltaMovement = {deltaMovement.x * horizAccel, deltaMovement.y + 0.04,
                       deltaMovement.z * horizAccel};
    }
    const Vec3 movement = deltaMovement;
    const Vec3 cur = position;
    const Vec3 next = cur + movement;
    blockHit = world.clipBlockIncludingBorder(cur, next, false, this);
    borderHit = isWorldBorderClipHit(world, cur, next, blockHit);
    const Vec3 clipEnd = blockHit.hit ? blockHit.location : next;
    const Aabb searchBox =
        boundingBox().expandTowards(clipEnd - cur).inflate(1.0);
    entityHit = world.clipEntity(
        this, cur, clipEnd, searchBox,
        [&](const Entity &e) { return canHitEntity(e); });
    move(world, MoverType::Self, movement);
    applyEffectsFromBlocks(world);
    setDeltaMovement(movement);
  }

  if (!noPhysics && isAlive()) {
    if (entityHit.has_value()) {
      hitTargetOrDeflectSelf(world, *entityHit);
    } else if (blockHit.hit) {
      hitTargetOrDeflectSelf(world, blockHit, borderHit);
    }
  }
  // 26.1 still advances life and checks expiry on the impact tick.
  updateRotation();
  if (life == 0 && !launchSoundPlayed_ && !isSilent()) {
    launchSoundPlayed_ = true;
    world.playSound("minecraft:entity.firework_rocket.launch",
                    SoundSource::Ambient, position, 3.0f, 1.0f);
  }
  ++life;
  world.sendParticles("minecraft:firework", position, 1, {0.0, 0.0, 0.0},
                      0.05f);
  if (life > lifetime) {
    explode(world);
  }
}

void FireworkRocketEntity::addAdditionalSaveData(nbt::Tag &compound) const {
  using namespace entity_nbt;
  Projectile::addAdditionalSaveData(compound);
  addTag(compound, "Life", intTag(3, life));
  addTag(compound, "LifeTime", intTag(3, lifetime));
  if (!item.empty())
    addTag(compound, "FireworksItem", encodeItemStackTag(item));
  addTag(compound, "ShotAtAngle", intTag(1, shotAtAngle ? 1 : 0));
}

void FireworkRocketEntity::readAdditionalSaveData(const nbt::Tag &compound) {
  using namespace entity_nbt;
  Projectile::readAdditionalSaveData(compound);
  if (auto l = integerField(compound, "Life"))
    life = static_cast<int>(*l);
  if (auto lt = integerField(compound, "LifeTime"))
    lifetime = static_cast<int>(*lt);
  if (const nbt::Tag *it = field(compound, "FireworksItem")) {
    ItemStack stack;
    if (decodeItemStackTag(*it, stack))
      item = std::move(stack);
  }
  if (auto sa = integerField(compound, "ShotAtAngle"))
    shotAtAngle = (*sa != 0);
}

// ===========================================================================
// EyeOfEnderEntity (`minecraft:eye_of_ender`)
// ===========================================================================

namespace {

Vec3 updateEyeDeltaMovement(const Vec3 &oldMovement, const Vec3 &pos,
                            const Vec3 &target) {
  const double dx = target.x - pos.x;
  const double dz = target.z - pos.z;
  const double horizLen = std::sqrt(dx * dx + dz * dz);
  const double oldHoriz =
      std::sqrt(oldMovement.x * oldMovement.x + oldMovement.z * oldMovement.z);
  double wantedSpeed = oldHoriz + 0.0025 * (horizLen - oldHoriz);
  double movY = oldMovement.y;
  if (horizLen < 1.0) {
    wantedSpeed *= 0.8;
    movY *= 0.8;
  }
  const double wantedY = (pos.y - oldMovement.y < target.y) ? 1.0 : -1.0;
  const double scale = horizLen > 1.0e-7 ? (wantedSpeed / horizLen) : 0.0;
  return Vec3{dx * scale, movY + (wantedY - movY) * 0.015, dz * scale};
}

bool boxHasNonAirBlock(const World &world, const Aabb &box) {
  const int minX = static_cast<int>(std::floor(box.minX));
  const int minY = static_cast<int>(std::floor(box.minY));
  const int minZ = static_cast<int>(std::floor(box.minZ));
  const int maxX = static_cast<int>(std::floor(box.maxX));
  const int maxY = static_cast<int>(std::floor(box.maxY));
  const int maxZ = static_cast<int>(std::floor(box.maxZ));
  for (int x = minX; x <= maxX; ++x) {
    for (int y = minY; y <= maxY; ++y) {
      for (int z = minZ; z <= maxZ; ++z) {
        if (!world.getBlock(Pos{x, y, z}).isAir())
          return true;
      }
    }
  }
  return false;
}

} // namespace

EyeOfEnderEntity::EyeOfEnderEntity() : Entity("minecraft:eye_of_ender") {
  entityData_.define(kDataItemStackId, EntityDataSerializer::ItemStack,
                     itemStack("minecraft:ender_eye", 1));
}

EyeOfEnderEntity::EyeOfEnderEntity(World &world, double x, double y, double z)
    : EyeOfEnderEntity() {
  (void)world;
  setPos(x, y, z);
  oldPosition = position;
}

ItemStack EyeOfEnderEntity::item() const {
  return entityData_.get<ItemStack>(kDataItemStackId);
}

void EyeOfEnderEntity::setItem(const ItemStack &stack) {
  if (stack.empty()) {
    entityData_.set(kDataItemStackId, itemStack("minecraft:ender_eye", 1));
    return;
  }
  ItemStack copy = stack;
  copy.count = 1;
  entityData_.set(kDataItemStackId, std::move(copy));
}

void EyeOfEnderEntity::signalTo(World &world, Vec3 target) {
  const Vec3 delta = target - position;
  const double horiz = std::sqrt(delta.x * delta.x + delta.z * delta.z);
  if (horiz > 12.0) {
    target_ = Vec3{position.x + delta.x / horiz * 12.0, position.y + 8.0,
                   position.z + delta.z / horiz * 12.0};
  } else {
    target_ = target;
  }
  life_ = 0;
  surviveAfterDeath_ = world.random.nextInt(5) > 0;
}

void EyeOfEnderEntity::tick(World &world) {
  baseTick(world);
  const Vec3 newPos = position + deltaMovement;
  if (target_.has_value()) {
    setDeltaMovement(updateEyeDeltaMovement(deltaMovement, newPos, *target_));
  }
  setPos(newPos);

  ++life_;
  if (life_ > kMaxLifeTicks) {
    world.playSound("minecraft:entity.ender_eye.death", SoundSource::Neutral,
                    position, 1.0f, 1.0f);
    discard();
    if (surviveAfterDeath_) {
      world.addEntity(std::make_shared<ItemEntity>(world, position, item()));
    } else {
      world.levelEvent(2003, blockPosition(), 0);
    }
  }
}

void EyeOfEnderEntity::syncDataFields() {}

void EyeOfEnderEntity::addAdditionalSaveData(nbt::Tag &compound) const {
  entity_nbt::addTag(compound, "Item", entity_nbt::encodeItemStackTag(item()));
}

void EyeOfEnderEntity::readAdditionalSaveData(const nbt::Tag &compound) {
  ItemStack stack;
  if (const nbt::Tag *it = entity_nbt::field(compound, "Item");
      it && entity_nbt::decodeItemStackTag(*it, stack)) {
    setItem(stack);
  } else {
    setItem(itemStack("minecraft:ender_eye", 1));
  }
}

// ===========================================================================
// LlamaSpitEntity (`minecraft:llama_spit`)
// ===========================================================================

LlamaSpitEntity::LlamaSpitEntity() : Projectile("minecraft:llama_spit") {}

LlamaSpitEntity::LlamaSpitEntity(World &world, const LivingEntity &owner)
    : LlamaSpitEntity() {
  (void)world;
  setOwner(&owner);
  constexpr double degToRad = std::numbers::pi / 180.0;
  const double bodyRad = static_cast<double>(owner.yBodyRot) * degToRad;
  const double offset = (static_cast<double>(owner.dimensions().width) + 1.0) * 0.5;
  setPos(owner.position.x - offset * std::sin(bodyRad),
         owner.eyePosition().y - 0.1,
         owner.position.z + offset * std::cos(bodyRad));
  oldPosition = position;
}

void LlamaSpitEntity::tick(World &world) {
  Projectile::tick(world);
  const Vec3 movement = deltaMovement;
  const Vec3 currentPos = position;
  const Vec3 rawNextPos = currentPos + movement;
  Vec3 nextPos = rawNextPos;

  const BlockHitResult blockHit =
      world.clipBlockIncludingBorder(currentPos, rawNextPos, false, this);
  const bool borderHit =
      isWorldBorderClipHit(world, currentPos, rawNextPos, blockHit);
  if (blockHit.hit)
    nextPos = blockHit.location;
  const Aabb searchBox =
      boundingBox().expandTowards(nextPos - currentPos).inflate(1.0);
  const auto entityHit =
      world.clipEntity(this, currentPos, nextPos, searchBox,
                       [&](const Entity &e) { return canHitEntity(e); });

  if (entityHit.has_value()) {
    hitTargetOrDeflectSelf(world, *entityHit);
  } else if (blockHit.hit) {
    hitTargetOrDeflectSelf(world, blockHit, borderHit);
  }

  if (isRemoved())
    return;

  updateRotation();
  if (boxHasNonAirBlock(world, boundingBox()) || isInWater()) {
    discard();
    return;
  }

  deltaMovement = movement * 0.99;
  if (!isNoGravity())
    deltaMovement.y -= 0.06;
  setPos(currentPos + movement);
}

void LlamaSpitEntity::onHitEntity(World &world, const EntityHitResult &hit) {
  Projectile::onHitEntity(world, hit);
  if (auto *livingOwner = dynamic_cast<LivingEntity *>(getOwner(world));
      livingOwner != nullptr && hit.entity != nullptr) {
    DamageSource src =
        DamageSource::fromKind(DamageKind::Projectile, livingOwner, this);
    src.handlesPostAttackEffects = true;
    if (hit.entity->hurtServer(world, src, 1.0f)) {
      if (auto *living = dynamic_cast<LivingEntity *>(hit.entity))
        EnchantmentHelper::doPostAttackEffects(world, *living, src);
    }
  }
}

void LlamaSpitEntity::onHitBlock(World &world, const BlockHitResult &hit) {
  Projectile::onHitBlock(world, hit);
  discard();
}

} // namespace tuff
