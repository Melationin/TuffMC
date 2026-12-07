#include "tuff/world/entity/mob.hpp"
#include "tuff/world/entity/ai/util/random_pos.hpp"
#include "tuff/world/entity/player.hpp"
#include "tuff/world/level/world.hpp"
#include "tuff/world/level/world_border.hpp"
#include "world/entity/entity_nbt_helpers.hpp"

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

bool closerThanXZ_Y(const Entity &a, const Entity &b, double distanceXZ,
                    double distanceY) noexcept {
  const double dx = b.position.x - a.position.x;
  const double dz = b.position.z - a.position.z;
  const double dy = std::abs(b.position.y - a.position.y);
  return (dx * dx + dz * dz) < (distanceXZ * distanceXZ) && dy < distanceY;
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

// ===========================================================================
// WardenEntitySensor (WardenEntitySensor.java)
// ===========================================================================

class WardenEntitySensor final : public Sensor {
public:
  explicit WardenEntitySensor(int scanRate = 20) : Sensor(scanRate) {}

  std::vector<MemoryModuleType> requiredMemories() const override {
    return {MemoryModuleType::NearestLivingEntities,
            MemoryModuleType::NearestAttackable};
  }

  void doTick(World &world, LivingEntity &body) override {
    if (!brain_)
      return;
    auto *warden = dynamic_cast<Warden *>(&body);
    if (!warden)
      return;

    const double range = body.attributeValue(AttributeId::FollowRange);
    const Aabb box =
        body.boundingBox().inflate(range, range, range);
    std::vector<Entity *> nearby = world.entitiesIn(box);
    std::vector<std::shared_ptr<LivingEntity>> livingList;
    livingList.reserve(nearby.size());
    for (Entity *e : nearby) {
      if (!e || e == &body || !e->isLiving() || !e->isAlive())
        continue;
      auto le = std::dynamic_pointer_cast<LivingEntity>(
          e->weak_from_this().lock());
      if (le)
        livingList.push_back(std::move(le));
    }

    std::sort(livingList.begin(), livingList.end(),
              [&body](const std::shared_ptr<LivingEntity> &a,
                      const std::shared_ptr<LivingEntity> &b) {
                return body.distanceToSqr(*a) < body.distanceToSqr(*b);
              });

    std::vector<std::weak_ptr<Entity>> weakList;
    weakList.reserve(livingList.size());
    std::shared_ptr<LivingEntity> closestPlayer;
    std::shared_ptr<LivingEntity> closestOther;
    for (const auto &le : livingList) {
      weakList.emplace_back(le);
      if (!warden->canTargetEntity(le.get()))
        continue;
      if (le->isPlayer()) {
        if (!closestPlayer)
          closestPlayer = le;
      } else {
        if (!closestOther)
          closestOther = le;
      }
    }

    brain_->setMemory(MemoryModuleType::NearestLivingEntities,
                      std::move(weakList));
    std::shared_ptr<LivingEntity> attackable =
        closestPlayer ? std::move(closestPlayer) : std::move(closestOther);
    if (attackable) {
      brain_->setMemory(MemoryModuleType::NearestAttackable,
                        std::weak_ptr<Entity>(attackable));
    } else {
      brain_->eraseMemory(MemoryModuleType::NearestAttackable);
    }
  }
};

// ===========================================================================
// Core Behaviors
// ===========================================================================

class WardenSwimBehavior final : public Behavior {
public:
  explicit WardenSwimBehavior(float chance = 0.8f)
      : Behavior({}, 0, 0), chance_(chance) {}

protected:
  bool checkExtraStartConditions(World &, LivingEntity &body) override {
    if (!body.isInWater() && !body.isInLava())
      return false;
    const double threshold = body.getFluidJumpThreshold();
    return (body.isInWater() && body.fluidHeight(false) > threshold) ||
           body.isInLava();
  }

  bool canStillUse(World &world, LivingEntity &body, std::int64_t) override {
    return checkExtraStartConditions(world, body);
  }

  void tick(World &world, LivingEntity &body, std::int64_t) override {
    auto *mob = dynamic_cast<Mob *>(&body);
    if (!mob)
      return;
    if (world.random.nextFloat() < chance_)
      mob->jumpControl().jump();
  }

private:
  float chance_;
};

class SetWardenLookTarget final : public Behavior {
public:
  SetWardenLookTarget()
      : Behavior({{MemoryModuleType::AttackTarget, MemoryStatus::ValueAbsent}},
                 0, 0) {}

protected:
  bool checkExtraStartConditions(World &, LivingEntity &) override {
    if (!brain_)
      return false;
    return brain_->hasMemoryValue(MemoryModuleType::RoarTarget) ||
           brain_->hasMemoryValue(MemoryModuleType::DisturbanceLocation);
  }

  void start(World &, LivingEntity &, std::int64_t) override {
    if (!brain_)
      return;
    if (auto roar = getLivingFromMemory(*brain_, MemoryModuleType::RoarTarget)) {
      brain_->setMemory(MemoryModuleType::LookTarget, roar->blockPosition());
      return;
    }
    if (const auto dist =
            brain_->getMemoryAs<Pos>(MemoryModuleType::DisturbanceLocation)) {
      brain_->setMemory(MemoryModuleType::LookTarget, *dist);
    }
  }
};

class WardenLookAtTargetSink final : public Behavior {
public:
  WardenLookAtTargetSink() : Behavior({}, 45, 90) {}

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
    if (auto target = getLivingFromMemory(*brain_, MemoryModuleType::LookTarget)) {
      mob->lookControl().setLookAt(*target, 30.0f, 30.0f);
    } else if (const auto pos =
                   brain_->getMemoryAs<Pos>(MemoryModuleType::LookTarget)) {
      mob->lookControl().setLookAt(static_cast<double>(pos->x) + 0.5,
                                   static_cast<double>(pos->y) + 0.5,
                                   static_cast<double>(pos->z) + 0.5, 30.0f,
                                   30.0f);
    } else if (const auto vec =
                   brain_->getMemoryAs<Vec3>(MemoryModuleType::LookTarget)) {
      mob->lookControl().setLookAt(vec->x, vec->y, vec->z, 30.0f, 30.0f);
    }
  }
};

class WardenMoveToTargetSink final : public Behavior {
public:
  WardenMoveToTargetSink()
      : Behavior({{MemoryModuleType::WalkTarget, MemoryStatus::ValuePresent}},
                 150, 250) {}

protected:
  bool canStillUse(World &, LivingEntity &, std::int64_t) override {
    return brain_ && brain_->hasMemoryValue(MemoryModuleType::WalkTarget);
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
    const double dx = wt->x - mob->position.x;
    const double dy = wt->y - mob->position.y;
    const double dz = wt->z - mob->position.z;
    const double distSqr = dx * dx + dy * dy + dz * dz;
    const double stopDistSqr =
        brain_->isActive(Activity::Investigate) ? 4.0 : 1.0;
    if (distSqr <= stopDistSqr) {
      mob->navigation().stop();
      brain_->eraseMemory(MemoryModuleType::WalkTarget);
      if (brain_->isActive(Activity::Investigate))
        brain_->eraseMemory(MemoryModuleType::DisturbanceLocation);
      return;
    }
    const double movedSqr = (wt->x - lastTarget_.x) * (wt->x - lastTarget_.x) +
                            (wt->y - lastTarget_.y) * (wt->y - lastTarget_.y) +
                            (wt->z - lastTarget_.z) * (wt->z - lastTarget_.z);
    if (mob->navigation().isDone() || movedSqr >= 1.0)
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

  double speedForActivity() const noexcept {
    if (!brain_)
      return 0.5;
    if (brain_->isActive(Activity::Fight))
      return 1.2;
    if (brain_->isActive(Activity::Investigate))
      return 0.7;
    return 0.5;
  }

  void repath(World &world, LivingEntity &body) {
    auto *mob = dynamic_cast<Mob *>(&body);
    if (!mob)
      return;
    const auto wt = resolveWalkTarget();
    if (!wt.has_value())
      return;
    lastTarget_ = *wt;
    const double speed = speedForActivity();
    if (!mob->navigation().moveTo(world, wt->x, wt->y, wt->z, speed))
      mob->moveControl().setWantedPosition(wt->x, wt->y, wt->z, speed);
  }

  Vec3 lastTarget_{};
};

// ===========================================================================
// Emerge / Dig / Roar / Sniff / Investigate Behaviors
// ===========================================================================

class EmergingBehavior final : public Behavior {
public:
  explicit EmergingBehavior(int ticks = Warden::kEmergeDuration)
      : Behavior({{MemoryModuleType::IsEmerging, MemoryStatus::ValuePresent},
                  {MemoryModuleType::WalkTarget, MemoryStatus::ValueAbsent}},
                 ticks) {}

protected:
  bool checkExtraStartConditions(World &, LivingEntity &) override {
    return brain_ && brain_->isActive(Activity::Emerge);
  }

