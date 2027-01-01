#ifdef TUFF_PLUGIN_LOADER
#include "mods/plugin_loader/bridge/action.hpp"
#endif
#include "tuff/world/entity/entity_section_manager.hpp"
#include "tuff/world/entity/mob/nether_mobs.hpp"
#include "tuff/world/entity/mob/piglin.hpp"
#include "tuff/world/entity/ai/util/random_pos.hpp"
#include "tuff/world/entity/item/item_entity.hpp"
#include "tuff/world/entity/player.hpp"
#include "tuff/world/item/item.hpp"
#include "tuff/world/item/item_tags.hpp"
#include "tuff/world/level/world.hpp"
#include "tuff/world/level/world_observers.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <memory>
#include <optional>
#include <utility>
#include <vector>

namespace tuff {
namespace {

constexpr int kAngerDuration = 600;
constexpr int kAdmireDuration = 119;
constexpr int kMaxDistanceToWalkToItem = 9;
constexpr int kMaxTimeToWalkToItem = 200;
constexpr int kDisableAdmireWalkDuration = 200;
constexpr int kCelebrationTime = 300;
constexpr int kEatCooldown = 200;
constexpr int kMeleeAttackCooldown = 20;
constexpr int kCrossbowRange = 8;
constexpr int kCrossbowChargeTicks = 25;
constexpr float kSpeedIdle = 0.6f;
constexpr float kSpeedActive = 1.0f;
constexpr float kSpeedDancing = 0.6f;
constexpr float kSpeedStrafeBack = 0.75f;
constexpr double kDespawnOrZombifiedAvoidDist = 6.0;

std::shared_ptr<LivingEntity>
findLivingByUuid(World &world, const std::array<std::int32_t, 4> &uuid) {
  return std::dynamic_pointer_cast<LivingEntity>(
      world.entitySectionManager().findByUuid(uuid));
}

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

std::shared_ptr<ServerPlayer> getPlayerFromMemory(const Brain &brain,
                                                  MemoryModuleType type) {
  auto living = getLivingFromMemory(brain, type);
  if (!living || !living->isPlayer())
    return nullptr;
  return std::dynamic_pointer_cast<ServerPlayer>(living);
}

std::shared_ptr<ItemEntity> getItemEntityFromMemory(const Brain &brain,
                                                    MemoryModuleType type) {
  const auto opt = brain.getMemoryAs<std::weak_ptr<Entity>>(type);
  if (!opt.has_value())
    return nullptr;
  auto locked = opt->lock();
  if (!locked || locked->isRemoved() || !locked->isItemEntity())
    return nullptr;
  return std::dynamic_pointer_cast<ItemEntity>(locked);
}

std::shared_ptr<LivingEntity>
getLivingFromUuidMemory(World &world, const Brain &brain,
                        MemoryModuleType type) {
  const auto uuidOpt = brain.getMemoryAs<std::array<std::int32_t, 4>>(type);
  if (!uuidOpt.has_value())
    return nullptr;
  return findLivingByUuid(world, *uuidOpt);
}

std::shared_ptr<LivingEntity>
pickNearestEntity(const LivingEntity &body,
                  const std::shared_ptr<LivingEntity> &a,
                  const std::shared_ptr<LivingEntity> &b) {
  if (!a)
    return b;
  if (!b)
    return a;
  return body.distanceToSqr(*a) < body.distanceToSqr(*b) ? a : b;
}

bool isValidAttackableEntity(World &world, const Mob &body,
                             const LivingEntity &target) {
  if (!target.isAlive() || target.isRemoved())
    return false;
  if (const auto *sp = dynamic_cast<const ServerPlayer *>(&target)) {
    if (sp->creative || sp->spectator || world.difficulty == Difficulty::Peaceful)
      return false;
  }
  return body.canAttack(world, target);
}

bool hasCrossbow(const LivingEntity &body) {
  const ItemStack &mainHand = body.getItemBySlot(EquipmentSlot::MainHand);
  return !mainHand.empty() && mainHand.is(Items::CROSSBOW);
}

bool isNearZombified(const Piglin &body) {
  const auto zombified =
      getLivingFromMemory(body.brain(), MemoryModuleType::NearestVisibleZombified);
  return zombified &&
         body.distanceToSqr(*zombified) <
             kDespawnOrZombifiedAvoidDist * kDespawnOrZombifiedAvoidDist;
}

bool isHoldingItemInOffHand(const Piglin &body) {
  return !body.getItemBySlot(EquipmentSlot::OffHand).empty();
}

bool isNotHoldingLovedItemInOffHand(const Piglin &body) {
  const ItemStack &off = body.getItemBySlot(EquipmentSlot::OffHand);
  return off.empty() || !PiglinAi::isLovedItem(off);
}

bool hasEatenRecently(const Piglin &body) {
  return body.brain().hasMemoryValue(MemoryModuleType::AteRecently);
}

bool seesPlayerHoldingLovedItem(const Brain &brain) {
  return brain.hasMemoryValue(
      MemoryModuleType::NearestPlayerHoldingWantedItem);
}

int randomRangeSeconds(Random &random, int minSeconds, int maxSeconds) {
  const int minTicks = minSeconds * 20;
  const int maxTicks = maxSeconds * 20;
  return minTicks + random.nextInt(maxTicks - minTicks + 1);
}

bool hoglinsOutnumberPiglins(const Piglin &body) {
  const int piglinCount =
      body.brain().getMemoryAs<int>(MemoryModuleType::VisibleAdultPiglinCount)
          .value_or(0) +
      1;
  const int hoglinCount =
      body.brain().getMemoryAs<int>(MemoryModuleType::VisibleAdultHoglinCount)
          .value_or(0);
  return hoglinCount > piglinCount;
}

void setAvoidTargetAndDontHunt(Piglin &body, World &world,
                               LivingEntity &target) {
  Brain &b = body.brain();
  b.eraseMemory(MemoryModuleType::AngryAt);
  b.eraseMemory(MemoryModuleType::AttackTarget);
  b.eraseMemory(MemoryModuleType::WalkTarget);
  b.setMemoryWithExpiry(
      MemoryModuleType::AvoidTarget,
      std::weak_ptr<Entity>(target.weak_from_this().lock()),
      randomRangeSeconds(world.random, 5, 20));
  PiglinAi::dontKillAnyMoreHoglinsForAWhile(body, world.random);
}

void setAngerTargetIfCloser(World &world, AbstractPiglin &body,
                            LivingEntity &newTarget) {
  auto current =
      getLivingFromUuidMemory(world, body.brain(), MemoryModuleType::AngryAt);
  std::shared_ptr<LivingEntity> newShared;
  if (auto locked = std::dynamic_pointer_cast<LivingEntity>(
          newTarget.weak_from_this().lock())) {
    newShared = locked;
  } else {
    return;
  }
  auto nearest = pickNearestEntity(body, current, newShared);
  if (!current || current.get() != nearest.get()) {
    PiglinAi::setAngerTarget(world, body, *nearest);
  }
}

void broadcastRetreat(Piglin &body, World &world, LivingEntity &target) {
  const auto visiblePiglins = body.brain().getMemoryAs<std::vector<std::weak_ptr<Entity>>>(
      MemoryModuleType::NearestVisibleAdultPiglins);
  if (!visiblePiglins.has_value())
    return;
  std::shared_ptr<LivingEntity> targetShared =
      std::dynamic_pointer_cast<LivingEntity>(target.weak_from_this().lock());
  if (!targetShared)
    return;
  for (const auto &wp : *visiblePiglins) {
    auto other = std::dynamic_pointer_cast<Piglin>(wp.lock());
    if (!other || !other->isAlive())
      continue;
    Brain &ob = other->brain();
    auto nearest = pickNearestEntity(
        *other, getLivingFromMemory(ob, MemoryModuleType::AvoidTarget),
        targetShared);
    nearest = pickNearestEntity(
        *other, getLivingFromMemory(ob, MemoryModuleType::AttackTarget),
        nearest);
    if (nearest)
      setAvoidTargetAndDontHunt(*other, world, *nearest);
  }
}

void throwItemEntity(World &world, LivingEntity &thrower,
                     const ItemStack &stack, const Vec3 &targetPos) {
  if (stack.empty())
    return;
  const double yHandPos = thrower.eyePosition().y - 0.3;
  Vec3 throwVector = targetPos - thrower.position;
  const double lenSqr = throwVector.lengthSqr();
  if (lenSqr > 1.0e-7) {
    throwVector = throwVector * (0.3 / std::sqrt(lenSqr));
  } else {
    throwVector = Vec3{0.0, 0.3, 0.0};
  }
  auto itemEntity = std::make_shared<ItemEntity>(
      world, Vec3{thrower.position.x, yHandPos, thrower.position.z}, stack,
      throwVector);
  itemEntity->setThrower(&thrower);
  itemEntity->pickupDelay = 10;
  world.addEntity(std::move(itemEntity));
}

void throwItemsTowardPos(World &world, Piglin &body,
                         const std::vector<ItemStack> &stacks,
                         const Vec3 &targetPos) {
  const Vec3 aimed = targetPos + Vec3{0.0, 1.0, 0.0};
  for (const ItemStack &stack : stacks) {
    throwItemEntity(world, body, stack, aimed);
  }
}

void throwItemsTowardRandomPos(World &world, Piglin &body,
                               const std::vector<ItemStack> &stacks) {
  const auto rnd = LandRandomPos::getPos(world, body, 4, 2);
  throwItemsTowardPos(world, body, stacks, rnd.value_or(body.position));
}

void throwItems(World &world, Piglin &body,
                const std::vector<ItemStack> &stacks) {
  if (auto player = getPlayerFromMemory(body.brain(),
                                        MemoryModuleType::NearestVisiblePlayer)) {
    throwItemsTowardPos(world, body, stacks, player->position);
  } else {
    throwItemsTowardRandomPos(world, body, stacks);
  }
}

void putInInventory(World &world, Piglin &body, const ItemStack &stack) {
  ItemStack leftover = body.addToInventory(stack);
  if (!leftover.empty())
    throwItemsTowardRandomPos(world, body, {leftover});
}

void holdInOffhand(World &world, Piglin &body, const ItemStack &stack) {
  const ItemStack current = body.getItemBySlot(EquipmentSlot::OffHand);
  if (!current.empty()) {
    auto drop = std::make_shared<ItemEntity>(world, body.position, current);
    drop->pickupDelay = 10;
    world.addEntity(std::move(drop));
  }
  // Piglin.holdInOffHand guarantees currency without making the mob persistent.
  if (isPiglinBarterCurrency(stack)) {
    body.setItemSlot(EquipmentSlot::OffHand, stack);
    body.setGuaranteedDrop(EquipmentSlot::OffHand);
  } else {
    body.setItemSlotAndDropWhenKilled(EquipmentSlot::OffHand, stack);
  }
}

std::shared_ptr<LivingEntity> findValidPiglinAttackTarget(World &world,
                                                          const Piglin &body) {
  if (isNearZombified(body))
    return nullptr;
  const Brain &b = body.brain();
  if (auto angry = getLivingFromUuidMemory(world, b, MemoryModuleType::AngryAt)) {
    if (isValidAttackableEntity(world, body, *angry))
      return angry;
  }
  if (b.hasMemoryValue(MemoryModuleType::UniversalAnger)) {
    if (auto player =
            getPlayerFromMemory(b, MemoryModuleType::NearestVisibleAttackablePlayer)) {
      if (isValidAttackableEntity(world, body, *player))
        return player;
    }
  }
  if (auto nemesis =
          getLivingFromMemory(b, MemoryModuleType::NearestVisibleNemesis)) {
    if (isValidAttackableEntity(world, body, *nemesis))
      return nemesis;
  }
  if (auto playerNotGold = getPlayerFromMemory(
          b, MemoryModuleType::NearestTargetablePlayerNotWearingGold)) {
    if (isValidAttackableEntity(world, body, *playerNotGold) &&
        body.hasLineOfSight(world, *playerNotGold)) {
      return playerNotGold;
    }
  }
  return nullptr;
}

std::shared_ptr<LivingEntity>
findValidBruteAttackTarget(World &world, const PiglinBrute &body) {
  const Brain &b = body.brain();
  if (auto angry = getLivingFromUuidMemory(world, b, MemoryModuleType::AngryAt)) {
    if (isValidAttackableEntity(world, body, *angry))
      return angry;
  }
  if (auto player =
          getPlayerFromMemory(b, MemoryModuleType::NearestVisibleAttackablePlayer)) {
    if (isValidAttackableEntity(world, body, *player))
      return player;
  }
  if (auto nemesis =
          getLivingFromMemory(b, MemoryModuleType::NearestVisibleNemesis)) {
    if (isValidAttackableEntity(world, body, *nemesis))
      return nemesis;
  }
  return nullptr;
}

bool isWithinAttackRange(const Mob &body, const LivingEntity &target) {
  if (hasCrossbow(body)) {
    return body.distanceToSqr(target) <=
           static_cast<double>(kCrossbowRange * kCrossbowRange);
  }
  return body.isWithinMeleeAttackRange(target);
}

// ===========================================================================
// Common Brain Sensors
// ===========================================================================

class NearestLivingEntitiesSensor final : public Sensor {
public:
  explicit NearestLivingEntitiesSensor(int scanRate = 10) : Sensor(scanRate) {}

