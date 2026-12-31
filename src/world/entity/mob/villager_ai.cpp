#include "tuff/world/entity/mob/villager.hpp"
#include "tuff/world/entity/mob/villager.hpp"
#include "tuff/world/block/block.hpp"
#include "tuff/world/entity/ai/util/random_pos.hpp"
#include "tuff/world/entity/item/item_entity.hpp"
#include "tuff/world/entity/player.hpp"
#include "tuff/world/item/item.hpp"
#include "tuff/world/item/item_tags.hpp"
#include "tuff/world/level/gameevent/game_event.hpp"
#include "tuff/world/level/world.hpp"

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

constexpr float kPanicSpeedModifier = 0.75f;
constexpr float kWalkSpeedModifier = 0.5f;
constexpr float kStrollSpeedModifier = 0.4f;
constexpr int kPoiSearchRadius = 48;

double distSqrToBlockCenter(const Vec3 &pos, Pos blockPos) noexcept {
  const double dx = pos.x - (static_cast<double>(blockPos.x) + 0.5);
  const double dy = pos.y - (static_cast<double>(blockPos.y) + 0.5);
  const double dz = pos.z - (static_cast<double>(blockPos.z) + 0.5);
  return dx * dx + dy * dy + dz * dz;
}

bool closerToCenterThan(Pos blockPos, const Vec3 &pos, double distance) noexcept {
  return distSqrToBlockCenter(pos, blockPos) < distance * distance;
}