  bool canStillUse(World &, LivingEntity &, std::int64_t) override {
    return brain_ && brain_->isActive(Activity::Emerge) &&
           brain_->hasMemoryValue(MemoryModuleType::IsEmerging);
  }

  void start(World &world, LivingEntity &body, std::int64_t) override {
    body.setPose(Pose::Emerging);
    world.playEntitySound("minecraft:entity.warden.emerge",
                          SoundSource::Hostile, body, 5.0f, 1.0f);
  }

  void stop(World &, LivingEntity &body, std::int64_t) override {
    if (body.pose() == Pose::Emerging)
      body.setPose(Pose::Standing);
  }
};

class DiggingBehavior final : public Behavior {
public:
  explicit DiggingBehavior(int ticks = Warden::kDiggingDuration)
      : Behavior({{MemoryModuleType::AttackTarget, MemoryStatus::ValueAbsent},
                  {MemoryModuleType::WalkTarget, MemoryStatus::ValueAbsent}},
                 ticks) {}

protected:
  bool checkExtraStartConditions(World &, LivingEntity &body) override {
    return brain_ && brain_->isActive(Activity::Dig) &&
           (body.onGround || body.isInWater() || body.isInLava());
  }

  bool canStillUse(World &, LivingEntity &body, std::int64_t) override {
    return brain_ && brain_->isActive(Activity::Dig) && !body.isRemoved();
  }

  void start(World &world, LivingEntity &body, std::int64_t timestamp) override {
    if (body.onGround) {
      body.setPose(Pose::Digging);
      world.playEntitySound("minecraft:entity.warden.dig", SoundSource::Hostile,
                            body, 5.0f, 1.0f);
    } else {
      world.playEntitySound("minecraft:entity.warden.agitated",
                            SoundSource::Hostile, body, 5.0f, 1.0f);
      stop(world, body, timestamp);
    }
  }

  void stop(World &, LivingEntity &body, std::int64_t) override {
    if (!body.isRemoved())
      body.discard();
  }
};

class SetRoarTargetBehavior final : public Behavior {
public:
  SetRoarTargetBehavior()
      : Behavior({{MemoryModuleType::RoarTarget, MemoryStatus::ValueAbsent},
                  {MemoryModuleType::AttackTarget, MemoryStatus::ValueAbsent}},
                 0, 0) {}

protected:
  bool checkExtraStartConditions(World &, LivingEntity &body) override {
    auto *warden = dynamic_cast<Warden *>(&body);
    if (!warden || !brain_)
      return false;
    auto angryAt = warden->getEntityAngryAt();
    if (!angryAt || !warden->canTargetEntity(angryAt.get()))
      return false;
    pendingTarget_ = angryAt;
    return true;
  }

  void start(World &, LivingEntity &, std::int64_t) override {
    auto target = pendingTarget_.lock();
    pendingTarget_.reset();
    if (!brain_ || !target)
      return;
    brain_->setMemory(MemoryModuleType::RoarTarget,
                      std::weak_ptr<Entity>(target));
    brain_->eraseMemory(MemoryModuleType::CantReachWalkTargetSince);
  }

private:
  std::weak_ptr<LivingEntity> pendingTarget_;
};

class RoarBehavior final : public Behavior {
public:
  RoarBehavior()
      : Behavior({{MemoryModuleType::RoarTarget, MemoryStatus::ValuePresent},
                  {MemoryModuleType::AttackTarget, MemoryStatus::ValueAbsent}},
                 Warden::kRoarDuration) {}

protected:
  bool checkExtraStartConditions(World &, LivingEntity &) override {
    return brain_ && brain_->isActive(Activity::Roar);
  }

  bool canStillUse(World &, LivingEntity &, std::int64_t) override {
    return brain_ && brain_->isActive(Activity::Roar) &&
           brain_->hasMemoryValue(MemoryModuleType::RoarTarget);
  }

  void start(World &world, LivingEntity &body, std::int64_t) override {
    auto *warden = dynamic_cast<Warden *>(&body);
    if (!warden || !brain_)
      return;
    brain_->setMemoryWithExpiry(MemoryModuleType::RoarSoundDelay, true, 25);
    brain_->eraseMemory(MemoryModuleType::WalkTarget);
    if (auto target =
            getLivingFromMemory(*brain_, MemoryModuleType::RoarTarget)) {
      brain_->setMemory(MemoryModuleType::LookTarget,
                        std::weak_ptr<Entity>(target));
      warden->lookControl().setLookAt(*target, 30.0f, 30.0f);
      body.setPose(Pose::Roaring);
      warden->increaseAngerAt(&world, target.get(), 20, false);
    } else {
      body.setPose(Pose::Roaring);
    }
  }

  void tick(World &world, LivingEntity &body, std::int64_t) override {
    if (!brain_)
      return;
    if (!brain_->hasMemoryValue(MemoryModuleType::RoarSoundDelay) &&
        !brain_->hasMemoryValue(MemoryModuleType::RoarSoundCooldown)) {
      brain_->setMemoryWithExpiry(MemoryModuleType::RoarSoundCooldown, true,
                                  Warden::kRoarDuration - 25);
      world.playEntitySound("minecraft:entity.warden.roar",
                            SoundSource::Hostile, body, 3.0f, 1.0f);
    }
  }

  void stop(World &, LivingEntity &body, std::int64_t) override {
    if (body.pose() == Pose::Roaring)
      body.setPose(Pose::Standing);
    auto *warden = dynamic_cast<Warden *>(&body);
    if (warden && brain_) {
      if (auto target =
              getLivingFromMemory(*brain_, MemoryModuleType::RoarTarget)) {
        if (warden->canTargetEntity(target.get()))
          warden->setAttackTarget(target);
      }
      brain_->eraseMemory(MemoryModuleType::RoarTarget);
    }
  }
};

class GoToDisturbanceBehavior final : public Behavior {
public:
  GoToDisturbanceBehavior()
      : Behavior(
            {{MemoryModuleType::DisturbanceLocation, MemoryStatus::ValuePresent}},
            0, 0) {}

protected:
  bool checkExtraStartConditions(World &, LivingEntity &) override {
    return brain_ && brain_->isActive(Activity::Investigate) &&
           brain_->hasMemoryValue(MemoryModuleType::DisturbanceLocation);
  }