  std::vector<MemoryModuleType> requiredMemories() const override {
    return {MemoryModuleType::NearestLivingEntities,
            MemoryModuleType::NearestVisibleLivingEntities};
  }

  void doTick(World &world, LivingEntity &body) override {
    Brain *b = brain();
    if (!b)
      return;
    const double followRange = body.attributeValue(AttributeId::FollowRange);
    const Aabb box =
        body.boundingBox().inflate(followRange, followRange, followRange);
    std::vector<std::shared_ptr<Entity>> living;
    for (Entity *e : world.entitiesIn(box)) {
      if (!e || e == &body || e->isRemoved() || !e->isLiving() || !e->isAlive())
        continue;
      if (auto sp = e->weak_from_this().lock())
        living.push_back(std::move(sp));
    }
    std::sort(living.begin(), living.end(),
              [&body](const std::shared_ptr<Entity> &a,
                      const std::shared_ptr<Entity> &c) {
                return body.distanceToSqr(*a) < body.distanceToSqr(*c);
              });

    std::vector<std::weak_ptr<Entity>> allWeak;
    allWeak.reserve(living.size());
    for (const auto &sp : living) {
      allWeak.emplace_back(sp);
    }
    auto visible = std::make_shared<NearestVisibleLivingEntities>(allWeak);
    b->setMemory(MemoryModuleType::NearestLivingEntities, std::move(allWeak));
    b->setMemory(MemoryModuleType::NearestVisibleLivingEntities,
                 std::move(visible));
  }
};

class PlayerSensor final : public Sensor {
public:
  explicit PlayerSensor(int scanRate = 10) : Sensor(scanRate) {}

  std::vector<MemoryModuleType> requiredMemories() const override {
    return {MemoryModuleType::NearestPlayers,
            MemoryModuleType::NearestVisiblePlayer,
            MemoryModuleType::NearestVisibleAttackablePlayer,
            MemoryModuleType::NearestVisibleAttackablePlayers};
  }

  void doTick(World &world, LivingEntity &body) override {
    Brain *b = brain();
    if (!b)
      return;
    double followRange = body.attributeValue(AttributeId::FollowRange);
    if (followRange <= 0.0)
      followRange = 16.0;
    const double maxDistSqr = followRange * followRange;

    std::vector<std::shared_ptr<ServerPlayer>> players;
    for (Entity *e : world.players()) {
      auto *sp = dynamic_cast<ServerPlayer *>(e);
      if (!sp || sp->isRemoved() || sp->spectator || !sp->isAlive())
        continue;
      if (body.distanceToSqr(*sp) <= maxDistSqr) {
        if (auto locked = std::dynamic_pointer_cast<ServerPlayer>(
                sp->weak_from_this().lock())) {
          players.push_back(std::move(locked));
        }
      }
    }
    std::sort(players.begin(), players.end(),
              [&body](const std::shared_ptr<ServerPlayer> &a,
                      const std::shared_ptr<ServerPlayer> &c) {
                return body.distanceToSqr(*a) < body.distanceToSqr(*c);
              });

    std::vector<std::weak_ptr<Entity>> nearWeak;
    std::vector<std::weak_ptr<Entity>> visibleAttackableWeak;
    std::shared_ptr<ServerPlayer> firstVisible;
    std::shared_ptr<ServerPlayer> firstVisibleAttackable;
    for (const auto &sp : players) {
      nearWeak.emplace_back(sp);
      if (body.hasLineOfSight(world, *sp)) {
        if (!firstVisible)
          firstVisible = sp;
        if (body.canAttack(world, *sp)) {
          visibleAttackableWeak.emplace_back(sp);
          if (!firstVisibleAttackable)
            firstVisibleAttackable = sp;
        }
      }
    }

    if (nearWeak.empty())
      b->eraseMemory(MemoryModuleType::NearestPlayers);
    else
      b->setMemory(MemoryModuleType::NearestPlayers, std::move(nearWeak));

    if (firstVisible)
      b->setMemory(MemoryModuleType::NearestVisiblePlayer,
                   std::weak_ptr<Entity>(firstVisible));
    else
      b->eraseMemory(MemoryModuleType::NearestVisiblePlayer);

    if (visibleAttackableWeak.empty())
      b->eraseMemory(MemoryModuleType::NearestVisibleAttackablePlayers);
    else
      b->setMemory(MemoryModuleType::NearestVisibleAttackablePlayers,
                   std::move(visibleAttackableWeak));

    if (firstVisibleAttackable)
      b->setMemory(MemoryModuleType::NearestVisibleAttackablePlayer,
                   std::weak_ptr<Entity>(firstVisibleAttackable));
    else
      b->eraseMemory(MemoryModuleType::NearestVisibleAttackablePlayer);
  }
};

class HurtBySensor final : public Sensor {
public:
  explicit HurtBySensor(int scanRate = 5) : Sensor(scanRate) {}

  std::vector<MemoryModuleType> requiredMemories() const override {
    return {MemoryModuleType::HurtBy, MemoryModuleType::HurtByEntity};
  }

  void doTick(World &, LivingEntity &body) override {
    Brain *b = brain();
    if (!b)
      return;
    const auto attacker = body.lastHurtByMob();
    if (attacker && attacker->isAlive() &&
        body.tickCount - body.lastHurtByMobTimestamp() <= 20) {
      b->setMemory(MemoryModuleType::HurtBy, true);
      b->setMemory(MemoryModuleType::HurtByEntity,
                   std::weak_ptr<Entity>(attacker));
    } else {
      b->eraseMemory(MemoryModuleType::HurtBy);
    }
    if (auto existing =
            getLivingFromMemory(*b, MemoryModuleType::HurtByEntity)) {
      if (!existing->isAlive())
        b->eraseMemory(MemoryModuleType::HurtByEntity);
    } else {
      b->eraseMemory(MemoryModuleType::HurtByEntity);
    }
  }
};

// ===========================================================================
// Shared Core & Activity Behaviors
// ===========================================================================

class LookAtTargetSink final : public Behavior {
public:
  LookAtTargetSink() : Behavior({}, 45, 90) {}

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
    if (auto targetEntity =
            getLivingFromMemory(*brain_, MemoryModuleType::LookTarget)) {
      mob->lookControl().setLookAt(*targetEntity, 30.0f, 30.0f);
    } else if (const auto optWp =
                   brain_->getMemoryAs<std::weak_ptr<Entity>>(
                       MemoryModuleType::LookTarget)) {
      if (auto ent = optWp->lock(); ent && !ent->isRemoved()) {
        mob->lookControl().setLookAt(ent->position.x, ent->eyePosition().y,
                                     ent->position.z, 30.0f, 30.0f);
      } else {
        brain_->eraseMemory(MemoryModuleType::LookTarget);
      }
    } else if (const auto pos =
                   brain_->getMemoryAs<Vec3>(MemoryModuleType::LookTarget)) {
      mob->lookControl().setLookAt(pos->x, pos->y, pos->z, 30.0f, 30.0f);
    } else if (const auto blockPos =
                   brain_->getMemoryAs<Pos>(MemoryModuleType::LookTarget)) {
      mob->lookControl().setLookAt(static_cast<double>(blockPos->x) + 0.5,
                                   static_cast<double>(blockPos->y) + 0.5,
                                   static_cast<double>(blockPos->z) + 0.5,
                                   30.0f, 30.0f);
    }
  }
};

class MoveToTargetSink final : public Behavior {
public:
  MoveToTargetSink()
      : Behavior({{MemoryModuleType::WalkTarget, MemoryStatus::ValuePresent}},
                 150, 250) {}

protected:
  bool canStillUse(World &, LivingEntity &, std::int64_t) override {
    return brain_ && brain_->hasMemoryValue(MemoryModuleType::WalkTarget);
  }

  void start(World &world, LivingEntity &body, std::int64_t) override {
    repath(world, body, true);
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
    const double dx = wt->x - mob->position.x;
    const double dz = wt->z - mob->position.z;
    const double dy = wt->y - mob->position.y;
    const double distSqr = dx * dx + dy * dy + dz * dz;
    const double stopDistSqr = stopThresholdSqr();
    if (distSqr <= stopDistSqr) {
      mob->navigation().stop();
      brain_->eraseMemory(MemoryModuleType::WalkTarget);
      return;
    }
    const double movedTargetSqr =
        (wt->x - lastTarget_.x) * (wt->x - lastTarget_.x) +
        (wt->y - lastTarget_.y) * (wt->y - lastTarget_.y) +
        (wt->z - lastTarget_.z) * (wt->z - lastTarget_.z);
    if (mob->navigation().isDone() || movedTargetSqr >= 1.0) {
      repath(world, body, false);
    }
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

  double speedForActivity() const {
    if (!brain_)
      return kSpeedActive;
    if (brain_->isActive(Activity::Idle))
      return kSpeedIdle;
    if (brain_->isActive(Activity::Celebrate) &&
        brain_->hasMemoryValue(MemoryModuleType::Dancing)) {
      return kSpeedDancing;
    }
    return kSpeedActive;
  }

  double stopThresholdSqr() const {
    if (brain_ && brain_->isActive(Activity::AdmireItem))
      return 0.64;
    if (brain_ && brain_->isActive(Activity::Celebrate))
      return 4.0;
    return 1.0;
  }

  void repath(World &world, LivingEntity &body, bool force) {
    (void)force;
    auto *mob = dynamic_cast<Mob *>(&body);
    if (!mob)
      return;
    const auto wt = resolveWalkTarget();
    if (!wt.has_value())
      return;
    lastTarget_ = *wt;
    const double speed = speedForActivity();
    if (!mob->navigation().moveTo(world, wt->x, wt->y, wt->z, speed)) {
      mob->moveControl().setWantedPosition(wt->x, wt->y, wt->z, speed);
    }
  }

  Vec3 lastTarget_{};
};

class StopHoldingItemIfNoLongerAdmiringBehavior final : public Behavior {
public:
  StopHoldingItemIfNoLongerAdmiringBehavior()
      : Behavior({{MemoryModuleType::AdmiringItem, MemoryStatus::ValueAbsent}},
                 1, 1) {}

protected:
  bool checkExtraStartConditions(World &, LivingEntity &body) override {
    auto *piglin = dynamic_cast<Piglin *>(&body);
    if (!piglin)
      return false;
    const ItemStack &off = piglin->getItemBySlot(EquipmentSlot::OffHand);
    if (off.empty())
      return false;
    const Item *item = off.item();
    return !item || !item->blocksAttacks();
  }