int manhattanDistance(Pos a, Pos b) noexcept {
  return std::abs(a.x - b.x) + std::abs(a.y - b.y) + std::abs(a.z - b.z);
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

std::shared_ptr<Villager> getVillagerFromMemory(const Brain &brain,
                                                MemoryModuleType type) {
  auto living = getLivingFromMemory(brain, type);
  if (!living)
    return nullptr;
  return std::dynamic_pointer_cast<Villager>(living);
}

void throwItemTowards(World &world, LivingEntity &thrower,
                      const ItemStack &stack, const Vec3 &targetPos) {
  if (stack.empty())
    return;
  const double yHand = thrower.eyePosition().y - 0.3;
  Vec3 vec = targetPos - thrower.position;
  const double lenSqr = vec.lengthSqr();
  if (lenSqr > 1.0e-7) {
    vec = vec * (0.3 / std::sqrt(lenSqr));
  } else {
    vec = Vec3{0.0, 0.3, 0.0};
  }
  auto itemEnt = std::make_shared<ItemEntity>(
      world, Vec3{thrower.position.x, yHand, thrower.position.z}, stack, vec);
  itemEnt->setThrower(&thrower);
  itemEnt->pickupDelay = 10;
  world.addEntity(std::move(itemEnt));
}

void lockGazeAndWalkToEachOther(Villager &self, Villager &other,
                                float speedModifier, int closeEnoughDist = 2) {
  (void)speedModifier;
  const double closeSq = static_cast<double>(closeEnoughDist * closeEnoughDist);
  const bool needWalk = self.distanceToSqr(other) > closeSq;
  if (auto otherSp = other.weak_from_this().lock()) {
    self.brain().setMemory(MemoryModuleType::LookTarget,
                           std::weak_ptr<Entity>(otherSp));
    if (needWalk) {
      self.brain().setMemory(MemoryModuleType::WalkTarget,
                             std::weak_ptr<Entity>(otherSp));
    }
  }
  if (auto selfSp = self.weak_from_this().lock()) {
    other.brain().setMemory(MemoryModuleType::LookTarget,
                            std::weak_ptr<Entity>(selfSp));
    if (needWalk) {
      other.brain().setMemory(MemoryModuleType::WalkTarget,
                              std::weak_ptr<Entity>(selfSp));
    }
  }
}

bool isMatureCrop(const BlockState &state) {
  const Block &b = state.block();
  const int age = static_cast<int>(propertyValue(state, PropertyKind::Age, 0));
  if (&b == &Blocks::WHEAT || &b == &Blocks::CARROTS ||
      &b == &Blocks::POTATOES) {
    return age >= 7;
  }
  if (&b == &Blocks::BEETROOTS) {
    return age >= 3;
  }
  return false;
}

bool isCropBlock(const Block &b) {
  return &b == &Blocks::WHEAT || &b == &Blocks::CARROTS ||
         &b == &Blocks::POTATOES || &b == &Blocks::BEETROOTS;
}

std::optional<BlockState> cropBlockForSeed(std::string_view itemId) {
  if (itemId == "minecraft:wheat_seeds")
    return Blocks::WHEAT.defaultState();
  if (itemId == "minecraft:carrot")
    return Blocks::CARROTS.defaultState();
  if (itemId == "minecraft:potato")
    return Blocks::POTATOES.defaultState();
  if (itemId == "minecraft:beetroot_seeds")
    return Blocks::BEETROOTS.defaultState();
  return std::nullopt;
}

// ===========================================================================
// Villager Brain Sensors
// ===========================================================================

class NearestLivingEntitiesSensor final : public Sensor {
public:
  explicit NearestLivingEntitiesSensor(int scanRate = kDefaultScanRate)
      : Sensor(scanRate) {}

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
  explicit PlayerSensor(int scanRate = kDefaultScanRate) : Sensor(scanRate) {}

  std::vector<MemoryModuleType> requiredMemories() const override {
    return {MemoryModuleType::NearestPlayers,
            MemoryModuleType::NearestVisiblePlayer};
  }

  void doTick(World &world, LivingEntity &body) override {
    Brain *b = brain();
    if (!b)
      return;
    const double maxDist = 16.0;
    const double maxDistSqr = maxDist * maxDist;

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
    std::shared_ptr<ServerPlayer> firstVisible;
    for (const auto &sp : players) {
      nearWeak.emplace_back(sp);
      if (!firstVisible && body.hasLineOfSight(world, *sp))
        firstVisible = sp;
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
  }
};

class NearestItemSensor final : public Sensor {
public:
  explicit NearestItemSensor(int scanRate = kDefaultScanRate)
      : Sensor(scanRate) {}

  std::vector<MemoryModuleType> requiredMemories() const override {
    return {MemoryModuleType::NearestVisibleWantedItem};
  }

  void doTick(World &world, LivingEntity &body) override {
    Brain *b = brain();
    auto *villager = dynamic_cast<Villager *>(&body);
    if (!b || !villager)
      return;
    const Aabb box = body.boundingBox().inflate(32.0, 16.0, 32.0);
    std::shared_ptr<Entity> bestItem;
    double bestDistSqr = 32.0 * 32.0;

    for (Entity *e : world.entitiesIn(box)) {
      if (!e || e->isRemoved() || !e->isItemEntity())
        continue;
      auto *itemEnt = static_cast<ItemEntity *>(e);
      if (itemEnt->item.empty() || itemEnt->pickupDelay != 0)
        continue;
      if (!villager->wantsToPickUp(world, itemEnt->item))
        continue;
      const double dSqr = body.distanceToSqr(*e);
      if (dSqr < bestDistSqr && body.hasLineOfSight(world, *e)) {
        if (auto sp = e->weak_from_this().lock()) {
          bestDistSqr = dSqr;
          bestItem = std::move(sp);
        }
      }
    }

    if (bestItem) {
      b->setMemory(MemoryModuleType::NearestVisibleWantedItem,
                   std::weak_ptr<Entity>(bestItem));
    } else {
      b->eraseMemory(MemoryModuleType::NearestVisibleWantedItem);
    }
  }
};

class HurtBySensor final : public Sensor {
public:
  explicit HurtBySensor(int scanRate = kDefaultScanRate) : Sensor(scanRate) {}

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
    if (auto existing = getLivingFromMemory(*b, MemoryModuleType::HurtByEntity)) {
      if (!existing->isAlive())
        b->eraseMemory(MemoryModuleType::HurtByEntity);
    } else {
      b->eraseMemory(MemoryModuleType::HurtByEntity);
    }
  }
};

// ===========================================================================
// Core Behaviors
// ===========================================================================

class SwimBehavior final : public Behavior {
public:
  explicit SwimBehavior(float chance = 0.8f)
      : Behavior({}, 60, 60), chance_(chance) {}

protected:
  bool checkExtraStartConditions(World &, LivingEntity &body) override {
    return (body.isInWater() &&
            body.fluidHeight(false) > body.getFluidJumpThreshold()) ||
           body.isInLava();
  }

  bool canStillUse(World &world, LivingEntity &body, std::int64_t) override {
    return checkExtraStartConditions(world, body);
  }

  void tick(World &world, LivingEntity &body, std::int64_t) override {
    if (auto *mob = dynamic_cast<Mob *>(&body)) {
      if (world.random.nextFloat() < chance_) {
        mob->jumpControl().jump();
      }
    }
  }

private:
  float chance_;
};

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

  // WorkAtPoi writes a block look target. Keeping it after timeout
  // permanently blocks both HarvestFarmland and UseBonemeal.
  void stop(World &, LivingEntity &, std::int64_t) override {
    brain_->eraseMemory(MemoryModuleType::LookTarget);
  }

  void tick(World &, LivingEntity &body, std::int64_t) override {
    auto *mob = dynamic_cast<Mob *>(&body);
    if (!mob || !brain_)
      return;
    if (auto targetEntity =
            getLivingFromMemory(*brain_, MemoryModuleType::LookTarget)) {
      mob->lookControl().setLookAt(*targetEntity, 30.0f, 30.0f);
    } else if (const auto optWp = brain_->getMemoryAs<std::weak_ptr<Entity>>(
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
  bool checkExtraStartConditions(World &world, LivingEntity &body) override {
    if (body.isSleeping())
      return false;
    if (remainingCooldown_ > 0) {
      --remainingCooldown_;
      return false;
    }
    const auto wt = resolveWalkTarget();
    if (!wt.has_value()) {
      if (brain_)
        brain_->eraseMemory(MemoryModuleType::WalkTarget);
      return false;
    }
    const double dx = wt->x - body.position.x;
    const double dy = wt->y - body.position.y;
    const double dz = wt->z - body.position.z;
    if (dx * dx + dy * dy + dz * dz <= stopThresholdSqr()) {
      if (brain_) {
        brain_->eraseMemory(MemoryModuleType::WalkTarget);
        brain_->eraseMemory(MemoryModuleType::CantReachWalkTargetSince);
      }
      return false;
    }
    if (!tryComputePath(world, body, *wt)) {
      if (brain_)
        brain_->eraseMemory(MemoryModuleType::WalkTarget);
      return false;
    }
    lastTarget_ = *wt;
    return true;
  }

  bool canStillUse(World &, LivingEntity &body, std::int64_t) override {
    auto *mob = dynamic_cast<Mob *>(&body);
    if (!mob || body.isSleeping() || !brain_ ||
        mob->navigation().getPath() == nullptr) {
      return false;
    }
    if (!brain_->hasMemoryValue(MemoryModuleType::WalkTarget))
      return false;
    if (mob->navigation().isDone())
      return false;
    const auto wt = resolveWalkTarget();
    if (!wt.has_value())
      return false;
    const double dx = wt->x - body.position.x;
    const double dy = wt->y - body.position.y;
    const double dz = wt->z - body.position.z;
    return dx * dx + dy * dy + dz * dz > stopThresholdSqr();
  }

  void start(World &world, LivingEntity &body, std::int64_t) override {
    if (auto *mob = dynamic_cast<Mob *>(&body); mob && computedPath_) {
      mob->navigation().moveTo(world, std::move(computedPath_),
                               speedForActivity());
    }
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
    const double dy = wt->y - mob->position.y;
    const double dz = wt->z - mob->position.z;
    const double distSqr = dx * dx + dy * dy + dz * dz;
    if (distSqr <= stopThresholdSqr()) {
      mob->navigation().stop();
      brain_->eraseMemory(MemoryModuleType::WalkTarget);
      brain_->eraseMemory(MemoryModuleType::CantReachWalkTargetSince);
      return;
    }
    const double movedSqr =
        (wt->x - lastTarget_.x) * (wt->x - lastTarget_.x) +
        (wt->y - lastTarget_.y) * (wt->y - lastTarget_.y) +
        (wt->z - lastTarget_.z) * (wt->z - lastTarget_.z);
    if (movedSqr > 4.0 && tryComputePath(world, body, *wt)) {
      lastTarget_ = *wt;
      start(world, body, world.gameTime());
    }
  }

  void stop(World &world, LivingEntity &body, std::int64_t) override {
    auto *mob = dynamic_cast<Mob *>(&body);
    if (mob && brain_ && brain_->hasMemoryValue(MemoryModuleType::WalkTarget) &&
        mob->navigation().isStuck()) {
      remainingCooldown_ = world.random.nextInt(40);
    }
    if (mob)
      mob->navigation().stop();
    if (brain_)
      brain_->eraseMemory(MemoryModuleType::WalkTarget);
    computedPath_.reset();
  }

private:
  std::optional<Vec3> resolveWalkTarget() const {
    if (!brain_)
      return std::nullopt;
    if (const auto v = brain_->getMemoryAs<Vec3>(MemoryModuleType::WalkTarget))
      return v;
    if (const auto p = brain_->getMemoryAs<Pos>(MemoryModuleType::WalkTarget))
      return Vec3{static_cast<double>(p->x) + 0.5,
                  static_cast<double>(p->y) + 0.5,
                  static_cast<double>(p->z) + 0.5};
    if (const auto wp = brain_->getMemoryAs<std::weak_ptr<Entity>>(
            MemoryModuleType::WalkTarget)) {
      if (auto ent = wp->lock(); ent && !ent->isRemoved())
        return ent->position;
    }
    return std::nullopt;
  }

  double speedForActivity() const {
    if (!brain_)
      return kWalkSpeedModifier;
    if (brain_->isActive(Activity::Panic))
      return kPanicSpeedModifier;
    return kWalkSpeedModifier;
  }

  double stopThresholdSqr() const {
    if (!brain_)
      return 1.0;
    if (brain_->hasMemoryValue(MemoryModuleType::BreedTarget) ||
        brain_->hasMemoryValue(MemoryModuleType::InteractTarget)) {
      return 4.0;
    }
    if (brain_->isActive(Activity::Meet))
      return 36.0;
    if (brain_->isActive(Activity::Work))
      return 1.73 * 1.73;
    if (brain_->isActive(Activity::Rest))
      return 2.25;
    if (brain_->getMemoryAs<Pos>(MemoryModuleType::WalkTarget).has_value())
      return 2.25;
    return 1.0;
  }

  bool tryComputePath(World &world, LivingEntity &body, const Vec3 &wt) {
    auto *mob = dynamic_cast<Mob *>(&body);
    if (!mob || !brain_)
      return false;
    std::unique_ptr<Path> path;
    if (const auto p = brain_->getMemoryAs<Pos>(MemoryModuleType::WalkTarget)) {
      const int acc = brain_->isActive(Activity::Meet) ? 6 : 0;
      path = mob->navigation().createPath(world, std::vector<Pos>{*p}, acc);
    } else {
      path = mob->navigation().createPath(world, wt.x, wt.y, wt.z, 0);
    }

    const bool canReach = path && path->canReach();
    if (canReach) {
      brain_->eraseMemory(MemoryModuleType::CantReachWalkTargetSince);
    } else if (!brain_->hasMemoryValue(
                   MemoryModuleType::CantReachWalkTargetSince)) {
      brain_->setMemory(MemoryModuleType::CantReachWalkTargetSince,
                        world.gameTime());
    }

    if (path) {
      computedPath_ = std::move(path);
      return true;
    }

    if (auto *pm = dynamic_cast<PathfinderMob *>(&body)) {
      if (const auto partial = DefaultRandomPos::getPosTowards(
              world, *pm, 10, 7, wt, 1.5707963)) {
        computedPath_ = mob->navigation().createPath(
            world, partial->x, partial->y, partial->z, 0);
        return computedPath_ != nullptr;
      }
    }
    computedPath_.reset();
    return false;
  }

  Vec3 lastTarget_{};
  int remainingCooldown_ = 0;
  std::unique_ptr<Path> computedPath_;
};

class VillagerPanicTrigger final : public Behavior {
public:
  VillagerPanicTrigger() : Behavior({}, 60, 60) {}

protected:
  bool checkExtraStartConditions(World &, LivingEntity &body) override {
    if (!brain_)
      return false;
    (void)body;
    return brain_->hasMemoryValue(MemoryModuleType::HurtBy) ||
           brain_->hasMemoryValue(MemoryModuleType::NearestHostile);
  }

  bool canStillUse(World &, LivingEntity &, std::int64_t) override {
    return brain_ && (brain_->hasMemoryValue(MemoryModuleType::HurtBy) ||
                      brain_->hasMemoryValue(MemoryModuleType::NearestHostile));
  }

  void start(World &world, LivingEntity &body, std::int64_t) override {
    auto *villager = dynamic_cast<Villager *>(&body);
    if (!villager || !brain_)
      return;
    if (villager->isSleeping()) {
      villager->stopSleeping(world);
    }
    if (!brain_->isActive(Activity::Panic)) {
      villager->navigation().stop();
      brain_->eraseMemory(MemoryModuleType::WalkTarget);
      brain_->eraseMemory(MemoryModuleType::LookTarget);
      brain_->eraseMemory(MemoryModuleType::BreedTarget);
      brain_->eraseMemory(MemoryModuleType::InteractTarget);
    }
    brain_->setActiveActivityIfPossible(Activity::Panic);
  }

  void tick(World &world, LivingEntity &body, std::int64_t timestamp) override {
    if (auto *villager = dynamic_cast<Villager *>(&body)) {
      if (timestamp % 100 == 0) {
        villager->spawnGolemIfNeeded(world, timestamp,
                                     Villager::kGolemNeededPanic);
      }
    }
  }
};

class WakeUpBehavior final : public Behavior {
public:
  WakeUpBehavior() : Behavior({}, 1, 1) {}

protected:
  bool checkExtraStartConditions(World &, LivingEntity &body) override {
    return brain_ && !brain_->isActive(Activity::Rest) && body.isSleeping();
  }

  void start(World &world, LivingEntity &body, std::int64_t) override {
    if (auto *villager = dynamic_cast<Villager *>(&body)) {
      villager->stopSleeping(world);
    } else {
      body.stopSleeping();
    }
  }
};

class ValidateNearbyPoiBehavior final : public Behavior {
public:
  ValidateNearbyPoiBehavior() : Behavior({}, 1, 1) {}

protected:
  bool checkExtraStartConditions(World &, LivingEntity &) override {
    return true;
  }

  void start(World &world, LivingEntity &body, std::int64_t) override {
    if (auto *villager = dynamic_cast<Villager *>(&body)) {
      villager->validatePois(world);
    }
  }
};

class PoiCompetitorScanBehavior final : public Behavior {
public:
  PoiCompetitorScanBehavior()
      : Behavior(
            {{MemoryModuleType::JobSite, MemoryStatus::ValuePresent},
             {MemoryModuleType::NearestLivingEntities,
              MemoryStatus::ValuePresent}},
            1, 1) {}

protected:
  void start(World &world, LivingEntity &body, std::int64_t) override {
    auto *villager = dynamic_cast<Villager *>(&body);
    if (!villager || !brain_)
      return;
    const auto jobPosOpt =
        villagerPoiInWorld(*brain_, MemoryModuleType::JobSite, world);
    const auto livingOpt =
        brain_->getMemoryAs<std::vector<std::weak_ptr<Entity>>>(
            MemoryModuleType::NearestLivingEntities);
    if (!jobPosOpt.has_value() || !livingOpt.has_value())
      return;

    const PoiTypeId poiType =
        world.pois().getType({jobPosOpt->x, jobPosOpt->y, jobPosOpt->z});
    if (poiType == PoiTypeId::None)
      return;

    Villager *winner = villager;
    for (const auto &wp : *livingOpt) {
      auto locked = wp.lock();
      auto *other = dynamic_cast<Villager *>(locked.get());
      if (!other || other == villager || !other->isAlive())
        continue;
      const auto otherJob =
          villagerPoiInWorld(other->brain(), MemoryModuleType::JobSite, world);
      if (!otherJob.has_value() || *otherJob != *jobPosOpt)
        continue;
      if (poiForProfession(other->profession()) != poiType)
        continue;

      if (winner->getVillagerXp() >= other->getVillagerXp()) {
        other->brain().eraseMemory(MemoryModuleType::JobSite);
      } else {
        winner->brain().eraseMemory(MemoryModuleType::JobSite);
        winner = other;
      }
    }
  }
};

class LookAndFollowTradingPlayerSink final : public Behavior {
public:
  LookAndFollowTradingPlayerSink() : Behavior({}, 60, 60) {}

protected:
  bool checkExtraStartConditions(World &, LivingEntity &body) override {
    auto *villager = dynamic_cast<Villager *>(&body);
    if (!villager || !villager->isAlive() || villager->isInWater() ||
        !villager->isTrading()) {
      return false;
    }
    auto tp = villager->getTradingPlayer();
    return tp && villager->distanceToSqr(*tp) <= 16.0;
  }

  bool canStillUse(World &world, LivingEntity &body, std::int64_t) override {
    return checkExtraStartConditions(world, body);
  }

  void start(World &, LivingEntity &body, std::int64_t) override {
    followPlayer(body);
  }

  void tick(World &, LivingEntity &body, std::int64_t) override {
    followPlayer(body);
  }

  void stop(World &, LivingEntity &, std::int64_t) override {
    if (brain_) {
      brain_->eraseMemory(MemoryModuleType::WalkTarget);
      brain_->eraseMemory(MemoryModuleType::LookTarget);
    }
  }

private:
  void followPlayer(LivingEntity &body) {
    auto *villager = dynamic_cast<Villager *>(&body);
    if (!villager || !brain_)
      return;
    if (auto tp = villager->getTradingPlayer()) {
      std::weak_ptr<Entity> wp(tp);
      brain_->setMemory(MemoryModuleType::WalkTarget, wp);
      brain_->setMemory(MemoryModuleType::LookTarget, wp);
    }
  }
};

class GoToWantedItemBehavior final : public Behavior {
public:
  explicit GoToWantedItemBehavior(float speedModifier = kWalkSpeedModifier,
                                  int maxDist = 4)
      : Behavior({{MemoryModuleType::NearestVisibleWantedItem,
                   MemoryStatus::ValuePresent},
                  {MemoryModuleType::WalkTarget, MemoryStatus::ValueAbsent}},
                 1, 1),
        speed_(speedModifier), maxDist_(maxDist) {}

protected:
  bool checkExtraStartConditions(World &, LivingEntity &body) override {
    if (!brain_ || body.isSleeping())
      return false;
    auto *mob = dynamic_cast<Mob *>(&body);
    if (!mob || !mob->canPickUpLoot())
      return false;
    const auto item = getItemEntityFromMemory(
        *brain_, MemoryModuleType::NearestVisibleWantedItem);
    return item && item->distanceToSqr(body) <=
                       static_cast<double>(maxDist_ * maxDist_);
  }

  void start(World &, LivingEntity &, std::int64_t) override {
    (void)speed_;
    if (!brain_)
      return;
    if (const auto item = getItemEntityFromMemory(
            *brain_, MemoryModuleType::NearestVisibleWantedItem)) {
      std::weak_ptr<Entity> wp(item);
      brain_->setMemory(MemoryModuleType::LookTarget, wp);
      brain_->setMemory(MemoryModuleType::WalkTarget, wp);
    }
  }

private:
  float speed_;
  int maxDist_;
};

class AcquirePoiBehavior final : public Behavior {
public:
  enum class Kind : std::uint8_t {
    Home,
    JobSite,
    MeetingPoint,
  };

  explicit AcquirePoiBehavior(Kind kind)
      : Behavior(entryConditionFor(kind), 1, 1), kind_(kind) {}

protected:
  bool checkExtraStartConditions(World &world, LivingEntity &body) override {
    auto *villager = dynamic_cast<Villager *>(&body);
    if (!villager || !brain_)
      return false;
    if (kind_ == Kind::JobSite) {
      if (villager->isBaby())
        return false;
      if (brain_->hasMemoryValue(MemoryModuleType::JobSite))
        return false;
      if (VillagerAi::acquirableJobSiteMask(villager->profession()) == 0)
        return false;
    } else if (kind_ == Kind::MeetingPoint) {
      if (villager->isBaby())
        return false;
    }
    const std::int64_t now = world.gameTime();
    if (!scheduleInitialized_) {
      scheduleInitialized_ = true;
      nextScheduledStart_ = now + 1 + world.random.nextInt(20);
      return false;
    }
    if (now < nextScheduledStart_)
      return false;
    nextScheduledStart_ = now + 20 + world.random.nextInt(20);
    return true;
  }

  void start(World &world, LivingEntity &body, std::int64_t timestamp) override {
    auto *villager = dynamic_cast<Villager *>(&body);
    if (!villager || !brain_)
      return;

    std::uint32_t mask = 0;
    MemoryModuleType targetSlot = MemoryModuleType::Home;
    if (kind_ == Kind::Home) {
      mask = poiTypeMask(PoiTypeId::Home);
      targetSlot = MemoryModuleType::Home;
    } else if (kind_ == Kind::MeetingPoint) {
      mask = poiTypeMask(PoiTypeId::Meeting);
      targetSlot = MemoryModuleType::MeetingPoint;
    } else {
      mask = VillagerAi::acquirableJobSiteMask(villager->profession());
      targetSlot = MemoryModuleType::PotentialJobSite;
    }
    if (mask == 0)
      return;

    // Purge stale retry entries (> 400 ticks).
    for (auto it = retryCache_.begin(); it != retryCache_.end();) {
      if (timestamp - it->second.lastAttempt >= 400)
        it = retryCache_.erase(it);
      else
        ++it;
    }

    const Pos origin = villager->blockPosition();
    const PoiPos center{origin.x, origin.y, origin.z};
    std::vector<PoiMatch> matches;
    world.pois().collectInRange(center, kPoiSearchRadius, mask,
                                PoiOccupancy::HasSpace, matches);
    if (matches.empty())
      return;

    std::sort(matches.begin(), matches.end(),
              [&origin](const PoiMatch &a, const PoiMatch &b) {
                const auto dist = [&origin](const PoiPos &p) {
                  const std::int64_t dx = p.x - origin.x;
                  const std::int64_t dy = p.y - origin.y;
                  const std::int64_t dz = p.z - origin.z;
                  return dx * dx + dy * dy + dz * dz;
                };
                return dist(a.pos) < dist(b.pos);
              });

    std::vector<Pos> candidates;
    int maxRange = 1;
    for (const PoiMatch &m : matches) {
      const Pos p{m.pos.x, m.pos.y, m.pos.z};
      if (kind_ == Kind::Home && !VillagerAi::isValidBedPoi(world, p))
        continue;
      const auto rit = retryCache_.find(p);
      if (rit != retryCache_.end() && timestamp < rit->second.nextRetry)
        continue;
      if (rit != retryCache_.end()) {
        rit->second.markAttempt(world.random, timestamp);
      }
      candidates.push_back(p);
      maxRange = std::max(maxRange,
                          static_cast<int>(poiTypeSpec(m.type).validRange));
      if (candidates.size() >= 5)
        break;
    }
    if (candidates.empty())
      return;

    auto path =
        villager->navigation().createPath(world, candidates, maxRange);
    if (path && path->canReach()) {
      const Pos chosen = path->getTarget();
      if (world.pois().acquireTicket(PoiPos{chosen.x, chosen.y, chosen.z})) {
        brain_->setMemory(targetSlot,
                          BrainGlobalPos{world.dimensionId(), chosen});
        retryCache_.clear();
        if (kind_ == Kind::Home || kind_ == Kind::MeetingPoint) {
          world.broadcastEntityEvent(*villager, EntityEvent::VillagerHappy);
        }
        return;
      }
    }

    for (const Pos &p : candidates) {
      auto &entry = retryCache_[p];
      if (entry.delay == 0) {
        entry.markAttempt(world.random, timestamp);
      }
    }
  }

private:
  struct RetryEntry {
    std::int64_t lastAttempt = 0;
    std::int64_t nextRetry = 0;
    int delay = 0;

    void markAttempt(Random &random, std::int64_t timestamp) {
      lastAttempt = timestamp;
      delay = std::min(delay + random.nextInt(40) + 40, 400);
      nextRetry = timestamp + delay;
    }
  };

  static EntryCondition entryConditionFor(Kind kind) {
    switch (kind) {
    case Kind::Home:
      return {{MemoryModuleType::Home, MemoryStatus::ValueAbsent}};
    case Kind::JobSite:
      return {{MemoryModuleType::JobSite, MemoryStatus::ValueAbsent},
              {MemoryModuleType::PotentialJobSite, MemoryStatus::ValueAbsent}};
    case Kind::MeetingPoint:
      return {{MemoryModuleType::MeetingPoint, MemoryStatus::ValueAbsent}};
    }
    return {};
  }

  Kind kind_;
  bool scheduleInitialized_ = false;
  std::int64_t nextScheduledStart_ = 0;
  PosMap<RetryEntry> retryCache_;
};

class GoToPotentialJobSiteBehavior final : public Behavior {
public:
  explicit GoToPotentialJobSiteBehavior(float speedModifier = kWalkSpeedModifier)
      : Behavior(
            {{MemoryModuleType::PotentialJobSite, MemoryStatus::ValuePresent}},
            1200, 1200),
        speed_(speedModifier) {}

protected:
  bool checkExtraStartConditions(World &, LivingEntity &) override {
    if (!brain_)
      return false;
    const auto active = brain_->getActiveNonCoreActivity();
    if (!active.has_value())
      return true;
    return *active == Activity::Idle || *active == Activity::Work ||
           *active == Activity::Play;
  }

  bool canStillUse(World &, LivingEntity &, std::int64_t) override {
    return brain_ && brain_->hasMemoryValue(MemoryModuleType::PotentialJobSite);
  }

  void tick(World &world, LivingEntity &, std::int64_t) override {
    (void)speed_;
    if (!brain_)
      return;
    if (const auto pot = villagerPoiInWorld(
            *brain_, MemoryModuleType::PotentialJobSite, world)) {
      brain_->setMemory(MemoryModuleType::LookTarget, *pot);
      brain_->setMemory(MemoryModuleType::WalkTarget, *pot);
    }
  }

  void stop(World &world, LivingEntity &body, std::int64_t) override {
    if (auto *villager = dynamic_cast<Villager *>(&body)) {
      villager->releasePoi(world, MemoryModuleType::PotentialJobSite);
    }
  }

private:
  float speed_;
};

class YieldJobSiteBehavior final : public Behavior {
public:
  YieldJobSiteBehavior()
      : Behavior({{MemoryModuleType::PotentialJobSite,
                   MemoryStatus::ValuePresent},
                  {MemoryModuleType::JobSite, MemoryStatus::ValueAbsent},
                  {MemoryModuleType::NearestLivingEntities,
                   MemoryStatus::ValuePresent}},
                 1, 1) {}

protected:
  bool checkExtraStartConditions(World &, LivingEntity &body) override {
    auto *villager = dynamic_cast<Villager *>(&body);
    return villager && !villager->isBaby() &&
           villager->profession() == VillagerProfessionId::None;
  }

  void start(World &world, LivingEntity &body, std::int64_t) override {
    auto *villager = dynamic_cast<Villager *>(&body);
    if (!villager || !brain_)
      return;
    const auto potOpt =
        villagerPoiInWorld(*brain_, MemoryModuleType::PotentialJobSite, world);
    const auto livingOpt =
        brain_->getMemoryAs<std::vector<std::weak_ptr<Entity>>>(
            MemoryModuleType::NearestLivingEntities);
    if (!potOpt.has_value() || !livingOpt.has_value())
      return;

    const PoiTypeId poiType =
        world.pois().getType({potOpt->x, potOpt->y, potOpt->z});
    if (poiType == PoiTypeId::None)
      return;

    for (const auto &wp : *livingOpt) {
      auto locked = wp.lock();
      auto *other = dynamic_cast<Villager *>(locked.get());
      if (!other || other == villager || !other->isAlive())
        continue;
      if (other->brain().hasMemoryValue(MemoryModuleType::PotentialJobSite))
        continue;
      if (poiForProfession(other->profession()) != poiType)
        continue;
      const auto otherJob =
          villagerPoiInWorld(other->brain(), MemoryModuleType::JobSite, world);
      bool wantsIt = false;
      if (otherJob.has_value()) {
        wantsIt = (*otherJob == *potOpt);
      } else {
        auto path = other->navigation().createPath(
            world, std::vector<Pos>{*potOpt},
            std::max(1, static_cast<int>(poiTypeSpec(poiType).validRange)));
        wantsIt = path && path->canReach();
      }
      if (wantsIt) {
        brain_->eraseMemory(MemoryModuleType::WalkTarget);
        brain_->eraseMemory(MemoryModuleType::LookTarget);
        brain_->eraseMemory(MemoryModuleType::PotentialJobSite);
        if (!otherJob.has_value()) {
          other->brain().setMemory(MemoryModuleType::LookTarget, *potOpt);
          other->brain().setMemory(MemoryModuleType::WalkTarget, *potOpt);
          other->brain().setMemory(
              MemoryModuleType::PotentialJobSite,
              BrainGlobalPos{world.dimensionId(), *potOpt});
        }
        return;
      }
    }
  }
};

class AssignProfessionFromJobSiteBehavior final : public Behavior {
public:
  AssignProfessionFromJobSiteBehavior()
      : Behavior({{MemoryModuleType::PotentialJobSite,
                   MemoryStatus::ValuePresent}},
                 1, 1) {}

protected:
  bool checkExtraStartConditions(World &world, LivingEntity &body) override {
    auto *villager = dynamic_cast<Villager *>(&body);
    if (!villager || !brain_)
      return false;
    const auto potOpt =
        villagerPoiInWorld(*brain_, MemoryModuleType::PotentialJobSite, world);
    if (!potOpt.has_value())
      return false;
    return closerToCenterThan(*potOpt, villager->position, 2.0) ||
           villager->assignProfessionWhenSpawned();
  }

  void start(World &world, LivingEntity &body, std::int64_t) override {
    auto *villager = dynamic_cast<Villager *>(&body);
    if (!villager || !brain_)
      return;
    const auto potOpt =
        villagerPoiInWorld(*brain_, MemoryModuleType::PotentialJobSite, world);
    if (!potOpt.has_value())
      return;
    const Pos poiPos = *potOpt;
    brain_->eraseMemory(MemoryModuleType::PotentialJobSite);
    brain_->setMemory(MemoryModuleType::JobSite,
                      BrainGlobalPos{world.dimensionId(), poiPos});
    world.broadcastEntityEvent(*villager, EntityEvent::VillagerHappy);

    if (villager->profession() != VillagerProfessionId::None)
      return;

    const PoiTypeId poiType =
        world.pois().getType({poiPos.x, poiPos.y, poiPos.z});
    const VillagerProfessionId prof = professionForPoi(poiType);
    if (prof != VillagerProfessionId::None) {
      villager->setProfession(prof);
      (void)villager->getOffers(world);
    }
  }
};

// ===========================================================================
// Panic Behaviors
// ===========================================================================

class VillagerCalmDownBehavior final : public Behavior {
public:
  VillagerCalmDownBehavior() : Behavior({}, 1, 1) {}

protected:
  void start(World &world, LivingEntity &body, std::int64_t) override {
    auto *villager = dynamic_cast<Villager *>(&body);
    if (!villager || !brain_)
      return;
    const bool hasHurtBy = brain_->hasMemoryValue(MemoryModuleType::HurtBy);
    const bool hasHostile =
        brain_->hasMemoryValue(MemoryModuleType::NearestHostile);
    bool dangerEntityNearOrRecent = false;
    if (auto hurtEnt =
            getLivingFromMemory(*brain_, MemoryModuleType::HurtByEntity)) {
      const bool withinSafeDist = hurtEnt->distanceToSqr(body) <= 36.0;
      const bool hurtRecently = (body.tickCount - body.lastHurtByMobTimestamp()) <= 36;
      dangerEntityNearOrRecent = hurtEnt->isAlive() && (withinSafeDist || hurtRecently);
    }
    if (!hasHurtBy && !hasHostile && !dangerEntityNearOrRecent) {
      brain_->eraseMemory(MemoryModuleType::HurtBy);
      brain_->eraseMemory(MemoryModuleType::HurtByEntity);
      VillagerAi::updateActivity(world, *villager);
    }
  }
};

class SetWalkTargetAwayFromBehavior final : public Behavior {
public:
  SetWalkTargetAwayFromBehavior(MemoryModuleType memory, float speedModifier,
                                int desiredDistance, bool interruptWalk)
      : Behavior({{memory, MemoryStatus::ValuePresent}}, 1, 1),
        avoidMemory_(memory), speed_(speedModifier),
        desiredDistance_(desiredDistance), interrupt_(interruptWalk) {}

protected:
  bool checkExtraStartConditions(World &, LivingEntity &body) override {
    if (!brain_)
      return false;
    if (!interrupt_ && brain_->hasMemoryValue(MemoryModuleType::WalkTarget))
      return false;
    const auto avoidEnt = getLivingFromMemory(*brain_, avoidMemory_);
    if (!avoidEnt)
      return false;
    return body.distanceToSqr(*avoidEnt) <
           static_cast<double>(desiredDistance_ * desiredDistance_);
  }

  void start(World &world, LivingEntity &body, std::int64_t) override {
    (void)speed_;
    auto *mob = dynamic_cast<PathfinderMob *>(&body);
    if (!mob || !brain_)
      return;
    const auto avoidEnt = getLivingFromMemory(*brain_, avoidMemory_);
    if (!avoidEnt)
      return;
    for (int attempt = 0; attempt < 10; ++attempt) {
      if (const auto fleePos =
              LandRandomPos::getPosAway(world, *mob, 16, 7, avoidEnt->position)) {
        brain_->setMemory(MemoryModuleType::WalkTarget, *fleePos);
        break;
      }
    }
  }

private:
  MemoryModuleType avoidMemory_;
  float speed_;
  int desiredDistance_;
  bool interrupt_;
};

// ===========================================================================
// Work, Rest, Meet, Idle, Play Behaviors
// ===========================================================================

class SetWalkTargetFromBlockMemoryBehavior final : public Behavior {
public:
  SetWalkTargetFromBlockMemoryBehavior(MemoryModuleType memory,
                                       float speedModifier, int closeEnoughDist,
                                       int tooFarDistance,
                                       int tooLongUnreachable = 1200)
      : Behavior({{memory, MemoryStatus::ValuePresent},
                  {MemoryModuleType::WalkTarget, MemoryStatus::ValueAbsent}},
                 1, 1),
        memory_(memory), speed_(speedModifier),
        closeEnoughDist_(closeEnoughDist), tooFarDist_(tooFarDistance),
        tooLongUnreachable_(tooLongUnreachable) {}

protected:
  void start(World &world, LivingEntity &body, std::int64_t timestamp) override {
    (void)speed_;
    auto *villager = dynamic_cast<Villager *>(&body);
    if (!villager || !brain_)
      return;
    const auto targetOpt = villagerPoiInWorld(*brain_, memory_, world);
    if (!targetOpt.has_value())
      return;
    const Pos targetPos = *targetOpt;

    const auto cantReachSince = brain_->getMemoryAs<std::int64_t>(
        MemoryModuleType::CantReachWalkTargetSince);
    if (cantReachSince.has_value() &&
        world.gameTime() - *cantReachSince > tooLongUnreachable_) {
      villager->releasePoi(world, memory_);
      brain_->eraseMemory(memory_);
      brain_->setMemory(MemoryModuleType::CantReachWalkTargetSince, timestamp);
      return;
    }

    const int manhattan = manhattanDistance(targetPos, villager->blockPosition());
    if (manhattan > tooFarDist_) {
      const Vec3 targetCenter{static_cast<double>(targetPos.x) + 0.5,
                              static_cast<double>(targetPos.y),
                              static_cast<double>(targetPos.z) + 0.5};
      std::optional<Vec3> stepPos;
      for (int tries = 0; tries < 50; ++tries) {
        auto candidate = DefaultRandomPos::getPosTowards(
            world, *villager, 15, 7, targetCenter, 1.5707963);
        if (candidate.has_value()) {
          const Pos cp{static_cast<int>(std::floor(candidate->x)),
                       static_cast<int>(std::floor(candidate->y)),
                       static_cast<int>(std::floor(candidate->z))};
          if (manhattanDistance(cp, villager->blockPosition()) <= tooFarDist_) {
            stepPos = candidate;
            break;
          }
        }
      }
      if (stepPos.has_value()) {
        brain_->setMemory(MemoryModuleType::WalkTarget, *stepPos);
      } else {
        villager->releasePoi(world, memory_);
        brain_->eraseMemory(memory_);
        brain_->setMemory(MemoryModuleType::CantReachWalkTargetSince, timestamp);
      }
    } else if (manhattan > closeEnoughDist_) {
      brain_->setMemory(MemoryModuleType::WalkTarget, targetPos);
    }
  }

private:
  MemoryModuleType memory_;
  float speed_;
  int closeEnoughDist_;
  int tooFarDist_;
  int tooLongUnreachable_;
};

class WorkAtPoiBehavior final : public Behavior {
public:
  WorkAtPoiBehavior()
      : Behavior({{MemoryModuleType::JobSite, MemoryStatus::ValuePresent}},
                 60, 60) {}

protected:
  bool checkExtraStartConditions(World &world, LivingEntity &body) override {
    if (!brain_)
      return false;
    if (world.gameTime() - lastCheck_ < 300 || world.random.nextInt(2) != 0)
      return false;
    lastCheck_ = world.gameTime();
    const auto jobPos =
        villagerPoiInWorld(*brain_, MemoryModuleType::JobSite, world);
    return jobPos.has_value() &&
           closerToCenterThan(*jobPos, body.position, 1.73);
  }

  bool canStillUse(World &world, LivingEntity &body, std::int64_t) override {
    if (!brain_)
      return false;
    const auto jobPos =
        villagerPoiInWorld(*brain_, MemoryModuleType::JobSite, world);
    return jobPos.has_value() &&
           closerToCenterThan(*jobPos, body.position, 1.73);
  }

  void start(World &world, LivingEntity &body, std::int64_t timestamp) override {
    auto *villager = dynamic_cast<Villager *>(&body);
    if (!villager || !brain_)
      return;
    brain_->setMemory(MemoryModuleType::LastWorkedAtPoi, timestamp);
    if (const auto jobPos =
            villagerPoiInWorld(*brain_, MemoryModuleType::JobSite, world)) {
      brain_->setMemory(MemoryModuleType::LookTarget, *jobPos);
      if (villager->profession() == VillagerProfessionId::Farmer) {
        useComposter(world, *villager, *jobPos);
      }
    }
    if (villager->shouldRestock(world)) {
      villager->restock(world);
    }
  }

private:
  static void useComposter(World &world, Villager &villager, Pos composterPos) {
    if (!world.isLoaded(composterPos))
      return;
    BlockState state = world.getBlock(composterPos);
    if (!state.is(Blocks::COMPOSTER))
      return;

    // 1. Make bread from wheat (26.1 WorkAtComposter.makeBread)
    if (villager.countItemInInventory("minecraft:bread") <= 36) {
      const int wheatCount = villager.countItemInInventory("minecraft:wheat");
      const int breadToMake = std::min(3, wheatCount / 3);
      if (breadToMake > 0) {
        villager.removeItemTypeFromInventory("minecraft:wheat", breadToMake * 3);
        ItemStack leftover = villager.addToInventory(
            itemStack("minecraft:bread", breadToMake));
        if (!leftover.empty()) {
          dropStackAt(world, villager.position + Vec3{0.0, 0.5, 0.0}, leftover);
        }
      }
    }

    // WorkAtComposter.extractProduce drops the item before emptying the block.
    int level = propertyValue(state, PropertyKind::Level, 0);
    auto setLevel = [&](int value) {
      level = value;
      state = state.with(PropertyKind::Level, static_cast<std::uint8_t>(value));
      world.setBlock(composterPos, state, 3);
      world.gameEvent(GameEventId::BlockChange, composterPos,
                      GameEventContext::of(&villager, state));
    };
    if (level == 8) {
      auto offset = [&]() { return (world.random.nextFloat() - 0.5f) * 0.7f; };
      dropStackAt(world,
                  {composterPos.x + 0.5 + offset(), composterPos.y + 1.01,
                   composterPos.z + 0.5 + offset()},
                  itemStack("minecraft:bone_meal", 1));
      setLevel(0);
      world.playSound("minecraft:block.composter.empty", SoundSource::Blocks,
                      composterPos);
    }

    const int initialLevel = level;
    int budget = 20;
    std::array<int, 2> seen{};
    auto &inventory = villager.mutableInventory();
    for (auto it = inventory.rbegin();
         it != inventory.rend() && budget > 0 && level < 7; ++it) {
      auto &slot = *it;
      if (slot.empty() || (slot.id() != "minecraft:wheat_seeds" &&
                           slot.id() != "minecraft:beetroot_seeds"))
        continue;
      int &count = seen[slot.id() == "minecraft:wheat_seeds" ? 0 : 1];
      count += slot.count;
      const int attempts = std::min({count - 10, budget, int(slot.count)});
      const float chance = slot.compostChance();
      for (int i = 0; i < attempts && level < 7; ++i) {
        if ((level == 0 && chance > 0.0f) || world.random.nextDouble() < chance) {
          setLevel(level + 1);
          if (level == 7)
            world.scheduleTick(composterPos, Blocks::COMPOSTER, 20);
        }
        --budget;
        if (--slot.count == 0)
          slot = {};
      }
    }
    world.levelEvent(1500, composterPos, level != initialLevel ? 1 : 0);
  }

  static void dropStackAt(World &world, const Vec3 &pos, const ItemStack &stack) {
    if (stack.empty())
      return;
    auto drop = std::make_shared<ItemEntity>(world, pos, stack);
    drop->pickupDelay = 10;
    world.addEntity(std::move(drop));
  }

  std::int64_t lastCheck_ = 0;
};

class UseBonemealBehavior final : public Behavior {
public:
  UseBonemealBehavior()
      : Behavior({{MemoryModuleType::LookTarget, MemoryStatus::ValueAbsent},
                  {MemoryModuleType::WalkTarget, MemoryStatus::ValueAbsent}}) {}

protected:
  bool checkExtraStartConditions(World &world, LivingEntity &body) override {
    auto *farmer = dynamic_cast<Villager *>(&body);
    if (!farmer || body.tickCount % 10 != 0 ||
        (lastSession_ && body.tickCount < lastSession_ + 160) ||
        farmer->countItemInInventory("minecraft:bone_meal") == 0)
      return false;
    pickCrop(world, body);
    return crop_.has_value();
  }

  bool canStillUse(World &, LivingEntity &, std::int64_t) override {
    return worked_ < 80 && crop_.has_value();
  }

  void start(World &, LivingEntity &body, std::int64_t now) override {
    targetCrop();
    body.setItemSlot(EquipmentSlot::MainHand, itemStack("minecraft:bone_meal", 1));
    nextCycle_ = now;
    worked_ = 0;
  }

  void stop(World &, LivingEntity &body, std::int64_t) override {
    body.setItemSlot(EquipmentSlot::MainHand, {});
    lastSession_ = body.tickCount;
  }

  void tick(World &world, LivingEntity &body, std::int64_t now) override {
    if (!crop_ || now < nextCycle_ ||
        !closerToCenterThan(*crop_, body.position, 1.0))
      return;
    ++worked_;
    auto &farmer = static_cast<Villager &>(body);
    const auto state = world.getBlock(*crop_);
    const auto &block = state.block();
    if (!farmer.countItemInInventory("minecraft:bone_meal") ||
        !block.isValidBonemealTarget(world, *crop_, state))
      return;
    if (block.isBonemealSuccess(world, world.random, *crop_, state))
      block.performBonemeal(world, *crop_, state);
    farmer.removeItemTypeFromInventory("minecraft:bone_meal", 1);
    world.levelEvent(1505, *crop_, 15);
    pickCrop(world, body);
    targetCrop();
    nextCycle_ = now + 40;
  }

private:
  void pickCrop(World &world, const LivingEntity &body) {
    crop_.reset();
    int count = 0;
    const Pos base = body.blockPosition();
    for (int x = -1; x <= 1; ++x)
      for (int y = -1; y <= 1; ++y)
        for (int z = -1; z <= 1; ++z) {
          const Pos p{base.x + x, base.y + y, base.z + z};
          const auto state = world.getBlock(p);
          if (isCropBlock(state.block()) && !isMatureCrop(state) &&
              world.random.nextInt(++count) == 0)
            crop_ = p;
        }
  }

  void targetCrop() {
    if (crop_) {
      brain_->setMemory(MemoryModuleType::LookTarget, *crop_);
      brain_->setMemory(MemoryModuleType::WalkTarget, *crop_);
    }
  }

  std::optional<Pos> crop_;
  std::int64_t nextCycle_ = 0;
  std::int64_t lastSession_ = 0;
  int worked_ = 0;
};

class HarvestFarmlandBehavior final : public Behavior {
public:
  HarvestFarmlandBehavior()
      : Behavior({{MemoryModuleType::LookTarget, MemoryStatus::ValueAbsent},
                  {MemoryModuleType::WalkTarget, MemoryStatus::ValueAbsent},
                  {MemoryModuleType::SecondaryJobSite,
                   MemoryStatus::ValuePresent}},
                 200, 200) {}

protected:
  bool checkExtraStartConditions(World &world, LivingEntity &body) override {
    if (!world.rules.mobGriefing)
      return false;
    auto *villager = dynamic_cast<Villager *>(&body);
    if (!villager || villager->profession() != VillagerProfessionId::Farmer)
      return false;
    validFarmland_.clear();
    const Pos base = villager->blockPosition();
    for (int dx = -1; dx <= 1; ++dx) {
      for (int dy = -1; dy <= 1; ++dy) {
        for (int dz = -1; dz <= 1; ++dz) {
          const Pos p{base.x + dx, base.y + dy, base.z + dz};
          if (isValidPos(world, p, *villager)) {
            validFarmland_.push_back(p);
          }
        }
      }
    }
    if (validFarmland_.empty())
      return false;
    targetPos_ = validFarmland_[static_cast<std::size_t>(
        world.random.nextInt(static_cast<int>(validFarmland_.size())))];
    return true;
  }

  bool canStillUse(World &, LivingEntity &, std::int64_t) override {
    return timeWorked_ < 200 && targetPos_.has_value();
  }

  void start(World &, LivingEntity &, std::int64_t timestamp) override {
    timeWorked_ = 0;
    if (timestamp > nextOkStartTime_ && targetPos_.has_value() && brain_) {
      brain_->setMemory(MemoryModuleType::LookTarget, *targetPos_);
      brain_->setMemory(MemoryModuleType::WalkTarget, *targetPos_);
    }
  }

  void tick(World &world, LivingEntity &body, std::int64_t timestamp) override {
    auto *villager = dynamic_cast<Villager *>(&body);
    if (!villager || !brain_)
      return;
    if (!targetPos_.has_value() ||
        closerToCenterThan(*targetPos_, villager->position, 1.0)) {
      if (targetPos_.has_value() && timestamp > nextOkStartTime_) {
        const Pos p = *targetPos_;
        BlockState state = world.getBlock(p);
        const BlockState below = world.getBlock(p.relative(Direction::Down));
        if (isMatureCrop(state)) {
          world.levelEventBlockState(2001, p, state);
          BlockLootOptions options;
          options.breaker = villager;
          world.dropBlockLoot(p, state, options);
          world.setBlock(p, Blocks::AIR.defaultState(), 3);
          world.gameEvent(GameEventId::BlockDestroy, p,
                          GameEventContext::of(villager, state));
        }

        // HarvestFarmland tests the original snapshot for both planting
        // and retargeting. A harvested crop is not replanted this tick.
        if (state.isAir() && below.is(Blocks::FARMLAND) &&
            villager->hasFarmSeeds()) {
          for (ItemStack &slot : villager->mutableInventory()) {
            if (slot.empty() || !Villager::isPlantableSeed(slot.id()))
              continue;
            if (const auto planted = cropBlockForSeed(slot.id())) {
              world.setBlock(p, *planted, 3);
              world.gameEvent(GameEventId::BlockPlace, p,
                              GameEventContext::of(villager, *planted));
              world.playSound("minecraft:item.crop.plant", SoundSource::Blocks,
                              Vec3{double(p.x), double(p.y), double(p.z)});
              --slot.count;
              if (slot.count <= 0)
                slot = {};
              break;
            }
          }
        }

        if (isCropBlock(state.block()) && !isMatureCrop(state)) {
          std::erase(validFarmland_, p);
          if (!validFarmland_.empty()) {
            targetPos_ = validFarmland_[static_cast<std::size_t>(
                world.random.nextInt(
                    static_cast<int>(validFarmland_.size())))];
            nextOkStartTime_ = timestamp + 20;
            brain_->setMemory(MemoryModuleType::WalkTarget, *targetPos_);
            brain_->setMemory(MemoryModuleType::LookTarget, *targetPos_);
          } else {
            targetPos_.reset();
          }
        }
      }
      ++timeWorked_;
    }
  }

  void stop(World &, LivingEntity &, std::int64_t timestamp) override {
    if (brain_) {
      brain_->eraseMemory(MemoryModuleType::LookTarget);
      brain_->eraseMemory(MemoryModuleType::WalkTarget);
    }
    timeWorked_ = 0;
    nextOkStartTime_ = timestamp + 40;
    targetPos_.reset();
  }

private:
  static bool isValidPos(World &world, Pos p, const Villager &villager) {
    if (!world.isLoaded(p))
      return false;
    const BlockState state = world.getBlock(p);
    if (isMatureCrop(state))
      return true;
    const BlockState below = world.getBlock(p.relative(Direction::Down));
    return state.isAir() && below.is(Blocks::FARMLAND) &&
           villager.hasFarmSeeds();
  }

  std::vector<Pos> validFarmland_;
  std::optional<Pos> targetPos_;
  std::int64_t nextOkStartTime_ = 0;
  int timeWorked_ = 0;
};

class SleepInBedBehavior final : public Behavior {
public:
  SleepInBedBehavior()
      : Behavior({{MemoryModuleType::Home, MemoryStatus::ValuePresent}},
                 60, 60) {}

protected:
  bool timedOut(std::int64_t) const noexcept { return false; }

  bool checkExtraStartConditions(World &world, LivingEntity &body) override {
    if (body.isPassenger() || !brain_)
      return false;
    if (world.gameTime() <= nextOkStartTime_)
      return false;
    const auto homeOpt =
        villagerPoiInWorld(*brain_, MemoryModuleType::Home, world);
    if (!homeOpt.has_value())
      return false;
    if (const auto lastWoken =
            brain_->getMemoryAs<std::int64_t>(MemoryModuleType::LastWoken)) {
      const std::int64_t sinceWoken = world.gameTime() - *lastWoken;
      if (sinceWoken > 0 && sinceWoken < 100)
        return false;
    }
    if (!closerToCenterThan(*homeOpt, body.position, 2.0))
      return false;
    const BlockState bed = world.getBlock(*homeOpt);
    return bed.block().isBed() &&
           propertyValue(bed, PropertyKind::Occupied, 0) == 0;
  }

  bool canStillUse(World &world, LivingEntity &body, std::int64_t) override {
    if (!brain_ || !brain_->isActive(Activity::Rest))
      return false;
    const auto homeOpt =
        villagerPoiInWorld(*brain_, MemoryModuleType::Home, world);
    if (!homeOpt.has_value())
      return false;
    const BlockState bed = world.getBlock(*homeOpt);
    return bed.block().isBed() &&
           body.position.y > static_cast<double>(homeOpt->y) + 0.4 &&
           closerToCenterThan(*homeOpt, body.position, 1.14);
  }

  void start(World &world, LivingEntity &body, std::int64_t) override {
    auto *villager = dynamic_cast<Villager *>(&body);
    if (!villager || !brain_)
      return;
    if (const auto homeOpt =
            villagerPoiInWorld(*brain_, MemoryModuleType::Home, world)) {
      villager->startSleeping(world, *homeOpt);
      brain_->eraseMemory(MemoryModuleType::WalkTarget);
      brain_->eraseMemory(MemoryModuleType::CantReachWalkTargetSince);
    }
  }

  void tick(World &, LivingEntity &, std::int64_t) override {
    // Keep endTimestamp refreshed while resting.
    endTimestamp_ = std::numeric_limits<std::int64_t>::max() - 1;
  }

  void stop(World &world, LivingEntity &body, std::int64_t timestamp) override {
    if (body.isSleeping()) {
      if (auto *villager = dynamic_cast<Villager *>(&body)) {
        villager->stopSleeping(world);
      } else {
        body.stopSleeping();
      }
      nextOkStartTime_ = timestamp + 40;
    }
  }

private:
  std::int64_t nextOkStartTime_ = -1;
};

class StrollAroundPoiBehavior final : public Behavior {
public:
  StrollAroundPoiBehavior(MemoryModuleType poiMemory, float speedModifier,
                          int maxDist)
      : Behavior({{poiMemory, MemoryStatus::ValuePresent},
                  {MemoryModuleType::WalkTarget, MemoryStatus::ValueAbsent}},
                 1, 1),
        poiMemory_(poiMemory), speed_(speedModifier), maxDist_(maxDist) {}

protected:
  bool checkExtraStartConditions(World &world, LivingEntity &body) override {
    if (!brain_ || body.isSleeping())
      return false;
    if (world.gameTime() < nextOkStartTime_)
      return false;
    const auto poiPos = villagerPoiInWorld(*brain_, poiMemory_, world);
    return poiPos.has_value() &&
           closerToCenterThan(*poiPos, body.position,
                              static_cast<double>(maxDist_));
  }

  void start(World &world, LivingEntity &body, std::int64_t timestamp) override {
    (void)speed_;
    auto *mob = dynamic_cast<PathfinderMob *>(&body);
    if (!mob || !brain_)
      return;
    nextOkStartTime_ = timestamp + 80 + world.random.nextInt(80);
    const auto poiPos = villagerPoiInWorld(*brain_, poiMemory_, world);
    if (!poiPos.has_value())
      return;
    const Vec3 center{static_cast<double>(poiPos->x) + 0.5,
                      static_cast<double>(poiPos->y),
                      static_cast<double>(poiPos->z) + 0.5};
    if (const auto rnd = LandRandomPos::getPosTowards(
            world, *mob, maxDist_, std::max(2, maxDist_ / 2), center)) {
      brain_->setMemory(MemoryModuleType::WalkTarget, *rnd);
    }
  }

private:
  MemoryModuleType poiMemory_;
  float speed_;
  int maxDist_;
  std::int64_t nextOkStartTime_ = 0;
};

class RandomStrollBehavior final : public Behavior {
public:
  RandomStrollBehavior(float speedModifier, int horizontalDist, int verticalDist,
                       int cooldownTicks = 60)
      : Behavior({{MemoryModuleType::WalkTarget, MemoryStatus::ValueAbsent}},
                 1, 1),
        speed_(speedModifier), hDist_(horizontalDist), vDist_(verticalDist),
        cooldown_(cooldownTicks) {}

protected:
  bool checkExtraStartConditions(World &world, LivingEntity &body) override {
    if (!brain_ || body.isSleeping())
      return false;
    return world.gameTime() >= nextOkStartTime_;
  }

  void start(World &world, LivingEntity &body, std::int64_t timestamp) override {
    (void)speed_;
    nextOkStartTime_ =
        timestamp + cooldown_ + world.random.nextInt(std::max(1, cooldown_));
    auto *mob = dynamic_cast<PathfinderMob *>(&body);
    if (!mob || !brain_)
      return;
    if (const auto rnd = LandRandomPos::getPos(world, *mob, hDist_, vDist_)) {
      brain_->setMemory(MemoryModuleType::WalkTarget, *rnd);
    }
  }

private:
  float speed_;
  int hDist_;
  int vDist_;
  int cooldown_;
  std::int64_t nextOkStartTime_ = 0;
};

class SocializeOrInteractBehavior final : public Behavior {
public:
  enum class Mode : std::uint8_t {
    MeetGossip,
    FoodShare,
    Breed,
  };

  explicit SocializeOrInteractBehavior(Mode mode)
      : Behavior(entryFor(mode), 1, 1), mode_(mode) {}

protected:
  bool checkExtraStartConditions(World &world, LivingEntity &body) override {
    auto *villager = dynamic_cast<Villager *>(&body);
    if (!villager || !brain_ || villager->isSleeping())
      return false;
    if (mode_ == Mode::MeetGossip) {
      const auto meetPos =
          villagerPoiInWorld(*brain_, MemoryModuleType::MeetingPoint, world);
      if (!meetPos.has_value() ||
          !closerToCenterThan(*meetPos, villager->position, 8.0)) {
        return false;
      }
      return world.gameTime() >= nextCheck_;
    }
    if (mode_ == Mode::Breed) {
      return !villager->isBaby() && villager->canBreed();
    }
    // FoodShare
    return villager->hasExcessFood();
  }

  void start(World &world, LivingEntity &body, std::int64_t timestamp) override {
    auto *villager = dynamic_cast<Villager *>(&body);
    if (!villager || !brain_)
      return;
    nextCheck_ = timestamp + 10;
    const auto visible = brain_->nearestVisibleLivingEntities();
    if (!visible || visible->empty())
      return;

    auto bestSp = visible->findClosest(world, body, [&](const Entity &e) {
      const auto *other = dynamic_cast<const Villager *>(&e);
      if (!other || other == villager || !other->isAlive() ||
          other->isSleeping()) {
        return false;
      }
      if (villager->distanceToSqr(*other) > 64.0)
        return false;
      if (mode_ == Mode::Breed) {
        return !other->isBaby() && other->canBreed();
      }
      if (mode_ == Mode::FoodShare) {
        return villager->profession() == VillagerProfessionId::Farmer ||
               other->wantsMoreFood();
      }
      return true;
    });

    if (!bestSp)
      return;
    const double bestDistSqr = villager->distanceToSqr(*bestSp);
    const MemoryModuleType slot = (mode_ == Mode::Breed)
                                      ? MemoryModuleType::BreedTarget
                                      : MemoryModuleType::InteractTarget;
    brain_->setMemory(slot, std::weak_ptr<Entity>(bestSp));
    brain_->setMemory(MemoryModuleType::LookTarget,
                      std::weak_ptr<Entity>(bestSp));
    if (bestDistSqr > 4.0) {
      brain_->setMemory(MemoryModuleType::WalkTarget,
                        std::weak_ptr<Entity>(bestSp));
    }
  }

private:
  static EntryCondition entryFor(Mode mode) {
    if (mode == Mode::Breed) {
      return {{MemoryModuleType::BreedTarget, MemoryStatus::ValueAbsent},
              {MemoryModuleType::NearestVisibleLivingEntities,
               MemoryStatus::ValuePresent}};
    }
    return {{MemoryModuleType::InteractTarget, MemoryStatus::ValueAbsent},
            {MemoryModuleType::NearestVisibleLivingEntities,
             MemoryStatus::ValuePresent}};
  }

  Mode mode_;
  std::int64_t nextCheck_ = 0;
};

class TradeWithVillagerBehavior final : public Behavior {
public:
  TradeWithVillagerBehavior()
      : Behavior({{MemoryModuleType::InteractTarget,
                   MemoryStatus::ValuePresent},
                  {MemoryModuleType::NearestVisibleLivingEntities,
                   MemoryStatus::ValuePresent}},
                 60, 60) {}

protected:
  bool checkExtraStartConditions(World &, LivingEntity &) override {
    return brain_ &&
           getVillagerFromMemory(*brain_, MemoryModuleType::InteractTarget) !=
               nullptr;
  }

  bool canStillUse(World &world, LivingEntity &body, std::int64_t) override {
    return checkExtraStartConditions(world, body);
  }

  void start(World &, LivingEntity &body, std::int64_t) override {
    auto *villager = dynamic_cast<Villager *>(&body);
    if (!villager || !brain_)
      return;
    auto target =
        getVillagerFromMemory(*brain_, MemoryModuleType::InteractTarget);
    if (!target)
      return;
    lockGazeAndWalkToEachOther(*villager, *target, Villager::kSpeedModifier);
  }

  void tick(World &world, LivingEntity &body, std::int64_t timestamp) override {
    auto *villager = dynamic_cast<Villager *>(&body);
    if (!villager || !brain_)
      return;
    auto target =
        getVillagerFromMemory(*brain_, MemoryModuleType::InteractTarget);
    if (!target || villager->distanceToSqr(*target) > 5.0)
      return;

    lockGazeAndWalkToEachOther(*villager, *target, Villager::kSpeedModifier);
    villager->gossip(world, *target, timestamp);

    const bool isFarmer =
        villager->profession() == VillagerProfessionId::Farmer;
    if (villager->hasExcessFood() && (isFarmer || target->wantsMoreFood())) {
      throwHalfStack(world, *villager,
                     {"minecraft:bread", "minecraft:carrot",
                      "minecraft:potato", "minecraft:beetroot"},
                     *target);
    }
    if (isFarmer && villager->countItemInInventory("minecraft:wheat") > 32) {
      throwHalfStack(world, *villager, {"minecraft:wheat"}, *target);
    }
    if (villager->profession() != target->profession() &&
        target->profession() == VillagerProfessionId::Farmer) {
      if (villager->countItemInInventory("minecraft:wheat_seeds") > 32 ||
          villager->countItemInInventory("minecraft:beetroot_seeds") > 32) {
        throwHalfStack(world, *villager,
                       {"minecraft:wheat_seeds", "minecraft:beetroot_seeds"},
                       *target);
      }
    }
  }

  void stop(World &, LivingEntity &, std::int64_t) override {
    if (brain_)
      brain_->eraseMemory(MemoryModuleType::InteractTarget);
  }

private:
  static void throwHalfStack(World &world, Villager &villager,
                             std::initializer_list<std::string_view> items,
                             LivingEntity &target) {
    for (ItemStack &slot : villager.mutableInventory()) {
      if (slot.empty())
        continue;
      bool matched = false;
      for (std::string_view id : items) {
        if (slot.id() == id) {
          matched = true;
          break;
        }
      }
      if (!matched)
        continue;
      int count = 0;
      const int maxStack = std::max(1, slot.maxStackSize());
      if (slot.count > maxStack / 2) {
        count = slot.count / 2;
      } else if (slot.count > 24) {
        count = slot.count - 24;
      }
      if (count > 0) {
        ItemStack thrown = slot;
        thrown.count = count;
        slot.count -= count;
        if (slot.count <= 0)
          slot = {};
        throwItemTowards(world, villager, thrown, target.position);
        return;
      }
    }
  }
};

class VillagerMakeLoveBehavior final : public Behavior {
public:
  VillagerMakeLoveBehavior()
      : Behavior({{MemoryModuleType::BreedTarget, MemoryStatus::ValuePresent},
                  {MemoryModuleType::NearestVisibleLivingEntities,
                   MemoryStatus::ValuePresent}},
                 350, 350) {}

protected:
  bool checkExtraStartConditions(World &world, LivingEntity &body) override {
    auto *villager = dynamic_cast<Villager *>(&body);
    return villager && breedingPartner(world, *villager) != nullptr;
  }

  bool canStillUse(World &world, LivingEntity &body,
                   std::int64_t timestamp) override {
    auto *villager = dynamic_cast<Villager *>(&body);
    return villager && timestamp <= birthTimestamp_ &&
           breedingPartner(world, *villager) != nullptr;
  }

  void start(World &world, LivingEntity &body, std::int64_t timestamp) override {
    auto *villager = dynamic_cast<Villager *>(&body);
    if (!villager || !brain_)
      return;
    auto target =
        getVillagerFromMemory(*brain_, MemoryModuleType::BreedTarget);
    if (!target)
      return;
    lockGazeAndWalkToEachOther(*villager, *target, Villager::kSpeedModifier);
    world.broadcastEntityEvent(*target, EntityEvent::InLoveHearts);
    world.broadcastEntityEvent(*villager, EntityEvent::InLoveHearts);
    const int duration = 275 + world.random.nextInt(50);
    birthTimestamp_ = timestamp + duration;
  }

  void tick(World &world, LivingEntity &body, std::int64_t timestamp) override {
    auto *villager = dynamic_cast<Villager *>(&body);
    if (!villager)
      return;
    auto target = breedingPartner(world, *villager);
    if (!target || villager->distanceToSqr(*target) > 5.0)
      return;
    lockGazeAndWalkToEachOther(*villager, *target, Villager::kSpeedModifier);
    if (timestamp >= birthTimestamp_) {
      villager->eatAndDigestFood();
      target->eatAndDigestFood();
      tryToGiveBirth(world, *villager, *target);
      birthTimestamp_ = timestamp - 1;
    } else if (world.random.nextInt(35) == 0) {
      world.broadcastEntityEvent(*target, EntityEvent::LoveHearts);
      world.broadcastEntityEvent(*villager, EntityEvent::LoveHearts);
    }
  }

  void stop(World &, LivingEntity &, std::int64_t) override {
    if (brain_)
      brain_->eraseMemory(MemoryModuleType::BreedTarget);
  }

private:
  std::shared_ptr<Villager> breedingPartner(World &world,
                                            const Villager &self) const {
    if (!brain_ || self.isBaby() || !self.canBreed())
      return nullptr;
    const auto target =
        getVillagerFromMemory(*brain_, MemoryModuleType::BreedTarget);
    const auto visible = brain_->nearestVisibleLivingEntities();
    if (!target || !target->isAlive() || !target->canBreed() || !visible ||
        !visible->contains(world, self, *target)) {
      return nullptr;
    }
    return target;
  }

  void tryToGiveBirth(World &world, Villager &self, Villager &target) {
    const Pos origin = self.blockPosition();
    const std::optional<PoiPos> bedPoi = world.pois().take(
        PoiPos{origin.x, origin.y, origin.z}, kPoiSearchRadius,
        poiTypeMask(PoiTypeId::Home), [&](PoiTypeId type, PoiPos pos) {
          if (type != PoiTypeId::Home)
            return false;
          const Pos p{pos.x, pos.y, pos.z};
          if (!VillagerAi::isValidBedPoi(world, p))
            return false;
          auto path = self.navigation().createPath(world, std::vector<Pos>{p}, 1);
          return path && path->canReach();
        });
    if (!bedPoi.has_value()) {
      world.broadcastEntityEvent(target, EntityEvent::VillagerAngry);
      world.broadcastEntityEvent(self, EntityEvent::VillagerAngry);
      return;
    }

    auto child = self.getBreedOffspring(world, target);
    if (!child) {
      world.pois().releaseTicket(*bedPoi);
      return;
    }
    self.setAge(6000);
    target.setAge(6000);
    child->setAge(Mob::kBabyStartAge);
    child->setPos(self.position.x, self.position.y, self.position.z);
    child->oldPosition = child->position;
    child->ensureAiInitialized();
    child->brain().setMemory(
        MemoryModuleType::Home,
        BrainGlobalPos{world.dimensionId(),
                       Pos{bedPoi->x, bedPoi->y, bedPoi->z}});
    child->finalizeSpawn(world, SpawnGroupData{}, EntitySpawnReason::Breeding);
    world.addEntity(child);
    world.broadcastEntityEvent(*child, EntityEvent::LoveHearts);
  }

  std::int64_t birthTimestamp_ = 0;
};

class GiveGiftToHeroBehavior final : public Behavior {
public:
  GiveGiftToHeroBehavior()
      : Behavior({{MemoryModuleType::NearestVisiblePlayer,
                   MemoryStatus::ValuePresent}},
                 100, 100) {}

protected:
  bool checkExtraStartConditions(World &, LivingEntity &) override {
    if (!heroVisible())
      return false;
    if (timeUntilNextGift_ > 0) {
      --timeUntilNextGift_;
      return false;
    }
    return true;
  }

  bool canStillUse(World &, LivingEntity &, std::int64_t) override {
    return heroVisible() && !giftGivenDuringRun_;
  }

  void start(World &, LivingEntity &body, std::int64_t timestamp) override {
    giftGivenDuringRun_ = false;
    timeSinceStart_ = timestamp;
    if (auto hero = nearestHero(); hero && brain_) {
      std::weak_ptr<Entity> wp(hero);
      brain_->setMemory(MemoryModuleType::InteractTarget, wp);
      brain_->setMemory(MemoryModuleType::LookTarget, wp);
      if (auto *mob = dynamic_cast<Mob *>(&body)) {
        mob->lookControl().setLookAt(*hero, 30.0f, 30.0f);
      }
    }
  }

  void tick(World &world, LivingEntity &body, std::int64_t timestamp) override {
    auto hero = nearestHero();
    if (!hero || !brain_)
      return;
    brain_->setMemory(MemoryModuleType::LookTarget, std::weak_ptr<Entity>(hero));
    if (body.distanceToSqr(*hero) <= 25.0) {
      if (timestamp - timeSinceStart_ > 20) {
        if (auto *villager = dynamic_cast<Villager *>(&body)) {
          throwGift(world, *villager, *hero);
        }
        giftGivenDuringRun_ = true;
      }
    } else {
      std::weak_ptr<Entity> wp(hero);
      brain_->setMemory(MemoryModuleType::WalkTarget, wp);
    }
  }

  void stop(World &world, LivingEntity &, std::int64_t) override {
    timeUntilNextGift_ = 600 + world.random.nextInt(6001);
    if (brain_) {
      brain_->eraseMemory(MemoryModuleType::InteractTarget);
      brain_->eraseMemory(MemoryModuleType::WalkTarget);
      brain_->eraseMemory(MemoryModuleType::LookTarget);
    }
  }

private:
  std::shared_ptr<ServerPlayer> nearestHero() const {
    if (!brain_)
      return nullptr;
    auto player =
        getPlayerFromMemory(*brain_, MemoryModuleType::NearestVisiblePlayer);
    if (player && player->hasEffect(MobEffectId::HeroOfTheVillage))
      return player;
    return nullptr;
  }

  bool heroVisible() const { return nearestHero() != nullptr; }

  static void throwGift(World &world, Villager &villager,
                        const ServerPlayer &hero) {
    std::string giftId = "minecraft:wheat_seeds";
    if (!villager.isBaby()) {
      switch (villager.profession()) {
      case VillagerProfessionId::Armorer:
        giftId = "minecraft:chainmail_helmet";
        break;
      case VillagerProfessionId::Butcher:
        giftId = "minecraft:cooked_beef";
        break;
      case VillagerProfessionId::Cartographer:
        giftId = "minecraft:map";
        break;
      case VillagerProfessionId::Cleric:
        giftId = "minecraft:redstone";
        break;
      case VillagerProfessionId::Farmer:
        giftId = "minecraft:bread";
        break;
      case VillagerProfessionId::Fisherman:
        giftId = "minecraft:cooked_cod";
        break;
      case VillagerProfessionId::Fletcher:
        giftId = "minecraft:arrow";
        break;
      case VillagerProfessionId::Leatherworker:
        giftId = "minecraft:leather";
        break;
      case VillagerProfessionId::Librarian:
        giftId = "minecraft:book";
        break;
      case VillagerProfessionId::Mason:
        giftId = "minecraft:clay_ball";
        break;
      case VillagerProfessionId::Shepherd:
        giftId = "minecraft:white_wool";
        break;
      case VillagerProfessionId::Toolsmith:
        giftId = "minecraft:stone_pickaxe";
        break;
      case VillagerProfessionId::Weaponsmith:
        giftId = "minecraft:stone_axe";
        break;
      default:
        break;
      }
    }
    throwItemTowards(world, villager, itemStack(giftId, 1), hero.position);
  }

  int timeUntilNextGift_ = 600;
  bool giftGivenDuringRun_ = false;
  std::int64_t timeSinceStart_ = 0;
};

class LookAtNearbyEntityBehavior final : public Behavior {
public:
  LookAtNearbyEntityBehavior()
      : Behavior({{MemoryModuleType::NearestVisibleLivingEntities,
                   MemoryStatus::ValuePresent},
                  {MemoryModuleType::LookTarget, MemoryStatus::ValueAbsent}},
                 1, 1) {}

protected:
  bool checkExtraStartConditions(World &world, LivingEntity &body) override {
    return !body.isSleeping() && world.gameTime() >= nextCheck_;
  }

  void start(World &world, LivingEntity &body, std::int64_t timestamp) override {
    nextCheck_ = timestamp + 40 + world.random.nextInt(40);
    if (!brain_)
      return;
    const auto visible = brain_->nearestVisibleLivingEntities();
    if (!visible || visible->empty())
      return;
    if (auto ent = visible->findClosest(world, body, [&](const Entity &e) {
          return e.isAlive() && body.distanceToSqr(e) <= 64.0;
        })) {
      brain_->setMemory(MemoryModuleType::LookTarget,
                        std::weak_ptr<Entity>(ent));
    }
  }

private:
  std::int64_t nextCheck_ = 0;
};

} // namespace

// ===========================================================================
// VillagerAi Public Helpers
// ===========================================================================

std::uint32_t
VillagerAi::acquirableJobSiteMask(VillagerProfessionId profession) {
  if (profession == VillagerProfessionId::None) {
    return kAcquirableJobSitePoiMask;
  }
  if (profession == VillagerProfessionId::Nitwit) {
    return 0u;
  }
  const PoiTypeId poi = poiForProfession(profession);
  return poi == PoiTypeId::None ? 0u : poiTypeMask(poi);
}

std::uint32_t VillagerAi::heldJobSiteMask(VillagerProfessionId profession) {
  const PoiTypeId poi = poiForProfession(profession);
  return poi == PoiTypeId::None ? 0u : poiTypeMask(poi);
}

bool VillagerAi::isValidBedPoi(World &world, Pos pos) {
  if (!world.isLoaded(pos))
    return false;
  const BlockState state = world.getBlock(pos);
  return state.block().isBed() &&
         propertyValue(state, PropertyKind::Occupied, 0) == 0;
}

void VillagerAi::initBrain(Villager &villager, Brain &brain) {
  // Register all Villager memories (preserving existing values if already registered).
  for (MemoryModuleType mem : {
           MemoryModuleType::Home,
           MemoryModuleType::JobSite,
           MemoryModuleType::PotentialJobSite,
           MemoryModuleType::MeetingPoint,
           MemoryModuleType::SecondaryJobSite,
           MemoryModuleType::NearestLivingEntities,
           MemoryModuleType::NearestVisibleLivingEntities,
           MemoryModuleType::VisibleVillagerBabies,
           MemoryModuleType::NearestPlayers,
           MemoryModuleType::NearestVisiblePlayer,
           MemoryModuleType::NearestVisibleWantedItem,
           MemoryModuleType::NearestHostile,
           MemoryModuleType::GolemDetectedRecently,
           MemoryModuleType::NearestBed,
           MemoryModuleType::LastSlept,
           MemoryModuleType::LastWoken,
           MemoryModuleType::LastWorkedAtPoi,
           MemoryModuleType::HeardBellTime,
           MemoryModuleType::BreedTarget,
           MemoryModuleType::InteractTarget,
           MemoryModuleType::WalkTarget,
           MemoryModuleType::LookTarget,
           MemoryModuleType::HurtBy,
           MemoryModuleType::HurtByEntity,
           MemoryModuleType::CantReachWalkTargetSince,
       }) {
    brain.registerMemory(mem);
  }

  // Register sensors once (26.1 Sensor.DEFAULT_SCAN_RATE = 20, GolemSensor = 200,
  // SecondaryPoiSensor = 40), staggered via randomlyDelayStart on entity RNG.
  if (brain.sensors().empty()) {
    Random *rng = &villager.getRandom();
    brain.addSensor(std::make_unique<NearestLivingEntitiesSensor>(20), rng);
    brain.addSensor(std::make_unique<PlayerSensor>(20), rng);
    brain.addSensor(std::make_unique<NearestItemSensor>(20), rng);
    brain.addSensor(std::make_unique<HurtBySensor>(20), rng);
    brain.addSensor(std::make_unique<VillagerHostilesSensor>(20), rng);
    brain.addSensor(std::make_unique<GolemSensor>(200), rng);
    brain.addSensor(std::make_unique<VillagerBabiesSensor>(20), rng);
    brain.addSensor(
        std::make_unique<SecondaryPoiSensor>(
            SecondaryPoiSensor::EntityPredicate{[](const LivingEntity &body) {
              const auto *v = dynamic_cast<const Villager *>(&body);
              return v != nullptr &&
                     v->profession() == VillagerProfessionId::Farmer;
            }},
            SecondaryPoiSensor::BlockPredicate{}, 40),
        rng);
  }

  brain.removeAllBehaviors();
  brain.setCoreActivities({Activity::Core});
  brain.setDefaultActivity(Activity::Idle);

  // Activity::Core
  std::vector<std::pair<int, std::unique_ptr<Behavior>>> core;
  core.emplace_back(0, std::make_unique<SwimBehavior>(0.8f));
  core.emplace_back(0, std::make_unique<LookAtTargetSink>());
  core.emplace_back(0, std::make_unique<VillagerPanicTrigger>());
  core.emplace_back(0, std::make_unique<WakeUpBehavior>());
  core.emplace_back(0, std::make_unique<ValidateNearbyPoiBehavior>());
  core.emplace_back(1, std::make_unique<MoveToTargetSink>());
  core.emplace_back(2, std::make_unique<PoiCompetitorScanBehavior>());
  core.emplace_back(3, std::make_unique<LookAndFollowTradingPlayerSink>());
  core.emplace_back(5, std::make_unique<GoToWantedItemBehavior>(
                           Villager::kSpeedModifier, 4));
  core.emplace_back(6, std::make_unique<AcquirePoiBehavior>(
                           AcquirePoiBehavior::Kind::JobSite));
  core.emplace_back(7, std::make_unique<GoToPotentialJobSiteBehavior>(
                           Villager::kSpeedModifier));
  core.emplace_back(8, std::make_unique<YieldJobSiteBehavior>());
  core.emplace_back(10, std::make_unique<AcquirePoiBehavior>(
                            AcquirePoiBehavior::Kind::Home));
  core.emplace_back(10, std::make_unique<AcquirePoiBehavior>(
                            AcquirePoiBehavior::Kind::MeetingPoint));
  core.emplace_back(10, std::make_unique<AssignProfessionFromJobSiteBehavior>());
  brain.addActivity(Activity::Core, std::move(core));

  // Activity::Panic
  std::vector<std::pair<int, std::unique_ptr<Behavior>>> panic;
  panic.emplace_back(0, std::make_unique<VillagerCalmDownBehavior>());
  panic.emplace_back(1, std::make_unique<SetWalkTargetAwayFromBehavior>(
                            MemoryModuleType::NearestHostile,
                            kPanicSpeedModifier, 12, false));
  panic.emplace_back(1, std::make_unique<SetWalkTargetAwayFromBehavior>(
                            MemoryModuleType::HurtByEntity, kPanicSpeedModifier,
                            12, false));
  panic.emplace_back(3, std::make_unique<RandomStrollBehavior>(
                            kPanicSpeedModifier, 4, 2, 10));
  brain.addActivity(Activity::Panic, std::move(panic));

  // Activity::Work (adult) or Activity::Play (baby)
  if (villager.isBaby()) {
    std::vector<std::pair<int, std::unique_ptr<Behavior>>> play;
    play.emplace_back(2, std::make_unique<RandomStrollBehavior>(
                             Villager::kSpeedModifier, 8, 4, 40));
    play.emplace_back(5, std::make_unique<LookAtNearbyEntityBehavior>());
    brain.addActivity(Activity::Play, std::move(play));
  } else {
    std::vector<std::pair<int, std::unique_ptr<Behavior>>> work;
    work.emplace_back(2, std::make_unique<SetWalkTargetFromBlockMemoryBehavior>(
                             MemoryModuleType::JobSite,
                             Villager::kSpeedModifier, 1, 100, 1200));
    work.emplace_back(3, std::make_unique<GiveGiftToHeroBehavior>());
    work.emplace_back(5, std::make_unique<WorkAtPoiBehavior>());
    if (villager.profession() == VillagerProfessionId::Farmer) {
      work.emplace_back(5, std::make_unique<HarvestFarmlandBehavior>());
      work.emplace_back(5, std::make_unique<UseBonemealBehavior>());
    }
    work.emplace_back(5, std::make_unique<StrollAroundPoiBehavior>(
                             MemoryModuleType::JobSite, kStrollSpeedModifier,
                             4));
    work.emplace_back(6, std::make_unique<LookAtNearbyEntityBehavior>());
    brain.addActivity(
        Activity::Work, std::move(work),
        {{MemoryModuleType::JobSite, MemoryStatus::ValuePresent}});
  }

  // Activity::Rest
  std::vector<std::pair<int, std::unique_ptr<Behavior>>> rest;
  rest.emplace_back(2, std::make_unique<SetWalkTargetFromBlockMemoryBehavior>(
                           MemoryModuleType::Home, Villager::kSpeedModifier, 1,
                           150, 1200));
  rest.emplace_back(3, std::make_unique<SleepInBedBehavior>());
  rest.emplace_back(5, std::make_unique<RandomStrollBehavior>(
                           Villager::kSpeedModifier, 8, 4, 60));
  rest.emplace_back(6, std::make_unique<LookAtNearbyEntityBehavior>());
  brain.addActivity(Activity::Rest, std::move(rest));

  // Activity::Meet
  std::vector<std::pair<int, std::unique_ptr<Behavior>>> meet;
  meet.emplace_back(2, std::make_unique<SetWalkTargetFromBlockMemoryBehavior>(
                           MemoryModuleType::MeetingPoint,
                           Villager::kSpeedModifier, 6, 100, 200));
  meet.emplace_back(2, std::make_unique<SocializeOrInteractBehavior>(
                           SocializeOrInteractBehavior::Mode::MeetGossip));
  meet.emplace_back(3, std::make_unique<TradeWithVillagerBehavior>());
  meet.emplace_back(3, std::make_unique<GiveGiftToHeroBehavior>());
  meet.emplace_back(4, std::make_unique<StrollAroundPoiBehavior>(
                           MemoryModuleType::MeetingPoint,
                           kStrollSpeedModifier, 8));
  meet.emplace_back(5, std::make_unique<LookAtNearbyEntityBehavior>());
  brain.addActivity(
      Activity::Meet, std::move(meet),
      {{MemoryModuleType::MeetingPoint, MemoryStatus::ValuePresent}});

  // Activity::Idle
  std::vector<std::pair<int, std::unique_ptr<Behavior>>> idle;
  idle.emplace_back(2, std::make_unique<SocializeOrInteractBehavior>(
                           SocializeOrInteractBehavior::Mode::Breed));
  idle.emplace_back(2, std::make_unique<SocializeOrInteractBehavior>(
                           SocializeOrInteractBehavior::Mode::FoodShare));
  idle.emplace_back(3, std::make_unique<VillagerMakeLoveBehavior>());
  idle.emplace_back(3, std::make_unique<TradeWithVillagerBehavior>());
  idle.emplace_back(3, std::make_unique<GiveGiftToHeroBehavior>());
  idle.emplace_back(4, std::make_unique<RandomStrollBehavior>(
                           kStrollSpeedModifier, 8, 4, 60));
  idle.emplace_back(5, std::make_unique<LookAtNearbyEntityBehavior>());
  brain.addActivity(Activity::Idle, std::move(idle));

  brain.useDefaultActivity();
}

void VillagerAi::updateActivity(World &world, Villager &villager) {
  Brain &brain = villager.brain();
  if (brain.hasMemoryValue(MemoryModuleType::HurtBy) ||
      brain.hasMemoryValue(MemoryModuleType::NearestHostile)) {
    if (villager.isSleeping()) {
      villager.stopSleeping(world);
    }
    brain.setActiveActivityIfPossible(Activity::Panic);
    return;
  }

  if (brain.isActive(Activity::Panic)) {
    const bool hurtEntityActive = [&]() {
      if (auto hurtEnt =
              getLivingFromMemory(brain, MemoryModuleType::HurtByEntity)) {
        return hurtEnt->isAlive() &&
               (hurtEnt->distanceToSqr(villager) <= 36.0 ||
                villager.tickCount - villager.lastHurtByMobTimestamp() <= 36);
      }
      return false;
    }();
    if (hurtEntityActive) {
      return;
    }
    brain.eraseMemory(MemoryModuleType::HurtByEntity);
  }

  const Activity scheduled =
      villagerActivityAtDayTime(world.dayTime(), villager.isBaby());
  const std::array<Activity, 2> candidates{scheduled, Activity::Idle};
  brain.setActiveActivityToFirstValid(candidates);
}

} // namespace tuff
