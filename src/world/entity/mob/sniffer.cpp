#include "tuff/world/entity/mob/sniffer.hpp"
#include "tuff/world/block/block.hpp"
#include "tuff/world/block/block_tags.hpp"
#include "tuff/world/entity/ai/goal/animal_goals.hpp"
#include "tuff/world/entity/ai/navigation/path_navigation.hpp"
#include "tuff/world/entity/ai/util/random_pos.hpp"
#include "tuff/world/entity/item/item_entity.hpp"
#include "tuff/world/entity/player.hpp"
#include "tuff/world/item/item.hpp"
#include "tuff/world/level/gameevent/game_event.hpp"
#include "tuff/world/level/world.hpp"
#include "tuff/world/level/world_border.hpp"
#include "world/entity/entity_nbt_helpers.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <memory>
#include <numbers>
#include <utility>
#include <vector>

namespace tuff {
namespace {

constexpr double kPi = std::numbers::pi;

bool itemTagged(const ItemStack &stack, std::string_view tag) {
  return !stack.empty() && stack.item() != nullptr && stack.item()->hasTag(tag);
}

std::shared_ptr<ServerPlayer> findNearestPlayerForSniffer(World &world,
                                                          const Mob &mob,
                                                          double range) {
  const double rangeSq = range * range;
  std::shared_ptr<ServerPlayer> best;
  double bestDistSq = rangeSq;
  for (Entity *e : world.players()) {
    auto *sp = dynamic_cast<ServerPlayer *>(e);
    if (!sp || sp->isRemoved() || sp->spectator || !sp->isAlive())
      continue;
    const double dSq = mob.distanceToSqr(*sp);
    if (dSq <= bestDistSq) {
      if (auto locked = std::dynamic_pointer_cast<ServerPlayer>(
              sp->weak_from_this().lock())) {
        bestDistSq = dSq;
        best = std::move(locked);
      }
    }
  }
  return best;
}

class SnifferSensor final : public Sensor {
public:
  explicit SnifferSensor(int scanRate = 10) : Sensor(scanRate) {}

  std::vector<MemoryModuleType> requiredMemories() const override {
    return {MemoryModuleType::TemptingPlayer,
            MemoryModuleType::IsTempted};
  }