  void start(World &world, LivingEntity &body, std::int64_t) override {
    if (auto *piglin = dynamic_cast<Piglin *>(&body)) {
      PiglinAi::stopHoldingOffHandItem(world, *piglin, true);
    }
  }
};

class StartAdmiringItemIfSeenBehavior final : public Behavior {
public:
  StartAdmiringItemIfSeenBehavior()
      : Behavior(
            {{MemoryModuleType::NearestVisibleWantedItem,
              MemoryStatus::ValuePresent},
             {MemoryModuleType::AdmiringItem, MemoryStatus::ValueAbsent},
             {MemoryModuleType::AdmiringDisabled, MemoryStatus::ValueAbsent},
             {MemoryModuleType::DisableWalkToAdmireItem,
              MemoryStatus::ValueAbsent}},
            1, 1) {}

protected:
  bool checkExtraStartConditions(World &, LivingEntity &) override {
    if (!brain_)
      return false;
    const auto itemEnt = getItemEntityFromMemory(
        *brain_, MemoryModuleType::NearestVisibleWantedItem);
    return itemEnt && PiglinAi::isLovedItem(itemEnt->item);
  }

  void start(World &, LivingEntity &, std::int64_t) override {
    if (brain_) {
      brain_->setMemoryWithExpiry(MemoryModuleType::AdmiringItem, true,
                                  kAdmireDuration);
    }
  }
};

class BabyAvoidNemesisBehavior final : public Behavior {
public:
  BabyAvoidNemesisBehavior()
      : Behavior({{MemoryModuleType::NearestVisibleNemesis,
                   MemoryStatus::ValuePresent},
                  {MemoryModuleType::AvoidTarget, MemoryStatus::ValueAbsent}},
                 1, 1) {}

protected:
  bool checkExtraStartConditions(World &, LivingEntity &body) override {
    const auto *piglin = dynamic_cast<const Piglin *>(&body);
    return piglin && piglin->isBaby();
  }

  void start(World &world, LivingEntity &, std::int64_t) override {
    if (!brain_)
      return;
    if (auto nemesis = brain_->getMemory(MemoryModuleType::NearestVisibleNemesis)) {
      brain_->setMemoryWithExpiry(MemoryModuleType::AvoidTarget, *nemesis,
                                  randomRangeSeconds(world.random, 5, 7));
    }
  }
};

class AvoidZombifiedBehavior final : public Behavior {
public:
  AvoidZombifiedBehavior()
      : Behavior({{MemoryModuleType::NearestVisibleZombified,
                   MemoryStatus::ValuePresent},
                  {MemoryModuleType::AvoidTarget, MemoryStatus::ValueAbsent}},
                 1, 1) {}

protected:
  bool checkExtraStartConditions(World &, LivingEntity &body) override {
    const auto *piglin = dynamic_cast<const Piglin *>(&body);
    return piglin && isNearZombified(*piglin);
  }

  void start(World &world, LivingEntity &, std::int64_t) override {
    if (!brain_)
      return;
    if (auto zombified =
            brain_->getMemory(MemoryModuleType::NearestVisibleZombified)) {
      brain_->setMemoryWithExpiry(MemoryModuleType::AvoidTarget, *zombified,
                                  randomRangeSeconds(world.random, 5, 7));
    }
  }
};

class StartCelebratingIfTargetDeadBehavior final : public Behavior {
public:
  StartCelebratingIfTargetDeadBehavior()
      : Behavior({{MemoryModuleType::AttackTarget, MemoryStatus::ValuePresent},
                  {MemoryModuleType::CelebrateLocation,
                   MemoryStatus::ValueAbsent}},
                 1, 1) {}

protected:
  bool checkExtraStartConditions(World &, LivingEntity &) override {
    if (!brain_)
      return false;
    auto target = getLivingFromMemory(*brain_, MemoryModuleType::AttackTarget);
    return target && target->isDeadOrDying();
  }

  void start(World &world, LivingEntity &, std::int64_t) override {
    if (!brain_)
      return;
    auto target = getLivingFromMemory(*brain_, MemoryModuleType::AttackTarget);
    if (!target)
      return;
    if (target->typeName() == "minecraft:hoglin" &&
        world.random.nextFloat() < 0.1f) {
      brain_->setMemoryWithExpiry(MemoryModuleType::Dancing, true,
                                  kCelebrationTime);
    }
    brain_->setMemoryWithExpiry(MemoryModuleType::CelebrateLocation,
                                target->blockPosition(), kCelebrationTime);
    brain_->eraseMemory(MemoryModuleType::AttackTarget);
    brain_->eraseMemory(MemoryModuleType::AngryAt);
  }
};

class StopBeingAngryIfTargetDeadBehavior final : public Behavior {
public:
  StopBeingAngryIfTargetDeadBehavior()
      : Behavior({{MemoryModuleType::AngryAt, MemoryStatus::ValuePresent}}, 1,
                 1) {}

protected:
  void start(World &world, LivingEntity &, std::int64_t) override {
    if (!brain_)
      return;
    auto angry =
        getLivingFromUuidMemory(world, *brain_, MemoryModuleType::AngryAt);
    if (!angry || angry->isDeadOrDying()) {
      brain_->eraseMemory(MemoryModuleType::AngryAt);
    }
  }
};

// ===========================================================================
// AdmireItem Behaviors
// ===========================================================================

class GoToWantedItemBehavior final : public Behavior {
public:
  GoToWantedItemBehavior()
      : Behavior(
            {{MemoryModuleType::NearestVisibleWantedItem,
              MemoryStatus::ValuePresent},
             {MemoryModuleType::ItemPickupCooldownTicks,
              MemoryStatus::ValueAbsent}},
            1, 1) {}

protected:
  bool checkExtraStartConditions(World &, LivingEntity &body) override {
    const auto *piglin = dynamic_cast<const Piglin *>(&body);
    if (!piglin || !piglin->canPickUpLoot() || !brain_)
      return false;
    if (!isNotHoldingLovedItemInOffHand(*piglin))
      return false;
    auto itemEnt = getItemEntityFromMemory(
        *brain_, MemoryModuleType::NearestVisibleWantedItem);
    return itemEnt &&
           itemEnt->distanceToSqr(*piglin) <
               static_cast<double>(kMaxDistanceToWalkToItem *
                                   kMaxDistanceToWalkToItem);
  }

  void start(World &, LivingEntity &, std::int64_t) override {
    if (!brain_)
      return;
    auto itemEnt = getItemEntityFromMemory(
        *brain_, MemoryModuleType::NearestVisibleWantedItem);
    if (!itemEnt)
      return;
    brain_->setMemory(MemoryModuleType::LookTarget,
                      std::weak_ptr<Entity>(itemEnt));
    brain_->setMemory(MemoryModuleType::WalkTarget, itemEnt->position);
  }
};

class StopAdmiringIfItemTooFarAwayBehavior final : public Behavior {
public:
  StopAdmiringIfItemTooFarAwayBehavior()
      : Behavior({{MemoryModuleType::AdmiringItem, MemoryStatus::ValuePresent}},
                 1, 1) {}

protected:
  bool checkExtraStartConditions(World &, LivingEntity &body) override {
    const auto *piglin = dynamic_cast<const Piglin *>(&body);
    if (!piglin || !piglin->getItemBySlot(EquipmentSlot::OffHand).empty() ||
        !brain_) {
      return false;
    }
    auto itemEnt = getItemEntityFromMemory(
        *brain_, MemoryModuleType::NearestVisibleWantedItem);
    return !itemEnt ||
           itemEnt->distanceToSqr(*piglin) >=
               static_cast<double>(kMaxDistanceToWalkToItem *
                                   kMaxDistanceToWalkToItem);
  }

  void start(World &, LivingEntity &, std::int64_t) override {
    if (brain_)
      brain_->eraseMemory(MemoryModuleType::AdmiringItem);
  }
};

class StopAdmiringIfTiredOfTryingToReachItemBehavior final : public Behavior {
public:
  StopAdmiringIfTiredOfTryingToReachItemBehavior()
      : Behavior({{MemoryModuleType::AdmiringItem, MemoryStatus::ValuePresent},
                  {MemoryModuleType::NearestVisibleWantedItem,
                   MemoryStatus::ValuePresent}},
                 1, 1) {}

protected:
  bool checkExtraStartConditions(World &, LivingEntity &body) override {
    const auto *piglin = dynamic_cast<const Piglin *>(&body);
    return piglin && piglin->getItemBySlot(EquipmentSlot::OffHand).empty();
  }

  void start(World &, LivingEntity &, std::int64_t) override {
    if (!brain_)
      return;
    const auto timeOpt =
        brain_->getMemoryAs<int>(MemoryModuleType::TimeTryingToReachAdmireItem);
    if (!timeOpt.has_value()) {
      brain_->setMemory(MemoryModuleType::TimeTryingToReachAdmireItem, 0);
    } else if (*timeOpt > kMaxTimeToWalkToItem) {
      brain_->eraseMemory(MemoryModuleType::AdmiringItem);
      brain_->eraseMemory(MemoryModuleType::TimeTryingToReachAdmireItem);
      brain_->setMemoryWithExpiry(MemoryModuleType::DisableWalkToAdmireItem,
                                  true, kDisableAdmireWalkDuration);
    } else {
      brain_->setMemory(MemoryModuleType::TimeTryingToReachAdmireItem,
                        *timeOpt + 1);
    }
  }
};

// ===========================================================================
// Fight Behaviors
// ===========================================================================

template <typename MobT>
class StopAttackingIfTargetInvalidBehavior final : public Behavior {
public:
  using TargetFinder = std::shared_ptr<LivingEntity> (*)(World &, const MobT &);

  explicit StopAttackingIfTargetInvalidBehavior(TargetFinder finder)
      : Behavior({{MemoryModuleType::AttackTarget, MemoryStatus::ValuePresent}},
                 1, 1),
        finder_(finder) {}

protected:
  bool checkExtraStartConditions(World &world, LivingEntity &body) override {
    const auto *typed = dynamic_cast<const MobT *>(&body);
    if (!typed || !brain_)
      return false;
    auto current = getLivingFromMemory(*brain_, MemoryModuleType::AttackTarget);
    if (!current || !isValidAttackableEntity(world, *typed, *current))
      return true;
    auto preferred = finder_(world, *typed);
    return !preferred || preferred.get() != current.get();
  }

