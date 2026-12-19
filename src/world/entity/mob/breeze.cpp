#include "tuff/world/entity/mob/breeze.hpp"
#include "tuff/world/entity/ai/util/random_pos.hpp"
#include "tuff/world/entity/ai/pathfinder/node_evaluator.hpp"
#include "tuff/world/entity/player.hpp"
#include "tuff/world/entity/projectile/projectile.hpp"
#include "tuff/world/level/world.hpp"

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

constexpr double kPi = std::numbers::pi;
constexpr float kDegToRadF = std::numbers::pi_v<float> / 180.0f;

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

bool breezeHasLineOfSightToPoint(World &world, const Breeze &breeze,
                                 Vec3 target) {
  const Vec3 from = breeze.position;
  const double maxRange =
      std::max(50.0, breeze.attributeValue(AttributeId::FollowRange));
  if ((target - from).lengthSqr() > maxRange * maxRange)
    return false;
  return !world.clipBlock(from, target, false).hit;
}

Vec3 randomPointBehindTarget(const LivingEntity &enemy, Random &random) {
  const double u1 = std::max(1.0e-6, static_cast<double>(random.nextFloat()));
  const double u2 = static_cast<double>(random.nextFloat());
  const double gaussian =
      std::sqrt(-2.0 * std::log(u1)) * std::cos(2.0 * kPi * u2);
  const float viewAngle =
      enemy.yHeadRot + 180.0f + static_cast<float>(gaussian) * 45.0f;
  const float r = 4.0f + random.nextFloat() * 4.0f;
  const double rad = static_cast<double>(viewAngle) * kDegToRadF;
  const Vec3 offset{-std::sin(rad) * r, 0.0, std::cos(rad) * r};
  return enemy.position + offset;
}

std::optional<Pos> snapJumpTargetToSurface(World &world, Vec3 target) {
  auto surface = world.clipBlock(target, target + Vec3{0.0, -10.0, 0.0});
  if (!surface.hit)
    surface = world.clipBlock(target, target + Vec3{0.0, 10.0, 0.0});
  if (!surface.hit)
    return std::nullopt;
  return surface.pos.relative(Direction::Up);
}

std::optional<Vec3> solveBreezeJump(World &world, const Breeze &breeze,
                                   Vec3 destination) {
  const Vec3 delta = destination - breeze.position;
  const Vec3 horizontal{delta.x, 0.0, delta.z};
  const double distance = horizontal.length() - 0.5;
  const double gravity = breeze.attributeValue(AttributeId::Gravity);
  if (distance <= 0.0 || gravity <= 0.0)
    return std::nullopt;

  const Vec3 direction = horizontal.normalize();
  const auto dimensions = breeze.getDimensions(Pose::LongJumping);
  const double step = std::min(dimensions.width, dimensions.height) * 0.9;
  const double maximumVelocity =
      0.058333334f * breeze.attributeValue(AttributeId::FollowRange);
  std::array angles{40, 55, 60, 75, 80};
  for (int i = static_cast<int>(angles.size()) - 1; i > 0; --i)
    std::swap(angles[i], angles[world.random.nextInt(i + 1)]);

  for (const int angle : angles) {
    const double radians = static_cast<float>(angle) * kDegToRadF;
    const double cosine = std::cos(radians);
    const double denominator = distance * std::sin(2.0 * radians) -
                               2.0 * delta.y * cosine * cosine;
    if (denominator <= 0.0)
      continue;
    const double velocity =
        std::sqrt(distance * distance * gravity / denominator);
    if (velocity > maximumVelocity)
      continue;
    const double vx = velocity * cosine;
    const double vy = velocity * std::sin(radians);
    const double slope = std::tan(radians);
    const double curvature = (slope * distance - delta.y) / (distance * distance);
    const double endSlope = slope - 2.0 * curvature * distance;
    const int samples = static_cast<int>(std::ceil(
        distance * std::hypot(1.0, std::max(slope, std::abs(endSlope))) / step));
    bool clear = true;
    for (int i = 1; i <= samples; ++i) {
      const double along = distance * i / samples;
      const Vec3 point = breeze.position + direction * along +
                         Vec3{0.0, along * (slope - curvature * along), 0.0};
      if (!world.noCollision(&breeze,
                             dimensions.makeBoundingBox(point).deflate(1.0e-6))) {
        clear = false;
        break;
      }
    }
    if (clear) {
      Vec3 result = (direction * vx + Vec3{0.0, vy, 0.0}) * 0.95f;
      if (const auto *boost = breeze.getEffect(MobEffectId::JumpBoost))
        result.y += result.normalize().y * 0.1 * (boost->amplifier + 1.0);
      return result;
    }
  }
  return std::nullopt;
}