  void doTick(World &world, LivingEntity &body) override {
    if (!brain_)
      return;
    auto *mob = dynamic_cast<Mob *>(&body);
    if (!mob)
      return;
    const double range = 16.0;
    const double rangeSq = range * range;
    std::shared_ptr<ServerPlayer> tempting;
    double bestDistSq = rangeSq;
    for (Entity *e : world.players()) {
      auto *sp = dynamic_cast<ServerPlayer *>(e);
      if (!sp || sp->isRemoved() || sp->spectator || !sp->isAlive())
        continue;
      const double dSq = mob->distanceToSqr(*sp);
      if (dSq > bestDistSq)
        continue;
      const bool mainTempt = itemTagged(
          sp->getItemBySlot(EquipmentSlot::MainHand), "minecraft:sniffer_food");
      const bool offTempt = itemTagged(
          sp->getItemBySlot(EquipmentSlot::OffHand), "minecraft:sniffer_food");
      if (mainTempt || offTempt) {
        if (auto locked = std::dynamic_pointer_cast<ServerPlayer>(
                sp->weak_from_this().lock())) {
          bestDistSq = dSq;
          tempting = std::move(locked);
        }
      }
    }
    if (tempting && !brain_->hasMemoryValue(MemoryModuleType::TemptationCooldownTicks)) {
      brain_->setMemory(MemoryModuleType::TemptingPlayer,
                        std::weak_ptr<Entity>(tempting));
      brain_->setMemory(MemoryModuleType::IsTempted, true);
    } else {
      brain_->eraseMemory(MemoryModuleType::TemptingPlayer);
      brain_->setMemory(MemoryModuleType::IsTempted, false);
    }
  }
};

class SnifferSwimBehavior final : public Behavior {
public:
  explicit SnifferSwimBehavior(float chance = 0.8f)
      : Behavior({}, 0, 0), chance_(chance) {}

protected:
  bool checkExtraStartConditions(World &, LivingEntity &body) override {
    return body.isInWater() || body.isInLava();
  }
  bool canStillUse(World &w, LivingEntity &b, std::int64_t) override {
    return checkExtraStartConditions(w, b);
  }
  void tick(World &world, LivingEntity &body, std::int64_t) override {
    if (world.random.nextFloat() < chance_) {
      if (auto *mob = dynamic_cast<Mob *>(&body))
        mob->jumpControl().jump();
    }
  }

private:
  float chance_;
};

class SnifferMoveToTargetSink final : public Behavior {
public:
  SnifferMoveToTargetSink()
      : Behavior({{MemoryModuleType::WalkTarget, MemoryStatus::ValuePresent}},
                 500, 700) {}

protected:
  bool canStillUse(World &, LivingEntity &, std::int64_t) override {
    return brain_ && brain_->hasMemoryValue(MemoryModuleType::WalkTarget);
  }
  void tick(World &world, LivingEntity &body, std::int64_t) override {
    auto *mob = dynamic_cast<Mob *>(&body);
    if (!mob || !brain_)
      return;
    const auto wt = brain_->getMemoryAs<Pos>(MemoryModuleType::WalkTarget);
    if (!wt.has_value())
      return;
    const Vec3 dest{wt->x + 0.5, static_cast<double>(wt->y), wt->z + 0.5};
    if ((dest - mob->position).lengthSqr() <= 2.25) {
      brain_->eraseMemory(MemoryModuleType::WalkTarget);
      mob->navigation().stop();
      return;
    }
    const double speed = mob->attributeValue(AttributeId::MovementSpeed);
    mob->moveControl().setWantedPosition(dest.x, dest.y, dest.z, speed > 0 ? 1.25 : 1.0);
    mob->lookControl().setLookAt(dest.x, mob->eyePosition().y, dest.z, 30.0f, 30.0f);
    if (mob->navigation().isDone())
      mob->navigation().moveTo(world, dest.x, dest.y, dest.z, 1.25);
  }
  void stop(World &, LivingEntity &body, std::int64_t) override {
    if (auto *mob = dynamic_cast<Mob *>(&body))
      mob->navigation().stop();
  }
};

class SnifferBreedGoal final : public BreedGoal {
public:
  explicit SnifferBreedGoal(Sniffer &sniffer) : BreedGoal(sniffer, 1.0) {}

  bool canUse(World &world) override {
    if (!animal_.isInLove())
      return false;
    partner_.reset();
    const auto targeting =
        TargetingConditions::forNonCombat().setRange(8.0).ignoreLineOfSight();
    double closestDistance = 8.0 * 8.0 + 1.0;
    for (Entity *entity : world.entitiesIn(animal_.boundingBox().inflate(8.0))) {
      auto *candidate = dynamic_cast<Sniffer *>(entity);
      if (!candidate || !candidate->isAlive() || candidate->isPanicking() ||
          !animal_.canMate(*candidate) ||
          !targeting.test(world, &animal_, *candidate)) {
        continue;
      }
      const double distance = animal_.distanceToSqr(*candidate);
      if (distance < closestDistance &&
          animal_.hasLineOfSight(world, *candidate)) {
        if (auto partner = std::dynamic_pointer_cast<Sniffer>(
                candidate->weak_from_this().lock())) {
          partner_ = partner;
          closestDistance = distance;
        }
      }
    }
    return !partner_.expired();
  }

  bool canContinueToUse(World &world) override {
    const auto partner = partner_.lock();
    return partner && BreedGoal::canContinueToUse(world) &&
           animal_.canMate(*partner) && animal_.hasLineOfSight(world, *partner);
  }
};

class SnifferMatingBehavior final : public Behavior {
public:
  explicit SnifferMatingBehavior(Sniffer &sniffer)
      : Behavior({}, 100, 100), breed_(sniffer) {}

protected:
  bool checkExtraStartConditions(World &world, LivingEntity &) override {
    return breed_.canUse(world);
  }

