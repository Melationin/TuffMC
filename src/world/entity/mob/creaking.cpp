#include "tuff/world/entity/mob.hpp"
#include "tuff/world/block/entity/storage_entities.hpp"
#include "tuff/world/entity/ai/util/random_pos.hpp"
#include "tuff/world/entity/player.hpp"
#include "tuff/world/entity/projectile/projectile.hpp"
#include "tuff/world/item/item.hpp"
#include "tuff/world/level/gameevent/game_event.hpp"
#include "tuff/world/level/world.hpp"
#include "world/entity/entity_nbt_helpers.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <memory>
#include <numbers>
#include <optional>
#include <utility>
#include <vector>

namespace tuff {
namespace {

std::shared_ptr<LivingEntity> getLivingFromMemory(const Brain &brain,
                                                  MemoryModuleType type) {
  const auto opt = brain.getMemoryAs<std::weak_ptr<Entity>>(type);
  if (!opt.has_value())
    return nullptr;
  auto locked = opt->lock();
  if (!locked || locked->isRemoved() || !locked->isLiving())
    return nullptr;
  return std::dynamic_pointer_cast<LivingEntity>(locked);
}

class CreakingPlayerSensor final : public Sensor {
public:
  explicit CreakingPlayerSensor(int scanRate = 20) : Sensor(scanRate) {}

  std::vector<MemoryModuleType> requiredMemories() const override {
    return {MemoryModuleType::NearestPlayers,
            MemoryModuleType::NearestVisibleAttackablePlayers,
            MemoryModuleType::NearestVisibleAttackablePlayer};
  }

  void doTick(World &world, LivingEntity &body) override {
    if (!brain_)
      return;
    const double range = body.attributeValue(AttributeId::FollowRange);
    const double rangeSq = range * range;
    std::vector<std::shared_ptr<ServerPlayer>> nearPlayers;
    for (Entity *e : world.players()) {
      auto *p = dynamic_cast<ServerPlayer *>(e);
      if (!p || p->isRemoved() || p->spectator || !p->isAlive())
        continue;
      if (body.distanceToSqr(*p) > rangeSq)
        continue;
      if (auto sp = std::dynamic_pointer_cast<ServerPlayer>(
              p->weak_from_this().lock())) {
        nearPlayers.push_back(std::move(sp));
      }
    }
    std::sort(nearPlayers.begin(), nearPlayers.end(),
              [&body](const std::shared_ptr<ServerPlayer> &a,
                      const std::shared_ptr<ServerPlayer> &b) {
                return body.distanceToSqr(*a) < body.distanceToSqr(*b);
              });

    std::vector<std::weak_ptr<Entity>> weakPlayers;
    std::vector<std::weak_ptr<Entity>> visibleAttackable;
    std::shared_ptr<ServerPlayer> nearestVisibleAttackable;
    auto *creaking = dynamic_cast<Creaking *>(&body);
    for (const auto &p : nearPlayers) {
      weakPlayers.emplace_back(p);
      if (!p->creative && !p->spectator &&
          (!creaking || creaking->canAttack(world, *p)) &&
          body.hasLineOfSight(world, *p)) {
        visibleAttackable.emplace_back(p);
        if (!nearestVisibleAttackable)
          nearestVisibleAttackable = p;
      }
    }
    brain_->setMemory(MemoryModuleType::NearestPlayers, std::move(weakPlayers));
    brain_->setMemory(MemoryModuleType::NearestVisibleAttackablePlayers,
                      std::move(visibleAttackable));
    if (nearestVisibleAttackable) {
      brain_->setMemory(MemoryModuleType::NearestVisibleAttackablePlayer,
                        std::weak_ptr<Entity>(nearestVisibleAttackable));
    } else {
      brain_->eraseMemory(MemoryModuleType::NearestVisibleAttackablePlayer);
    }
  }
};

class CreakingSwimBehavior final : public Behavior {
public:
  explicit CreakingSwimBehavior(float chance = 0.8f)
      : Behavior({}, 0, 0), chance_(chance) {}

protected:
  bool checkExtraStartConditions(World &, LivingEntity &body) override {
    auto *creaking = dynamic_cast<Creaking *>(&body);
    if (!creaking || !creaking->canMove())
      return false;
    if (!body.isInWater() && !body.isInLava())
      return false;
    return (body.isInWater() &&
            body.fluidHeight(false) > body.getFluidJumpThreshold()) ||
           body.isInLava();
  }