  void start(World &, LivingEntity &body, std::int64_t) override {
    if (!brain_)
      return;
    const auto dist =
        brain_->getMemoryAs<Pos>(MemoryModuleType::DisturbanceLocation);
    if (!dist)
      return;
    const Vec3 center{static_cast<double>(dist->x) + 0.5,
                      static_cast<double>(dist->y),
                      static_cast<double>(dist->z) + 0.5};
    if ((body.position - center).lengthSqr() <= 4.0) {
      brain_->eraseMemory(MemoryModuleType::DisturbanceLocation);
      brain_->eraseMemory(MemoryModuleType::WalkTarget);
    } else {
      brain_->setMemory(MemoryModuleType::WalkTarget, *dist);
    }
  }
};

class TryToSniffBehavior final : public Behavior {
public:
  TryToSniffBehavior()
      : Behavior(
            {{MemoryModuleType::SniffCooldown, MemoryStatus::ValueAbsent},
             {MemoryModuleType::NearestAttackable, MemoryStatus::ValuePresent},
             {MemoryModuleType::DisturbanceLocation,
              MemoryStatus::ValueAbsent}},
            0, 0) {}

protected:
  bool checkExtraStartConditions(World &, LivingEntity &) override {
    return brain_ && brain_->isActive(Activity::Idle);
  }

  void start(World &world, LivingEntity &body, std::int64_t) override {
    if (!brain_)
      return;
    const int cooldown = 100 + world.random.nextInt(101);
    brain_->setMemory(MemoryModuleType::IsSniffing, true);
    brain_->setMemoryWithExpiry(MemoryModuleType::SniffCooldown, true,
                                cooldown);
    brain_->eraseMemory(MemoryModuleType::WalkTarget);
    body.setPose(Pose::Sniffing);
  }
};

class SniffingBehavior final : public Behavior {
public:
  explicit SniffingBehavior(int ticks = Warden::kSniffingDuration)
      : Behavior(
            {{MemoryModuleType::IsSniffing, MemoryStatus::ValuePresent},
             {MemoryModuleType::AttackTarget, MemoryStatus::ValueAbsent},
             {MemoryModuleType::WalkTarget, MemoryStatus::ValueAbsent}},
            ticks) {}

protected:
  bool checkExtraStartConditions(World &, LivingEntity &) override {
    return brain_ && brain_->isActive(Activity::Sniff);
  }

  bool canStillUse(World &, LivingEntity &, std::int64_t) override {
    return brain_ && brain_->isActive(Activity::Sniff) &&
           brain_->hasMemoryValue(MemoryModuleType::IsSniffing);
  }

  void start(World &world, LivingEntity &body, std::int64_t) override {
    world.playEntitySound("minecraft:entity.warden.sniff", SoundSource::Hostile,
                          body, 5.0f, 1.0f);
  }

  void stop(World &world, LivingEntity &body, std::int64_t) override {
    if (body.pose() == Pose::Sniffing)
      body.setPose(Pose::Standing);
    if (!brain_)
      return;
    brain_->eraseMemory(MemoryModuleType::IsSniffing);
    auto *warden = dynamic_cast<Warden *>(&body);
    if (!warden)
      return;
    if (auto entity =
            getLivingFromMemory(*brain_, MemoryModuleType::NearestAttackable)) {
      if (warden->canTargetEntity(entity.get())) {
        if (closerThanXZ_Y(body, *entity, 6.0, 20.0))
          warden->increaseAngerAt(&world, entity.get());
        if (!brain_->hasMemoryValue(MemoryModuleType::DisturbanceLocation))
          warden->setDisturbanceLocation(world, entity->blockPosition());
      }
    }
  }
};

class WardenRandomStrollBehavior final : public Behavior {
public:
  WardenRandomStrollBehavior()
      : Behavior({{MemoryModuleType::IsSniffing, MemoryStatus::ValueAbsent},
                  {MemoryModuleType::WalkTarget, MemoryStatus::ValueAbsent}},
                 0, 0) {}

protected:
  bool checkExtraStartConditions(World &world, LivingEntity &) override {
    if (!brain_ || !brain_->isActive(Activity::Idle))
      return false;
    return world.random.nextInt(120) == 0;
  }

  void start(World &world, LivingEntity &body, std::int64_t) override {
    auto *mob = dynamic_cast<PathfinderMob *>(&body);
    if (!mob || !brain_)
      return;
    if (auto pos = LandRandomPos::getPos(world, *mob, 10, 7))
      brain_->setMemory(MemoryModuleType::WalkTarget, *pos);
  }
};

// ===========================================================================
// Fight Behaviors (SonicBoom, MeleeAttack, Target Validation & Pursuit)
// ===========================================================================

class DigCooldownSetterBehavior final : public Behavior {
public:
  DigCooldownSetterBehavior() : Behavior({}, 0, 0) {}

protected:
  void start(World &, LivingEntity &body, std::int64_t) override {
    if (auto *warden = dynamic_cast<Warden *>(&body))
      warden->setDigCooldown();
  }
};

bool isWardenTargetInWorld(const World &world, const Entity &target) noexcept {
  if (target.isRemoved())
    return false;
  if (const World *tw = target.lastWorldPtr(); tw != nullptr)
    return tw == &world;
  return target.id <= 0 || world.hasEntityUuid(target.uuid);
}

class StopAttackingIfTargetInvalidBehavior final : public Behavior {
public:
  StopAttackingIfTargetInvalidBehavior()
      : Behavior({{MemoryModuleType::AttackTarget, MemoryStatus::ValuePresent}},
                 0, 0) {}

protected:
  bool checkExtraStartConditions(World &world, LivingEntity &body) override {
    auto *warden = dynamic_cast<Warden *>(&body);
    if (!warden || !brain_)
      return false;
    auto target = getLivingFromMemory(*brain_, MemoryModuleType::AttackTarget);
    return !target || !isWardenTargetInWorld(world, *target) ||
           warden->getAngerLevel() != AngerLevel::Angry ||
           !warden->canTargetEntity(target.get());
  }

  void start(World &world, LivingEntity &body, std::int64_t) override {
    auto *warden = dynamic_cast<Warden *>(&body);
    if (!warden || !brain_)
      return;
    if (auto target =
            getLivingFromMemory(*brain_, MemoryModuleType::AttackTarget)) {
      if (isWardenTargetInWorld(world, *target) &&
          !warden->canTargetEntity(target.get()))
        warden->clearAnger(*target);
    }
    warden->setDigCooldown();
    brain_->eraseMemory(MemoryModuleType::AttackTarget);
    warden->setTarget(nullptr);
  }
};

class SetFightLookTargetBehavior final : public Behavior {
public:
  SetFightLookTargetBehavior()
      : Behavior({{MemoryModuleType::AttackTarget, MemoryStatus::ValuePresent}},
                 0, 0) {}

protected:
  bool checkExtraStartConditions(World &, LivingEntity &) override {
    return brain_ && brain_->isActive(Activity::Fight);
  }