// ===========================================================================
// Sensors (BreezeAttackEntitySensor + NearestPlayersSensor)
// ===========================================================================

class BreezeAttackEntitySensor final : public Sensor {
public:
  explicit BreezeAttackEntitySensor(int scanRate = 20) : Sensor(scanRate) {}

  std::vector<MemoryModuleType> requiredMemories() const override {
    return {MemoryModuleType::NearestLivingEntities,
            MemoryModuleType::NearestPlayers,
            MemoryModuleType::NearestAttackable};
  }

  void doTick(World &world, LivingEntity &body) override {
    if (!brain_)
      return;
    auto *breeze = dynamic_cast<Breeze *>(&body);
    if (!breeze)
      return;

    const double range = body.attributeValue(AttributeId::FollowRange);
    const Aabb box = body.boundingBox().inflate(range, range, range);
    std::vector<Entity *> nearby = world.entitiesIn(box);
    std::vector<std::shared_ptr<LivingEntity>> livingList;
    livingList.reserve(nearby.size());
    for (Entity *e : nearby) {
      if (!e || e == &body || !e->isLiving() || !e->isAlive())
        continue;
      if (auto le = std::dynamic_pointer_cast<LivingEntity>(
              e->weak_from_this().lock())) {
        livingList.push_back(std::move(le));
      }
    }

    std::sort(livingList.begin(), livingList.end(),
              [&body](const std::shared_ptr<LivingEntity> &a,
                      const std::shared_ptr<LivingEntity> &b) {
                return body.distanceToSqr(*a) < body.distanceToSqr(*b);
              });

    std::vector<std::weak_ptr<Entity>> weakLiving;
    std::vector<std::weak_ptr<Entity>> weakPlayers;
    std::shared_ptr<LivingEntity> attackable;
    for (const auto &le : livingList) {
      weakLiving.emplace_back(le);
      if (le->isPlayer())
        weakPlayers.emplace_back(le);
      if (!attackable && breeze->canAttack(world, *le) &&
          breeze->sensing().hasLineOfSight(world, *le)) {
        attackable = le;
      }
    }

    brain_->setMemory(MemoryModuleType::NearestLivingEntities,
                      std::move(weakLiving));
    brain_->setMemory(MemoryModuleType::NearestPlayers, std::move(weakPlayers));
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

class BreezeSwimBehavior final : public Behavior {
public:
  explicit BreezeSwimBehavior(float chance = 0.8f)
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
    if (mob && world.random.nextFloat() < chance_)
      mob->jumpControl().jump();
  }

private:
  float chance_;
};

class BreezeLookAtTargetSink final : public Behavior {
public:
  BreezeLookAtTargetSink() : Behavior({}, 45, 90) {}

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

// ===========================================================================
// Idle Behaviors (StartAttacking, SlideToTargetSink, RandomStroll)
// ===========================================================================

class BreezeStartAttackingBehavior final : public Behavior {
public:
  BreezeStartAttackingBehavior()
      : Behavior({{MemoryModuleType::AttackTarget, MemoryStatus::ValueAbsent}},
                 0, 0) {}

protected:
  bool checkExtraStartConditions(World &world, LivingEntity &body) override {
    auto *breeze = dynamic_cast<Breeze *>(&body);
    if (!breeze || !brain_ || !brain_->isActive(Activity::Idle))
      return false;
    auto target =
        getLivingFromMemory(*brain_, MemoryModuleType::NearestAttackable);
    if (!target)
      target = getLivingFromMemory(*brain_, MemoryModuleType::HurtByEntity);
    if (!target || !breeze->canAttack(world, *target))
      return false;
    pending_ = target;
    return true;
  }