  bool canStillUse(World &world, LivingEntity &body, std::int64_t) override {
    return checkExtraStartConditions(world, body);
  }

  void tick(World &world, LivingEntity &body, std::int64_t) override {
    auto *mob = dynamic_cast<Mob *>(&body);
    if (mob && world.random.nextFloat() < chance_)
      mob->jumpControl().jump();
  }

private:
  float chance_;
};

class CreakingLookAtTargetSink final : public Behavior {
public:
  CreakingLookAtTargetSink() : Behavior({}, 45, 90) {}

protected:
  bool checkExtraStartConditions(World &, LivingEntity &) override {
    return brain_ && brain_->hasMemoryValue(MemoryModuleType::LookTarget);
  }

  bool canStillUse(World &, LivingEntity &, std::int64_t) override {
    return brain_ && brain_->hasMemoryValue(MemoryModuleType::LookTarget);
  }

  void tick(World &, LivingEntity &body, std::int64_t) override {
    auto *mob = dynamic_cast<Mob *>(&body);
    if (!mob || !brain_)
      return;
    if (auto target =
            getLivingFromMemory(*brain_, MemoryModuleType::LookTarget)) {
      mob->lookControl().setLookAt(*target, 30.0f, 30.0f);
    } else if (const auto pos =
                   brain_->getMemoryAs<Pos>(MemoryModuleType::LookTarget)) {
      mob->lookControl().setLookAt(pos->x + 0.5, pos->y + 0.5, pos->z + 0.5,
                                   30.0f, 30.0f);
    }
  }
};

class CreakingMoveToTargetSink final : public Behavior {
public:
  CreakingMoveToTargetSink()
      : Behavior({{MemoryModuleType::WalkTarget, MemoryStatus::ValuePresent}},
                 150, 250) {}

protected:
  bool checkExtraStartConditions(World &, LivingEntity &body) override {
    auto *creaking = dynamic_cast<Creaking *>(&body);
    return creaking && creaking->canMove();
  }

  bool canStillUse(World &, LivingEntity &body, std::int64_t) override {
    auto *creaking = dynamic_cast<Creaking *>(&body);
    return creaking && creaking->canMove() && brain_ &&
           brain_->hasMemoryValue(MemoryModuleType::WalkTarget);
  }

  void start(World &world, LivingEntity &body, std::int64_t) override {
    repath(world, body);
  }

  void tick(World &world, LivingEntity &body, std::int64_t) override {
    auto *mob = dynamic_cast<Mob *>(&body);
    if (!mob || !brain_)
      return;
    const auto wt = resolveWalkTarget();
    if (!wt.has_value()) {
      brain_->eraseMemory(MemoryModuleType::WalkTarget);
      return;
    }
    if ((mob->position - *wt).lengthSqr() <= 1.0) {
      mob->navigation().stop();
      brain_->eraseMemory(MemoryModuleType::WalkTarget);
      return;
    }
    if (mob->navigation().isDone())
      repath(world, body);
  }

  void stop(World &, LivingEntity &body, std::int64_t) override {
    if (auto *mob = dynamic_cast<Mob *>(&body))
      mob->navigation().stop();
    if (brain_)
      brain_->eraseMemory(MemoryModuleType::WalkTarget);
  }

private:
  std::optional<Vec3> resolveWalkTarget() const {
    if (!brain_)
      return std::nullopt;
    if (const auto v = brain_->getMemoryAs<Vec3>(MemoryModuleType::WalkTarget))
      return v;
    if (const auto p = brain_->getMemoryAs<Pos>(MemoryModuleType::WalkTarget))
      return Vec3{static_cast<double>(p->x) + 0.5, static_cast<double>(p->y),
                  static_cast<double>(p->z) + 0.5};
    return std::nullopt;
  }