  void start(World &, LivingEntity &, std::int64_t) override {
    if (brain_)
      brain_->eraseMemory(MemoryModuleType::AttackTarget);
  }

private:
  TargetFinder finder_;
};

class EraseAttackTargetIfNearZombifiedBehavior final : public Behavior {
public:
  EraseAttackTargetIfNearZombifiedBehavior()
      : Behavior({{MemoryModuleType::AttackTarget, MemoryStatus::ValuePresent}},
                 1, 1) {}

protected:
  bool checkExtraStartConditions(World &, LivingEntity &body) override {
    const auto *piglin = dynamic_cast<const Piglin *>(&body);
    return piglin && isNearZombified(*piglin);
  }

  void start(World &, LivingEntity &, std::int64_t) override {
    if (brain_)
      brain_->eraseMemory(MemoryModuleType::AttackTarget);
  }
};

class BackUpIfTooCloseBehavior final : public Behavior {
public:
  BackUpIfTooCloseBehavior()
      : Behavior({{MemoryModuleType::WalkTarget, MemoryStatus::ValueAbsent},
                  {MemoryModuleType::AttackTarget, MemoryStatus::ValuePresent}},
                 1, 1) {}

protected:
  bool checkExtraStartConditions(World &world, LivingEntity &body) override {
    if (!hasCrossbow(body) || !brain_)
      return false;
    auto target = getLivingFromMemory(*brain_, MemoryModuleType::AttackTarget);
    return target && body.distanceToSqr(*target) < 25.0 &&
           body.hasLineOfSight(world, *target);
  }

  void start(World &, LivingEntity &body, std::int64_t) override {
    auto *mob = dynamic_cast<Mob *>(&body);
    if (!mob || !brain_)
      return;
    auto target = getLivingFromMemory(*brain_, MemoryModuleType::AttackTarget);
    if (!target)
      return;
    brain_->setMemory(MemoryModuleType::LookTarget,
                      std::weak_ptr<Entity>(target));
    mob->moveControl().strafe(-kSpeedStrafeBack, 0.0f);
  }
};

class SetWalkTargetFromAttackTargetBehavior final : public Behavior {
public:
  SetWalkTargetFromAttackTargetBehavior()
      : Behavior({{MemoryModuleType::AttackTarget, MemoryStatus::ValuePresent}},
                 1, 1) {}

protected:
  void start(World &world, LivingEntity &body, std::int64_t) override {
    auto *mob = dynamic_cast<Mob *>(&body);
    if (!mob || !brain_)
      return;
    auto target = getLivingFromMemory(*brain_, MemoryModuleType::AttackTarget);
    if (!target)
      return;
    if (mob->hasLineOfSight(world, *target) &&
        isWithinAttackRange(*mob, *target)) {
      brain_->eraseMemory(MemoryModuleType::WalkTarget);
    } else {
      brain_->setMemory(MemoryModuleType::LookTarget,
                        std::weak_ptr<Entity>(target));
      brain_->setMemory(MemoryModuleType::WalkTarget, target->position);
    }
  }
};

class CrossbowAttackBehavior final : public Behavior {
public:
  CrossbowAttackBehavior()
      : Behavior({{MemoryModuleType::AttackTarget, MemoryStatus::ValuePresent}},
                 1200) {}

protected:
  bool checkExtraStartConditions(World &world, LivingEntity &body) override {
    auto *piglin = dynamic_cast<Piglin *>(&body);
    if (!piglin || !hasCrossbow(*piglin) || !brain_)
      return false;
    auto target = getLivingFromMemory(*brain_, MemoryModuleType::AttackTarget);
    return target && isValidAttackableEntity(world, *piglin, *target) &&
           piglin->hasLineOfSight(world, *target) &&
           piglin->distanceToSqr(*target) <=
               static_cast<double>(kCrossbowRange * kCrossbowRange);
  }

  bool canStillUse(World &world, LivingEntity &body, std::int64_t) override {
    return brain_ && brain_->isActive(Activity::Fight) &&
           brain_->hasMemoryValue(MemoryModuleType::AttackTarget) &&
           checkExtraStartConditions(world, body);
  }

  void tick(World &world, LivingEntity &body, std::int64_t) override {
    auto *piglin = dynamic_cast<Piglin *>(&body);
    if (!piglin || !brain_)
      return;
    auto target = getLivingFromMemory(*brain_, MemoryModuleType::AttackTarget);
    if (!target)
      return;
    brain_->setMemory(MemoryModuleType::LookTarget,
                      std::weak_ptr<Entity>(target));

    if (state_ == State::Uncharged) {
      state_ = State::Charging;
      chargeTicks_ = 0;
      piglin->setChargingCrossbow(true);
    } else if (state_ == State::Charging) {
      ++chargeTicks_;
      if (chargeTicks_ >= kCrossbowChargeTicks) {
        piglin->setChargingCrossbow(false);
        state_ = State::Charged;
        attackDelay_ = 20 + world.random.nextInt(20);
      }
    } else if (state_ == State::Charged) {
      if (--attackDelay_ <= 0) {
        state_ = State::ReadyToAttack;
      }
    } else if (state_ == State::ReadyToAttack) {
      piglin->performRangedAttack(world, *target, 1.0f);
      state_ = State::Uncharged;
    }
  }

  void stop(World &, LivingEntity &body, std::int64_t) override {
    if (auto *piglin = dynamic_cast<Piglin *>(&body)) {
      piglin->setChargingCrossbow(false);
    }
    state_ = State::Uncharged;
    chargeTicks_ = 0;
    attackDelay_ = 0;
  }

private:
  enum class State : std::uint8_t {
    Uncharged = 0,
    Charging,
    Charged,
    ReadyToAttack,
  };
  State state_ = State::Uncharged;
  int chargeTicks_ = 0;
  int attackDelay_ = 0;
};

class MeleeAttackBehavior final : public Behavior {
public:
  MeleeAttackBehavior()
      : Behavior(
            {{MemoryModuleType::AttackTarget, MemoryStatus::ValuePresent},
             {MemoryModuleType::AttackCoolingDown, MemoryStatus::ValueAbsent}},
            1, 1) {}

protected:
  bool checkExtraStartConditions(World &world, LivingEntity &body) override {
    auto *mob = dynamic_cast<Mob *>(&body);
    if (!mob || hasCrossbow(*mob) || !brain_)
      return false;
    auto target = getLivingFromMemory(*brain_, MemoryModuleType::AttackTarget);
    return target && isValidAttackableEntity(world, *mob, *target) &&
           mob->isWithinMeleeAttackRange(*target) &&
           mob->hasLineOfSight(world, *target);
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
    mob->doHurtTarget(world, *target);
    brain_->setMemoryWithExpiry(MemoryModuleType::AttackCoolingDown, true,
                                kMeleeAttackCooldown);
  }
};

class RememberIfHoglinWasKilledBehavior final : public Behavior {
public:
  RememberIfHoglinWasKilledBehavior()
      : Behavior({{MemoryModuleType::AttackTarget, MemoryStatus::ValuePresent}},
                 1, 1) {}

protected:
  bool checkExtraStartConditions(World &, LivingEntity &) override {
    if (!brain_)
      return false;
    auto target = getLivingFromMemory(*brain_, MemoryModuleType::AttackTarget);
    return target && target->typeName() == "minecraft:hoglin" &&
           target->isDeadOrDying();
  }

  void start(World &world, LivingEntity &body, std::int64_t) override {
    if (auto *piglin = dynamic_cast<AbstractPiglin *>(&body)) {
      PiglinAi::dontKillAnyMoreHoglinsForAWhile(*piglin, world.random);
    }
  }
};

// ===========================================================================
// Avoid / Celebrate / Idle Behaviors
// ===========================================================================

class AvoidRepellentBehavior final : public Behavior {
public:
  AvoidRepellentBehavior()
      : Behavior(
            {{MemoryModuleType::NearestRepellent, MemoryStatus::ValuePresent},
             {MemoryModuleType::WalkTarget, MemoryStatus::ValueAbsent}},
            1, 1) {}

protected:
  bool checkExtraStartConditions(World &, LivingEntity &body) override {
    if (!brain_)
      return false;
    const auto rep =
        brain_->getMemoryAs<Pos>(MemoryModuleType::NearestRepellent);
    if (!rep.has_value())
      return false;
    const Vec3 repCenter{static_cast<double>(rep->x) + 0.5,
                         static_cast<double>(rep->y),
                         static_cast<double>(rep->z) + 0.5};
    return body.distanceToSqr(repCenter) < 64.0;
  }

  void start(World &world, LivingEntity &body, std::int64_t) override {
    auto *mob = dynamic_cast<PathfinderMob *>(&body);
    if (!mob || !brain_)
      return;
    const auto rep =
        brain_->getMemoryAs<Pos>(MemoryModuleType::NearestRepellent);
    if (!rep.has_value())
      return;
    const Vec3 repVec{static_cast<double>(rep->x) + 0.5,
                      static_cast<double>(rep->y),
                      static_cast<double>(rep->z) + 0.5};
    if (const auto away =
            LandRandomPos::getPosAway(world, *mob, 16, 7, repVec)) {
      brain_->setMemory(MemoryModuleType::WalkTarget, *away);
    }
  }
};

class SetWalkTargetAwayFromEntityBehavior final : public Behavior {
public:
  SetWalkTargetAwayFromEntityBehavior()
      : Behavior({{MemoryModuleType::AvoidTarget, MemoryStatus::ValuePresent},
                  {MemoryModuleType::WalkTarget, MemoryStatus::ValueAbsent}},
                 1, 1) {}

protected:
  bool checkExtraStartConditions(World &, LivingEntity &body) override {
    if (!brain_)
      return false;
    auto avoid = getLivingFromMemory(*brain_, MemoryModuleType::AvoidTarget);
    return avoid && body.distanceToSqr(*avoid) < 144.0;
  }

  void start(World &world, LivingEntity &body, std::int64_t) override {
    auto *mob = dynamic_cast<PathfinderMob *>(&body);
    if (!mob || !brain_)
      return;
    auto avoid = getLivingFromMemory(*brain_, MemoryModuleType::AvoidTarget);
    if (!avoid)
      return;
    if (const auto away =
            LandRandomPos::getPosAway(world, *mob, 16, 7, avoid->position)) {
      brain_->setMemory(MemoryModuleType::WalkTarget, *away);
    }
  }
};

class EraseAvoidIfStoppedFleeingBehavior final : public Behavior {
public:
  EraseAvoidIfStoppedFleeingBehavior()
      : Behavior({{MemoryModuleType::AvoidTarget, MemoryStatus::ValuePresent}},
                 1, 1) {}

protected:
  bool checkExtraStartConditions(World &, LivingEntity &body) override {
    const auto *piglin = dynamic_cast<const Piglin *>(&body);
    if (!piglin || !brain_)
      return false;
    auto avoided = getLivingFromMemory(*brain_, MemoryModuleType::AvoidTarget);
    if (!avoided || !avoided->isAlive())
      return true;
    if (avoided->typeName() == "minecraft:hoglin")
      return !hoglinsOutnumberPiglins(*piglin);
    if (PiglinAi::isZombified(*avoided)) {
      auto nearestZ =
          getLivingFromMemory(*brain_, MemoryModuleType::NearestVisibleZombified);
      return !nearestZ || nearestZ.get() != avoided.get();
    }
    return false;
  }