  void start(World &, LivingEntity &, std::int64_t) override {
    auto target = pending_.lock();
    pending_.reset();
    if (!brain_ || !target)
      return;
    brain_->setMemory(MemoryModuleType::AttackTarget,
                      std::weak_ptr<Entity>(target));
    brain_->eraseMemory(MemoryModuleType::CantReachWalkTargetSince);
  }

private:
  std::weak_ptr<LivingEntity> pending_;
};

class SlideToTargetSink final : public Behavior {
public:
  SlideToTargetSink()
      : Behavior({{MemoryModuleType::WalkTarget, MemoryStatus::ValuePresent}},
                 20, 40) {}

protected:
  bool canStillUse(World &, LivingEntity &, std::int64_t) override {
    return brain_ && brain_->hasMemoryValue(MemoryModuleType::WalkTarget);
  }

  void start(World &world, LivingEntity &body, std::int64_t) override {
    repath(world, body);
    world.playEntitySound("minecraft:entity.breeze.slide",
                          SoundSource::Hostile, body, 1.0f, 1.0f);
    body.setPose(Pose::Sliding);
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
    if ((body.position - *wt).lengthSqr() <= 1.0) {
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
    if (body.pose() == Pose::Sliding)
      body.setPose(Pose::Standing);
    if (brain_) {
      brain_->eraseMemory(MemoryModuleType::WalkTarget);
      if (brain_->hasMemoryValue(MemoryModuleType::AttackTarget)) {
        brain_->setMemoryWithExpiry(MemoryModuleType::BreezeShoot, true, 60);
      }
    }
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
    if (!mob)
      return;
    const auto wt = resolveWalkTarget();
    if (!wt.has_value())
      return;
    const double speed = BreezeAiSpeed(brain_);
    if (!mob->navigation().moveTo(world, wt->x, wt->y, wt->z, speed))
      mob->moveControl().setWantedPosition(wt->x, wt->y, wt->z, speed);
  }

  static double BreezeAiSpeed(const Brain *) noexcept {
    return 0.6;
  }
};

class BreezeRandomStrollBehavior final : public Behavior {
public:
  BreezeRandomStrollBehavior()
      : Behavior({{MemoryModuleType::WalkTarget, MemoryStatus::ValueAbsent},
                  {MemoryModuleType::AttackTarget, MemoryStatus::ValueAbsent}},
                 0, 0) {}

protected:
  bool checkExtraStartConditions(World &world, LivingEntity &) override {
    return brain_ && brain_->isActive(Activity::Idle) &&
           world.random.nextInt(80) == 0;
  }

  void start(World &world, LivingEntity &body, std::int64_t) override {
    auto *mob = dynamic_cast<PathfinderMob *>(&body);
    if (!mob || !brain_)
      return;
    if (auto pos = DefaultRandomPos::getPos(world, *mob, 10, 7))
      brain_->setMemory(MemoryModuleType::WalkTarget, *pos);
  }
};

// ===========================================================================
// Fight Behaviors (StopAttacking, Shoot, LongJump, ShootWhenStuck, Slide)
// ===========================================================================

class BreezeStopAttackingBehavior final : public Behavior {
public:
  BreezeStopAttackingBehavior()
      : Behavior({{MemoryModuleType::AttackTarget, MemoryStatus::ValuePresent}},
                 0, 0) {}

protected:
  bool checkExtraStartConditions(World &world, LivingEntity &body) override {
    auto *breeze = dynamic_cast<Breeze *>(&body);
    if (!breeze || !brain_)
      return false;
    auto target = getLivingFromMemory(*brain_, MemoryModuleType::AttackTarget);
    if (!target || !breeze->canAttack(world, *target))
      return true;
    const double range = body.attributeValue(AttributeId::FollowRange);
    return body.distanceToSqr(*target) > range * range;
  }

  void start(World &, LivingEntity &body, std::int64_t) override {
    if (brain_)
      brain_->eraseMemory(MemoryModuleType::AttackTarget);
    if (auto *mob = dynamic_cast<Mob *>(&body))
      mob->setTarget(nullptr);
  }
};

class BreezeShootBehavior final : public Behavior {
public:
  static constexpr int kShootInitialDelayTicks = 15;
  static constexpr int kShootRecoverDelayTicks = 4;
  static constexpr int kShootCooldownTicks = 10;
  static constexpr float kProjectileSpeed = 0.7f;