  void start(World &world, LivingEntity &body, std::int64_t) override {
    brain_->eraseMemory(MemoryModuleType::WalkTarget);
    brain_->eraseMemory(MemoryModuleType::LookTarget);
    brain_->setMemory(MemoryModuleType::BreedTarget, true);
    static_cast<Sniffer &>(body).transitionTo(Sniffer::State::Idling);
    breed_.start(world);
  }

  bool canStillUse(World &world, LivingEntity &, std::int64_t) override {
    return breed_.canContinueToUse(world);
  }

  void tick(World &world, LivingEntity &, std::int64_t) override {
    breed_.tick(world);
  }

  void stop(World &world, LivingEntity &, std::int64_t) override {
    breed_.stop(world);
    brain_->eraseMemory(MemoryModuleType::BreedTarget);
  }

private:
  SnifferBreedGoal breed_;
};

class SnifferFollowTemptationBehavior final : public Behavior {
public:
  SnifferFollowTemptationBehavior()
      : Behavior(
            {{MemoryModuleType::TemptingPlayer, MemoryStatus::ValuePresent},
             {MemoryModuleType::TemptationCooldownTicks,
              MemoryStatus::ValueAbsent},
             {MemoryModuleType::BreedTarget, MemoryStatus::ValueAbsent}},
            40, 80) {}

protected:
  bool canStillUse(World &, LivingEntity &, std::int64_t) override {
    return brain_ && brain_->hasMemoryValue(MemoryModuleType::TemptingPlayer) &&
           !brain_->hasMemoryValue(MemoryModuleType::BreedTarget);
  }
  void tick(World &, LivingEntity &, std::int64_t) override {
    if (!brain_)
      return;
    const auto wp =
        brain_->getMemoryAs<std::weak_ptr<Entity>>(MemoryModuleType::TemptingPlayer);
    if (!wp.has_value())
      return;
    if (auto sp = wp->lock()) {
      brain_->setMemory(MemoryModuleType::WalkTarget, sp->blockPosition());
      brain_->setMemory(MemoryModuleType::LookTarget,
                        std::weak_ptr<Entity>(sp));
    }
  }
  void stop(World &, LivingEntity &, std::int64_t) override {
    if (brain_) {
      brain_->eraseMemory(MemoryModuleType::WalkTarget);
      brain_->setMemoryWithExpiry(MemoryModuleType::TemptationCooldownTicks,
                                  100, 100);
    }
  }
};

class SnifferSniffingBehavior final : public Behavior {
public:
  SnifferSniffingBehavior()
      : Behavior({{MemoryModuleType::WalkTarget, MemoryStatus::ValueAbsent},
                  {MemoryModuleType::SnifferSniffingTarget,
                   MemoryStatus::ValueAbsent},
                  {MemoryModuleType::SniffCooldown, MemoryStatus::ValueAbsent},
                  {MemoryModuleType::BreedTarget, MemoryStatus::ValueAbsent}},
                 40, 80) {}

protected:
  bool checkExtraStartConditions(World &, LivingEntity &body) override {
    auto *sniffer = dynamic_cast<Sniffer *>(&body);
    return sniffer && !sniffer->isBaby() && sniffer->canSniff();
  }
  bool canStillUse(World &, LivingEntity &body, std::int64_t) override {
    auto *sniffer = dynamic_cast<Sniffer *>(&body);
    return sniffer && sniffer->canSniff();
  }
  void start(World &, LivingEntity &body, std::int64_t) override {
    if (auto *sniffer = dynamic_cast<Sniffer *>(&body))
      sniffer->transitionTo(Sniffer::State::Sniffing);
  }
  void stop(World &world, LivingEntity &body, std::int64_t timestamp) override {
    auto *sniffer = dynamic_cast<Sniffer *>(&body);
    if (!sniffer || !brain_)
      return;
    const bool finished = timedOut(timestamp);
    sniffer->transitionTo(Sniffer::State::Idling);
    if (finished) {
      if (const auto target = sniffer->calculateDigPosition(world)) {
        brain_->setMemory(MemoryModuleType::SnifferSniffingTarget, *target);
        brain_->setMemory(MemoryModuleType::WalkTarget, *target);
      }
    }
  }
};

class SnifferSearchingBehavior final : public Behavior {
public:
  SnifferSearchingBehavior()
      : Behavior(
            {{MemoryModuleType::WalkTarget, MemoryStatus::ValuePresent},
             {MemoryModuleType::SnifferSniffingTarget,
              MemoryStatus::ValuePresent}},
            600) {}

protected:
  bool checkExtraStartConditions(World &, LivingEntity &body) override {
    auto *sniffer = dynamic_cast<Sniffer *>(&body);
    return sniffer && sniffer->canSniff();
  }
  bool canStillUse(World &, LivingEntity &body, std::int64_t) override {
    auto *sniffer = dynamic_cast<Sniffer *>(&body);
    if (!sniffer || !brain_ || !sniffer->canSniff()) {
      if (sniffer)
        sniffer->transitionTo(Sniffer::State::Idling);
      return false;
    }
    const auto wt = brain_->getMemoryAs<Pos>(MemoryModuleType::WalkTarget);
    const auto st =
        brain_->getMemoryAs<Pos>(MemoryModuleType::SnifferSniffingTarget);
    return wt.has_value() && st.has_value() && *wt == *st;
  }
  void start(World &, LivingEntity &body, std::int64_t) override {
    if (auto *sniffer = dynamic_cast<Sniffer *>(&body))
      sniffer->transitionTo(Sniffer::State::Searching);
  }
  void stop(World &world, LivingEntity &body, std::int64_t) override {
    auto *sniffer = dynamic_cast<Sniffer *>(&body);
    if (!sniffer || !brain_)
      return;
    if (sniffer->canDig(world) && sniffer->canSniff())
      brain_->setMemory(MemoryModuleType::SnifferDigging, true);
    brain_->eraseMemory(MemoryModuleType::WalkTarget);
    brain_->eraseMemory(MemoryModuleType::SnifferSniffingTarget);
  }
};

class SnifferDiggingBehavior final : public Behavior {
public:
  SnifferDiggingBehavior()
      : Behavior(
            {{MemoryModuleType::WalkTarget, MemoryStatus::ValueAbsent},
             {MemoryModuleType::SnifferDigging, MemoryStatus::ValuePresent},
             {MemoryModuleType::SniffCooldown, MemoryStatus::ValueAbsent}},
            160, 180) {}

protected:
  bool checkExtraStartConditions(World &, LivingEntity &body) override {
    auto *sniffer = dynamic_cast<Sniffer *>(&body);
    return sniffer && sniffer->canSniff();
  }
  bool canStillUse(World &world, LivingEntity &body, std::int64_t) override {
    auto *sniffer = dynamic_cast<Sniffer *>(&body);
    return sniffer && brain_ &&
           brain_->hasMemoryValue(MemoryModuleType::SnifferDigging) &&
           sniffer->canDig(world) && !sniffer->isInLove();
  }
  void start(World &, LivingEntity &body, std::int64_t) override {
    if (auto *sniffer = dynamic_cast<Sniffer *>(&body))
      sniffer->transitionTo(Sniffer::State::Digging);
  }
  void stop(World &, LivingEntity &body, std::int64_t timestamp) override {
    auto *sniffer = dynamic_cast<Sniffer *>(&body);
    if (!sniffer || !brain_)
      return;
    if (timedOut(timestamp)) {
      brain_->setMemoryWithExpiry(MemoryModuleType::SniffCooldown, true,
                                  Sniffer::kSniffingCooldownTicks);
    } else {
      brain_->eraseMemory(MemoryModuleType::SnifferDigging);
      brain_->eraseMemory(MemoryModuleType::SnifferSniffingTarget);
      sniffer->transitionTo(Sniffer::State::Idling);
    }
  }
};

class SnifferFinishedDiggingBehavior final : public Behavior {
public:
  SnifferFinishedDiggingBehavior()
      : Behavior(
            {{MemoryModuleType::WalkTarget, MemoryStatus::ValueAbsent},
             {MemoryModuleType::SnifferDigging, MemoryStatus::ValuePresent},
             {MemoryModuleType::SniffCooldown, MemoryStatus::ValuePresent}},
            40, 40) {}

protected:
  bool canStillUse(World &, LivingEntity &, std::int64_t) override {
    return brain_ && brain_->hasMemoryValue(MemoryModuleType::SnifferDigging);
  }
  void start(World &, LivingEntity &body, std::int64_t) override {
    if (auto *sniffer = dynamic_cast<Sniffer *>(&body))
      sniffer->transitionTo(Sniffer::State::Rising);
  }
  void stop(World &, LivingEntity &body, std::int64_t timestamp) override {
    auto *sniffer = dynamic_cast<Sniffer *>(&body);
    if (!sniffer || !brain_)
      return;
    const bool finished = timedOut(timestamp);
    sniffer->transitionTo(Sniffer::State::Idling);
    if (finished)
      sniffer->storeExploredPosition(sniffer->blockPosition().relative(Direction::Down));
    brain_->eraseMemory(MemoryModuleType::SnifferDigging);
    brain_->setMemory(MemoryModuleType::SnifferHappy, true);
  }
};

class SnifferRandomStrollBehavior final : public Behavior {
public:
  SnifferRandomStrollBehavior()
      : Behavior({{MemoryModuleType::WalkTarget, MemoryStatus::ValueAbsent},
                  {MemoryModuleType::SnifferDigging, MemoryStatus::ValueAbsent},
                  {MemoryModuleType::BreedTarget, MemoryStatus::ValueAbsent}},
                 10, 40) {}

protected:
  bool checkExtraStartConditions(World &world, LivingEntity &body) override {
    auto *mob = dynamic_cast<PathfinderMob *>(&body);
    if (!mob || !brain_ || world.random.nextInt(4) != 0)
      return false;
    if (auto target = LandRandomPos::getPos(world, *mob, 10, 4)) {
      brain_->setMemory(
          MemoryModuleType::WalkTarget,
          Pos{static_cast<int>(std::floor(target->x)),
              static_cast<int>(std::floor(target->y)),
              static_cast<int>(std::floor(target->z))});
    }
    return false;
  }
};

} // namespace

// ===========================================================================
// Sniffer
// ===========================================================================

Sniffer::Sniffer(std::string_view typeId) : Animal(typeId) {
  entityData_.define(kDataStateId, EntityDataSerializer::Int,
                     static_cast<int>(State::Idling));
  entityData_.define(kDataDropSeedAtTickId, EntityDataSerializer::Int, 0);
  initBrain();
}

void Sniffer::initBrain() {
  brain_.registerMemory(MemoryModuleType::BreedTarget);
  brain_.registerMemory(MemoryModuleType::TemptingPlayer);
  brain_.registerMemory(MemoryModuleType::TemptationCooldownTicks);
  brain_.registerMemory(MemoryModuleType::IsTempted);
  brain_.registerMemory(MemoryModuleType::WalkTarget);
  brain_.registerMemory(MemoryModuleType::LookTarget);
  brain_.registerMemory(MemoryModuleType::SniffCooldown);
  brain_.registerMemory(MemoryModuleType::SnifferSniffingTarget);
  brain_.registerMemory(MemoryModuleType::SnifferDigging);
  brain_.registerMemory(MemoryModuleType::SnifferHappy);

  brain_.addSensor(std::make_unique<SnifferSensor>(10));

  std::vector<std::pair<int, std::unique_ptr<Behavior>>> core;
  core.emplace_back(0, std::make_unique<SnifferSwimBehavior>(0.8f));
  core.emplace_back(0, std::make_unique<SnifferMoveToTargetSink>());
  brain_.addActivity(Activity::Core, std::move(core));

  std::vector<std::pair<int, std::unique_ptr<Behavior>>> idle;
  idle.emplace_back(0, std::make_unique<SnifferMatingBehavior>(*this));
  idle.emplace_back(1, std::make_unique<SnifferFollowTemptationBehavior>());
  idle.emplace_back(1, std::make_unique<SnifferSniffingBehavior>());
  idle.emplace_back(2, std::make_unique<SnifferRandomStrollBehavior>());
  brain_.addActivity(
      Activity::Idle, std::move(idle),
      {{MemoryModuleType::SnifferDigging, MemoryStatus::ValueAbsent}});

  std::vector<std::pair<int, std::unique_ptr<Behavior>>> sniff;
  sniff.emplace_back(0, std::make_unique<SnifferSearchingBehavior>());
  brain_.addActivity(
      Activity::Sniff, std::move(sniff),
      {{MemoryModuleType::SnifferSniffingTarget, MemoryStatus::ValuePresent},
       {MemoryModuleType::WalkTarget, MemoryStatus::ValuePresent}});

  std::vector<std::pair<int, std::unique_ptr<Behavior>>> dig;
  dig.emplace_back(0, std::make_unique<SnifferDiggingBehavior>());
  dig.emplace_back(0, std::make_unique<SnifferFinishedDiggingBehavior>());
  brain_.addActivity(
      Activity::Dig, std::move(dig),
      {{MemoryModuleType::WalkTarget, MemoryStatus::ValueAbsent},
       {MemoryModuleType::SnifferDigging, MemoryStatus::ValuePresent}});

  brain_.setCoreActivities({Activity::Core});
  brain_.setDefaultActivity(Activity::Idle);
  brain_.useDefaultActivity();
}

Sniffer::State Sniffer::state() const {
  const int raw = entityData_.get<int>(kDataStateId);
  if (raw < 0 || raw > static_cast<int>(State::Rising))
    return State::Idling;
  return static_cast<State>(raw);
}

int Sniffer::dropSeedAtTick() const {
  return entityData_.get<int>(kDataDropSeedAtTickId);
}

Sniffer &Sniffer::transitionTo(State nextState) {
  entityData_.set(kDataStateId, static_cast<int>(nextState));
  if (nextState == State::Digging) {
    entityData_.set(kDataDropSeedAtTickId,
                    ticksInCurrentTick_ + kDiggingDropSeedOffsetTicks);
    if (lastWorld_)
      lastWorld_->broadcastEntityEvent(*this,
                                       EntityEvent::SnifferDiggingSound);
  }
  if (nextState == State::FeelingHappy || nextState == State::Sniffing ||
      nextState == State::Scenting || nextState == State::Rising) {
    if (lastWorld_) {
      const char *sound = (nextState == State::FeelingHappy)
                              ? "minecraft:entity.sniffer.happy"
                          : (nextState == State::Sniffing)
                              ? "minecraft:entity.sniffer.sniffing"
                          : (nextState == State::Scenting)
                              ? "minecraft:entity.sniffer.scenting"
                              : "minecraft:entity.sniffer.digging_stop";
      lastWorld_->playEntitySound(sound, SoundSource::Neutral, *this, 1.0f,
                                  1.0f);
    }
  }
  refreshDimensions();
  return *this;
}

bool Sniffer::canSniff() const {
  const auto tempted = brain_.getMemoryAs<bool>(MemoryModuleType::IsTempted);
  return !tempted.value_or(false) && !isPanicking() && !isInWater() &&
         !isInLove() && onGround && !isPassenger() && !isLeashed();
}

Pos Sniffer::headBlock() const {
  const double rad = static_cast<double>(yaw) * (kPi / 180.0);
  const Vec3 forward{-std::sin(rad), 0.0, std::cos(rad)};
  const Vec3 headPos = position + forward * 2.25;
  return Pos{static_cast<int>(std::floor(headPos.x)),
             static_cast<int>(std::floor(position.y + 0.2)),
             static_cast<int>(std::floor(headPos.z))};
}

bool Sniffer::canDigAt(World &world, Pos pos) const {
  if (!world.worldBorder().isWithinBounds(pos) ||
      !world.hasTag(world.getBlock(pos), BlockTag::SnifferDiggableBlock))
    return false;
  for (const Pos &explored : exploredPositions_) {
    if (explored == pos)
      return false;
  }
  auto &nav = const_cast<PathNavigation &>(navigation());
  const auto path = nav.createPath(world, pos, 1);
  return path && path->canReach();
}

bool Sniffer::canDig(World &world) const {
  const auto tempted = brain_.getMemoryAs<bool>(MemoryModuleType::IsTempted);
  if (isPanicking() || tempted.value_or(false) || isBaby() || isInWater() ||
      !onGround || isPassenger()) {
    return false;
  }
  return canDigAt(world, headBlock().relative(Direction::Down));
}

std::optional<Pos> Sniffer::calculateDigPosition(World &world) const {
  for (int idx = 0; idx < 5; ++idx) {
    if (auto p = LandRandomPos::getPos(world, const_cast<Sniffer &>(*this),
                                       10 + 2 * idx, 3)) {
      const Pos candidate{static_cast<int>(std::floor(p->x)),
                          static_cast<int>(std::floor(p->y)) - 1,
                          static_cast<int>(std::floor(p->z))};
      if (canDigAt(world, candidate))
        return candidate;
    }
  }
  return std::nullopt;
}

void Sniffer::storeExploredPosition(Pos pos) {
  exploredPositions_.erase(
      std::remove(exploredPositions_.begin(), exploredPositions_.end(), pos),
      exploredPositions_.end());
  exploredPositions_.insert(exploredPositions_.begin(), pos);
  if (exploredPositions_.size() > kMaxExploredPositions)
    exploredPositions_.resize(kMaxExploredPositions);
}

void Sniffer::dropSeed(World &world) {
  if (dropSeedAtTick() != ticksInCurrentTick_)
    return;
  const Pos head = headBlock();
  const Item &seedItem =
      (world.random.nextInt(2) == 0) ? Items::TORCHFLOWER_SEEDS
                                     : Items::PITCHER_POD;
  auto item = std::make_shared<ItemEntity>(
      world,
      Vec3{static_cast<double>(head.x), static_cast<double>(head.y),
           static_cast<double>(head.z)},
      ItemStack(seedItem, 1));
  item->pickupDelay = 10;
  world.addEntity(std::move(item));
  world.playEntitySound("minecraft:entity.sniffer.drop_seed",
                        SoundSource::Neutral, *this, 1.0f, 1.0f);
}

EntityDimensions Sniffer::getDimensions(Pose pose) const {
  EntityDimensions dims = Animal::getDimensions(pose);
  if (state() == State::Digging) {
    const float scale = isBaby() ? 0.5f : 1.0f;
    dims.height = std::max(0.1f, dims.height - 0.4f * scale);
    dims.eyeHeight = 0.81f * scale;
  }
  return dims;
}

bool Sniffer::isFood(const ItemStack &stack) const {
  return itemTagged(stack, "minecraft:sniffer_food");
}

bool Sniffer::canMate(const Animal &partner) const {
  const auto *other = dynamic_cast<const Sniffer *>(&partner);
  if (!other || other == this)
    return false;
  const auto validState = [](State s) {
    return s == State::Idling || s == State::Scenting ||
           s == State::FeelingHappy;
  };
  return validState(state()) && validState(other->state()) &&
         Animal::canMate(partner);
}

std::shared_ptr<AgeableMob>
Sniffer::getBreedOffspring(World &, const AgeableMob &) {
  auto baby = std::make_shared<Sniffer>();
  baby->setAge(kBabyStartAge);
  return baby;
}

void Sniffer::spawnChildFromBreeding(World &world, Animal &partner) {
  auto egg = std::make_shared<ItemEntity>(
      world, position, ItemStack(Items::SNIFFER_EGG, 1));
  egg->pickupDelay = 10;
  finishBreeding(world, partner);
  const float first = getRandom().nextFloat();
  const float pitch = (first - getRandom().nextFloat()) * 0.2f + 0.5f;
  world.playEntitySound("minecraft:entity.sniffer.egg_plop",
                        SoundSource::Neutral, *this, 1.0f, pitch);
  world.addEntity(std::move(egg));
}

bool Sniffer::interact(World &world, ServerPlayer &player) {
  const ItemStack &held = player.getItemBySlot(EquipmentSlot::MainHand);
  const bool feeding = isFood(held);
  const bool handled = Animal::interact(world, player);
  if (handled && feeding) {
    world.playEntitySound("minecraft:entity.sniffer.eat", SoundSource::Neutral,
                          *this, 1.0f, 1.0f);
  }
  return handled;
}

void Sniffer::die(World &world, const DamageSource &source) {
  transitionTo(State::Idling);
  Animal::die(world, source);
}

void Sniffer::tick(World &world) {
  lastWorld_ = &world;
  ++ticksInCurrentTick_;
  if (state() == State::Digging) {
    dropSeed(world);
    if (ticksInCurrentTick_ % 10 == 0) {
      world.gameEvent(GameEventId::EntityAction, headBlock(),
                      GameEventContext::of(this));
    }
  }
  Animal::tick(world);
}

void Sniffer::customServerAiStep(World &world) {
  brain_.tick(world, *this);
  static constexpr std::array<Activity, 3> kActivities{
      Activity::Dig, Activity::Sniff, Activity::Idle};
  brain_.setActiveActivityToFirstValid(kActivities);
  if (auto p = findNearestPlayerForSniffer(world, *this, 6.0);
      p != nullptr && state() == State::Idling) {
    lookControl().setLookAt(*p, 30.0f, 30.0f);
  }
  Animal::customServerAiStep(world);
}

SpawnGroupData Sniffer::finalizeSpawn(Random &random, float specialMultiplier,
                                      SpawnGroupData groupData,
                                      EntitySpawnReason reason) {
  groupData =
      Animal::finalizeSpawn(random, specialMultiplier, groupData, reason);
  if (isBaby())
    setAge(kBabyStartAge);
  return groupData;
}

void Sniffer::syncDataFields() { Animal::syncDataFields(); }

void Sniffer::addAdditionalSaveData(nbt::Tag &compound) const {
  Animal::addAdditionalSaveData(compound);
  if (!exploredPositions_.empty()) {
    nbt::Tag list = nbt::Tag::makeList(11);
    auto &entries = list.asList();
    for (const Pos &p : exploredPositions_) {
      entries.push_back(entity_nbt::makeIntArray({p.x, p.y, p.z}));
    }
    entity_nbt::addTag(compound, "explored_positions", std::move(list));
  }
}

void Sniffer::readAdditionalSaveData(const nbt::Tag &compound) {
  Animal::readAdditionalSaveData(compound);
  exploredPositions_.clear();
  if (const nbt::Tag *ep = entity_nbt::field(compound, "explored_positions");
      ep && ep->isList()) {
    for (const nbt::Tag &elem : ep->asList()) {
      if (elem.isIntArray() && elem.asInts().size() == 3) {
        const auto &v = elem.asInts();
        exploredPositions_.push_back(Pos{v[0], v[1], v[2]});
        if (exploredPositions_.size() >= kMaxExploredPositions)
          break;
      }
    }
  }
}

bool Sniffer::isAllowedAdditionalSaveField(std::string_view name) const {
  return name == "explored_positions" ||
         Animal::isAllowedAdditionalSaveField(name);
}

} // namespace tuff