  void start(World &, LivingEntity &body, std::int64_t) override {
    if (!brain_)
      return;
    auto target = getLivingFromMemory(*brain_, MemoryModuleType::AttackTarget);
    if (!target)
      return;
    const double followRange = body.attributeValue(AttributeId::FollowRange);
    if (body.distanceToSqr(*target) <= followRange * followRange) {
      brain_->setMemory(MemoryModuleType::LookTarget,
                        std::weak_ptr<Entity>(target));
    }
  }
};

class SetWalkTargetFromAttackTargetBehavior final : public Behavior {
public:
  SetWalkTargetFromAttackTargetBehavior()
      : Behavior({{MemoryModuleType::AttackTarget, MemoryStatus::ValuePresent}},
                 0, 0) {}

protected:
  bool checkExtraStartConditions(World &, LivingEntity &) override {
    return brain_ && brain_->isActive(Activity::Fight);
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

class SonicBoomBehavior final : public Behavior {
public:
  static constexpr double kDistanceXZ = 15.0;
  static constexpr double kDistanceY = 20.0;
  static constexpr double kKnockbackVertical = 0.5;
  static constexpr double kKnockbackHorizontal = 2.5;
  static constexpr int kCooldown = 40;
  static constexpr int kTicksBeforePlayingSound = 34;
  static constexpr int kDuration = 60;

  SonicBoomBehavior()
      : Behavior({{MemoryModuleType::AttackTarget, MemoryStatus::ValuePresent},
                  {MemoryModuleType::SonicBoomCooldown,
                   MemoryStatus::ValueAbsent}},
                 kDuration) {}

protected:
  bool checkExtraStartConditions(World &world, LivingEntity &body) override {
    auto *warden = dynamic_cast<Warden *>(&body);
    if (!warden || !brain_ || !brain_->isActive(Activity::Fight))
      return false;
    auto target = getLivingFromMemory(*brain_, MemoryModuleType::AttackTarget);
    return target && isWardenTargetInWorld(world, *target) &&
           warden->canTargetEntity(target.get()) &&
           closerThanXZ_Y(body, *target, kDistanceXZ, kDistanceY);
  }

  bool canStillUse(World &world, LivingEntity &body, std::int64_t) override {
    auto *warden = dynamic_cast<Warden *>(&body);
    if (!warden || !brain_ || !brain_->isActive(Activity::Fight))
      return false;
    auto target = getLivingFromMemory(*brain_, MemoryModuleType::AttackTarget);
    return target && isWardenTargetInWorld(world, *target) &&
           warden->canTargetEntity(target.get());
  }

  void start(World &world, LivingEntity &body, std::int64_t) override {
    if (!brain_)
      return;
    brain_->setMemoryWithExpiry(MemoryModuleType::AttackCoolingDown, true,
                                kDuration);
    brain_->setMemoryWithExpiry(MemoryModuleType::SonicBoomSoundDelay, true,
                                kTicksBeforePlayingSound);
    world.broadcastEntityEvent(body, EntityEvent::SonicCharge);
    world.playEntitySound("minecraft:entity.warden.sonic_charge",
                          SoundSource::Hostile, body, 3.0f, 1.0f);
  }

  void tick(World &world, LivingEntity &body, std::int64_t) override {
    auto *warden = dynamic_cast<Warden *>(&body);
    if (!warden || !brain_)
      return;
    auto target = getLivingFromMemory(*brain_, MemoryModuleType::AttackTarget);
    if (target && !isWardenTargetInWorld(world, *target)) {
      brain_->eraseMemory(MemoryModuleType::AttackTarget);
      warden->setTarget(nullptr);
      return;
    }
    if (target)
      warden->lookControl().setLookAt(target->position);

    if (!brain_->hasMemoryValue(MemoryModuleType::SonicBoomSoundDelay) &&
        !brain_->hasMemoryValue(MemoryModuleType::SonicBoomSoundCooldown)) {
      brain_->setMemoryWithExpiry(MemoryModuleType::SonicBoomSoundCooldown,
                                  true, kDuration - kTicksBeforePlayingSound);
      if (target && isWardenTargetInWorld(world, *target) &&
          warden->canTargetEntity(target.get()) &&
          closerThanXZ_Y(body, *target, kDistanceXZ, kDistanceY)) {
        // 26.1 WARDEN_CHEST attachment offset is (0, 1.6, 0).
        const Vec3 source = body.position + Vec3{0.0, 1.6, 0.0};
        const Vec3 delta = target->eyePosition() - source;
        const double len = delta.length();
        const Vec3 dir =
            len > 1.0e-6 ? (delta * (1.0 / len)) : Vec3{0.0, 0.0, 1.0};
        const int steps = static_cast<int>(std::floor(len)) + 7;
        for (int i = 1; i < steps; ++i) {
          const Vec3 p = source + dir * static_cast<double>(i);
          world.sendParticles("minecraft:sonic_boom", p, 1, Vec3{0.0, 0.0, 0.0},
                              0.0f);
        }
        world.playEntitySound("minecraft:entity.warden.sonic_boom",
                              SoundSource::Hostile, body, 3.0f, 1.0f);
        const DamageSource sonic =
            DamageSource::fromKind(DamageKind::SonicBoom, &body, &body);
        if (target->hurtServer(world, sonic, 10.0f)) {
          const double kbRes =
              target->attributeValue(AttributeId::KnockbackResistance);
          const double kbVert = kKnockbackVertical * (1.0 - kbRes);
          const double kbHoriz = kKnockbackHorizontal * (1.0 - kbRes);
          target->push(dir.x * kbHoriz, dir.y * kbVert, dir.z * kbHoriz);
        }
      }
    }
  }

  void stop(World &, LivingEntity &, std::int64_t) override {
    if (brain_) {
      brain_->setMemoryWithExpiry(MemoryModuleType::SonicBoomCooldown, true,
                                  kCooldown);
    }
  }
};

class WardenMeleeAttackBehavior final : public Behavior {
public:
  static constexpr int kMeleeCooldown = 18;

  WardenMeleeAttackBehavior()
      : Behavior({{MemoryModuleType::AttackTarget, MemoryStatus::ValuePresent},
                  {MemoryModuleType::AttackCoolingDown,
                   MemoryStatus::ValueAbsent}},
                 0, 0) {}

protected:
  bool checkExtraStartConditions(World &, LivingEntity &body) override {
    auto *mob = dynamic_cast<Mob *>(&body);
    if (!mob || !brain_ || !brain_->isActive(Activity::Fight))
      return false;
    auto target = getLivingFromMemory(*brain_, MemoryModuleType::AttackTarget);
    return target && mob->isWithinMeleeAttackRange(*target);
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
                                kMeleeCooldown);
  }
};

} // namespace

// ===========================================================================
// AngerManagement
// ===========================================================================

AngerManagement::AngerManagement(EntityFilter filter,
                                 std::vector<UuidAngerPair> initialUuids)
    : filter_(std::move(filter)), angerByUuid_(std::move(initialUuids)) {}

void AngerManagement::tick(World &world) {
  --conversionDelay_;
  if (conversionDelay_ <= 0) {
    convertFromUuids(world);
    conversionDelay_ = kConversionDelay;
  }

  for (auto it = angerByUuid_.begin(); it != angerByUuid_.end();) {
    if (it->second <= 1) {
      it = angerByUuid_.erase(it);
    } else {
      --it->second;
      ++it;
    }
  }

  for (auto it = suspects_.begin(); it != suspects_.end();) {
    const auto &suspect = *it->entity;
    // Chunk unload and dimension transfer detach entities. Disconnect
    // discards the live player after saving it.
    const bool disconnected = suspect.isPlayer() && suspect.isRemoved() &&
                              !static_cast<const LivingEntity &>(suspect)
                                   .isDeadOrDying();
    const bool detached = disconnected ||
        (!suspect.isRemoved() && suspect.id > 0 &&
         (suspect.lastWorldPtr() != &world || !world.hasEntityUuid(it->uuid)));
    if (it->anger > 1 && !suspect.isRemoved() && !detached &&
        (!filter_ || filter_(suspect))) {
      --it->anger;
      ++it;
    } else {
      if (it->anger > 1 && detached) {
        const auto saved = std::ranges::find(angerByUuid_, it->uuid,
                                             &UuidAngerPair::first);
        if (saved == angerByUuid_.end())
          angerByUuid_.emplace_back(it->uuid, it->anger - 1);
        else
          saved->second = std::max(saved->second, it->anger - 1);
      }
      it = suspects_.erase(it);
    }
  }

  sortAndUpdateHighestAnger();
}

int AngerManagement::increaseAnger(const std::shared_ptr<Entity> &entity,
                                   int increment) {
  if (!entity)
    return 0;
  for (auto &entry : suspects_) {
    if (entry.uuid == entity->uuid) {
      entry.entity = entity;
      entry.anger = std::clamp(entry.anger + increment, 0, kMaxAnger);
      const int total = entry.anger;
      sortAndUpdateHighestAnger();
      return total;
    }
  }

  int serializedAnger = 0;
  for (auto it = angerByUuid_.begin(); it != angerByUuid_.end(); ++it) {
    if (it->first == entity->uuid) {
      serializedAnger = it->second;
      angerByUuid_.erase(it);
      break;
    }
  }

  const int total = std::clamp(serializedAnger + increment, 0, kMaxAnger);
  suspects_.push_back(SuspectEntry{entity, entity->uuid, total});
  sortAndUpdateHighestAnger();
  return total;
}

void AngerManagement::clearAnger(const Entity &entity) {
  std::erase_if(suspects_,
                [&entity](const SuspectEntry &entry) {
                  return entry.uuid == entity.uuid;
                });
  std::erase_if(angerByUuid_, [&entity](const UuidAngerPair &entry) {
    return entry.first == entity.uuid;
  });
  sortAndUpdateHighestAnger();
}

int AngerManagement::getActiveAnger(
    const LivingEntity *currentTarget) const noexcept {
  if (!currentTarget)
    return highestAnger_;
  return getAngerFor(*currentTarget);
}

int AngerManagement::getAngerFor(const Entity &entity) const noexcept {
  for (const auto &entry : suspects_) {
    if (entry.uuid == entity.uuid)
      return entry.anger;
  }
  return 0;
}

std::shared_ptr<LivingEntity> AngerManagement::getActiveEntity() const {
  auto top = getTopSuspect();
  if (!top || !top->isLiving())
    return nullptr;
  return std::dynamic_pointer_cast<LivingEntity>(top);
}

void AngerManagement::convertFromUuids(World &world) {
  if (angerByUuid_.empty())
    return;
  for (auto it = angerByUuid_.begin(); it != angerByUuid_.end();) {
    std::shared_ptr<Entity> found;
    for (const auto &e : world.entities) {
      if (e && !e->isRemoved() && e->uuid == it->first) {
        found = e;
        break;
      }
    }
    if (!found) {
      for (Entity *p : world.players()) {
        if (p && !p->isRemoved() && p->uuid == it->first) {
          found = p->weak_from_this().lock();
          break;
        }
      }
    }
    if (found) {
      bool merged = false;
      for (auto &s : suspects_) {
        if (s.uuid == found->uuid) {
          s.entity = found;
          s.anger = std::clamp(std::max(s.anger, it->second), 0, kMaxAnger);
          merged = true;
          break;
        }
      }
      if (!merged)
        suspects_.push_back(SuspectEntry{found, found->uuid, it->second});
      it = angerByUuid_.erase(it);
    } else {
      ++it;
    }
  }
  sortAndUpdateHighestAnger();
}

void AngerManagement::sortAndUpdateHighestAnger() {
  std::sort(suspects_.begin(), suspects_.end(),
            [](const SuspectEntry &a, const SuspectEntry &b) {
              const bool angryA = angerLevelByAnger(a.anger) == AngerLevel::Angry;
              const bool angryB = angerLevelByAnger(b.anger) == AngerLevel::Angry;
              if (angryA != angryB)
                return angryA;
              const bool playerA = a.entity->isPlayer();
              const bool playerB = b.entity->isPlayer();
              if (playerA != playerB)
                return playerA;
              return a.anger > b.anger;
            });

  highestAnger_ = 0;
  for (const auto &entry : suspects_)
    highestAnger_ = std::max(highestAnger_, entry.anger);
}

std::shared_ptr<Entity> AngerManagement::getTopSuspect() const {
  for (const auto &entry : suspects_) {
    if (!entry.entity->isRemoved() && (!filter_ || filter_(*entry.entity)))
      return entry.entity;
  }
  return nullptr;
}

void AngerManagement::save(nbt::Tag &compound) const {
  nbt::Tag angerTag = nbt::Tag::makeCompound();
  nbt::Tag list = nbt::Tag::makeList(10);
  auto &items = list.asList();
  for (const auto &entry : suspects_) {
    if (entry.anger <= 0)
      continue;
    nbt::Tag pairTag = nbt::Tag::makeCompound();
    entity_nbt::addTag(
        pairTag, "uuid",
        nbt::Tag::makeIntArray(std::vector<std::int32_t>(
            entry.uuid.begin(), entry.uuid.end())));
    entity_nbt::addTag(pairTag, "anger", entity_nbt::intTag(3, entry.anger));
    items.push_back(std::move(pairTag));
  }
  for (const auto &[uuid, anger] : angerByUuid_) {
    if (anger <= 0)
      continue;
    nbt::Tag pairTag = nbt::Tag::makeCompound();
    entity_nbt::addTag(
        pairTag, "uuid",
        nbt::Tag::makeIntArray(
            std::vector<std::int32_t>(uuid.begin(), uuid.end())));
    entity_nbt::addTag(pairTag, "anger", entity_nbt::intTag(3, anger));
    items.push_back(std::move(pairTag));
  }
  entity_nbt::addTag(angerTag, "suspects", std::move(list));
  entity_nbt::addTag(compound, "anger", std::move(angerTag));
}

void AngerManagement::load(const nbt::Tag &compound) {
  suspects_.clear();
  angerByUuid_.clear();
  highestAnger_ = 0;
  const nbt::Tag *angerTag = entity_nbt::field(compound, "anger");
  if (!angerTag || !angerTag->isCompound())
    return;
  const nbt::Tag *list = entity_nbt::field(*angerTag, "suspects");
  if (!list || !list->isList())
    return;
  for (const nbt::Tag &elem : list->asList()) {
    if (!elem.isCompound())
      continue;
    const nbt::Tag *uuidTag = entity_nbt::field(elem, "uuid");
    const auto angerOpt = entity_nbt::integerField(elem, "anger");
    if (!uuidTag || !uuidTag->isIntArray() ||
        uuidTag->asInts().size() != 4 || !angerOpt || *angerOpt < 0) {
      continue;
    }
    std::array<std::int32_t, 4> uuid{};
    const auto &arr = uuidTag->asInts();
    for (std::size_t i = 0; i < 4; ++i)
      uuid[i] = arr[i];
    angerByUuid_.emplace_back(
        uuid, std::clamp(static_cast<int>(*angerOpt), 0, kMaxAnger));
  }
}

// ===========================================================================
// Warden
// ===========================================================================

Warden::Warden(std::string_view typeId)
    : Monster(typeId),
      angerManagement_([this](const Entity &e) { return canTargetEntity(&e); }) {
  attributes_.ensure(AttributeId::MaxHealth).setBaseValue(500.0);
  setHealth(500.0f);
  attributes_.ensure(AttributeId::MovementSpeed).setBaseValue(0.3);
  attributes_.ensure(AttributeId::KnockbackResistance).setBaseValue(1.0);
  attributes_.ensure(AttributeId::AttackKnockback).setBaseValue(1.5);
  attributes_.ensure(AttributeId::AttackDamage).setBaseValue(30.0);
  attributes_.ensure(AttributeId::FollowRange).setBaseValue(24.0);

  entityData_.define(kDataClientAngerLevelId, EntityDataSerializer::Int, 0);

  navigation().setCanFloat(true);
  setPathfindingMalus(PathType::UNPASSABLE_RAIL, 0.0f);
  setPathfindingMalus(PathType::DAMAGING, 8.0f);
  setPathfindingMalus(PathType::POWDER_SNOW, 8.0f);
  setPathfindingMalus(PathType::LAVA, 8.0f);
  setPathfindingMalus(PathType::FIRE, 0.0f);
  setPathfindingMalus(PathType::FIRE_IN_NEIGHBOR, 0.0f);

  initBrain();
  brain_.setMemoryWithExpiry(MemoryModuleType::DigCooldown, true,
                             kDiggingCooldown);
}

void Warden::initBrain() {
  brain_.registerMemory(MemoryModuleType::NearestLivingEntities);
  brain_.registerMemory(MemoryModuleType::NearestAttackable);
  brain_.registerMemory(MemoryModuleType::AttackTarget);
  brain_.registerMemory(MemoryModuleType::AttackCoolingDown);
  brain_.registerMemory(MemoryModuleType::WalkTarget);
  brain_.registerMemory(MemoryModuleType::LookTarget);
  brain_.registerMemory(MemoryModuleType::CantReachWalkTargetSince);
  brain_.registerMemory(MemoryModuleType::DisturbanceLocation);
  brain_.registerMemory(MemoryModuleType::IsEmerging);
  brain_.registerMemory(MemoryModuleType::RoarTarget);
  brain_.registerMemory(MemoryModuleType::RoarSoundDelay);
  brain_.registerMemory(MemoryModuleType::RoarSoundCooldown);
  brain_.registerMemory(MemoryModuleType::IsSniffing);
  brain_.registerMemory(MemoryModuleType::SniffCooldown);
  brain_.registerMemory(MemoryModuleType::DigCooldown);
  brain_.registerMemory(MemoryModuleType::TouchCooldown);
  brain_.registerMemory(MemoryModuleType::VibrationCooldown);
  brain_.registerMemory(MemoryModuleType::RecentProjectile);
  brain_.registerMemory(MemoryModuleType::SonicBoomCooldown);
  brain_.registerMemory(MemoryModuleType::SonicBoomSoundCooldown);
  brain_.registerMemory(MemoryModuleType::SonicBoomSoundDelay);

  brain_.addSensor(std::make_unique<WardenEntitySensor>(20));

  // Core
  std::vector<std::pair<int, std::unique_ptr<Behavior>>> core;
  core.emplace_back(0, std::make_unique<WardenSwimBehavior>(0.8f));
  core.emplace_back(0, std::make_unique<SetWardenLookTarget>());
  core.emplace_back(0, std::make_unique<WardenLookAtTargetSink>());
  core.emplace_back(0, std::make_unique<WardenMoveToTargetSink>());
  brain_.addActivity(Activity::Core, std::move(core));

  // Emerge
  std::vector<std::pair<int, std::unique_ptr<Behavior>>> emerge;
  emerge.emplace_back(5, std::make_unique<EmergingBehavior>(kEmergeDuration));
  brain_.addActivity(
      Activity::Emerge, std::move(emerge),
      {{MemoryModuleType::IsEmerging, MemoryStatus::ValuePresent}});

  // Dig
  std::vector<std::pair<int, std::unique_ptr<Behavior>>> dig;
  dig.emplace_back(1, std::make_unique<DiggingBehavior>(kDiggingDuration));
  brain_.addActivity(
      Activity::Dig, std::move(dig),
      {{MemoryModuleType::RoarTarget, MemoryStatus::ValueAbsent},
       {MemoryModuleType::DigCooldown, MemoryStatus::ValueAbsent}});

  // Idle
  std::vector<std::pair<int, std::unique_ptr<Behavior>>> idle;
  idle.emplace_back(0, std::make_unique<SetRoarTargetBehavior>());
  idle.emplace_back(1, std::make_unique<TryToSniffBehavior>());
  idle.emplace_back(2, std::make_unique<WardenRandomStrollBehavior>());
  brain_.addActivity(Activity::Idle, std::move(idle));

  // Roar
  std::vector<std::pair<int, std::unique_ptr<Behavior>>> roar;
  roar.emplace_back(10, std::make_unique<RoarBehavior>());
  brain_.addActivity(
      Activity::Roar, std::move(roar),
      {{MemoryModuleType::RoarTarget, MemoryStatus::ValuePresent}});

  // Fight
  std::vector<std::pair<int, std::unique_ptr<Behavior>>> fight;
  fight.emplace_back(0, std::make_unique<DigCooldownSetterBehavior>());
  fight.emplace_back(1, std::make_unique<StopAttackingIfTargetInvalidBehavior>());
  fight.emplace_back(2, std::make_unique<SetFightLookTargetBehavior>());
  fight.emplace_back(3,
                     std::make_unique<SetWalkTargetFromAttackTargetBehavior>());
  fight.emplace_back(4, std::make_unique<SonicBoomBehavior>());
  fight.emplace_back(5, std::make_unique<WardenMeleeAttackBehavior>());
  brain_.addActivity(
      Activity::Fight, std::move(fight),
      {{MemoryModuleType::AttackTarget, MemoryStatus::ValuePresent}});

  // Investigate
  std::vector<std::pair<int, std::unique_ptr<Behavior>>> investigate;
  investigate.emplace_back(0, std::make_unique<SetRoarTargetBehavior>());
  investigate.emplace_back(1, std::make_unique<GoToDisturbanceBehavior>());
  brain_.addActivity(
      Activity::Investigate, std::move(investigate),
      {{MemoryModuleType::DisturbanceLocation, MemoryStatus::ValuePresent}});

  // Sniff
  std::vector<std::pair<int, std::unique_ptr<Behavior>>> sniff;
  sniff.emplace_back(0, std::make_unique<SetRoarTargetBehavior>());
  sniff.emplace_back(5, std::make_unique<SniffingBehavior>(kSniffingDuration));
  brain_.addActivity(
      Activity::Sniff, std::move(sniff),
      {{MemoryModuleType::IsSniffing, MemoryStatus::ValuePresent}});

  brain_.setCoreActivities({Activity::Core});
  brain_.setDefaultActivity(Activity::Idle);
  brain_.useDefaultActivity();
}

int Warden::getClientAngerLevel() const {
  return entityData_.get<int>(kDataClientAngerLevelId);
}

void Warden::syncClientAngerLevel() {
  entityData_.set(kDataClientAngerLevelId, getActiveAnger());
}

int Warden::getActiveAnger() const noexcept {
  auto target = getLivingFromMemory(brain_, MemoryModuleType::AttackTarget);
  return angerManagement_.getActiveAnger(target.get());
}

std::shared_ptr<LivingEntity> Warden::getEntityAngryAt() const {
  if (getAngerLevel() != AngerLevel::Angry)
    return nullptr;
  return angerManagement_.getActiveEntity();
}

void Warden::clearAnger(const Entity &entity) {
  angerManagement_.clearAnger(entity);
}

void Warden::increaseAngerAt(World *world, Entity *entity, int amount,
                             bool playSound) {
  if (isNoAi() || !canTargetEntity(entity))
    return;
  setDigCooldown();
  auto currentTarget =
      getLivingFromMemory(brain_, MemoryModuleType::AttackTarget);
  const bool maybeSwitchTarget =
      !(currentTarget && currentTarget->isPlayer());
  const std::shared_ptr<Entity> shared =
      entity->weak_from_this().lock();
  if (!shared)
    return;
  const int newAnger = angerManagement_.increaseAnger(shared, amount);
  if (entity->isPlayer() && maybeSwitchTarget &&
      angerLevelByAnger(newAnger) == AngerLevel::Angry) {
    brain_.eraseMemory(MemoryModuleType::AttackTarget);
    setTarget(nullptr);
  }
  syncClientAngerLevel();
  if (playSound && world)
    playListeningSound(*world);
}

void Warden::playListeningSound(World &world) {
  if (pose() != Pose::Roaring) {
    world.playEntitySound(angerLevelListeningSound(getAngerLevel()),
                          SoundSource::Hostile, *this, 10.0f, 1.0f);
  }
}

void Warden::setAttackTarget(const std::shared_ptr<LivingEntity> &target) {
  brain_.eraseMemory(MemoryModuleType::RoarTarget);
  const bool valid = canTargetEntity(target.get());
  if (valid) {
    brain_.setMemory(MemoryModuleType::AttackTarget,
                     std::weak_ptr<Entity>(target));
  } else {
    brain_.eraseMemory(MemoryModuleType::AttackTarget);
  }
  brain_.eraseMemory(MemoryModuleType::CantReachWalkTargetSince);
  brain_.setMemoryWithExpiry(MemoryModuleType::SonicBoomCooldown, true,
                             kTimeToUseMeleeUntilSonicBoom);
  setTarget(valid ? target : nullptr);
}

void Warden::setDigCooldown() {
  if (brain_.isMemoryRegistered(MemoryModuleType::DigCooldown)) {
    brain_.setMemoryWithExpiry(MemoryModuleType::DigCooldown, true,
                               kDiggingCooldown);
  }
}

void Warden::setDisturbanceLocation(const World &world, Pos position) {
  (void)world;
  if (getEntityAngryAt())
    return;
  if (brain_.hasMemoryValue(MemoryModuleType::AttackTarget))
    return;
  setDigCooldown();
  brain_.setMemoryWithExpiry(MemoryModuleType::SniffCooldown, true,
                             kDisturbanceLocationExpiryTime);
  brain_.setMemoryWithExpiry(MemoryModuleType::LookTarget, position,
                             kDisturbanceLocationExpiryTime);
  brain_.setMemoryWithExpiry(MemoryModuleType::DisturbanceLocation, position,
                             kDisturbanceLocationExpiryTime);
  brain_.eraseMemory(MemoryModuleType::WalkTarget);
}

bool Warden::canTargetEntity(const Entity *entity) const {
  if (!entity || !entity->isLiving() || entity->isRemoved() ||
      entity->isInvulnerable() || isAlliedTo(*entity))
    return false;
  if (lastWorld_ != nullptr) {
    if (!lastWorld_->worldBorder().isWithinBounds(entity->boundingBox()))
      return false;
    const World *targetWorld = entity->lastWorldPtr();
    if (targetWorld != nullptr && targetWorld != lastWorld_)
      return false;
    if (targetWorld == nullptr && entity->id > 0 &&
        !lastWorld_->hasEntityUuid(entity->uuid)) {
      return false;
    }
    if (areOnSameScoreboardTeam(*lastWorld_, *this, *entity))
      return false;
  }
  const auto *living = static_cast<const LivingEntity *>(entity);
  if (living->isDeadOrDying())
    return false;
  if (entity->typeName() == "minecraft:armor_stand" ||
      entity->typeName() == "minecraft:warden") {
    return false;
  }
  if (entity->isPlayer()) {
    const auto *player = static_cast<const ServerPlayer *>(entity);
    if (player->creative || player->spectator)
      return false;
  }
  return true;
}

void Warden::applyDarknessAround(World &world, Vec3 position, Entity *source,
                                 int darknessRadius) {
  const double radiusSq = static_cast<double>(darknessRadius) *
                          static_cast<double>(darknessRadius);
  const MobEffectInstance darkness(MobEffectId::Darkness, kDarknessDuration, 0,
                                   false, false);

  world.playerGrid().forEachNonSpectatorPlayer([&](Entity &e) {
    auto *player = dynamic_cast<ServerPlayer *>(&e);
    if (!player || player->creative || player->spectator || !player->isAlive())
      return true;
    if (source && (source->isAlliedTo(*player) ||
                   areOnSameScoreboardTeam(world, *source, *player))) {
      return true;
    }
    if ((player->position - position).lengthSqr() >= radiusSq)
      return true;
    const MobEffectInstance *existing =
        player->getEffect(MobEffectId::Darkness);
    if (!existing || existing->amplifier < darkness.amplifier ||
        (!existing->isInfiniteDuration() && existing->duration < 200)) {
      player->addEffect(darkness, source);
    }
    return true;
  });
}

VibrationUserCallbacks Warden::makeVibrationUser() {
  VibrationUserCallbacks user;
  user.radius = kVibrationRadius;
  user.pos = blockPosition();
  user.positionFn = [](const World &, void *raw) -> std::optional<Vec3> {
    auto *self = static_cast<const Warden *>(raw);
    return self->eyePosition();
  };
  user.listenableTag = GameEventTag::WardenCanListen;
  user.canReceiveVibration = [](World &world, Pos eventPos, GameEventId,
                                const GameEventContext &ctx,
                                void *raw) -> bool {
    auto *self = static_cast<const Warden *>(raw);
    if (self->isNoAi() || self->isDeadOrDying() ||
        self->brain_.hasMemoryValue(MemoryModuleType::VibrationCooldown) ||
        self->isDiggingOrEmerging() ||
        !world.worldBorder().isWithinBounds(eventPos)) {
      return false;
    }
    if (ctx.sourceEntity && ctx.sourceEntity->isLiving() &&
        !self->canTargetEntity(ctx.sourceEntity)) {
      return false;
    }
    return true;
  };
  user.onReceiveVibration = [](World &world, Pos pos, GameEventId,
                               Entity *sourceEntity, Entity *projectileOwner,
                               float, void *raw) {
    auto *self = static_cast<Warden *>(raw);
    if (self->isDeadOrDying())
      return;
    self->brain_.setMemoryWithExpiry(MemoryModuleType::VibrationCooldown, true,
                                     kVibrationCooldownTicks);
    world.broadcastEntityEvent(*self, EntityEvent::TendrilsShiver);
    world.playEntitySound("minecraft:entity.warden.tendril_clicks",
                          SoundSource::Hostile, *self, 5.0f, 1.0f);
    Pos suspiciousPos = pos;
    if (projectileOwner != nullptr) {
      if (self->distanceToSqr(*projectileOwner) < 900.0) {
        if (self->brain_.hasMemoryValue(MemoryModuleType::RecentProjectile)) {
          if (self->canTargetEntity(projectileOwner))
            suspiciousPos = projectileOwner->blockPosition();
          self->increaseAngerAt(&world, projectileOwner);
        } else {
          self->increaseAngerAt(&world, projectileOwner, kProjectileAnger,
                                true);
        }
      }
      self->brain_.setMemoryWithExpiry(MemoryModuleType::RecentProjectile, true,
                                       kRecentProjectileTickThreshold);
    } else {
      self->increaseAngerAt(&world, sourceEntity);
    }

    if (self->getAngerLevel() != AngerLevel::Angry) {
      auto active = self->angerManagement_.getActiveEntity();
      if (projectileOwner != nullptr || !active ||
          active.get() == sourceEntity) {
        self->setDisturbanceLocation(world, suspiciousPos);
      }
    }
  };
  user.userData = this;
  return user;
}

void Warden::refreshVibrationListener(World &world) {
  const Pos bp = blockPosition();
  const int sx = bp.x >> 4;
  const int sy = bp.y >> 4;
  const int sz = bp.z >> 4;
  if (listenerHandle_ && listenerHandle_.sectionX == sx &&
      listenerHandle_.sectionY == sy && listenerHandle_.sectionZ == sz) {
    return;
  }
  auto &dispatcher = world.gameEventDispatcher();
  if (listenerHandle_) {
    dispatcher.unregisterListener(listenerHandle_);
    listenerHandle_ = {};
  }
  GameEventListener listener;
  listener.blockPos = bp;
  listener.positionFn = [](const World &, void *raw) -> std::optional<Vec3> {
    auto *self = static_cast<const Warden *>(raw);
    return self->eyePosition();
  };
  listener.radius = kVibrationRadius;
  listener.deliveryMode = GameEventDeliveryMode::Unspecified;
  listener.handleEvent = [](World &w, GameEventId event,
                            const GameEventContext &ctx, Vec3 sourcePos,
                            void *raw) -> bool {
    auto *self = static_cast<Warden *>(raw);
    if (self->isRemoved())
      return false;
    const VibrationUserCallbacks user = self->makeVibrationUser();
    return handleVibrationGameEvent(w, self->vibrationData_, user, event,
                                    sourcePos, ctx);
  };
  listener.userData = this;
  listenerHandle_ = dispatcher.registerListener(bp, listener);
}

void Warden::onAddedToWorld(World &world) {
  Monster::onAddedToWorld(world);
  refreshVibrationListener(world);
}

void Warden::onRemovedFromWorld(World &world) {
  if (listenerHandle_) {
    world.gameEventDispatcher().unregisterListener(listenerHandle_);
    listenerHandle_ = {};
  }
}

bool Warden::checkSpawnObstruction(World &world) const {
  return Monster::checkSpawnObstruction(world) &&
         world.noCollision(this, type_->dimensions().makeBoundingBox(position));
}

EntityDimensions Warden::getDimensions(Pose pose) const {
  EntityDimensions dims = Monster::getDimensions(pose);
  if (pose == Pose::Digging || pose == Pose::Emerging)
    return EntityDimensions::fixedBox(dims.width, 1.0f);
  return dims;
}

void Warden::tick(World &world) {
  if (persistenceRequired || requiresCustomPersistence())
    setDigCooldown();
  Monster::tick(world);
  if (!isRemoved()) {
    refreshVibrationListener(world);
    const VibrationUserCallbacks user = makeVibrationUser();
    tickVibrationSystem(world, vibrationData_, user);
  }
}

void Warden::customServerAiStep(World &world) {
  brain_.tick(world, *this);
  Monster::customServerAiStep(world);

  if ((tickCount + id) % kDarknessInterval == 0)
    applyDarknessAround(world, position, this, kDarknessRadius);

  if (tickCount % kAngerManagementTickDelay == 0) {
    angerManagement_.tick(world);
    syncClientAngerLevel();
  }

  static constexpr std::array<Activity, 7> kActivities{
      Activity::Emerge, Activity::Dig,         Activity::Roar,
      Activity::Fight,  Activity::Investigate, Activity::Sniff,
      Activity::Idle,
  };
  brain_.setActiveActivityToFirstValid(kActivities);
}

bool Warden::doHurtTarget(World &world, Entity &target) {
  world.broadcastEntityEvent(*this, EntityEvent::StartAttacking);
  world.playEntitySound("minecraft:entity.warden.attack_impact",
                        SoundSource::Hostile, *this, 10.0f, 1.0f);
  brain_.setMemoryWithExpiry(MemoryModuleType::SonicBoomCooldown, true,
                             SonicBoomBehavior::kCooldown);
  return Monster::doHurtTarget(world, target);
}

bool Warden::hurtServer(World &world, const DamageSource &source,
                        float damage) {
  if (isDiggingOrEmerging() && !source.bypassesInvulnerability)
    return false;
  const bool wasHurt = Monster::hurtServer(world, source, damage);
  if (!isNoAi() && !isDiggingOrEmerging()) {
    Entity *attacker = source.causingEntity;
    increaseAngerAt(&world, attacker,
                    angerLevelMinimum(AngerLevel::Angry) + kOnHurtAngerBoost,
                    false);
    if (!brain_.hasMemoryValue(MemoryModuleType::AttackTarget) && attacker &&
        attacker->isLiving()) {
      const bool direct = (source.directEntity == nullptr ||
                           source.directEntity == source.causingEntity);
      if (direct || distanceToSqr(*attacker) <= 25.0) {
        if (auto sp = std::dynamic_pointer_cast<LivingEntity>(
                attacker->weak_from_this().lock())) {
          setAttackTarget(sp);
        }
      }
    }
  }
  return wasHurt;
}

void Warden::doPush(Entity &other) {
  if (!isNoAi() && !brain_.hasMemoryValue(MemoryModuleType::TouchCooldown)) {
    brain_.setMemoryWithExpiry(MemoryModuleType::TouchCooldown, true,
                               kTouchCooldownTicks);
    increaseAngerAt(lastWorld_, &other);
    if (lastWorld_)
      setDisturbanceLocation(*lastWorld_, other.blockPosition());
  }
  Monster::doPush(other);
}

SpawnGroupData Warden::finalizeSpawn(World &world, SpawnGroupData groupData,
                                     EntitySpawnReason reason) {
  groupData = Monster::finalizeSpawn(world, groupData, reason);
  brain_.setMemoryWithExpiry(MemoryModuleType::DigCooldown, true,
                             kDiggingCooldown);
  if (reason == EntitySpawnReason::Triggered) {
    setPose(Pose::Emerging);
    brain_.setMemoryWithExpiry(MemoryModuleType::IsEmerging, true,
                               kEmergeDuration);
    static constexpr std::array<Activity, 7> kActivities{
        Activity::Emerge, Activity::Dig,         Activity::Roar,
        Activity::Fight,  Activity::Investigate, Activity::Sniff,
        Activity::Idle,
    };
    brain_.setActiveActivityToFirstValid(kActivities);
    world.playEntitySound("minecraft:entity.warden.agitated",
                          SoundSource::Hostile, *this, 5.0f, 1.0f);
  }
  return groupData;
}

SpawnGroupData Warden::finalizeSpawn(Random &random, float specialMultiplier,
                                     SpawnGroupData groupData,
                                     EntitySpawnReason reason) {
  groupData =
      Monster::finalizeSpawn(random, specialMultiplier, groupData, reason);
  brain_.setMemoryWithExpiry(MemoryModuleType::DigCooldown, true,
                             kDiggingCooldown);
  if (reason == EntitySpawnReason::Triggered) {
    setPose(Pose::Emerging);
    brain_.setMemoryWithExpiry(MemoryModuleType::IsEmerging, true,
                               kEmergeDuration);
  }
  return groupData;
}

void Warden::syncDataFields() {
  Monster::syncDataFields();
  syncClientAngerLevel();
}

void Warden::addAdditionalSaveData(nbt::Tag &compound) const {
  Monster::addAdditionalSaveData(compound);
  angerManagement_.save(compound);
  entity_nbt::addTag(compound, std::string(kVibrationDataNbtKey),
                     codec::encodeNbt(vibrationData_));
}

void Warden::readAdditionalSaveData(const nbt::Tag &compound) {
  Monster::readAdditionalSaveData(compound);
  angerManagement_.load(compound);
  syncClientAngerLevel();
  if (const nbt::Tag *listenerTag =
          entity_nbt::field(compound, kVibrationDataNbtKey)) {
    if (auto decoded = codec::decodeNbt<VibrationData>(*listenerTag);
        decoded.hasValue()) {
      vibrationData_ = std::move(decoded.value());
    }
  }
  brain_.setMemoryWithExpiry(MemoryModuleType::DigCooldown, true,
                             kDiggingCooldown);
}

bool Warden::isAllowedAdditionalSaveField(std::string_view name) const {
  return name == "anger" || name == kVibrationDataNbtKey;
}

} // namespace tuff