  BreezeShootBehavior()
      : Behavior(
            {{MemoryModuleType::AttackTarget, MemoryStatus::ValuePresent},
             {MemoryModuleType::BreezeShootCooldown,
              MemoryStatus::ValueAbsent},
             {MemoryModuleType::BreezeShootCharging,
              MemoryStatus::ValueAbsent},
             {MemoryModuleType::BreezeShootRecovering,
              MemoryStatus::ValueAbsent},
             {MemoryModuleType::BreezeShoot, MemoryStatus::ValuePresent},
             {MemoryModuleType::WalkTarget, MemoryStatus::ValueAbsent},
             {MemoryModuleType::BreezeJumpTarget, MemoryStatus::ValueAbsent}},
            kShootInitialDelayTicks + 1 + kShootRecoverDelayTicks) {}

protected:
  bool checkExtraStartConditions(World &, LivingEntity &body) override {
    if (!brain_ || !brain_->isActive(Activity::Fight) ||
        body.pose() != Pose::Standing) {
      return false;
    }
    auto target = getLivingFromMemory(*brain_, MemoryModuleType::AttackTarget);
    if (!target || body.distanceToSqr(*target) >= 256.0) {
      brain_->eraseMemory(MemoryModuleType::BreezeShoot);
      return false;
    }
    return true;
  }

  bool canStillUse(World &, LivingEntity &, std::int64_t) override {
    return brain_ && brain_->isActive(Activity::Fight) &&
           brain_->hasMemoryValue(MemoryModuleType::AttackTarget) &&
           brain_->hasMemoryValue(MemoryModuleType::BreezeShoot);
  }

  void start(World &world, LivingEntity &body, std::int64_t) override {
    if (!brain_)
      return;
    body.setPose(Pose::Shooting);
    brain_->setMemoryWithExpiry(MemoryModuleType::BreezeShootCharging, true,
                                kShootInitialDelayTicks);
    world.playEntitySound("minecraft:entity.breeze.inhale",
                          SoundSource::Hostile, body, 1.0f, 1.0f);
  }

  void tick(World &world, LivingEntity &body, std::int64_t) override {
    auto *breeze = dynamic_cast<Breeze *>(&body);
    if (!breeze || !brain_)
      return;
    auto target = getLivingFromMemory(*brain_, MemoryModuleType::AttackTarget);
    if (!target)
      return;
    breeze->lookControl().setLookAt(*target, 30.0f, 30.0f);
    if (!brain_->hasMemoryValue(MemoryModuleType::BreezeShootCharging) &&
        !brain_->hasMemoryValue(MemoryModuleType::BreezeShootRecovering)) {
      brain_->setMemoryWithExpiry(MemoryModuleType::BreezeShootRecovering, true,
                                  kShootRecoverDelayTicks);
      const double targetY =
          target->position.y +
          static_cast<double>(target->dimensions().height) *
              (target->isPassenger() ? 0.8 : 0.3);
      const double xd = target->position.x - breeze->position.x;
      const double yd = targetY - breeze->getFiringYPosition();
      const double zd = target->position.z - breeze->position.z;
      auto charge = std::make_shared<BreezeWindCharge>();
      charge->setOwner(breeze);
      charge->setPos(breeze->position.x, breeze->getFiringYPosition(),
                     breeze->position.z);
      const float inaccuracy =
          static_cast<float>(5 - static_cast<int>(world.difficulty) * 4);
      charge->shoot(world, xd, yd, zd, kProjectileSpeed, inaccuracy);
      world.addEntity(std::move(charge));
      world.playEntitySound("minecraft:entity.breeze.shoot",
                            SoundSource::Hostile, *breeze, 1.5f, 1.0f);
    }
  }

  void stop(World &, LivingEntity &body, std::int64_t) override {
    if (body.pose() == Pose::Shooting)
      body.setPose(Pose::Standing);
    if (brain_) {
      brain_->setMemoryWithExpiry(MemoryModuleType::BreezeShootCooldown, true,
                                  kShootCooldownTicks);
      brain_->eraseMemory(MemoryModuleType::BreezeShoot);
    }
  }
};

class BreezeLongJumpBehavior final : public Behavior {
public:
  static constexpr int kJumpCooldownTicks = 10;
  static constexpr int kJumpCooldownWhenHurtTicks = 2;
  static constexpr int kInhalingDurationTicks = 10;