  void repath(World &world, LivingEntity &body) {
    auto *mob = dynamic_cast<Mob *>(&body);
    if (!mob || !brain_)
      return;
    const auto wt = resolveWalkTarget();
    if (!wt.has_value())
      return;
    const double speed = brain_->isActive(Activity::Fight) ? 1.0 : 0.3;
    if (!mob->navigation().moveTo(world, wt->x, wt->y, wt->z, speed))
      mob->moveControl().setWantedPosition(wt->x, wt->y, wt->z, speed);
  }
};

class CreakingStartAttackingBehavior final : public Behavior {
public:
  CreakingStartAttackingBehavior()
      : Behavior({{MemoryModuleType::AttackTarget, MemoryStatus::ValueAbsent}},
                 0, 0) {}

protected:
  bool checkExtraStartConditions(World &, LivingEntity &body) override {
    auto *creaking = dynamic_cast<Creaking *>(&body);
    if (!creaking || !brain_ || !brain_->isActive(Activity::Idle) ||
        !creaking->isActive() || !creaking->canMove()) {
      return false;
    }
    return brain_->hasMemoryValue(
        MemoryModuleType::NearestVisibleAttackablePlayer);
  }

  void start(World &, LivingEntity &, std::int64_t) override {
    if (!brain_)
      return;
    if (auto player = getLivingFromMemory(
            *brain_, MemoryModuleType::NearestVisibleAttackablePlayer)) {
      brain_->setMemory(MemoryModuleType::AttackTarget,
                        std::weak_ptr<Entity>(player));
    }
  }
};

class CreakingRandomStrollBehavior final : public Behavior {
public:
  CreakingRandomStrollBehavior()
      : Behavior({{MemoryModuleType::WalkTarget, MemoryStatus::ValueAbsent}},
                 0, 0) {}

protected:
  bool checkExtraStartConditions(World &world, LivingEntity &body) override {
    auto *creaking = dynamic_cast<Creaking *>(&body);
    return creaking && creaking->canMove() && brain_ &&
           brain_->isActive(Activity::Idle) && world.random.nextInt(120) == 0;
  }

  void start(World &world, LivingEntity &body, std::int64_t) override {
    auto *mob = dynamic_cast<PathfinderMob *>(&body);
    if (!mob || !brain_)
      return;
    if (auto pos = LandRandomPos::getPos(world, *mob, 10, 7))
      brain_->setMemory(MemoryModuleType::WalkTarget, *pos);
  }
};

class CreakingSetWalkToAttackTargetBehavior final : public Behavior {
public:
  CreakingSetWalkToAttackTargetBehavior()
      : Behavior({{MemoryModuleType::AttackTarget, MemoryStatus::ValuePresent}},
                 0, 0) {}

protected:
  bool checkExtraStartConditions(World &, LivingEntity &body) override {
    auto *creaking = dynamic_cast<Creaking *>(&body);
    return creaking && creaking->canMove() && brain_ &&
           brain_->isActive(Activity::Fight);
  }

  void start(World &, LivingEntity &body, std::int64_t) override {
    auto *mob = dynamic_cast<Mob *>(&body);
    if (!mob || !brain_)
      return;
    auto target = getLivingFromMemory(*brain_, MemoryModuleType::AttackTarget);
    if (!target)
      return;
    if (mob->isWithinMeleeAttackRange(*target)) {
      brain_->eraseMemory(MemoryModuleType::WalkTarget);
    } else {
      brain_->setMemory(MemoryModuleType::WalkTarget, target->position);
    }
  }
};

class CreakingMeleeAttackBehavior final : public Behavior {
public:
  CreakingMeleeAttackBehavior()
      : Behavior({{MemoryModuleType::AttackTarget, MemoryStatus::ValuePresent},
                  {MemoryModuleType::AttackCoolingDown,
                   MemoryStatus::ValueAbsent}},
                 0, 0) {}

protected:
  bool checkExtraStartConditions(World &, LivingEntity &body) override {
    auto *creaking = dynamic_cast<Creaking *>(&body);
    if (!creaking || !creaking->canMove() || !brain_ ||
        !brain_->isActive(Activity::Fight)) {
      return false;
    }
    auto target = getLivingFromMemory(*brain_, MemoryModuleType::AttackTarget);
    return target && creaking->isWithinMeleeAttackRange(*target);
  }