  void start(World &, LivingEntity &, std::int64_t) override {
    if (brain_)
      brain_->eraseMemory(MemoryModuleType::AvoidTarget);
  }
};

template <typename MobT>
class StartAttackingBehavior final : public Behavior {
public:
  using TargetFinder = std::shared_ptr<LivingEntity> (*)(World &, const MobT &);

  StartAttackingBehavior(TargetFinder finder, bool (*canStart)(const MobT &) = nullptr)
      : Behavior({{MemoryModuleType::AttackTarget, MemoryStatus::ValueAbsent}},
                 1, 1),
        finder_(finder), canStart_(canStart) {}

protected:
  bool checkExtraStartConditions(World &world, LivingEntity &body) override {
    const auto *typed = dynamic_cast<const MobT *>(&body);
    if (!typed)
      return false;
    if (canStart_ && !canStart_(*typed))
      return false;
    return finder_(world, *typed) != nullptr;
  }

  void start(World &world, LivingEntity &body, std::int64_t) override {
    const auto *typed = dynamic_cast<const MobT *>(&body);
    if (!typed || !brain_)
      return;
    if (auto target = finder_(world, *typed)) {
      brain_->setMemory(MemoryModuleType::AttackTarget,
                        std::weak_ptr<Entity>(target));
      brain_->eraseMemory(MemoryModuleType::CantReachWalkTargetSince);
    }
  }

private:
  TargetFinder finder_;
  bool (*canStart_)(const MobT &);
};

class StartHuntingHoglinBehavior final : public Behavior {
public:
  StartHuntingHoglinBehavior()
      : Behavior(
            {{MemoryModuleType::NearestVisibleHuntableHoglin,
              MemoryStatus::ValuePresent},
             {MemoryModuleType::AngryAt, MemoryStatus::ValueAbsent},
             {MemoryModuleType::HuntedRecently, MemoryStatus::ValueAbsent}},
            1, 1) {}

protected:
  bool checkExtraStartConditions(World &, LivingEntity &body) override {
    const auto *piglin = dynamic_cast<const Piglin *>(&body);
    if (!piglin || !piglin->canHunt() || piglin->isBaby() || !brain_)
      return false;
    if (hoglinsOutnumberPiglins(*piglin))
      return false;
    const auto visiblePiglins =
        brain_->getMemoryAs<std::vector<std::weak_ptr<Entity>>>(
            MemoryModuleType::NearestVisibleAdultPiglins);
    if (visiblePiglins.has_value()) {
      for (const auto &wp : *visiblePiglins) {
        auto other = std::dynamic_pointer_cast<AbstractPiglin>(wp.lock());
        if (other && other->isAlive() &&
            other->brain().hasMemoryValue(MemoryModuleType::HuntedRecently)) {
          return false;
        }
      }
    }
    return true;
  }