  BreezeLongJumpBehavior()
      : Behavior(
            {{MemoryModuleType::AttackTarget, MemoryStatus::ValuePresent},
             {MemoryModuleType::BreezeJumpCooldown, MemoryStatus::ValueAbsent},
             {MemoryModuleType::BreezeShoot, MemoryStatus::ValueAbsent},
             {MemoryModuleType::WalkTarget, MemoryStatus::ValueAbsent}},
            200) {}

protected:
  bool checkExtraStartConditions(World &world, LivingEntity &body) override {
    auto *breeze = dynamic_cast<Breeze *>(&body);
    if (!breeze || !brain_ || !brain_->isActive(Activity::Fight))
      return false;
    if (!breeze->onGround && !breeze->isInWater())
      return false;
    if (breeze->isInWater() &&
        breeze->fluidHeight(false) > breeze->getFluidJumpThreshold()) {
      return false;
    }
    auto target = getLivingFromMemory(*brain_, MemoryModuleType::AttackTarget);
    if (!target)
      return false;
    const double follow = breeze->attributeValue(AttributeId::FollowRange);
    const double distSqr = breeze->distanceToSqr(*target);
    if (distSqr > follow * follow) {
      brain_->eraseMemory(MemoryModuleType::AttackTarget);
      return false;
    }
    if (std::sqrt(distSqr) <= 4.0)
      return false;

    const Pos cur = breeze->blockPosition();
    if (world.getBlock(cur).is(Blocks::HONEY_BLOCK))
      return false;
    for (int i = 1; i <= 4; ++i) {
      const Pos above{cur.x, cur.y + i, cur.z};
      const BlockState st = world.getBlock(above);
      if (!st.isAir() && !fluidHasTag(fluidStateOf(st).getType(), FluidTag::Water))
        return false;
    }

    const auto landing = snapJumpTargetToSurface(
        world, randomPointBehindTarget(*target, world.random));
    if (!landing)
      return false;
    const auto surface = world.getBlock(landing->relative(Direction::Down));
    if ((!breeze->fireImmune() && NodeEvaluator::isBurningBlock(world, surface)) ||
        surface.is(Blocks::WITHER_ROSE) || surface.is(Blocks::SWEET_BERRY_BUSH) ||
        surface.is(Blocks::CACTUS) || surface.is(Blocks::POWDER_SNOW))
      return false;
    const Vec3 center{landing->x + 0.5, landing->y + 0.5, landing->z + 0.5};
    if (!breezeHasLineOfSightToPoint(world, *breeze, center) &&
        !breezeHasLineOfSightToPoint(world, *breeze, center + Vec3{0, 4, 0})) {
      return false;
    }
    brain_->setMemory(MemoryModuleType::BreezeJumpTarget, *landing);
    return true;
  }

  bool canStillUse(World &, LivingEntity &body, std::int64_t) override {
    return brain_ && brain_->isActive(Activity::Fight) &&
           body.pose() != Pose::Standing &&
           !brain_->hasMemoryValue(MemoryModuleType::BreezeJumpCooldown);
  }

  void start(World &world, LivingEntity &body, std::int64_t) override {
    if (!brain_)
      return;
    if (!brain_->hasMemoryValue(MemoryModuleType::BreezeJumpInhaling)) {
      brain_->setMemoryWithExpiry(MemoryModuleType::BreezeJumpInhaling, true,
                                  kInhalingDurationTicks);
    }
    body.setPose(Pose::Inhaling);
    world.playEntitySound("minecraft:entity.breeze.charge",
                          SoundSource::Hostile, body, 1.0f, 1.0f);
    if (const auto targetPos =
            brain_->getMemoryAs<Pos>(MemoryModuleType::BreezeJumpTarget)) {
      if (auto *mob = dynamic_cast<Mob *>(&body)) {
        mob->lookControl().setLookAt(targetPos->x + 0.5, targetPos->y + 0.5,
                                     targetPos->z + 0.5, 30.0f, 30.0f);
      }
    }
  }