  void start(World &world, LivingEntity &body, std::int64_t) override {
    auto *mob = dynamic_cast<Mob *>(&body);
    if (!mob || !brain_)
      return;
    auto target = getLivingFromMemory(*brain_, MemoryModuleType::AttackTarget);
    if (!target)
      return;
    brain_->setMemory(MemoryModuleType::LookTarget,
                      std::weak_ptr<Entity>(target));
    mob->lookControl().setLookAt(*target, 30.0f, 30.0f);
    mob->doHurtTarget(world, *target);
    brain_->setMemoryWithExpiry(MemoryModuleType::AttackCoolingDown, true,
                                Creaking::kAttackInterval);
  }
};

class CreakingStopAttackingBehavior final : public Behavior {
public:
  CreakingStopAttackingBehavior()
      : Behavior({{MemoryModuleType::AttackTarget, MemoryStatus::ValuePresent}},
                 0, 0) {}

protected:
  bool checkExtraStartConditions(World &, LivingEntity &) override {
    if (!brain_ || !brain_->isActive(Activity::Fight))
      return false;
    auto target = getLivingFromMemory(*brain_, MemoryModuleType::AttackTarget);
    if (!target)
      return true;
    const auto vis = brain_->getMemoryAs<std::vector<std::weak_ptr<Entity>>>(
        MemoryModuleType::NearestVisibleAttackablePlayers);
    if (!vis.has_value())
      return true;
    for (const auto &wp : *vis) {
      if (auto sp = wp.lock(); sp && sp.get() == target.get())
        return false;
    }
    return true;
  }

