#include "tuff/world/entity/projectile/shulker_bullet.hpp"
#include "tuff/core/shapes.hpp"
#include "world/entity/entity_nbt_helpers.hpp"

#include <algorithm>
#include <cmath>
#include <vector>

namespace tuff {
namespace {

constexpr int stepX(Direction dir) noexcept {
  switch (dir) {
  case Direction::West:
    return -1;
  case Direction::East:
    return 1;
  default:
    return 0;
  }
}

constexpr int stepY(Direction dir) noexcept {
  switch (dir) {
  case Direction::Down:
    return -1;
  case Direction::Up:
    return 1;
  default:
    return 0;
  }
}

constexpr int stepZ(Direction dir) noexcept {
  switch (dir) {
  case Direction::North:
    return -1;
  case Direction::South:
    return 1;
  default:
    return 0;
  }
}

Direction randomDirection(Random &random) {
  return static_cast<Direction>(random.nextInt(6));
}

bool isEmptyBlock(const World &world, Pos pos) {
  return world.getBlock(pos).isAir();
}

bool closerToCenterThan(Pos blockPos, const Vec3 &pos, double distance) {
  const double dx = static_cast<double>(blockPos.x) + 0.5 - pos.x;
  const double dy = static_cast<double>(blockPos.y) + 0.5 - pos.y;
  const double dz = static_cast<double>(blockPos.z) + 0.5 - pos.z;
  return dx * dx + dy * dy + dz * dz < distance * distance;
}

bool loadedAndEntityCanStandOn(World &world, Pos pos) {
  if (!world.isLoaded(pos))
    return false;
  return faceSturdy(world, pos, world.getBlock(pos), Direction::Up,
                    SupportType::Full);
}

bool isZeroUuid(const std::array<std::int32_t, 4> &uuid) noexcept {
  return uuid[0] == 0 && uuid[1] == 0 && uuid[2] == 0 && uuid[3] == 0;
}

} // namespace

ShulkerBullet::ShulkerBullet() : Projectile("minecraft:shulker_bullet") {
  noPhysics = true;
}

ShulkerBullet::ShulkerBullet(World &world, LivingEntity &owner, Entity &target,
                             Axis startAxis)
    : ShulkerBullet() {
  setOwner(&owner);
  const Vec3 center = owner.boundingBox().getCenter();
  setPos(center);
  setOldPosAndRot();
  finalTarget_ = target.weak_from_this();
  if (!isZeroUuid(target.uuid)) {
    targetUuid_ = target.uuid;
  }
  currentMoveDirection_ = Direction::Up;
  selectNextMoveDirection(world, startAxis);
}

Entity *ShulkerBullet::resolveFinalTarget(World &world) {
  if (auto locked = finalTarget_.lock()) {
    if (!locked->isRemoved()) {
      return locked.get();
    }
    finalTarget_.reset();
    targetUuid_.reset();
    return nullptr;
  }
  if (!targetUuid_.has_value()) {
    return nullptr;
  }
  for (const auto &entity : world.entities) {
    if (!entity || entity->isRemoved())
      continue;
    if (entity->uuid == *targetUuid_) {
      finalTarget_ = entity;
      return entity.get();
    }
  }
  return nullptr;
}

void ShulkerBullet::selectNextMoveDirection(World &world,
                                            std::optional<Axis> avoidAxis) {
  Entity *target = resolveFinalTarget(world);
  double yOffset = 0.5;
  Pos targetPos;
  if (target == nullptr) {
    targetPos = blockPosition().relative(Direction::Down);
  } else {
    yOffset = static_cast<double>(target->dimensions().height) * 0.5;
    targetPos = Pos{static_cast<int>(std::floor(target->position.x)),
                    static_cast<int>(std::floor(target->position.y + yOffset)),
                    static_cast<int>(std::floor(target->position.z))};
  }

  double targetX = static_cast<double>(targetPos.x) + 0.5;
  double targetY = static_cast<double>(targetPos.y) + yOffset;
  double targetZ = static_cast<double>(targetPos.z) + 0.5;
  std::optional<Direction> selection;

  if (!closerToCenterThan(targetPos, position, 2.0)) {
    const Pos current = blockPosition();
    std::vector<Direction> options;
    options.reserve(3);

    if (!avoidAxis.has_value() || *avoidAxis != Axis::X) {
      if (current.x < targetPos.x &&
          isEmptyBlock(world, current.relative(Direction::East))) {
        options.push_back(Direction::East);
      } else if (current.x > targetPos.x &&
                 isEmptyBlock(world, current.relative(Direction::West))) {
        options.push_back(Direction::West);
      }
    }

    if (!avoidAxis.has_value() || *avoidAxis != Axis::Y) {
      if (current.y < targetPos.y &&
          isEmptyBlock(world, current.relative(Direction::Up))) {
        options.push_back(Direction::Up);
      } else if (current.y > targetPos.y &&
                 isEmptyBlock(world, current.relative(Direction::Down))) {
        options.push_back(Direction::Down);
      }
    }

    if (!avoidAxis.has_value() || *avoidAxis != Axis::Z) {
      if (current.z < targetPos.z &&
          isEmptyBlock(world, current.relative(Direction::South))) {
        options.push_back(Direction::South);
      } else if (current.z > targetPos.z &&
                 isEmptyBlock(world, current.relative(Direction::North))) {
        options.push_back(Direction::North);
      }
    }

    Direction chosen = randomDirection(world.random);
    if (options.empty()) {
      for (int attempts = 5;
           !isEmptyBlock(world, current.relative(chosen)) && attempts > 0;
           --attempts) {
        chosen = randomDirection(world.random);
      }
    } else {
      chosen = options[static_cast<std::size_t>(
          world.random.nextInt(static_cast<int>(options.size())))];
    }
    selection = chosen;
    targetX = position.x + static_cast<double>(stepX(chosen));
    targetY = position.y + static_cast<double>(stepY(chosen));
    targetZ = position.z + static_cast<double>(stepZ(chosen));
  }

  currentMoveDirection_ = selection;
  const double xa = targetX - position.x;
  const double ya = targetY - position.y;
  const double za = targetZ - position.z;
  const double distance = std::sqrt(xa * xa + ya * ya + za * za);
  if (distance == 0.0) {
    targetDeltaX_ = 0.0;
    targetDeltaY_ = 0.0;
    targetDeltaZ_ = 0.0;
  } else {
    targetDeltaX_ = xa / distance * kSpeed;
    targetDeltaY_ = ya / distance * kSpeed;
    targetDeltaZ_ = za / distance * kSpeed;
  }

  flightSteps_ = 10 + world.random.nextInt(5) * 10;
}

void ShulkerBullet::checkDespawn(World &world) {
  if (world.difficulty == Difficulty::Peaceful) {
    discard();
  }
}

void ShulkerBullet::tick(World &world) {
  if (world.difficulty == Difficulty::Peaceful) {
    discard();
    return;
  }

  Projectile::tick(world);
  Entity *finalTarget = resolveFinalTarget(world);
  if (finalTarget == nullptr) {
    finalTarget_.reset();
    targetUuid_.reset();
  }

  if (finalTarget == nullptr || !finalTarget->isAlive() ||
      (finalTarget->isPlayer() && finalTarget->isSpectator())) {
    if (!isNoGravity()) {
      deltaMovement.y -= kDefaultGravity;
    }
  } else {
    targetDeltaX_ = std::clamp(targetDeltaX_ * 1.025, -1.0, 1.0);
    targetDeltaY_ = std::clamp(targetDeltaY_ * 1.025, -1.0, 1.0);
    targetDeltaZ_ = std::clamp(targetDeltaZ_ * 1.025, -1.0, 1.0);
    deltaMovement = deltaMovement +
                    Vec3{(targetDeltaX_ - deltaMovement.x) * 0.2,
                         (targetDeltaY_ - deltaMovement.y) * 0.2,
                         (targetDeltaZ_ - deltaMovement.z) * 0.2};
  }

  const Vec3 currentPos = position;
  const Vec3 rawNextPos = currentPos + deltaMovement;
  Vec3 nextPos = rawNextPos;
  const BlockHitResult blockHit =
      world.clipBlockIncludingBorder(currentPos, rawNextPos, false, this);
  const bool borderHit =
      isWorldBorderClipHit(world, currentPos, rawNextPos, blockHit);
  if (blockHit.hit) {
    nextPos = blockHit.location;
  }
  const Aabb searchBox =
      boundingBox().expandTowards(nextPos - currentPos).inflate(1.0);
  const auto entityHit =
      world.clipEntity(this, currentPos, nextPos, searchBox,
                       [&](const Entity &e) { return canHitEntity(e); });

  setPos(currentPos + deltaMovement);
  applyEffectsFromBlocks(world, currentPos, position);
  bool portalQueued = false;
  if (portalProcess().active && portalProcess().insidePortalThisTick) {
    const bool wasOnCooldown = isOnPortalCooldown();
    handlePortal(world);
    if (!wasOnCooldown && isOnPortalCooldown()) {
      portalQueued = true;
    }
  }

  if (isAlive() && !portalQueued) {
    if (entityHit.has_value()) {
      hitTargetOrDeflectSelf(world, *entityHit);
    } else if (blockHit.hit) {
      hitTargetOrDeflectSelf(world, blockHit, borderHit);
    }
  }

  updateRotation();

  if (isAlive() && finalTarget != nullptr) {
    if (flightSteps_ > 0) {
      --flightSteps_;
      if (flightSteps_ == 0) {
        const std::optional<Axis> avoid =
            currentMoveDirection_.has_value()
                ? std::optional<Axis>{axisOf(*currentMoveDirection_)}
                : std::nullopt;
        selectNextMoveDirection(world, avoid);
      }
    }

    if (currentMoveDirection_.has_value()) {
      const Pos current = blockPosition();
      const Axis axis = axisOf(*currentMoveDirection_);
      if (loadedAndEntityCanStandOn(world,
                                    current.relative(*currentMoveDirection_))) {
        selectNextMoveDirection(world, axis);
      } else {
        const Pos targetPos = finalTarget->blockPosition();
        if ((axis == Axis::X && current.x == targetPos.x) ||
            (axis == Axis::Z && current.z == targetPos.z) ||
            (axis == Axis::Y && current.y == targetPos.y)) {
          selectNextMoveDirection(world, axis);
        }
      }
    }
  }
}

bool ShulkerBullet::canHitEntity(const Entity &target) const {
  return Projectile::canHitEntity(target) && !target.noPhysics;
}

void ShulkerBullet::destroyBullet() { discard(); }

void ShulkerBullet::onHitEntity(World &world, const EntityHitResult &hit) {
  Projectile::onHitEntity(world, hit);
  if (!hit.entity || hit.entity->isRemoved()) {
    destroyBullet();
    return;
  }
  Entity *owner = getOwner(world);
  const DamageSource damageSource =
      DamageSource::fromKind(DamageKind::Projectile, owner, this);
  const bool wasHurt =
      hit.entity->hurtServer(world, damageSource, kHitDamage);
  if (wasHurt) {
    if (auto *livingTarget = dynamic_cast<LivingEntity *>(hit.entity)) {
      livingTarget->addEffect(
          MobEffectInstance{MobEffectId::Levitation, kLevitationDurationTicks,
                            0},
          owner != nullptr ? owner : this);
    }
  }
  destroyBullet();
}

void ShulkerBullet::onHitBlock(World &world, const BlockHitResult &hit) {
  Projectile::onHitBlock(world, hit);
  destroyBullet();
}

bool ShulkerBullet::hurt(World &world, DamageKind kind, float damage) {
  (void)world;
  (void)kind;
  (void)damage;
  destroyBullet();
  return true;
}

bool ShulkerBullet::hurtServer(World &world, const DamageSource &source,
                               float damage) {
  (void)world;
  (void)source;
  (void)damage;
  destroyBullet();
  return true;
}

void ShulkerBullet::addAdditionalSaveData(nbt::Tag &compound) const {
  using namespace entity_nbt;
  Projectile::addAdditionalSaveData(compound);
  if (auto target = finalTarget_.lock();
      target && !isZeroUuid(target->uuid)) {
    addTag(compound, "Target",
           makeIntArray({target->uuid[0], target->uuid[1], target->uuid[2],
                         target->uuid[3]}));
  } else if (targetUuid_.has_value() && !isZeroUuid(*targetUuid_)) {
    addTag(compound, "Target",
           makeIntArray({(*targetUuid_)[0], (*targetUuid_)[1],
                         (*targetUuid_)[2], (*targetUuid_)[3]}));
  }
  if (currentMoveDirection_.has_value()) {
    addTag(compound, "Dir",
           intTag(1, static_cast<int>(*currentMoveDirection_)));
  }
  addTag(compound, "Steps", intTag(3, flightSteps_));
  addTag(compound, "TXD", realTag(6, targetDeltaX_));
  addTag(compound, "TYD", realTag(6, targetDeltaY_));
  addTag(compound, "TZD", realTag(6, targetDeltaZ_));
}

void ShulkerBullet::readAdditionalSaveData(const nbt::Tag &compound) {
  using namespace entity_nbt;
  Projectile::readAdditionalSaveData(compound);
  flightSteps_ = static_cast<int>(integerField(compound, "Steps").value_or(0));
  targetDeltaX_ = realField(compound, "TXD").value_or(0.0);
  targetDeltaY_ = realField(compound, "TYD").value_or(0.0);
  targetDeltaZ_ = realField(compound, "TZD").value_or(0.0);
  if (auto dir = integerField(compound, "Dir");
      dir.has_value() && *dir >= 0 && *dir <= 5) {
    currentMoveDirection_ = static_cast<Direction>(*dir);
  } else {
    currentMoveDirection_.reset();
  }
  finalTarget_.reset();
  targetUuid_.reset();
  if (const nbt::Tag *targetTag = field(compound, "Target")) {
    if (targetTag->isIntArray() && targetTag->asInts().size() == 4) {
      const auto &ints = targetTag->asInts();
      targetUuid_ = {ints[0], ints[1], ints[2], ints[3]};
    }
  }
}

} // namespace tuff