  void tick(World &world, LivingEntity &body, std::int64_t) override {
    auto *breeze = dynamic_cast<Breeze *>(&body);
    if (!breeze || !brain_)
      return;
    const bool inWater = breeze->isInWater();
    if (!inWater &&
        brain_->hasMemoryValue(MemoryModuleType::BreezeLeavingWater)) {
      brain_->eraseMemory(MemoryModuleType::BreezeLeavingWater);
    }

    if (!brain_->hasMemoryValue(MemoryModuleType::BreezeJumpInhaling) &&
        breeze->pose() == Pose::Inhaling) {
      const auto targetPos =
          brain_->getMemoryAs<Pos>(MemoryModuleType::BreezeJumpTarget);
      const auto velocity = targetPos ? solveBreezeJump(
          world, *breeze, {targetPos->x + 0.5, static_cast<double>(targetPos->y),
                           targetPos->z + 0.5}) : std::nullopt;
      if (!velocity) {
        breeze->setPose(Pose::Standing);
        return;
      }
      if (inWater)
        brain_->setMemory(MemoryModuleType::BreezeLeavingWater, true);
      world.playEntitySound("minecraft:entity.breeze.jump",
                            SoundSource::Hostile, *breeze, 1.0f, 1.0f);
      breeze->setPose(Pose::LongJumping);
      breeze->yaw = breeze->yBodyRot;
      breeze->setDiscardFriction(true);
      breeze->setDeltaMovement(*velocity);
    } else if (breeze->pose() == Pose::LongJumping &&
               (breeze->onGround ||
                (inWater &&
                 !brain_->hasMemoryValue(
                     MemoryModuleType::BreezeLeavingWater)))) {
      world.playEntitySound("minecraft:entity.breeze.land",
                            SoundSource::Hostile, *breeze, 1.0f, 1.0f);
      breeze->setPose(Pose::Standing);
      breeze->setDiscardFriction(false);
      const bool wasHurt = brain_->hasMemoryValue(MemoryModuleType::HurtBy);
      brain_->setMemoryWithExpiry(
          MemoryModuleType::BreezeJumpCooldown, true,
          wasHurt ? kJumpCooldownWhenHurtTicks : kJumpCooldownTicks);
      brain_->setMemoryWithExpiry(MemoryModuleType::BreezeShoot, true, 100);
    }
  }

  void stop(World &, LivingEntity &body, std::int64_t) override {
    if (body.pose() == Pose::LongJumping || body.pose() == Pose::Inhaling)
      body.setPose(Pose::Standing);
    if (auto *breeze = dynamic_cast<Breeze *>(&body))
      breeze->setDiscardFriction(false);
    if (brain_) {
      brain_->eraseMemory(MemoryModuleType::BreezeJumpTarget);
      brain_->eraseMemory(MemoryModuleType::BreezeJumpInhaling);
      brain_->eraseMemory(MemoryModuleType::BreezeLeavingWater);
    }
  }
};

class BreezeShootWhenStuckBehavior final : public Behavior {
public:
  BreezeShootWhenStuckBehavior()
      : Behavior(
            {{MemoryModuleType::AttackTarget, MemoryStatus::ValuePresent},
             {MemoryModuleType::BreezeJumpInhaling,
              MemoryStatus::ValueAbsent},
             {MemoryModuleType::BreezeJumpTarget, MemoryStatus::ValueAbsent},
             {MemoryModuleType::WalkTarget, MemoryStatus::ValueAbsent},
             {MemoryModuleType::BreezeShoot, MemoryStatus::ValueAbsent}},
            0, 0) {}

protected:
  bool checkExtraStartConditions(World &, LivingEntity &body) override {
    return brain_ && brain_->isActive(Activity::Fight) &&
           (body.isPassenger() || body.isInWater() ||
            body.hasEffect(MobEffectId::Levitation));
  }

  void start(World &, LivingEntity &, std::int64_t) override {
    if (brain_)
      brain_->setMemoryWithExpiry(MemoryModuleType::BreezeShoot, true, 60);
  }
};

class BreezeSlideBehavior final : public Behavior {
public:
  BreezeSlideBehavior()
      : Behavior(
            {{MemoryModuleType::AttackTarget, MemoryStatus::ValuePresent},
             {MemoryModuleType::WalkTarget, MemoryStatus::ValueAbsent},
             {MemoryModuleType::BreezeJumpCooldown, MemoryStatus::ValueAbsent},
             {MemoryModuleType::BreezeShoot, MemoryStatus::ValueAbsent}},
            0, 0) {}

protected:
  bool checkExtraStartConditions(World &, LivingEntity &body) override {
    return brain_ && brain_->isActive(Activity::Fight) && body.onGround &&
           !body.isInWater() && body.pose() == Pose::Standing;
  }