  void start(World &world, LivingEntity &body, std::int64_t) override {
    auto *piglin = dynamic_cast<Piglin *>(&body);
    if (!piglin || !brain_)
      return;
    auto hoglin = getLivingFromMemory(
        *brain_, MemoryModuleType::NearestVisibleHuntableHoglin);
    if (!hoglin)
      return;
    PiglinAi::setAngerTarget(world, *piglin, *hoglin);
    PiglinAi::dontKillAnyMoreHoglinsForAWhile(*piglin, world.random);
    PiglinAi::broadcastAngerTarget(world, *piglin, *hoglin);
    const auto visiblePiglins =
        brain_->getMemoryAs<std::vector<std::weak_ptr<Entity>>>(
            MemoryModuleType::NearestVisibleAdultPiglins);
    if (visiblePiglins.has_value()) {
      for (const auto &wp : *visiblePiglins) {
        if (auto other = std::dynamic_pointer_cast<AbstractPiglin>(wp.lock());
            other && other->isAlive()) {
          PiglinAi::dontKillAnyMoreHoglinsForAWhile(*other, world.random);
        }
      }
    }
  }
};

class GoToCelebrateLocationBehavior final : public Behavior {
public:
  GoToCelebrateLocationBehavior()
      : Behavior(
            {{MemoryModuleType::CelebrateLocation, MemoryStatus::ValuePresent},
             {MemoryModuleType::WalkTarget, MemoryStatus::ValueAbsent}},
            1, 1) {}

protected:
  void start(World &, LivingEntity &body, std::int64_t) override {
    if (!brain_)
      return;
    const auto pos =
        brain_->getMemoryAs<Pos>(MemoryModuleType::CelebrateLocation);
    if (!pos.has_value())
      return;
    const Vec3 target{static_cast<double>(pos->x) + 0.5,
                      static_cast<double>(pos->y),
                      static_cast<double>(pos->z) + 0.5};
    const double closeDist =
        brain_->hasMemoryValue(MemoryModuleType::Dancing) ? 4.0 : 2.0;
    if (body.distanceToSqr(target) > closeDist * closeDist) {
      brain_->setMemory(MemoryModuleType::WalkTarget, target);
    }
  }
};

class IdleLookAndStrollBehavior final : public Behavior {
public:
  explicit IdleLookAndStrollBehavior(bool isBrute = false)
      : Behavior({}, 1, 1), isBrute_(isBrute) {}

protected:
  void start(World &world, LivingEntity &body, std::int64_t) override {
    auto *mob = dynamic_cast<PathfinderMob *>(&body);
    if (!mob || !brain_)
      return;
    if (!brain_->hasMemoryValue(MemoryModuleType::LookTarget)) {
      if (!isBrute_ && seesPlayerHoldingLovedItem(*brain_)) {
        if (auto holder = getLivingFromMemory(
                *brain_, MemoryModuleType::NearestPlayerHoldingWantedItem)) {
          if (mob->distanceToSqr(*holder) <= 196.0)
            brain_->setMemory(MemoryModuleType::LookTarget,
                              std::weak_ptr<Entity>(holder));
        }
      } else if (auto player = getLivingFromMemory(
                     *brain_, MemoryModuleType::NearestVisiblePlayer)) {
        if (mob->distanceToSqr(*player) <= 64.0)
          brain_->setMemory(MemoryModuleType::LookTarget,
                            std::weak_ptr<Entity>(player));
      }
    }
    if (!brain_->hasMemoryValue(MemoryModuleType::WalkTarget)) {
      if (isBrute_) {
        if (const auto home =
                brain_->getMemoryAs<Pos>(MemoryModuleType::Home)) {
          const Vec3 homeCenter{static_cast<double>(home->x) + 0.5,
                                static_cast<double>(home->y),
                                static_cast<double>(home->z) + 0.5};
          if (mob->distanceToSqr(homeCenter) > 100.0 * 100.0) {
            if (const auto towards = DefaultRandomPos::getPosTowards(
                    world, *mob, 10, 7, homeCenter, 1.57)) {
              brain_->setMemory(MemoryModuleType::WalkTarget, *towards);
              return;
            }
          }
        }
      }
      if (world.random.nextInt(40) == 0) {
        if (const auto stroll = LandRandomPos::getPos(world, *mob, 10, 7)) {
          brain_->setMemory(MemoryModuleType::WalkTarget, *stroll);
        }
      }
    }
  }

private:
  bool isBrute_ = false;
};

} // namespace

// ===========================================================================
// PiglinSpecificSensor & PiglinBruteSpecificSensor
// ===========================================================================

PiglinSpecificSensor::PiglinSpecificSensor(int scanRate) : Sensor(scanRate) {}

std::vector<MemoryModuleType> PiglinSpecificSensor::requiredMemories() const {
  return {
      MemoryModuleType::NearestVisibleLivingEntities,
      MemoryModuleType::NearestLivingEntities,
      MemoryModuleType::NearestVisibleNemesis,
      MemoryModuleType::NearestTargetablePlayerNotWearingGold,
      MemoryModuleType::NearestPlayerHoldingWantedItem,
      MemoryModuleType::NearestVisibleHuntableHoglin,
      MemoryModuleType::NearestVisibleBabyHoglin,
      MemoryModuleType::NearestVisibleAdultPiglins,
      MemoryModuleType::NearbyAdultPiglins,
      MemoryModuleType::VisibleAdultPiglinCount,
      MemoryModuleType::VisibleAdultHoglinCount,
      MemoryModuleType::NearestVisibleZombified,
      MemoryModuleType::NearestVisibleWantedItem,
      MemoryModuleType::NearestRepellent,
  };
}

void PiglinSpecificSensor::doTick(World &world, LivingEntity &body) {
  Brain *b = brain();
  if (!b)
    return;

  // 1. Nearest repellent within +/-8 XZ, +/-4 Y.
  const Pos center = body.blockPosition();
  std::optional<Pos> bestRepellent;
  double bestRepDistSqr = std::numeric_limits<double>::max();
  for (int dy = -4; dy <= 4; ++dy) {
    for (int dx = -8; dx <= 8; ++dx) {
      for (int dz = -8; dz <= 8; ++dz) {
        const Pos p{center.x + dx, center.y + dy, center.z + dz};
        if (!world.isLoaded(p))
          continue;
        if (isPiglinRepellent(world, world.getBlock(p))) {
          const double dSqr = static_cast<double>(dx * dx + dy * dy + dz * dz);
          if (dSqr < bestRepDistSqr) {
            bestRepDistSqr = dSqr;
            bestRepellent = p;
          }
        }
      }
    }
  }
  if (bestRepellent.has_value())
    b->setMemory(MemoryModuleType::NearestRepellent, *bestRepellent);
  else
    b->eraseMemory(MemoryModuleType::NearestRepellent);

  // 2. Scan nearby living entities (via lazy NearestVisibleLivingEntities when
  // available, falling back to 16-block spatial query before first scan).
  std::shared_ptr<Entity> nemesis;
  std::shared_ptr<Entity> huntableHoglin;
  std::shared_ptr<Entity> babyHoglin;
  std::shared_ptr<Entity> zombified;
  std::shared_ptr<Entity> playerNotWearingGold;
  std::shared_ptr<Entity> playerHoldingWantedItem;
  int visibleAdultHoglinCount = 0;
  std::vector<std::weak_ptr<Entity>> visibleAdultPiglins;
  std::vector<std::weak_ptr<Entity>> nearbyAdultPiglins;

  const auto needsVisibilityCheck = [&](const Entity &e) -> bool {
    if (dynamic_cast<const Hoglin *>(&e) != nullptr)
      return true;
    if (const auto *ap = dynamic_cast<const AbstractPiglin *>(&e))
      return ap->isAdult();
    if (const auto *player = dynamic_cast<const ServerPlayer *>(&e)) {
      return (!playerNotWearingGold &&
              !PiglinAi::isWearingSafeArmor(*player) &&
              body.canAttack(world, *player)) ||
             (!playerHoldingWantedItem && !player->spectator &&
              PiglinAi::isPlayerHoldingLovedItem(*player));
    }
    if (!nemesis && (e.typeName() == "minecraft:wither_skeleton" ||
                     e.typeName() == "minecraft:wither")) {
      return true;
    }
    return !zombified && PiglinAi::isZombified(e);
  };

  const auto classifyVisible = [&](const std::shared_ptr<Entity> &sp) {
    if (const auto *hoglin = dynamic_cast<const Hoglin *>(sp.get())) {
      if (hoglin->isBaby() && !babyHoglin) {
        babyHoglin = sp;
      } else if (!hoglin->isBaby()) {
        ++visibleAdultHoglinCount;
        if (!huntableHoglin && hoglin->canBeHunted())
          huntableHoglin = sp;
      }
    } else if (const auto *ap = dynamic_cast<const AbstractPiglin *>(sp.get())) {
      if (ap->isAdult())
        visibleAdultPiglins.emplace_back(sp);
    } else if (const auto *player =
                   dynamic_cast<const ServerPlayer *>(sp.get())) {
      if (!playerNotWearingGold && !PiglinAi::isWearingSafeArmor(*player) &&
          body.canAttack(world, *player)) {
        playerNotWearingGold = sp;
      }
      if (!playerHoldingWantedItem && !player->spectator &&
          PiglinAi::isPlayerHoldingLovedItem(*player)) {
        playerHoldingWantedItem = sp;
      }
    } else if (!nemesis && (sp->typeName() == "minecraft:wither_skeleton" ||
                            sp->typeName() == "minecraft:wither")) {
      nemesis = sp;
    } else if (!zombified && PiglinAi::isZombified(*sp)) {
      zombified = sp;
    }
  };

  if (const auto visible = b->nearestVisibleLivingEntities()) {
    nearbyAdultPiglins = PiglinAi::findNearbyAdultPiglins(*b);
    visible->forEachVisible(world, body, needsVisibilityCheck, classifyVisible);
  } else {
    const Aabb entityBox = body.boundingBox().inflate(16.0);
    std::vector<std::shared_ptr<Entity>> nearbyLiving;
    for (Entity *e : world.entitiesIn(entityBox)) {
      if (!e || e == &body || e->isRemoved() || !e->isLiving() ||
          !e->isAlive()) {
        continue;
      }
      if (auto sp = e->weak_from_this().lock())
        nearbyLiving.push_back(std::move(sp));
    }
    std::sort(nearbyLiving.begin(), nearbyLiving.end(),
              [&body](const std::shared_ptr<Entity> &a,
                      const std::shared_ptr<Entity> &c) {
                return body.distanceToSqr(*a) < body.distanceToSqr(*c);
              });

    for (const auto &sp : nearbyLiving) {
      if (const auto *ap = dynamic_cast<const AbstractPiglin *>(sp.get())) {
        if (ap->isAdult())
          nearbyAdultPiglins.emplace_back(sp);
      }
      if (needsVisibilityCheck(*sp) && body.hasLineOfSight(world, *sp))
        classifyVisible(sp);
    }
  }

  auto setOrErase = [b](MemoryModuleType m, const std::shared_ptr<Entity> &e) {
    if (e)
      b->setMemory(m, std::weak_ptr<Entity>(e));
    else
      b->eraseMemory(m);
  };

  setOrErase(MemoryModuleType::NearestVisibleNemesis, nemesis);
  setOrErase(MemoryModuleType::NearestVisibleHuntableHoglin, huntableHoglin);
  setOrErase(MemoryModuleType::NearestVisibleBabyHoglin, babyHoglin);
  setOrErase(MemoryModuleType::NearestVisibleZombified, zombified);
  setOrErase(MemoryModuleType::NearestTargetablePlayerNotWearingGold,
             playerNotWearingGold);
  setOrErase(MemoryModuleType::NearestPlayerHoldingWantedItem,
             playerHoldingWantedItem);

  if (nearbyAdultPiglins.empty())
    b->eraseMemory(MemoryModuleType::NearbyAdultPiglins);
  else
    b->setMemory(MemoryModuleType::NearbyAdultPiglins,
                 std::move(nearbyAdultPiglins));

  b->setMemory(MemoryModuleType::VisibleAdultPiglinCount,
               static_cast<int>(visibleAdultPiglins.size()));
  b->setMemory(MemoryModuleType::VisibleAdultHoglinCount,
               visibleAdultHoglinCount);
  if (visibleAdultPiglins.empty())
    b->eraseMemory(MemoryModuleType::NearestVisibleAdultPiglins);
  else
    b->setMemory(MemoryModuleType::NearestVisibleAdultPiglins,
                 std::move(visibleAdultPiglins));

  // 3. Nearest visible wanted ItemEntity within 8 blocks.
  const auto *piglinBody = dynamic_cast<const Piglin *>(&body);
  std::shared_ptr<Entity> bestItem;
  if (piglinBody) {
    const Aabb itemBox = body.boundingBox().inflate(32.0, 16.0, 32.0);
    double bestItemDistSqr = 32.0 * 32.0;
    for (Entity *e : world.entitiesIn(itemBox)) {
      if (!e || e->isRemoved() || !e->isItemEntity())
        continue;
      auto *itemEnt = static_cast<ItemEntity *>(e);
      if (itemEnt->item.empty())
        continue;
      const double dSqr = body.distanceToSqr(*itemEnt);
      if (dSqr >= bestItemDistSqr)
        continue;
      if (!piglinBody->wantsToPickUp(world, itemEnt->item))
        continue;
      if (!body.hasLineOfSight(world, *itemEnt))
        continue;
      if (auto sp = e->weak_from_this().lock()) {
        bestItemDistSqr = dSqr;
        bestItem = std::move(sp);
      }
    }
  }
  setOrErase(MemoryModuleType::NearestVisibleWantedItem, bestItem);
}

PiglinBruteSpecificSensor::PiglinBruteSpecificSensor(int scanRate)
    : Sensor(scanRate) {}

std::vector<MemoryModuleType>
PiglinBruteSpecificSensor::requiredMemories() const {
  return {MemoryModuleType::NearestVisibleLivingEntities,
          MemoryModuleType::NearestLivingEntities,
          MemoryModuleType::NearestVisibleNemesis,
          MemoryModuleType::NearbyAdultPiglins};
}

void PiglinBruteSpecificSensor::doTick(World &world, LivingEntity &body) {
  Brain *b = brain();
  if (!b)
    return;
  std::shared_ptr<Entity> nemesis;
  std::vector<std::weak_ptr<Entity>> nearbyAdultPiglins;
  if (const auto visible = b->nearestVisibleLivingEntities()) {
    nearbyAdultPiglins = PiglinAi::findNearbyAdultPiglins(*b);
    nemesis = visible->findClosest(world, body, [](const Entity &e) {
      return e.typeName() == "minecraft:wither_skeleton" ||
             e.typeName() == "minecraft:wither";
    });
  } else {
    const Aabb box = body.boundingBox().inflate(12.0);
    std::vector<std::shared_ptr<Entity>> nearbyLiving;
    for (Entity *e : world.entitiesIn(box)) {
      if (!e || e == &body || e->isRemoved() || !e->isLiving() ||
          !e->isAlive()) {
        continue;
      }
      if (auto sp = e->weak_from_this().lock())
        nearbyLiving.push_back(std::move(sp));
    }
    std::sort(nearbyLiving.begin(), nearbyLiving.end(),
              [&body](const std::shared_ptr<Entity> &a,
                      const std::shared_ptr<Entity> &c) {
                return body.distanceToSqr(*a) < body.distanceToSqr(*c);
              });

    for (const auto &sp : nearbyLiving) {
      if (const auto *ap = dynamic_cast<const AbstractPiglin *>(sp.get())) {
        if (ap->isAdult())
          nearbyAdultPiglins.emplace_back(sp);
      }
      if (!nemesis && (sp->typeName() == "minecraft:wither_skeleton" ||
                       sp->typeName() == "minecraft:wither") &&
          body.hasLineOfSight(world, *sp)) {
        nemesis = sp;
      }
    }
  }
  if (nemesis)
    b->setMemory(MemoryModuleType::NearestVisibleNemesis,
                 std::weak_ptr<Entity>(nemesis));
  else
    b->eraseMemory(MemoryModuleType::NearestVisibleNemesis);

  if (nearbyAdultPiglins.empty())
    b->eraseMemory(MemoryModuleType::NearbyAdultPiglins);
  else
    b->setMemory(MemoryModuleType::NearbyAdultPiglins,
                 std::move(nearbyAdultPiglins));
}

// ===========================================================================
// PiglinAi
// ===========================================================================

void PiglinAi::initBrain(Piglin &piglin, Brain &brain) {
  Random *rng = &piglin.getRandom();
  brain.registerMemory(MemoryModuleType::UniversalAnger);
  brain.registerMemory(MemoryModuleType::AteRecently);
  brain.registerMemory(MemoryModuleType::HuntedRecently);
  brain.registerMemory(MemoryModuleType::AngryAt);
  brain.registerMemory(MemoryModuleType::AdmiringItem);
  brain.registerMemory(MemoryModuleType::AdmiringDisabled);
  brain.registerMemory(MemoryModuleType::TimeTryingToReachAdmireItem);
  brain.registerMemory(MemoryModuleType::DisableWalkToAdmireItem);
  brain.registerMemory(MemoryModuleType::CelebrateLocation);
  brain.registerMemory(MemoryModuleType::Dancing);
  brain.registerMemory(MemoryModuleType::AttackTarget);
  brain.registerMemory(MemoryModuleType::AttackCoolingDown);
  brain.registerMemory(MemoryModuleType::AvoidTarget);
  brain.registerMemory(MemoryModuleType::WalkTarget);
  brain.registerMemory(MemoryModuleType::LookTarget);
  brain.registerMemory(MemoryModuleType::CantReachWalkTargetSince);
  brain.registerMemory(MemoryModuleType::ItemPickupCooldownTicks);
  brain.registerMemory(MemoryModuleType::RideTarget);

  brain.addSensor(std::make_unique<NearestLivingEntitiesSensor>(10), rng);
  brain.addSensor(std::make_unique<PlayerSensor>(10), rng);
  brain.addSensor(std::make_unique<HurtBySensor>(5), rng);
  brain.addSensor(std::make_unique<PiglinSpecificSensor>(10), rng);

  brain.setCoreActivities({Activity::Core});
  brain.setDefaultActivity(Activity::Idle);

  // Core
  {
    std::vector<std::pair<int, std::unique_ptr<Behavior>>> list;
    list.emplace_back(0, std::make_unique<LookAtTargetSink>());
    list.emplace_back(1, std::make_unique<MoveToTargetSink>());
    list.emplace_back(0, std::make_unique<BabyAvoidNemesisBehavior>());
    list.emplace_back(0, std::make_unique<AvoidZombifiedBehavior>());
    list.emplace_back(
        0, std::make_unique<StopHoldingItemIfNoLongerAdmiringBehavior>());
    list.emplace_back(0, std::make_unique<StartAdmiringItemIfSeenBehavior>());
    list.emplace_back(0,
                      std::make_unique<StartCelebratingIfTargetDeadBehavior>());
    list.emplace_back(0, std::make_unique<StopBeingAngryIfTargetDeadBehavior>());
    brain.addActivity(Activity::Core, std::move(list));
  }

  // Idle
  {
    std::vector<std::pair<int, std::unique_ptr<Behavior>>> list;
    list.emplace_back(
        10, std::make_unique<StartAttackingBehavior<Piglin>>(
                &findValidPiglinAttackTarget,
                [](const Piglin &p) { return p.isAdult(); }));
    list.emplace_back(10, std::make_unique<StartHuntingHoglinBehavior>());
    list.emplace_back(10, std::make_unique<AvoidRepellentBehavior>());
    list.emplace_back(10, std::make_unique<IdleLookAndStrollBehavior>(false));
    brain.addActivity(Activity::Idle, std::move(list));
  }

  // AdmireItem
  {
    std::vector<std::pair<int, std::unique_ptr<Behavior>>> list;
    list.emplace_back(10, std::make_unique<GoToWantedItemBehavior>());
    list.emplace_back(10,
                      std::make_unique<StopAdmiringIfItemTooFarAwayBehavior>());
    list.emplace_back(
        10,
        std::make_unique<StopAdmiringIfTiredOfTryingToReachItemBehavior>());
    brain.addActivity(
        Activity::AdmireItem, std::move(list),
        {{MemoryModuleType::AdmiringItem, MemoryStatus::ValuePresent}});
  }

  // Fight
  {
    std::vector<std::pair<int, std::unique_ptr<Behavior>>> list;
    list.emplace_back(
        10, std::make_unique<StopAttackingIfTargetInvalidBehavior<Piglin>>(
                &findValidPiglinAttackTarget));
    list.emplace_back(10, std::make_unique<BackUpIfTooCloseBehavior>());
    list.emplace_back(
        10, std::make_unique<SetWalkTargetFromAttackTargetBehavior>());
    list.emplace_back(10, std::make_unique<CrossbowAttackBehavior>());
    list.emplace_back(10, std::make_unique<MeleeAttackBehavior>());
    list.emplace_back(10,
                      std::make_unique<RememberIfHoglinWasKilledBehavior>());
    list.emplace_back(
        10, std::make_unique<EraseAttackTargetIfNearZombifiedBehavior>());
    brain.addActivity(
        Activity::Fight, std::move(list),
        {{MemoryModuleType::AttackTarget, MemoryStatus::ValuePresent}},
        {MemoryModuleType::AttackTarget});
  }

  // Avoid
  {
    std::vector<std::pair<int, std::unique_ptr<Behavior>>> list;
    list.emplace_back(
        10, std::make_unique<SetWalkTargetAwayFromEntityBehavior>());
    list.emplace_back(10, std::make_unique<IdleLookAndStrollBehavior>(false));
    list.emplace_back(
        10, std::make_unique<EraseAvoidIfStoppedFleeingBehavior>());
    brain.addActivity(
        Activity::Avoid, std::move(list),
        {{MemoryModuleType::AvoidTarget, MemoryStatus::ValuePresent}},
        {MemoryModuleType::AvoidTarget});
  }

  // Celebrate
  {
    std::vector<std::pair<int, std::unique_ptr<Behavior>>> list;
    list.emplace_back(10, std::make_unique<AvoidRepellentBehavior>());
    list.emplace_back(
        10, std::make_unique<StartAttackingBehavior<Piglin>>(
                &findValidPiglinAttackTarget,
                [](const Piglin &p) { return p.isAdult(); }));
    list.emplace_back(10, std::make_unique<GoToCelebrateLocationBehavior>());
    brain.addActivity(
        Activity::Celebrate, std::move(list),
        {{MemoryModuleType::CelebrateLocation, MemoryStatus::ValuePresent}});
  }

  brain.useDefaultActivity();
}

void PiglinAi::initMemories(Piglin &body, Random &random) {
  body.ensureAiInitialized();
  dontKillAnyMoreHoglinsForAWhile(body, random);
}

void PiglinAi::updateActivity(Piglin &body) {
  static constexpr std::array<Activity, 5> kPiglinActivities{
      Activity::AdmireItem, Activity::Fight, Activity::Avoid,
      Activity::Celebrate, Activity::Idle};
  Brain &b = body.brain();
  b.setActiveActivityToFirstValid(kPiglinActivities);
  auto target = body.getAttackTargetFromBrain();
  body.setTarget(target);
  body.setAggressive(target != nullptr);
  if (body.isBaby() && body.isPassenger()) {
    if (auto v = body.getVehicle()) {
      if (const auto *mob = dynamic_cast<const Mob *>(v.get());
          mob && mob->isBaby() && !b.hasMemoryValue(MemoryModuleType::RideTarget)) {
        body.stopRiding();
      }
    }
  }
  if (!b.hasMemoryValue(MemoryModuleType::CelebrateLocation))
    b.eraseMemory(MemoryModuleType::Dancing);
  body.setDancing(b.hasMemoryValue(MemoryModuleType::Dancing));
}

bool PiglinAi::isIdle(const AbstractPiglin &body) {
  return body.brain().isActive(Activity::Idle);
}

bool PiglinAi::isAdmiringItem(const Piglin &body) {
  return body.brain().hasMemoryValue(MemoryModuleType::AdmiringItem);
}

bool PiglinAi::isAdmiringDisabled(const Piglin &body) {
  return body.brain().hasMemoryValue(MemoryModuleType::AdmiringDisabled);
}

bool PiglinAi::isLovedItem(const ItemStack &stack) {
  return isPiglinLoved(stack);
}

bool PiglinAi::isWearingSafeArmor(const LivingEntity &entity) {
  return isWearingGold(entity);
}

bool PiglinAi::isPlayerHoldingLovedItem(const LivingEntity &entity) {
  if (!entity.isPlayer())
    return false;
  return isLovedItem(entity.getItemBySlot(EquipmentSlot::MainHand)) ||
         isLovedItem(entity.getItemBySlot(EquipmentSlot::OffHand));
}

bool PiglinAi::isZombified(const Entity &entity) {
  return entity.typeName() == "minecraft:zombified_piglin" ||
         entity.typeName() == "minecraft:zoglin";
}

bool PiglinAi::wantsToPickup(const Piglin &body, const ItemStack &stack) {
  if (stack.empty())
    return false;
  if (body.isBaby() &&
      itemHasTag(stack.id(), "minecraft:ignored_by_piglin_babies")
          .value_or(false)) {
    return false;
  }
  if (itemHasTag(stack.id(), "minecraft:piglin_repellents").value_or(false))
    return false;
  if (isAdmiringDisabled(body) &&
      body.brain().hasMemoryValue(MemoryModuleType::AttackTarget)) {
    return false;
  }
  if (isPiglinBarterCurrency(stack))
    return isNotHoldingLovedItemInOffHand(body);

  const bool hasSpace = body.canAddToInventory(stack);
  if (stack.is(Items::GOLD_NUGGET))
    return hasSpace;
  if (isPiglinFood(stack))
    return !hasEatenRecently(body) && hasSpace;
  if (!isLovedItem(stack)) {
    const Item *item = stack.item();
    if (!item)
      return false;
    for (EquipmentSlot slot : {EquipmentSlot::Head, EquipmentSlot::Chest,
                               EquipmentSlot::Legs, EquipmentSlot::Feet,
                               EquipmentSlot::MainHand}) {
      if ((slot == EquipmentSlot::Head &&
           item->equipSlot() == EquipSlotKind::Head) ||
          (slot == EquipmentSlot::Chest &&
           item->equipSlot() == EquipSlotKind::Chest) ||
          (slot == EquipmentSlot::Legs &&
           item->equipSlot() == EquipSlotKind::Legs) ||
          (slot == EquipmentSlot::Feet &&
           item->equipSlot() == EquipSlotKind::Feet) ||
          (slot == EquipmentSlot::MainHand && isPiglinWeaponItem(*item))) {
        return body.canReplaceCurrentItem(stack, body.getItemBySlot(slot),
                                          slot);
      }
    }
    return false;
  }
  return isNotHoldingLovedItemInOffHand(body) && hasSpace;
}

bool PiglinAi::mobInteract(World &world, Piglin &body, ServerPlayer &player,
                           bool offhand) {
  if (!body.isAlive() || body.isNoAi() || !body.isAdult())
    return false;
  if (isAdmiringDisabled(body) || isAdmiringItem(body))
    return false;
  const EquipmentSlot hand =
      offhand ? EquipmentSlot::OffHand : EquipmentSlot::MainHand;
  const ItemStack held = player.getItemBySlot(hand);
  if (!isPiglinBarterCurrency(held))
    return false;

  ItemStack taken = held;
  taken.count = 1;
  if (!player.creative) {
    ItemStack next = held;
    --next.count;
    player.setItemSlot(hand, next.count > 0 ? std::move(next) : ItemStack{});
  }
  holdInOffhand(world, body, taken);
  body.brain().setMemoryWithExpiry(MemoryModuleType::AdmiringItem, true,
                                   kAdmireDuration);
  body.brain().eraseMemory(MemoryModuleType::WalkTarget);
  body.navigation().stop();
  updateActivity(body);
  return true;
}

void PiglinAi::pickUpItem(World &world, Piglin &body, ItemEntity &itemEntity) {
#ifdef TUFF_PLUGIN_LOADER
  plugin::Action pickup(world, &body, TP_PICKUP);
  if (pickup) {
    pickup.pos = itemEntity.blockPosition();
    pickup.text = itemEntity.item.id();
    pickup.data = body.typeName();
    pickup.value = itemEntity.item.count;
    if (!pickup.allow())
      return;
  }
#endif
  itemEntity.notifyPickup(world, body);
  body.brain().eraseMemory(MemoryModuleType::WalkTarget);
  body.navigation().stop();
  ItemStack taken;
  if (itemEntity.item.is(Items::GOLD_NUGGET)) {
    taken = itemEntity.item;
    if (world.observers().entityTakenObserver)
      world.observers().entityTakenObserver(body.id, itemEntity.id, taken.count);
    itemEntity.discard();
  } else {
    taken = itemEntity.item;
    taken.count = 1;
    if (world.observers().entityTakenObserver)
      world.observers().entityTakenObserver(body.id, itemEntity.id, 1);
    --itemEntity.item.count;
    if (itemEntity.item.count <= 0)
      itemEntity.discard();
    else
      itemEntity.syncDataFields();
  }

  if (isLovedItem(taken)) {
    body.brain().eraseMemory(MemoryModuleType::TimeTryingToReachAdmireItem);
    holdInOffhand(world, body, taken);
    body.brain().setMemoryWithExpiry(MemoryModuleType::AdmiringItem, true,
                                     kAdmireDuration);
  } else if (isPiglinFood(taken) && !hasEatenRecently(body)) {
    body.brain().setMemoryWithExpiry(MemoryModuleType::AteRecently, true,
                                     kEatCooldown);
  } else {
    const ItemStack equipped = body.equipItemIfPossible(world, taken);
    if (equipped.empty())
      putInInventory(world, body, taken);
  }
#ifdef TUFF_PLUGIN_LOADER
  if (pickup) {
    pickup.flags = itemEntity.isRemoved() ? 0u : static_cast<uint32_t>(itemEntity.item.count);
    pickup.value -= pickup.flags;
    pickup.finish(pickup.value > 0);
  }
#endif
}

void PiglinAi::stopHoldingOffHandItem(World &world, Piglin &body,
                                      bool barteringEnabled) {
  const ItemStack stack = body.getItemBySlot(EquipmentSlot::OffHand);
  if (stack.empty())
    return;
  body.setItemSlot(EquipmentSlot::OffHand, ItemStack{});
  if (body.isAdult()) {
    const bool barterCurrency = isPiglinBarterCurrency(stack);
    if (barteringEnabled && barterCurrency) {
      throwItems(world, body, rollPiglinBarterLoot(world, &body));
    } else if (!barterCurrency) {
      const ItemStack equipped = body.equipItemIfPossible(world, stack);
      if (equipped.empty())
        putInInventory(world, body, stack);
    }
  } else {
    const ItemStack equipped = body.equipItemIfPossible(world, stack);
    if (equipped.empty()) {
      const ItemStack mainHand = body.getItemBySlot(EquipmentSlot::MainHand);
      if (!mainHand.empty()) {
        if (isLovedItem(mainHand))
          putInInventory(world, body, mainHand);
        else
          throwItems(world, body, {mainHand});
      }
      body.setItemSlot(EquipmentSlot::MainHand, stack);
    }
  }
}

void PiglinAi::cancelAdmiring(World &world, Piglin &body) {
  if (isAdmiringItem(body) &&
      !body.getItemBySlot(EquipmentSlot::OffHand).empty()) {
    const ItemStack off = body.getItemBySlot(EquipmentSlot::OffHand);
    auto drop = std::make_shared<ItemEntity>(world, body.position, off);
    drop->pickupDelay = 10;
    world.addEntity(std::move(drop));
    body.setItemSlot(EquipmentSlot::OffHand, ItemStack{});
  }
  body.brain().eraseMemory(MemoryModuleType::AdmiringItem);
}

void PiglinAi::wasHurtBy(World &world, Piglin &body, LivingEntity &attacker) {
  if (attacker.typeName() == "minecraft:piglin")
    return;

  if (isHoldingItemInOffHand(body))
    stopHoldingOffHandItem(world, body, false);

  Brain &b = body.brain();
  b.eraseMemory(MemoryModuleType::CelebrateLocation);
  b.eraseMemory(MemoryModuleType::Dancing);
  b.eraseMemory(MemoryModuleType::AdmiringItem);
  if (attacker.isPlayer())
    b.setMemoryWithExpiry(MemoryModuleType::AdmiringDisabled, true, 400);

  if (const auto avoid =
          getLivingFromMemory(b, MemoryModuleType::AvoidTarget)) {
    if (avoid->typeName() != attacker.typeName())
      b.eraseMemory(MemoryModuleType::AvoidTarget);
  }

  if (body.isBaby()) {
    b.setMemoryWithExpiry(
        MemoryModuleType::AvoidTarget,
        std::weak_ptr<Entity>(attacker.weak_from_this().lock()), 100);
    if (isValidAttackableEntity(world, body, attacker))
      broadcastAngerTarget(world, body, attacker);
  } else if (attacker.typeName() == "minecraft:hoglin" &&
             hoglinsOutnumberPiglins(body)) {
    setAvoidTargetAndDontHunt(body, world, attacker);
    broadcastRetreat(body, world, attacker);
  } else {
    maybeRetaliate(world, body, attacker);
  }
  updateActivity(body);
}

void PiglinAi::maybeRetaliate(World &world, AbstractPiglin &body,
                              LivingEntity &attacker) {
  if (body.brain().isActive(Activity::Avoid) &&
      attacker.typeName() == "minecraft:zombified_piglin") {
    return;
  }
  if (!isValidAttackableEntity(world, body, attacker))
    return;
  if (attacker.typeName() == "minecraft:piglin")
    return;
  setAngerTarget(world, body, attacker);
  broadcastAngerTarget(world, body, attacker);
}

void PiglinAi::setAngerTarget(World &world, AbstractPiglin &body,
                              LivingEntity &target) {
  if (!isValidAttackableEntity(world, body, target))
    return;
  Brain &b = body.brain();
  b.eraseMemory(MemoryModuleType::CantReachWalkTargetSince);
  b.setMemoryWithExpiry(MemoryModuleType::AngryAt, target.uuid, kAngerDuration);
  if (target.isPlayer() && world.rules.universalAnger) {
    b.setMemoryWithExpiry(MemoryModuleType::UniversalAnger, true,
                          kAngerDuration);
  }
  if (auto shared = std::dynamic_pointer_cast<LivingEntity>(
          target.weak_from_this().lock())) {
    b.setMemory(MemoryModuleType::AttackTarget, std::weak_ptr<Entity>(shared));
    body.setTarget(shared);
    body.setAggressive(true);
  }
  if (target.typeName() == "minecraft:hoglin" && body.canHunt())
    dontKillAnyMoreHoglinsForAWhile(body, world.random);
}

void PiglinAi::broadcastAngerTarget(World &world, AbstractPiglin &body,
                                    LivingEntity &target) {
  const auto nearby = body.brain().getMemoryAs<std::vector<std::weak_ptr<Entity>>>(
      MemoryModuleType::NearbyAdultPiglins);
  if (!nearby.has_value())
    return;
  const auto *hoglin = dynamic_cast<const Hoglin *>(&target);
  for (const auto &wp : *nearby) {
    auto other = std::dynamic_pointer_cast<AbstractPiglin>(wp.lock());
    if (!other || other.get() == &body || !other->isAlive())
      continue;
    if (hoglin && (!other->canHunt() || !hoglin->canBeHunted()))
      continue;
    setAngerTargetIfCloser(world, *other, target);
    if (auto *p = dynamic_cast<Piglin *>(other.get()))
      updateActivity(*p);
    else if (auto *pb = dynamic_cast<PiglinBrute *>(other.get()))
      PiglinBruteAi::updateActivity(*pb);
  }
}

void PiglinAi::angerNearbyPiglins(World &world, ServerPlayer &player,
                                    bool onlyIfCanSee) {
  if (player.creative || player.spectator ||
      world.difficulty == Difficulty::Peaceful) {
    return;
  }
  const Aabb search = player.boundingBox().inflate(16.0);
  for (Entity *e : world.entitiesIn(search)) {
    auto *piglin = dynamic_cast<Piglin *>(e);
    if (!piglin || piglin->isRemoved() || !piglin->isAlive() ||
        !piglin->isAdult()) {
      continue;
    }
    if (isAdmiringItem(*piglin) || !isIdle(*piglin))
      continue;
    if (onlyIfCanSee && !piglin->hasLineOfSight(world, player))
      continue;
    piglin->ensureAiInitialized();
    auto nearest = world.rules.universalAnger
                       ? getPlayerFromMemory(
                             piglin->brain(),
                             MemoryModuleType::NearestVisibleAttackablePlayer)
                       : nullptr;
    if (nearest && isValidAttackableEntity(world, *piglin, *nearest)) {
      setAngerTarget(world, *piglin, *nearest);
    } else {
      setAngerTarget(world, *piglin, player);
    }
    updateActivity(*piglin);
  }
}

void PiglinAi::dontKillAnyMoreHoglinsForAWhile(AbstractPiglin &body,
                                               Random &random) {
  body.brain().setMemoryWithExpiry(MemoryModuleType::HuntedRecently, true,
                                   randomRangeSeconds(random, 30, 120));
}

std::vector<std::weak_ptr<Entity>>
PiglinAi::findNearbyAdultPiglins(const Brain &brain) {
  std::vector<std::weak_ptr<Entity>> result;
  const auto nearby = brain.getMemoryAs<std::vector<std::weak_ptr<Entity>>>(
      MemoryModuleType::NearestLivingEntities);
  if (!nearby.has_value())
    return result;
  for (const auto &wp : *nearby) {
    if (auto ap = std::dynamic_pointer_cast<AbstractPiglin>(wp.lock());
        ap && ap->isAdult()) {
      result.emplace_back(ap);
    }
  }
  return result;
}

// ===========================================================================
// PiglinBruteAi
// ===========================================================================

void PiglinBruteAi::initBrain(PiglinBrute &brute, Brain &brain) {
  Random *rng = &brute.getRandom();
  brain.registerMemory(MemoryModuleType::Home);
  brain.registerMemory(MemoryModuleType::AngryAt);
  brain.registerMemory(MemoryModuleType::AttackTarget);
  brain.registerMemory(MemoryModuleType::AttackCoolingDown);
  brain.registerMemory(MemoryModuleType::WalkTarget);
  brain.registerMemory(MemoryModuleType::LookTarget);
  brain.registerMemory(MemoryModuleType::CantReachWalkTargetSince);

  brain.addSensor(std::make_unique<NearestLivingEntitiesSensor>(10), rng);
  brain.addSensor(std::make_unique<PlayerSensor>(10), rng);
  brain.addSensor(std::make_unique<HurtBySensor>(5), rng);
  brain.addSensor(std::make_unique<PiglinBruteSpecificSensor>(10), rng);

  brain.setCoreActivities({Activity::Core});
  brain.setDefaultActivity(Activity::Idle);

  {
    std::vector<std::pair<int, std::unique_ptr<Behavior>>> list;
    list.emplace_back(0, std::make_unique<LookAtTargetSink>());
    list.emplace_back(1, std::make_unique<MoveToTargetSink>());
    list.emplace_back(0, std::make_unique<StopBeingAngryIfTargetDeadBehavior>());
    brain.addActivity(Activity::Core, std::move(list));
  }

  {
    std::vector<std::pair<int, std::unique_ptr<Behavior>>> list;
    list.emplace_back(
        10, std::make_unique<StartAttackingBehavior<PiglinBrute>>(
                &findValidBruteAttackTarget));
    list.emplace_back(10, std::make_unique<IdleLookAndStrollBehavior>(true));
    brain.addActivity(Activity::Idle, std::move(list));
  }

  {
    std::vector<std::pair<int, std::unique_ptr<Behavior>>> list;
    list.emplace_back(
        10,
        std::make_unique<StopAttackingIfTargetInvalidBehavior<PiglinBrute>>(
            &findValidBruteAttackTarget));
    list.emplace_back(
        10, std::make_unique<SetWalkTargetFromAttackTargetBehavior>());
    list.emplace_back(10, std::make_unique<MeleeAttackBehavior>());
    brain.addActivity(
        Activity::Fight, std::move(list),
        {{MemoryModuleType::AttackTarget, MemoryStatus::ValuePresent}},
        {MemoryModuleType::AttackTarget});
  }

  brain.useDefaultActivity();
}

void PiglinBruteAi::initMemories(PiglinBrute &body) {
  body.ensureAiInitialized();
  body.brain().setMemory(MemoryModuleType::Home, body.blockPosition());
}

void PiglinBruteAi::updateActivity(PiglinBrute &body) {
  static constexpr std::array<Activity, 2> kBruteActivities{Activity::Fight,
                                                            Activity::Idle};
  body.brain().setActiveActivityToFirstValid(kBruteActivities);
  auto target = body.getAttackTargetFromBrain();
  body.setTarget(target);
  body.setAggressive(target != nullptr);
}

void PiglinBruteAi::wasHurtBy(World &world, PiglinBrute &body,
                              LivingEntity &attacker) {
  if (dynamic_cast<const AbstractPiglin *>(&attacker) != nullptr)
    return;
  PiglinAi::maybeRetaliate(world, body, attacker);
  updateActivity(body);
}

void PiglinBruteAi::setAngerTarget(PiglinBrute &body, LivingEntity &target) {
  body.brain().eraseMemory(MemoryModuleType::CantReachWalkTargetSince);
  body.brain().setMemoryWithExpiry(MemoryModuleType::AngryAt, target.uuid,
                                   kAngerDuration);
  if (auto shared = std::dynamic_pointer_cast<LivingEntity>(
          target.weak_from_this().lock())) {
    body.brain().setMemory(MemoryModuleType::AttackTarget,
                           std::weak_ptr<Entity>(shared));
    body.setTarget(shared);
    body.setAggressive(true);
  }
}

} // namespace tuff