  void start(World &, LivingEntity &body, std::int64_t) override {
    if (brain_)
      brain_->eraseMemory(MemoryModuleType::AttackTarget);
    if (auto *mob = dynamic_cast<Mob *>(&body))
      mob->setTarget(nullptr);
  }
};

} // namespace

// ===========================================================================
// Creaking
// ===========================================================================

Creaking::Creaking(std::string_view typeId) : Monster(typeId) {
  xpReward_ = 0;
  entityData_.define(kDataCanMoveId, EntityDataSerializer::Boolean, true);
  entityData_.define(kDataIsActiveId, EntityDataSerializer::Boolean, false);
  entityData_.define(kDataIsTearingDownId, EntityDataSerializer::Boolean,
                     false);
  entityData_.define(kDataHomePosId, EntityDataSerializer::OptionalBlockPos,
                     std::optional<Pos>{});
  initBrain();
}

void Creaking::initBrain() {
  brain_.registerMemory(MemoryModuleType::NearestPlayers);
  brain_.registerMemory(MemoryModuleType::NearestVisibleAttackablePlayers);
  brain_.registerMemory(MemoryModuleType::NearestVisibleAttackablePlayer);
  brain_.registerMemory(MemoryModuleType::AttackTarget);
  brain_.registerMemory(MemoryModuleType::AttackCoolingDown);
  brain_.registerMemory(MemoryModuleType::WalkTarget);
  brain_.registerMemory(MemoryModuleType::LookTarget);

  brain_.addSensor(std::make_unique<CreakingPlayerSensor>(20));

  std::vector<std::pair<int, std::unique_ptr<Behavior>>> core;
  core.emplace_back(0, std::make_unique<CreakingSwimBehavior>(0.8f));
  core.emplace_back(0, std::make_unique<CreakingLookAtTargetSink>());
  core.emplace_back(0, std::make_unique<CreakingMoveToTargetSink>());
  brain_.addActivity(Activity::Core, std::move(core));

  std::vector<std::pair<int, std::unique_ptr<Behavior>>> idle;
  idle.emplace_back(0, std::make_unique<CreakingStartAttackingBehavior>());
  idle.emplace_back(2, std::make_unique<CreakingRandomStrollBehavior>());
  brain_.addActivity(Activity::Idle, std::move(idle));

  std::vector<std::pair<int, std::unique_ptr<Behavior>>> fight;
  fight.emplace_back(0, std::make_unique<CreakingSetWalkToAttackTargetBehavior>());
  fight.emplace_back(1, std::make_unique<CreakingMeleeAttackBehavior>());
  fight.emplace_back(2, std::make_unique<CreakingStopAttackingBehavior>());
  brain_.addActivity(
      Activity::Fight, std::move(fight),
      {{MemoryModuleType::AttackTarget, MemoryStatus::ValuePresent}});

  brain_.setCoreActivities({Activity::Core});
  brain_.setDefaultActivity(Activity::Idle);
  brain_.useDefaultActivity();
}

bool Creaking::canMove() const {
  return entityData_.get<bool>(kDataCanMoveId);
}

bool Creaking::isActive() const {
  return entityData_.get<bool>(kDataIsActiveId);
}

void Creaking::setIsActive(bool active) {
  entityData_.set(kDataIsActiveId, active);
}

bool Creaking::isTearingDown() const {
  return entityData_.get<bool>(kDataIsTearingDownId);
}

void Creaking::setTearingDown() {
  entityData_.set(kDataIsTearingDownId, true);
}

std::optional<Pos> Creaking::getHomePos() const {
  return entityData_.get<std::optional<Pos>>(kDataHomePosId);
}

void Creaking::setHomePos(std::optional<Pos> pos) {
  entityData_.set(kDataHomePosId, pos);
}

void Creaking::setTransient(Pos homePos) {
  setHomePos(homePos);
  persistenceRequired = false;
}

bool Creaking::isLookingAtMe(World &world, const ServerPlayer &player) const {
  constexpr double kDegToRad = std::numbers::pi / 180.0;
  const double f = static_cast<double>(player.pitch) * kDegToRad;
  const double g = static_cast<double>(-player.yaw) * kDegToRad;
  const Vec3 look{std::sin(g) * std::cos(f), -std::sin(f),
                  std::cos(g) * std::cos(f)};
  const Vec3 playerEye = player.eyePosition();
  const double scale = attributeValue(AttributeId::Scale);
  const std::array<double, 3> gazeHeights{
      eyePosition().y, position.y + 0.5 * scale,
      (eyePosition().y + position.y) / 2.0};
  for (double gazeY : gazeHeights) {
    const Vec3 dir{position.x - player.position.x, gazeY - playerEye.y,
                   position.z - player.position.z};
    const double len = std::sqrt(dir.lengthSqr());
    if (len <= 1.0e-7)
      continue;
    const double dot =
        (look.x * dir.x + look.y * dir.y + look.z * dir.z) / len;
    if (dot > 0.5) {
      const Vec3 targetPt{position.x, gazeY, position.z};
      if (!world.clipBlock(playerEye, targetPt, false).hit)
        return true;
    }
  }
  return false;
}

bool Creaking::checkCanMove(World &world) {
  const auto playersOpt = brain_.getMemoryAs<std::vector<std::weak_ptr<Entity>>>(
      MemoryModuleType::NearestPlayers);
  const bool active = isActive();
  if (!playersOpt.has_value() || playersOpt->empty()) {
    if (active)
      deactivate(world);
    return true;
  }

  bool hasPotentialTarget = false;
  for (const auto &wp : *playersOpt) {
    auto sp = std::dynamic_pointer_cast<ServerPlayer>(wp.lock());
    if (!sp || !canAttack(world, *sp))
      continue;
    hasPotentialTarget = true;
    const bool wearingPumpkin =
        sp->getItemBySlot(EquipmentSlot::Head).is(Items::CARVED_PUMPKIN);
    if ((!active || !wearingPumpkin) && isLookingAtMe(world, *sp)) {
      if (active)
        return false;
      if (sp->distanceToSqr(*this) < kActivationRangeSqr) {
        activate(world, *sp);
        return false;
      }
    }
  }

  if (!hasPotentialTarget && active)
    deactivate(world);
  return true;
}

void Creaking::activate(World &world, ServerPlayer &player) {
  if (auto sp = std::dynamic_pointer_cast<LivingEntity>(
          player.weak_from_this().lock())) {
    brain_.setMemory(MemoryModuleType::AttackTarget,
                     std::weak_ptr<Entity>(sp));
    setTarget(sp);
  }
  world.gameEvent(GameEventId::EntityAction, position,
                  GameEventContext::of(this));
  world.playEntitySound("minecraft:entity.creaking.activate",
                        SoundSource::Hostile, *this, 1.0f, 1.0f);
  setIsActive(true);
}

void Creaking::deactivate(World &world) {
  brain_.eraseMemory(MemoryModuleType::AttackTarget);
  setTarget(nullptr);
  world.gameEvent(GameEventId::EntityAction, position,
                  GameEventContext::of(this));
  world.playEntitySound("minecraft:entity.creaking.deactivate",
                        SoundSource::Hostile, *this, 1.0f, 1.0f);
  setIsActive(false);
}

void Creaking::tearDown(World &world) {
  const Aabb box = boundingBox();
  const Vec3 center{(box.minX + box.maxX) * 0.5, (box.minY + box.maxY) * 0.5,
                    (box.minZ + box.maxZ) * 0.5};
  const Vec3 spread{(box.maxX - box.minX) * 0.3, (box.maxY - box.minY) * 0.3,
                    (box.maxZ - box.minZ) * 0.3};
  world.sendParticles("minecraft:block_crumble", center, 100, spread, 0.0f);
  world.playEntitySound("minecraft:entity.creaking.death",
                        SoundSource::Hostile, *this, 1.0f, 1.0f);
  discard();
}

bool Creaking::playerIsStuckInYou() const {
  const auto playersOpt = brain_.getMemoryAs<std::vector<std::weak_ptr<Entity>>>(
      MemoryModuleType::NearestPlayers);
  if (!playersOpt.has_value() || playersOpt->empty()) {
    playerStuckCounter_ = 0;
    return false;
  }
  const Aabb ownBox = boundingBox();
  for (const auto &wp : *playersOpt) {
    auto sp = wp.lock();
    if (!sp)
      continue;
    const Vec3 eye = sp->eyePosition();
    if (eye.x >= ownBox.minX && eye.x <= ownBox.maxX && eye.y >= ownBox.minY &&
        eye.y <= ownBox.maxY && eye.z >= ownBox.minZ && eye.z <= ownBox.maxZ) {
      ++playerStuckCounter_;
      return playerStuckCounter_ > 4;
    }
  }
  playerStuckCounter_ = 0;
  return false;
}

void Creaking::tick(World &world) {
  if (const auto hp = getHomePos()) {
    const BlockState heartState = world.getBlock(*hp);
    const bool validHeart =
        heartState.is(Blocks::CREAKING_HEART) &&
        heartState.getView("creaking_heart_state") != "uprooted" &&
        (heartState.getView("creaking_heart_state") != "dormant" ||
         persistenceRequired);
    const Vec3 heartCenter{hp->x + 0.5, static_cast<double>(hp->y),
                           hp->z + 0.5};
    const bool withinHeartRange =
        (position - heartCenter).lengthSqr() <= kHeartMaxDistanceSqr;
    if (!validHeart || !withinHeartRange) {
      if (!isTearingDown())
        setTearingDown();
      if (health() > 0.0f)
        setHealth(0.0f);
    }
  }
  Monster::tick(world);
}

void Creaking::aiStep(World &world) {
  if (invulnerabilityAnimationRemainingTicks_ > 0)
    --invulnerabilityAnimationRemainingTicks_;
  if (attackAnimationRemainingTicks_ > 0)
    --attackAnimationRemainingTicks_;

  const bool oldCanMove = canMove();
  const bool nowCanMove = checkCanMove(world);
  if (nowCanMove != oldCanMove) {
    world.gameEvent(GameEventId::EntityAction, position,
                    GameEventContext::of(this));
    if (nowCanMove) {
      world.playEntitySound("minecraft:entity.creaking.unfreeze",
                            SoundSource::Hostile, *this, 1.0f, 1.0f);
    } else {
      navigation().stop();
      setDeltaMovement(0.0, deltaMovement.y, 0.0);
      world.playEntitySound("minecraft:entity.creaking.freeze",
                            SoundSource::Hostile, *this, 1.0f, 1.0f);
    }
  }
  entityData_.set(kDataCanMoveId, nowCanMove);

  if (!nowCanMove) {
    xxa = 0.0f;
    yya = 0.0f;
    zza = 0.0f;
    setSpeed(0.0f);
    setDeltaMovement(0.0, deltaMovement.y, 0.0);
  }
  Monster::aiStep(world);
}

void Creaking::customServerAiStep(World &world) {
  brain_.tick(world, *this);
  if (!canMove()) {
    brain_.useDefaultActivity();
  } else {
    static constexpr std::array<Activity, 2> kActivities{Activity::Fight,
                                                         Activity::Idle};
    brain_.setActiveActivityToFirstValid(kActivities);
  }
  if (auto target = getLivingFromMemory(brain_, MemoryModuleType::AttackTarget)) {
    setTarget(target);
  } else {
    setTarget(nullptr);
  }
}

bool Creaking::doHurtTarget(World &world, Entity &target) {
  if (!target.isLiving())
    return false;
  attackAnimationRemainingTicks_ = kAttackAnimationDuration;
  world.broadcastEntityEvent(*this, EntityEvent::StartAttacking);
  world.playEntitySound("minecraft:entity.creaking.attack",
                        SoundSource::Hostile, *this, 1.0f, 1.0f);
  return Monster::doHurtTarget(world, target);
}

bool Creaking::hurtServer(World &world, const DamageSource &source,
                          float damage) {
  const auto hp = getHomePos();
  if (!hp.has_value() || source.bypassesInvulnerability) {
    return Monster::hurtServer(world, source, damage);
  }
  if (invulnerabilityAnimationRemainingTicks_ > 0 || isDeadOrDying())
    return false;

  Entity *direct = source.directEntity;
  Entity *causing = source.causingEntity;
  const bool validSource =
      (direct && (direct->isLiving() ||
                  dynamic_cast<const Projectile *>(direct) != nullptr)) ||
      (causing && causing->isPlayer());
  if (!validSource)
    return false;

  invulnerabilityAnimationRemainingTicks_ = kInvulnerabilityAnimationDuration;
  world.broadcastEntityEvent(*this, EntityEvent::Shake);
  world.gameEvent(GameEventId::EntityAction, position,
                  GameEventContext::of(this));
  world.playEntitySound("minecraft:entity.creaking.sway", SoundSource::Hostile,
                        *this, 1.0f, 1.0f);

  // 对应 `blameSourceForDamage(source)`：只有玩家负责的伤害才触发心喷树脂。
  ServerPlayer *responsiblePlayer = nullptr;
  if (auto *player = dynamic_cast<ServerPlayer *>(causing))
    responsiblePlayer = player;
  else if (auto *player = dynamic_cast<ServerPlayer *>(direct))
    responsiblePlayer = player;
  if (responsiblePlayer) {
    // `getBlockEntity(homePos) instanceof CreakingHeartBlockEntity &&
    //  isProtector(this)`：BE 保存的 UUID 必须就是这只 Creaking。
    auto heart = creakingHeartEntityAt(world, *hp);
    if (heart && heart->creakingUuid && *heart->creakingUuid == uuid)
      storage_detail::creakingHeartHurt(world, *hp, *heart);
  }
  return true;
}

void Creaking::tickDeath(World &world) {
  if (isHeartBound() && isTearingDown()) {
    ++deathTime;
    if (deathTime > kTwitchDeathDuration && !isRemoved())
      tearDown(world);
  } else {
    Monster::tickDeath(world);
  }
}

void Creaking::syncDataFields() {
  Monster::syncDataFields();
}

void Creaking::addAdditionalSaveData(nbt::Tag &compound) const {
  Monster::addAdditionalSaveData(compound);
  if (const auto hp = getHomePos()) {
    entity_nbt::addTag(compound, "home_pos",
                       entity_nbt::makeIntArray({hp->x, hp->y, hp->z}));
  }
}

void Creaking::readAdditionalSaveData(const nbt::Tag &compound) {
  Monster::readAdditionalSaveData(compound);
  if (const nbt::Tag *hpTag = entity_nbt::field(compound, "home_pos")) {
    if (hpTag->isIntArray() && hpTag->asInts().size() == 3) {
      const auto &ints = hpTag->asInts();
      setTransient(Pos{ints[0], ints[1], ints[2]});
    }
  }
}

bool Creaking::isAllowedAdditionalSaveField(std::string_view name) const {
  return name == "home_pos" || Monster::isAllowedAdditionalSaveField(name);
}

} // namespace tuff