  void start(World &world, LivingEntity &body, std::int64_t) override {
    auto *breeze = dynamic_cast<Breeze *>(&body);
    if (!breeze || !brain_)
      return;
    auto enemy = getLivingFromMemory(*brain_, MemoryModuleType::AttackTarget);
    if (!enemy)
      return;

    std::optional<Vec3> targetPos;
    if (breeze->withinInnerCircleRange(enemy->position)) {
      if (auto pos0 = DefaultRandomPos::getPosAway(world, *breeze, 5, 5,
                                                   enemy->position)) {
        if (breezeHasLineOfSightToPoint(world, *breeze, *pos0) &&
            enemy->distanceToSqr(*pos0) > enemy->distanceToSqr(*breeze)) {
          targetPos = pos0;
        }
      }
    }
    if (!targetPos) {
      if (world.random.nextInt(2) == 0) {
        targetPos = randomPointBehindTarget(*enemy, world.random);
      } else {
        Vec3 dir = enemy->position - breeze->position;
        const double len = std::sqrt(dir.lengthSqr());
        const double mid = 4.0 + world.random.nextDouble() * 4.0;
        if (len > 1.0e-5) {
          targetPos = breeze->position + dir * ((len - mid) / len);
        } else {
          targetPos = breeze->position;
        }
      }
    }
    brain_->setMemory(
        MemoryModuleType::WalkTarget,
        Pos{static_cast<int>(std::floor(targetPos->x)),
            static_cast<int>(std::floor(targetPos->y)),
            static_cast<int>(std::floor(targetPos->z))});
  }
};

} // namespace

// ===========================================================================
// Breeze
// ===========================================================================

Breeze::Breeze(std::string_view typeId) : Monster(typeId) {
  xpReward_ = 10;
  setPathfindingMalus(PathType::ON_TOP_OF_TRAPDOOR, -1.0f);
  setPathfindingMalus(PathType::FIRE, -1.0f);
  initBrain();
}

void Breeze::initBrain() {
  brain_.registerMemory(MemoryModuleType::NearestLivingEntities);
  brain_.registerMemory(MemoryModuleType::NearestPlayers);
  brain_.registerMemory(MemoryModuleType::NearestAttackable);
  brain_.registerMemory(MemoryModuleType::HurtBy);
  brain_.registerMemory(MemoryModuleType::HurtByEntity);
  brain_.registerMemory(MemoryModuleType::AttackTarget);
  brain_.registerMemory(MemoryModuleType::WalkTarget);
  brain_.registerMemory(MemoryModuleType::LookTarget);
  brain_.registerMemory(MemoryModuleType::CantReachWalkTargetSince);
  brain_.registerMemory(MemoryModuleType::BreezeJumpCooldown);
  brain_.registerMemory(MemoryModuleType::BreezeJumpInhaling);
  brain_.registerMemory(MemoryModuleType::BreezeJumpTarget);
  brain_.registerMemory(MemoryModuleType::BreezeLeavingWater);
  brain_.registerMemory(MemoryModuleType::BreezeShoot);
  brain_.registerMemory(MemoryModuleType::BreezeShootCharging);
  brain_.registerMemory(MemoryModuleType::BreezeShootRecovering);
  brain_.registerMemory(MemoryModuleType::BreezeShootCooldown);

  brain_.addSensor(std::make_unique<BreezeAttackEntitySensor>(20));

  std::vector<std::pair<int, std::unique_ptr<Behavior>>> core;
  core.emplace_back(0, std::make_unique<BreezeSwimBehavior>(0.8f));
  core.emplace_back(0, std::make_unique<BreezeLookAtTargetSink>());
  brain_.addActivity(Activity::Core, std::move(core));

  std::vector<std::pair<int, std::unique_ptr<Behavior>>> idle;
  idle.emplace_back(0, std::make_unique<BreezeStartAttackingBehavior>());
  idle.emplace_back(2, std::make_unique<SlideToTargetSink>());
  idle.emplace_back(3, std::make_unique<BreezeRandomStrollBehavior>());
  brain_.addActivity(Activity::Idle, std::move(idle));

  std::vector<std::pair<int, std::unique_ptr<Behavior>>> fight;
  fight.emplace_back(0, std::make_unique<BreezeStopAttackingBehavior>());
  fight.emplace_back(1, std::make_unique<BreezeShootBehavior>());
  fight.emplace_back(2, std::make_unique<BreezeLongJumpBehavior>());
  fight.emplace_back(3, std::make_unique<BreezeShootWhenStuckBehavior>());
  fight.emplace_back(4, std::make_unique<BreezeSlideBehavior>());
  brain_.addActivity(
      Activity::Fight, std::move(fight),
      {{MemoryModuleType::AttackTarget, MemoryStatus::ValuePresent},
       {MemoryModuleType::WalkTarget, MemoryStatus::ValueAbsent}});

  brain_.setCoreActivities({Activity::Core});
  brain_.setDefaultActivity(Activity::Idle);
  brain_.useDefaultActivity();
}

bool Breeze::withinInnerCircleRange(Vec3 target) const noexcept {
  const Vec3 center{static_cast<double>(blockPosition().x) + 0.5,
                    static_cast<double>(blockPosition().y) + 0.5,
                    static_cast<double>(blockPosition().z) + 0.5};
  const double dx = target.x - center.x;
  const double dz = target.z - center.z;
  const double dy = std::abs(target.y - center.y);
  return (dx * dx + dz * dz) < 16.0 && dy < 10.0;
}

ProjectileDeflection Breeze::deflection(const Projectile &projectile) const {
  if (projectile.typeName() == "minecraft:breeze_wind_charge" ||
      projectile.typeName() == "minecraft:wind_charge") {
    return ProjectileDeflection::None;
  }
  return tagBundle().hasTag(typeName(), EntityTypeTag::DeflectsProjectiles)
             ? ProjectileDeflection::Reverse
             : ProjectileDeflection::None;
}

bool Breeze::canAttack(const LivingEntity &target) const {
  return (target.isPlayer() || target.typeName() == "minecraft:iron_golem") &&
         Monster::canAttack(target);
}

bool Breeze::canAttack(World &world, const LivingEntity &target) const {
  return (target.isPlayer() || target.typeName() == "minecraft:iron_golem") &&
         Monster::canAttack(world, target);
}

bool Breeze::hurtServer(World &world, const DamageSource &source,
                        float damage) {
  if (dynamic_cast<const Breeze *>(source.causingEntity) != nullptr)
    return false;
  const bool hurt = Monster::hurtServer(world, source, damage);
  if (hurt && source.causingEntity && source.causingEntity->isLiving()) {
    if (auto sp = std::dynamic_pointer_cast<LivingEntity>(
            source.causingEntity->weak_from_this().lock())) {
      brain_.setMemory(MemoryModuleType::HurtByEntity,
                       std::weak_ptr<Entity>(sp));
    }
  }
  return hurt;
}

bool Breeze::causeFallDamage(World &world, double fallDistance,
                             float damageMultiplier, DamageKind kind) {
  if (fallDistance > 3.0) {
    world.playEntitySound("minecraft:entity.breeze.land", SoundSource::Hostile,
                          *this, 1.0f, 1.0f);
  }
  return Monster::causeFallDamage(world, fallDistance, damageMultiplier, kind);
}

void Breeze::tick(World &world) {
  soundTick_ = soundTick_ == 0 ? (1 + world.random.nextInt(80)) : soundTick_ - 1;
  if (soundTick_ == 0 && !isSilent()) {
    const float pitch = 0.7f + 0.4f * world.random.nextFloat();
    const float volume = 0.8f + 0.2f * world.random.nextFloat();
    world.playEntitySound("minecraft:entity.breeze.whirl", SoundSource::Hostile,
                          *this, volume, pitch);
  }
  Monster::tick(world);
}

void Breeze::customServerAiStep(World &world) {
  brain_.tick(world, *this);
  static constexpr std::array<Activity, 2> kActivities{Activity::Fight,
                                                       Activity::Idle};
  brain_.setActiveActivityToFirstValid(kActivities);
  if (auto target = getLivingFromMemory(brain_, MemoryModuleType::AttackTarget)) {
    setTarget(target);
  } else {
    setTarget(nullptr);
  }
  Monster::customServerAiStep(world);
}

} // namespace tuff
