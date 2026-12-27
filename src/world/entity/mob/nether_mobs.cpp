#include "world/entity/ai/control/rotation_math.hpp"
#include "universal_anger_goal.hpp"
#include "tuff/world/entity/mob/nether_mobs.hpp"

#include "tuff/world/block/block.hpp"
#include "tuff/world/entity/ai/goal/animal_goals.hpp"
#include "tuff/world/entity/ai/goal/combat_goals.hpp"
#include "tuff/world/entity/ai/goal/common_goals.hpp"
#include "tuff/world/entity/ai/goal/target_goals.hpp"
#include "tuff/world/entity/ai/util/random_pos.hpp"
#include "tuff/world/entity/player.hpp"
#include "tuff/world/entity/projectile/fireballs.hpp"
#include "tuff/world/entity/projectile/projectile.hpp"
#include "tuff/world/level/world.hpp"
#include "world/entity/entity_nbt_helpers.hpp"
#include "zombie_turtle_egg_goal.hpp"

#include <algorithm>
#include <cmath>
#include <numbers>
#include <utility>

namespace tuff {
namespace {

constexpr float kRadToDegF = 180.0f / std::numbers::pi_v<float>;
constexpr double kDegToRad = std::numbers::pi / 180.0;

void throwHoglinTarget(World &world, const LivingEntity &attacker,
                       LivingEntity &target) {
  const double knockback =
      attacker.attributeValue(AttributeId::AttackKnockback) -
      target.attributeValue(AttributeId::KnockbackResistance);
  if (knockback <= 0.0)
    return;

  // HoglinBase passes the integer angle directly to Vec3.yRot (radians).
  const int angle = world.random.nextInt(21) - 10;
  const double horizontalScale =
      knockback * (world.random.nextFloat() * 0.5f + 0.2f);
  const Vec3 direction{target.position.x - attacker.position.x, 0.0,
                       target.position.z - attacker.position.z};
  const double distance = direction.length();
  const Vec3 horizontal =
      distance < 1.0e-5f
          ? Vec3{}
          : Vec3{direction.x / distance, 0.0, direction.z / distance} *
                horizontalScale;
  // Sample the same angles as Mth's 65,536-entry sine table.
  constexpr int kSamples = 65536;
  constexpr double kSampleAngle = 2.0 * std::numbers::pi / kSamples;
  const auto sample = [angle](int phase) {
    const int index =
        static_cast<int>(angle / kSampleAngle + phase) & (kSamples - 1);
    return static_cast<float>(std::sin(index * kSampleAngle));
  };
  const float cos = sample(kSamples / 4);
  const float sin = sample(0);
  const double vertical = knockback * world.random.nextFloat() * 0.5;
  target.push(horizontal.x * cos + horizontal.z * sin, vertical,
              horizontal.z * cos - horizontal.x * sin);
  target.hurtMarked = true;
}

bool hurtAndThrowHoglinTarget(World &world, LivingEntity &attacker,
                             LivingEntity &target) {
  float damage =
      static_cast<float>(attacker.attributeValue(AttributeId::AttackDamage));
  if (!attacker.isBaby() && static_cast<int>(damage) > 0) {
    damage = damage * 0.5f +
             static_cast<float>(world.random.nextInt(static_cast<int>(damage)));
  }
  const auto source =
      DamageSource::fromKind(DamageKind::MobAttack, &attacker, &attacker);
  const bool hurt = target.hurtServer(world, source, damage);
  if (hurt && !attacker.isBaby())
    throwHoglinTarget(world, attacker, target);
  return hurt;
}

// ===========================================================================
// Blaze Goals & MoveTowardsRestrictionGoal
// ===========================================================================

class MoveTowardsRestrictionGoal final : public Goal {
public:
  MoveTowardsRestrictionGoal(PathfinderMob &mob, double speedModifier)
      : mob_(mob), speedModifier_(speedModifier) {
    setFlags(Goal::Flag::Move);
  }

  bool canUse(World &world) override {
    if (!mob_.hasHome() || mob_.isWithinHome(mob_.blockPosition())) {
      return false;
    }
    const Pos home = mob_.homePosition();
    const auto target = DefaultRandomPos::getPosTowards(
        world, mob_, 16, 7,
        Vec3{static_cast<double>(home.x), static_cast<double>(home.y),
             static_cast<double>(home.z)},
        std::numbers::pi * 0.5);
    if (!target.has_value()) {
      return false;
    }
    wantedX_ = target->x;
    wantedY_ = target->y;
    wantedZ_ = target->z;
    return true;
  }

  bool canContinueToUse(World &world) override {
    (void)world;
    return !mob_.navigation().isDone();
  }

  void start(World &world) override {
    mob_.navigation().moveTo(world, wantedX_, wantedY_, wantedZ_,
                             speedModifier_);
  }

private:
  PathfinderMob &mob_;
  double wantedX_ = 0.0;
  double wantedY_ = 0.0;
  double wantedZ_ = 0.0;
  double speedModifier_ = 1.0;
};

class BlazeAttackGoal final : public Goal {
public:
  explicit BlazeAttackGoal(Blaze &blaze) : blaze_(blaze) {
    setFlags(Goal::Flag::Move | Goal::Flag::Look);
  }

  bool canUse(World &world) override {
    const auto target = blaze_.getTarget();
    return target != nullptr && target->isAlive() &&
           blaze_.canAttack(world, *target);
  }

  void start(World &world) override {
    (void)world;
    attackStep_ = 0;
  }

  void stop(World &world) override {
    (void)world;
    blaze_.setCharged(false);
    lastSeen_ = 0;
  }

  bool requiresUpdateEveryTick() const override { return true; }

  void tick(World &world) override {
    --attackTime_;
    const auto target = blaze_.getTarget();
    if (!target) {
      return;
    }
    const bool hasLos = blaze_.sensing().hasLineOfSight(world, *target);
    if (hasLos) {
      lastSeen_ = 0;
    } else {
      ++lastSeen_;
    }

    const double distSqr = blaze_.distanceToSqr(*target);
    const double followRange = blaze_.attributeValue(AttributeId::FollowRange);
    if (distSqr < 4.0) {
      if (!hasLos) {
        return;
      }
      if (attackTime_ <= 0) {
        attackTime_ = 20;
        blaze_.doHurtTarget(world, *target);
      }
      blaze_.moveControl().setWantedPosition(
          target->position.x, target->position.y, target->position.z, 1.0);
    } else if (distSqr < followRange * followRange && hasLos) {
      const double xd = target->position.x - blaze_.position.x;
      const double yd =
          (target->position.y +
           static_cast<double>(target->dimensions().height) * 0.5) -
          (blaze_.position.y +
           static_cast<double>(blaze_.dimensions().height) * 0.5);
      const double zd = target->position.z - blaze_.position.z;

      if (attackTime_ <= 0) {
        ++attackStep_;
        if (attackStep_ == 1) {
          attackTime_ = 60;
          blaze_.setCharged(true);
        } else if (attackStep_ <= 4) {
          attackTime_ = 6;
        } else {
          attackTime_ = 100;
          attackStep_ = 0;
          blaze_.setCharged(false);
        }

        if (attackStep_ > 1) {
          const double sqd = std::sqrt(std::sqrt(distSqr)) * 0.5;
          if (!blaze_.isSilent()) {
            world.levelEvent(LevelEvents::SOUND_BLAZE_FIREBALL,
                             blaze_.blockPosition(), 0);
          }
          const double spread = 2.297 * sqd;
          const double dx =
              xd + (world.random.nextDouble() - world.random.nextDouble()) *
                       spread;
          const double dz =
              zd + (world.random.nextDouble() - world.random.nextDouble()) *
                       spread;
          auto fireball = std::make_shared<SmallFireball>();
          fireball->setOwner(&blaze_);
          fireball->setPos(
              blaze_.position.x,
              blaze_.position.y +
                  static_cast<double>(blaze_.dimensions().height) * 0.5 + 0.5,
              blaze_.position.z);
          fireball->assignDirectionalMovement(Vec3{dx, yd, dz},
                                              fireball->accelerationPower());
          world.addEntity(std::move(fireball));
        }
      }

      blaze_.lookControl().setLookAt(*target, 10.0f, 10.0f);
    } else if (lastSeen_ < 5) {
      blaze_.moveControl().setWantedPosition(
          target->position.x, target->position.y, target->position.z, 1.0);
    }
  }

private:
  Blaze &blaze_;
  int attackStep_ = 0;
  int attackTime_ = 0;
  int lastSeen_ = 0;
};

// ===========================================================================
// Ghast MoveControl & Goals
// ===========================================================================

class GhastMoveControl final : public MoveControl {
public:
  explicit GhastMoveControl(Ghast &ghast) : MoveControl(ghast), ghast_(ghast) {}

  void tick(World &world) override {
    if (operation_ != Operation::MoveTo) {
      return;
    }
    if (floatDuration_-- <= 0) {
      floatDuration_ += world.random.nextInt(5) + 2;
      const Vec3 travel{wantedX_ - ghast_.position.x,
                        wantedY_ - ghast_.position.y,
                        wantedZ_ - ghast_.position.z};
      const double dist = travel.length();
      const int steps = std::max(1, static_cast<int>(std::ceil(dist)));
      if (dist > 1.0e-7 && canReach(world, travel, steps)) {
        const double flyingSpeed =
            ghast_.attributeValue(AttributeId::FlyingSpeed);
        ghast_.setDeltaMovement(ghast_.deltaMovement +
                                travel.normalize() * (flyingSpeed * 5.0 / 3.0));
        ++ghast_.motionRevision;
      } else {
        operation_ = Operation::Wait;
      }
    }
  }

private:
  bool canReach(World &world, Vec3 travel, int steps) const {
    const Aabb box = ghast_.boundingBox();
    for (int i = 1; i <= steps; ++i) {
      const double t = static_cast<double>(i) / static_cast<double>(steps);
      if (!world.noCollision(&ghast_, box.move(travel * t))) {
        return false;
      }
    }
    return true;
  }

  Ghast &ghast_;
  int floatDuration_ = 0;
};

class RandomFloatAroundGoal final : public Goal {
public:
  explicit RandomFloatAroundGoal(Ghast &ghast) : ghast_(ghast) {
    setFlags(Goal::Flag::Move);
  }

  bool canUse(World &world) override {
    (void)world;
    const MoveControl &mc = ghast_.moveControl();
    if (!mc.hasWanted()) {
      return true;
    }
    const double dx = mc.getWantedX() - ghast_.position.x;
    const double dy = mc.getWantedY() - ghast_.position.y;
    const double dz = mc.getWantedZ() - ghast_.position.z;
    const double distSqr = dx * dx + dy * dy + dz * dz;
    return distSqr < 1.0 || distSqr > 3600.0;
  }

  bool canContinueToUse(World &world) override {
    (void)world;
    return false;
  }

  void start(World &world) override {
    auto &random = ghast_.getRandom();
    const auto draw = [&]() {
      const auto offset = [&]() {
        return (random.nextFloat() * 2.0f - 1.0f) * 16.0f;
      };
      return Vec3{ghast_.position.x + offset(), ghast_.position.y + offset(),
                  ghast_.position.z + offset()};
    };
    // Ordinary ghasts use distanceToBlocks == 0. MoveControl checks the path.
    for (int attempt = 0; attempt < 64; ++attempt) {
      const auto target = draw();
      if (!ghast_.hasHome() || ghast_.isWithinHome(target)) {
        ghast_.moveControl().setWantedPosition(target.x, target.y, target.z, 1.0);
        return;
      }
    }
    auto target = draw();
    const int height = world.getHeight(HeightmapType::MotionBlocking,
                                       static_cast<int>(std::floor(target.x)),
                                       static_cast<int>(std::floor(target.z)));
    if (height < std::floor(target.y) && height > world.minY())
      target.y = ghast_.position.y - std::abs(ghast_.position.y - target.y);
    ghast_.moveControl().setWantedPosition(target.x, target.y, target.z, 1.0);
  }

private:
  Ghast &ghast_;
};

class GhastLookGoal final : public Goal {
public:
  explicit GhastLookGoal(Ghast &ghast) : ghast_(ghast) {
    setFlags(Goal::Flag::Look);
  }

  bool canUse(World &world) override {
    (void)world;
    return true;
  }

  bool requiresUpdateEveryTick() const override { return true; }

  void tick(World &world) override {
    (void)world;
    const auto target = ghast_.getTarget();
    if (!target) {
      const Vec3 movement = ghast_.deltaMovement;
      // Ghast.faceMovementDirection casts to float before converting to degrees.
      ghast_.yaw = -static_cast<float>(
                       ai_control::atan2Radians(movement.x, movement.z)) *
                   kRadToDegF;
      ghast_.yBodyRot = ghast_.yaw;
    } else if (target->distanceToSqr(ghast_) < 4096.0) {
      const double xdd = target->position.x - ghast_.position.x;
      const double zdd = target->position.z - ghast_.position.z;
      ghast_.yaw = -static_cast<float>(ai_control::atan2Radians(xdd, zdd)) * kRadToDegF;
      ghast_.yBodyRot = ghast_.yaw;
    }
  }

private:
  Ghast &ghast_;
};

class GhastShootFireballGoal final : public Goal {
public:
  explicit GhastShootFireballGoal(Ghast &ghast) : ghast_(ghast) {}

  bool canUse(World &world) override {
    (void)world;
    return ghast_.getTarget() != nullptr;
  }

  void start(World &world) override {
    (void)world;
    chargeTime_ = 0;
  }

  void stop(World &world) override {
    (void)world;
    ghast_.setCharging(false);
  }

  bool requiresUpdateEveryTick() const override { return true; }

  void tick(World &world) override {
    const auto target = ghast_.getTarget();
    if (!target) {
      return;
    }
    if (target->distanceToSqr(ghast_) < 4096.0 &&
        ghast_.hasLineOfSight(world, *target)) {
      ++chargeTime_;
      if (chargeTime_ == 10 && !ghast_.isSilent()) {
        world.levelEvent(LevelEvents::SOUND_GHAST_WARNING,
                         ghast_.blockPosition(), 0);
      }
      if (chargeTime_ == 20) {
        const double yawRad = static_cast<double>(-ghast_.yaw) * kDegToRad;
        const double pitchRad = static_cast<double>(ghast_.pitch) * kDegToRad;
        const double cosPitch = std::cos(pitchRad);
        const Vec3 viewVector{std::sin(yawRad) * cosPitch, -std::sin(pitchRad),
                              std::cos(yawRad) * cosPitch};
        const double spawnX = ghast_.position.x + viewVector.x * 4.0;
        const double spawnY =
            ghast_.position.y +
            static_cast<double>(ghast_.dimensions().height) * 0.5 + 0.5;
        const double spawnZ = ghast_.position.z + viewVector.z * 4.0;
        const Vec3 dir{
            target->position.x - spawnX,
            (target->position.y +
             static_cast<double>(target->dimensions().height) * 0.5) -
                spawnY,
            target->position.z - spawnZ};
        if (!ghast_.isSilent()) {
          world.levelEvent(LevelEvents::SOUND_GHAST_FIREBALL,
                           ghast_.blockPosition(), 0);
        }
        auto fireball =
            std::make_shared<LargeFireball>(ghast_.getExplosionPower());
        fireball->setOwner(&ghast_);
        fireball->setPos(spawnX, spawnY, spawnZ);
        fireball->assignDirectionalMovement(dir, fireball->accelerationPower());
        world.addEntity(std::move(fireball));
        chargeTime_ = -40;
      }
    } else if (chargeTime_ > 0) {
      --chargeTime_;
    }

    ghast_.setCharging(chargeTime_ > 10);
  }

private:
  Ghast &ghast_;
  int chargeTime_ = 0;
};

// ===========================================================================
// Hoglin Goals
// ===========================================================================

class ZombifiedPiglinHurtByTargetGoal final : public HurtByTargetGoal {
public:
  explicit ZombifiedPiglinHurtByTargetGoal(ZombifiedPiglin &piglin)
      : HurtByTargetGoal(piglin), piglin_(piglin) {}

  void start(World &world) override {
    HurtByTargetGoal::start(world);
    piglin_.alertOthers(world);
  }

private:
  ZombifiedPiglin &piglin_;
};

class HoglinBabyPanicGoal final : public PanicGoal {
public:
  HoglinBabyPanicGoal(Hoglin &hoglin, double speedModifier)
      : PanicGoal(hoglin, speedModifier), hoglin_(hoglin) {}

  bool canUse(World &world) override {
    return hoglin_.isBaby() && PanicGoal::canUse(world);
  }

private:
  Hoglin &hoglin_;
};

class HoglinMeleeAttackGoal final : public MeleeAttackGoal {
public:
  HoglinMeleeAttackGoal(Hoglin &hoglin, double speedModifier,
                        bool followEvenIfNotSeen)
      : MeleeAttackGoal(hoglin, speedModifier, followEvenIfNotSeen),
        hoglin_(hoglin) {}

  bool canUse(World &world) override {
    // Do not start the pursuit retry timer before a target even exists.
    return hoglin_.getTarget() && !hoglin_.isInLove() &&
           MeleeAttackGoal::canUse(world);
  }
  bool canContinueToUse(World &world) override {
    return !hoglin_.isInLove() && MeleeAttackGoal::canContinueToUse(world);
  }

protected:
  void checkAndPerformAttack(World &world, LivingEntity &target) override {
    if (hoglin_.tickCount < nextAttack_ || !canPerformAttack(world, target))
      return;
    hoglin_.doHurtTarget(world, target);
    // MemorySlot checks expiration before decrementing; zero lasts one tick.
    nextAttack_ = hoglin_.tickCount + (hoglin_.isBaby() ? 15 : 40) + 1;
  }

private:
  Hoglin &hoglin_;
  std::int64_t nextAttack_ = 0;
};

class HoglinAvoidRepellentGoal final : public Goal {
public:
  explicit HoglinAvoidRepellentGoal(Hoglin &hoglin) : hoglin_(hoglin) {
    setFlags(Flag::Move);
  }

  bool canUse(World &world) override {
    const auto &repellent = hoglin_.nearestRepellent();
    if (!repellent)
      return false;
    const Vec3 center{repellent->x + 0.5, static_cast<double>(repellent->y),
                      repellent->z + 0.5};
    if ((hoglin_.position - center).lengthSqr() >= 64.0)
      return false;
    for (int i = 0; i < 10; ++i) {
      if (const auto away =
              LandRandomPos::getPosAway(world, hoglin_, 16, 7, center)) {
        destination_ = *away;
        repellent_ = *repellent;
        return true;
      }
    }
    return false;
  }

  bool canContinueToUse(World &) override {
    return hoglin_.nearestRepellent() == repellent_ &&
           !hoglin_.navigation().isDone();
  }

  void start(World &world) override {
    hoglin_.navigation().moveTo(world, destination_.x, destination_.y,
                                destination_.z, 1.0);
  }

private:
  Hoglin &hoglin_;
  Vec3 destination_{};
  Pos repellent_{};
};

} // namespace

// ===========================================================================
// Blaze
// ===========================================================================

Blaze::Blaze(std::string_view typeId) : Monster(typeId) {
  xpReward_ = 10;
  entityData_.define(kDataFlagsId, EntityDataSerializer::Byte, std::int8_t{0});
  setPathfindingMalus(PathType::WATER, -1.0f);
  setPathfindingMalus(PathType::LAVA, 8.0f);
  setPathfindingMalus(PathType::FIRE_IN_NEIGHBOR, 0.0f);
  setPathfindingMalus(PathType::FIRE, 0.0f);
}

void Blaze::registerGoals() {
  goalSelector().addGoal(4, std::make_unique<BlazeAttackGoal>(*this));
  goalSelector().addGoal(5,
                         std::make_unique<MoveTowardsRestrictionGoal>(*this, 1.0));
  goalSelector().addGoal(
      7, std::make_unique<WaterAvoidingRandomStrollGoal>(*this, 1.0, 0.0f));
  goalSelector().addGoal(8, std::make_unique<LookAtPlayerGoal>(*this, 8.0f));
  goalSelector().addGoal(8, std::make_unique<RandomLookAroundGoal>(*this));
  targetSelector().addGoal(1, std::make_unique<HurtByTargetGoal>(*this, true));
  targetSelector().addGoal(
      2, std::make_unique<NearestAttackableTargetGoal>(
             *this, NearestAttackableTargetGoal::TargetClass::Player, true));
}

bool Blaze::isCharged() const {
  return (entityData_.get<std::int8_t>(kDataFlagsId) & kFlagCharged) != 0;
}

void Blaze::setCharged(bool charged) {
  auto flags = entityData_.get<std::int8_t>(kDataFlagsId);
  flags = charged ? static_cast<std::int8_t>(flags | kFlagCharged)
                  : static_cast<std::int8_t>(flags & ~kFlagCharged);
  entityData_.set(kDataFlagsId, flags);
}

void Blaze::syncDataFields() { Monster::syncDataFields(); }

void Blaze::aiStep(World &world) {
  // Blaze.getLightLevelDependentMagicValue always returns 1.
  noActionTime += 2;
  if (!onGround && deltaMovement.y < 0.0) {
    deltaMovement.y *= 0.6;
  }
  Monster::aiStep(world);
}

void Blaze::customServerAiStep(World &world) {
  if (--nextHeightOffsetChangeTick_ <= 0) {
    nextHeightOffsetChangeTick_ = 100;
    allowedHeightOffset_ = static_cast<float>(
        0.5 + (world.random.nextDouble() - world.random.nextDouble()) * 6.891);
  }
  if (const auto target = getTarget();
      target &&
      target->eyePosition().y >
          eyePosition().y + static_cast<double>(allowedHeightOffset_) &&
      canAttack(world, *target)) {
    deltaMovement.y += (0.3 - deltaMovement.y) * 0.3;
    ++motionRevision;
  }
  Monster::customServerAiStep(world);
}

// ===========================================================================
// Ghast
// ===========================================================================

Ghast::Ghast(std::string_view typeId) : Mob(typeId) {
  xpReward_ = 5;
  entityData_.define(kDataIsCharging, EntityDataSerializer::Boolean, false);
  attributes_.ensure(AttributeId::FlyingSpeed);
  attributes_.setBaseValue(AttributeId::FlyingSpeed, 0.06);
}

std::unique_ptr<MoveControl> Ghast::createMoveControl() {
  return std::make_unique<GhastMoveControl>(*this);
}

void Ghast::registerGoals() {
  goalSelector().addGoal(5, std::make_unique<RandomFloatAroundGoal>(*this));
  goalSelector().addGoal(7, std::make_unique<GhastLookGoal>(*this));
  goalSelector().addGoal(7, std::make_unique<GhastShootFireballGoal>(*this));
  targetSelector().addGoal(
      1, std::make_unique<NearestAttackableTargetGoal>(
             *this, NearestAttackableTargetGoal::TargetClass::Player, 10, true,
             false, [this](const LivingEntity &target, World &) {
               return std::abs(target.position.y - position.y) <= 4.0;
             }));
}

bool Ghast::isCharging() const {
  return entityData_.get<bool>(kDataIsCharging);
}

void Ghast::setCharging(bool charging) {
  entityData_.set(kDataIsCharging, charging);
}

void Ghast::syncDataFields() { Mob::syncDataFields(); }

void Ghast::travel(World &world, Vec3 input) {
  if (isInWater()) {
    moveRelative(0.02f, input);
    move(world, MoverType::Self, deltaMovement);
    deltaMovement = deltaMovement * 0.8f;
  } else if (isInLava()) {
    moveRelative(0.02f, input);
    move(world, MoverType::Self, deltaMovement);
    deltaMovement = deltaMovement * 0.5;
  } else {
    moveRelative(0.02f, input);
    move(world, MoverType::Self, deltaMovement);
    deltaMovement = deltaMovement * 0.91f;
  }
}

bool Ghast::hurtServer(World &world, const DamageSource &source, float damage) {
  const bool isReflectedFireball =
      dynamic_cast<const LargeFireball *>(source.directEntity) != nullptr &&
      source.causingEntity != nullptr && source.causingEntity->isPlayer();
  if (isReflectedFireball) {
    DamageSource reflectedSource = source;
    reflectedSource.isFire = false;
    Mob::hurtServer(world, reflectedSource, 1000.0f);
    return true;
  }
  return Mob::hurtServer(world, source, damage);
}

bool Ghast::isAllowedAdditionalSaveField(std::string_view name) const {
  return name == "ExplosionPower" || Mob::isAllowedAdditionalSaveField(name);
}

void Ghast::addAdditionalSaveData(nbt::Tag &compound) const {
  Mob::addAdditionalSaveData(compound);
  entity_nbt::addTag(
      compound, "ExplosionPower",
      entity_nbt::intTag(1, std::clamp(explosionPower_, -128, 127)));
}

void Ghast::readAdditionalSaveData(const nbt::Tag &compound) {
  if (const auto power = entity_nbt::integerField(compound, "ExplosionPower")) {
    explosionPower_ = static_cast<int>(*power);
  } else {
    explosionPower_ = 1;
  }
  Mob::readAdditionalSaveData(compound);
}

// ===========================================================================
// WitherSkeleton
// ===========================================================================

WitherSkeleton::WitherSkeleton(std::string_view typeId)
    : AbstractSkeleton(typeId) {
  setPathfindingMalus(PathType::LAVA, 8.0f);
}

void WitherSkeleton::registerGoals() {
  targetSelector().addGoal(
      3, std::make_unique<NearestAttackableTargetGoal>(
             *this, NearestAttackableTargetGoal::TargetClass::Living, 10, true,
             false, [](const LivingEntity &e, World &) {
               return e.typeName() == "minecraft:piglin" ||
                      e.typeName() == "minecraft:piglin_brute";
             }));
  AbstractSkeleton::registerGoals();
}

bool WitherSkeleton::canBeAffected(MobEffectId id) const {
  return id != MobEffectId::Wither && AbstractSkeleton::canBeAffected(id);
}

void WitherSkeleton::populateDefaultEquipmentSlots(Random &random,
                                                   float specialMultiplier) {
  (void)random;
  (void)specialMultiplier;
  setItemSlot(EquipmentSlot::MainHand, itemStack("minecraft:stone_sword", 1));
}

SpawnGroupData WitherSkeleton::finalizeSpawn(Random &random,
                                             float specialMultiplier,
                                             SpawnGroupData groupData,
                                             EntitySpawnReason reason) {
  SpawnGroupData result = AbstractSkeleton::finalizeSpawn(
      random, specialMultiplier, groupData, reason);
  attributes_.setBaseValue(AttributeId::AttackDamage, 4.0);
  reassessWeaponGoal(nullptr);
  return result;
}

SpawnGroupData WitherSkeleton::finalizeSpawn(World &world,
                                             SpawnGroupData groupData,
                                             EntitySpawnReason reason) {
  SpawnGroupData result =
      AbstractSkeleton::finalizeSpawn(world, groupData, reason);
  attributes_.setBaseValue(AttributeId::AttackDamage, 4.0);
  reassessWeaponGoal(&world);
  return result;
}

bool WitherSkeleton::doHurtTarget(World &world, Entity &target) {
  if (!AbstractSkeleton::doHurtTarget(world, target)) {
    return false;
  }
  if (auto *living = dynamic_cast<LivingEntity *>(&target)) {
    living->addEffect(MobEffectInstance{MobEffectId::Wither, 200, 0}, this);
  }
  return true;
}

std::shared_ptr<Arrow> WitherSkeleton::getArrow(World &world,
                                                float distanceFactor) {
  std::shared_ptr<Arrow> arrow =
      AbstractSkeleton::getArrow(world, distanceFactor);
  if (arrow) {
    arrow->igniteForSeconds(100.0f);
  }
  return arrow;
}

// ===========================================================================
// ZombifiedPiglin
// ===========================================================================

ZombifiedPiglin::ZombifiedPiglin(std::string_view typeId) : Zombie(typeId) {
  setPathfindingMalus(PathType::LAVA, 8.0f);
}

void ZombifiedPiglin::registerGoals() {
  goalSelector().addGoal(4, std::make_unique<ZombieAttackTurtleEggGoal>(*this));
  goalSelector().addGoal(2, std::make_unique<MeleeAttackGoal>(*this, 1.0, false));
  goalSelector().addGoal(
      7, std::make_unique<WaterAvoidingRandomStrollGoal>(*this, 1.0));
  goalSelector().addGoal(8, std::make_unique<LookAtPlayerGoal>(*this, 8.0f));
  goalSelector().addGoal(8, std::make_unique<RandomLookAroundGoal>(*this));
  targetSelector().addGoal(
      1, std::make_unique<ZombifiedPiglinHurtByTargetGoal>(*this));
  targetSelector().addGoal(
      2, std::make_unique<NearestAttackableTargetGoal>(
             *this, NearestAttackableTargetGoal::TargetClass::Player, 10, true,
             false, [this](const LivingEntity &cand, World &world) {
               return anger_.isAngryAt(cand, world);
             }));
  targetSelector().addGoal(
      3,
      std::make_unique<ResetUniversalAngerGoal<ZombifiedPiglin>>(*this, true));
}

EntityDimensions ZombifiedPiglin::getDimensions(Pose pose) const {
  if (isBaby()) {
    return EntityDimensions{0.49f, 0.99f, 0.78f, false};
  }
  return Zombie::getDimensions(pose);
}

void ZombifiedPiglin::setTarget(std::shared_ptr<LivingEntity> target) {
  if (getTarget() == nullptr && target != nullptr) {
    ticksUntilNextAlert_ = 80 + getRandom().nextInt(41);
  }
  Zombie::setTarget(std::move(target));
}

void ZombifiedPiglin::alertOthers(World &world) {
  const auto target = getTarget();
  if (!target) {
    return;
  }
  const double followRange = attributeValue(AttributeId::FollowRange);
  const Aabb searchBox =
      Aabb{position.x, position.y, position.z, position.x + 1.0,
           position.y + 1.0, position.z + 1.0}
          .inflate(followRange, 10.0, followRange);
  for (Entity *e : world.entitiesIn(searchBox)) {
    auto *other = dynamic_cast<ZombifiedPiglin *>(e);
    if (!other || other == this || !other->isAlive() || other->isSpectator()) {
      continue;
    }
    if (other->getTarget() != nullptr) {
      continue;
    }
    if (other->isAlliedTo(*target)) {
      continue;
    }
    other->setTarget(target);
    other->anger_.startPersistentAngerTimer(world.random, 400, 780);
    other->anger_.persistentAngerTarget = target->uuid;
    other->anger_.cachedAngerTarget_ = target;
  }
}

void ZombifiedPiglin::maybeAlertOthers(World &world) {
  if (ticksUntilNextAlert_ > 0) {
    --ticksUntilNextAlert_;
    return;
  }
  const auto target = getTarget();
  if (target && sensing().hasLineOfSight(world, *target)) {
    alertOthers(world);
  }
  ticksUntilNextAlert_ = 80 + world.random.nextInt(41);
}

void ZombifiedPiglin::customServerAiStep(World &world) {
  const auto currentTarget = getTarget();
  if (currentTarget != nullptr && !anger_.isAngry()) {
    const bool alreadyTracked =
        anger_.persistentAngerTarget.has_value() &&
        *anger_.persistentAngerTarget == currentTarget->uuid;
    if (!alreadyTracked) {
      anger_.startPersistentAngerTimer(world.random, 400, 780);
    }
  }

  anger_.updatePersistentAnger(*this, world, true);

  AttributeInstance &speed = attributes_.ensure(AttributeId::MovementSpeed);
  if (anger_.isAngry()) {
    if (!isBaby() && !speed.hasModifier(kSpeedModifierAttackingId)) {
      speed.addTransientModifier(AttributeModifier{
          std::string(kSpeedModifierAttackingId), 0.05, AttributeOp::AddValue,
          false});
      refreshDirtyAttributes();
    }
  } else if (speed.hasModifier(kSpeedModifierAttackingId)) {
    speed.removeModifier(kSpeedModifierAttackingId);
    refreshDirtyAttributes();
  }

  if (getTarget() != nullptr) {
    maybeAlertOthers(world);
  }

  Zombie::customServerAiStep(world);
}

SpawnGroupData ZombifiedPiglin::finalizeSpawn(Random &random,
                                              float specialMultiplier,
                                              SpawnGroupData groupData,
                                              EntitySpawnReason reason) {
  setItemSlot(EquipmentSlot::MainHand, itemStack("minecraft:golden_sword", 1));
  return Zombie::finalizeSpawn(random, specialMultiplier, groupData, reason);
}

bool ZombifiedPiglin::isAllowedAdditionalSaveField(std::string_view name) const {
  return name == "AngerTime" || name == "AngryAt" ||
         name == "anger_end_time" || name == "angry_at" ||
         Zombie::isAllowedAdditionalSaveField(name);
}

void ZombifiedPiglin::addAdditionalSaveData(nbt::Tag &compound) const {
  Zombie::addAdditionalSaveData(compound);
  anger_.addPersistentAngerSaveData(compound);
}

void ZombifiedPiglin::readAdditionalSaveData(const nbt::Tag &compound) {
  Zombie::readAdditionalSaveData(compound);
  anger_.readPersistentAngerSaveData(nullptr, compound);
}

// ===========================================================================
// Hoglin
// ===========================================================================

Hoglin::Hoglin(std::string_view typeId) : Animal(typeId) {
  xpReward_ = 5;
  entityData_.define(kDataImmuneToZombification, EntityDataSerializer::Boolean,
                     false);
  attributes_.ensure(AttributeId::KnockbackResistance);
  attributes_.setBaseValue(AttributeId::KnockbackResistance, 0.6);
  attributes_.ensure(AttributeId::AttackKnockback);
  attributes_.setBaseValue(AttributeId::AttackKnockback, 1.0);
}

void Hoglin::registerGoals() {
  goalSelector().addGoal(0, std::make_unique<FloatGoal>(*this));
  goalSelector().addGoal(1, std::make_unique<HoglinAvoidRepellentGoal>(*this));
  goalSelector().addGoal(1, std::make_unique<HoglinBabyPanicGoal>(*this, 1.2));
  goalSelector().addGoal(
      2, std::make_unique<HoglinMeleeAttackGoal>(*this, 1.0, true));
  goalSelector().addGoal(3, std::make_unique<BreedGoal>(*this, 1.0));
  goalSelector().addGoal(
      4, std::make_unique<TemptGoal>(
             *this, 1.0, [this](const ItemStack &stack) {
               return isFood(stack);
             }));
  goalSelector().addGoal(5, std::make_unique<FollowParentGoal>(*this, 1.1));
  goalSelector().addGoal(
      6, std::make_unique<WaterAvoidingRandomStrollGoal>(*this, 0.8));
  goalSelector().addGoal(7, std::make_unique<LookAtPlayerGoal>(*this, 8.0f));
  goalSelector().addGoal(8, std::make_unique<RandomLookAroundGoal>(*this));
  targetSelector().addGoal(1, std::make_unique<HurtByTargetGoal>(*this));
  targetSelector().addGoal(
      2, std::make_unique<NearestAttackableTargetGoal>(
             *this, NearestAttackableTargetGoal::TargetClass::Player, 10, true,
             false, [this](const LivingEntity &, World &) {
               return pacifiedTicks_ == 0 && !isInLove();
             }));
}

bool Hoglin::isImmuneToZombification() const {
  return entityData_.get<bool>(kDataImmuneToZombification);
}

void Hoglin::setImmuneToZombification(bool immune) {
  entityData_.set(kDataImmuneToZombification, immune);
}

bool Hoglin::isConverting(World &world) const {
  return !isImmuneToZombification() && !isNoAi() &&
         mob_conversion::piglinsZombifyAt(world, blockPosition());
}

bool Hoglin::canAttack(World &world, const LivingEntity &target) const {
  return pacifiedTicks_ == 0 && Animal::canAttack(world, target);
}

bool Hoglin::canAttack(const LivingEntity &target) const {
  return pacifiedTicks_ == 0 && Animal::canAttack(target);
}

void Hoglin::updateRepellent(World &world) {
  // The world advances tickCount before this runs, so an attack between
  // Hoglin ticks is recorded against the previous tick.
  if (pacifiedTicks_ > 0 && tickCount - lastHurtByMobTimestamp() <= 1 &&
      lastHurtByMob()) {
    pacifiedTicks_ = 0;
    repellentScanTicks_ = 0;
  }
  if (repellentScanTicks_ == 0) {
    repellentScanTicks_ = 20;
    nearestRepellent_.reset();
    int bestDistance = 8 + 8 + 4 + 1;
    const Pos center = blockPosition();
    for (int dy = -4; dy <= 4; ++dy) {
      for (int dx = -8; dx <= 8; ++dx) {
        for (int dz = -8; dz <= 8; ++dz) {
          const int distance = std::abs(dx) + std::abs(dy) + std::abs(dz);
          if (distance >= bestDistance)
            continue;
          const Pos pos{center.x + dx, center.y + dy, center.z + dz};
          if (world.isLoaded(pos) &&
              world.hasTag(world.getBlock(pos), BlockTag::HoglinRepellents)) {
            nearestRepellent_ = pos;
            bestDistance = distance;
          }
        }
      }
    }
  }
  --repellentScanTicks_;
  if (pacifiedTicks_ > 0)
    --pacifiedTicks_;
  if (nearestRepellent_ && pacifiedTicks_ == 0)
    pacifiedTicks_ = 200;
  if (pacifiedTicks_ > 0 && getTarget()) {
    setTarget(nullptr);
    navigation().stop();
  }
}

void Hoglin::tick(World &world) {
  if (isAlive() && !isNoAi())
    updateRepellent(world);
  Animal::tick(world);
}

bool Hoglin::removeWhenFarAway(double distSqr) const {
  (void)distSqr;
  return true;
}

float Hoglin::getWalkTargetValue(World &world, Pos pos) const {
  if (nearestRepellent_) {
    const Pos r = *nearestRepellent_;
    if (Vec3{double(pos.x - r.x), double(pos.y - r.y), double(pos.z - r.z)}
            .lengthSqr() < 64.0)
      return -1.0f;
  }
  return world.getBlock(pos.relative(Direction::Down)).is(Blocks::CRIMSON_NYLIUM)
             ? 10.0f
             : 0.0f;
}

bool Hoglin::isFood(const ItemStack &stack) const {
  if (stack.empty() || stack.item() == nullptr)
    return false;
  return lastWorld_ != nullptr
             ? lastWorld_->hasTag(*stack.item(), ItemTag::HoglinFood)
             : vanillaTagBundle()->hasTag(*stack.item(), ItemTag::HoglinFood);
}

std::shared_ptr<AgeableMob>
Hoglin::getBreedOffspring(World &world, const AgeableMob &partner) {
  (void)world;
  (void)partner;
  auto offspring = std::make_shared<Hoglin>();
  offspring->setPersistenceRequired();
  return offspring;
}

void Hoglin::updateAttackDamageForAge() {
  xpReward_ = isBaby() ? 3 : 5;
  attributes_.setBaseValue(AttributeId::AttackDamage, isBaby() ? 0.5 : 6.0);
}

void Hoglin::setAge(int newAge) {
  const bool wasBaby = isBaby();
  Animal::setAge(newAge);
  if (wasBaby != isBaby()) {
    updateAttackDamageForAge();
  }
}

void Hoglin::aiStep(World &world) {
  if (attackAnimationRemainingTicks_ > 0) {
    --attackAnimationRemainingTicks_;
  }
  Animal::aiStep(world);
}

void Hoglin::customServerAiStep(World &world) {
  lastWorld_ = &world;
  if (isConverting(world)) {
    ++timeInOverworld_;
    if (timeInOverworld_ > kConversionTime) {
      world.playEntitySound("minecraft:entity.hoglin.converted_to_zombified",
                            SoundSource::Hostile, *this, 1.0f, 1.0f);
      if (auto zoglin =
              mob_conversion::replace(world, *this, "minecraft:zoglin", false)) {
        zoglin->addEffect(MobEffectInstance{MobEffectId::Nausea, 200, 0});
        return;
      }
    }
  } else {
    timeInOverworld_ = 0;
  }
  Animal::customServerAiStep(world);
}

bool Hoglin::doHurtTarget(World &world, Entity &target) {
  auto *living = dynamic_cast<LivingEntity *>(&target);
  if (!living) {
    return false;
  }
  attackAnimationRemainingTicks_ = 10;
  world.broadcastEntityEvent(*this, EntityEvent::StartAttacking);
  return hurtAndThrowHoglinTarget(world, *this, *living);
}

void Hoglin::blockedByItem(World &world, LivingEntity &defender) {
  if (!isBaby())
    throwHoglinTarget(world, *this, defender);
}

SpawnGroupData Hoglin::finalizeSpawn(Random &random, float specialMultiplier,
                                     SpawnGroupData groupData,
                                     EntitySpawnReason reason) {
  if (random.nextFloat() < 0.2f) {
    setBaby(true);
  }
  return Animal::finalizeSpawn(random, specialMultiplier, groupData, reason);
}

void Hoglin::syncDataFields() { Animal::syncDataFields(); }

bool Hoglin::isAllowedAdditionalSaveField(std::string_view name) const {
  return name == "IsImmuneToZombification" || name == "TimeInOverworld" ||
         name == "CannotBeHunted" || Animal::isAllowedAdditionalSaveField(name);
}

void Hoglin::addAdditionalSaveData(nbt::Tag &compound) const {
  Animal::addAdditionalSaveData(compound);
  entity_nbt::addTag(compound, "IsImmuneToZombification",
                     entity_nbt::intTag(1, isImmuneToZombification() ? 1 : 0));
  entity_nbt::addTag(compound, "TimeInOverworld",
                     entity_nbt::intTag(3, timeInOverworld_));
  entity_nbt::addTag(compound, "CannotBeHunted",
                     entity_nbt::intTag(1, cannotBeHunted_ ? 1 : 0));
}

void Hoglin::readAdditionalSaveData(const nbt::Tag &compound) {
  if (const auto imm =
          entity_nbt::integerField(compound, "IsImmuneToZombification")) {
    setImmuneToZombification(*imm != 0);
  }
  if (const auto time =
          entity_nbt::integerField(compound, "TimeInOverworld")) {
    timeInOverworld_ = static_cast<int>(*time);
  }
  if (const auto hunt = entity_nbt::integerField(compound, "CannotBeHunted")) {
    cannotBeHunted_ = (*hunt != 0);
  }
  Animal::readAdditionalSaveData(compound);
}

// ===========================================================================
// Zoglin (Zoglin.java + HoglinBase.java)
// ===========================================================================

namespace {

std::shared_ptr<LivingEntity> getZoglinMemoryLiving(const Brain &brain,
                                                    MemoryModuleType type) {
  const auto opt = brain.getMemoryAs<std::weak_ptr<Entity>>(type);
  if (!opt.has_value())
    return nullptr;
  auto locked = opt->lock();
  if (!locked || locked->isRemoved() || !locked->isLiving())
    return nullptr;
  return std::dynamic_pointer_cast<LivingEntity>(locked);
}

bool isZoglinAttackable(const Zoglin &self, const LivingEntity &target) {
  if (!target.isAlive() || target.isRemoved())
    return false;
  if (target.typeName() == "minecraft:zoglin" ||
      target.typeName() == "minecraft:creeper") {
    return false;
  }
  if (target.isPlayer()) {
    const auto *p = static_cast<const ServerPlayer *>(&target);
    if (p->creative || p->spectator)
      return false;
  }
  const double follow = self.attributeValue(AttributeId::FollowRange);
  return self.distanceToSqr(target) <= follow * follow;
}

class ZoglinLivingSensor final : public Sensor {
public:
  explicit ZoglinLivingSensor(int scanRate = 20) : Sensor(scanRate) {}

  std::vector<MemoryModuleType> requiredMemories() const override {
    return {MemoryModuleType::NearestLivingEntities,
            MemoryModuleType::NearestVisibleLivingEntities};
  }

  void doTick(World &world, LivingEntity &body) override {
    if (!brain_)
      return;
    const double range = body.attributeValue(AttributeId::FollowRange);
    const Aabb box = body.boundingBox().inflate(range, range, range);
    std::vector<Entity *> nearby = world.entitiesIn(box);
    std::vector<std::shared_ptr<LivingEntity>> list;
    list.reserve(nearby.size());
    for (Entity *e : nearby) {
      if (!e || e == &body || !e->isLiving() || !e->isAlive())
        continue;
      if (auto le = std::dynamic_pointer_cast<LivingEntity>(
              e->weak_from_this().lock())) {
        list.push_back(std::move(le));
      }
    }
    std::sort(list.begin(), list.end(),
              [&body](const std::shared_ptr<LivingEntity> &a,
                      const std::shared_ptr<LivingEntity> &b) {
                return body.distanceToSqr(*a) < body.distanceToSqr(*b);
              });
    std::vector<std::weak_ptr<Entity>> weak;
    weak.reserve(list.size());
    for (const auto &le : list)
      weak.emplace_back(le);
    brain_->setMemory(MemoryModuleType::NearestLivingEntities, weak);
    brain_->setMemory(MemoryModuleType::NearestVisibleLivingEntities,
                      std::make_shared<NearestVisibleLivingEntities>(weak));
  }
};

class ZoglinLookAtTargetSink final : public Behavior {
public:
  ZoglinLookAtTargetSink() : Behavior({}, 45, 90) {}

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
            getZoglinMemoryLiving(*brain_, MemoryModuleType::LookTarget)) {
      mob->lookControl().setLookAt(*target, 30.0f, 30.0f);
    } else if (const auto p =
                   brain_->getMemoryAs<Pos>(MemoryModuleType::LookTarget)) {
      mob->lookControl().setLookAt(p->x + 0.5, p->y + 0.5, p->z + 0.5, 30.0f,
                                   30.0f);
    }
  }
};

class ZoglinMoveToTargetSink final : public Behavior {
public:
  ZoglinMoveToTargetSink()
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
    const auto wt = resolve();
    if (!wt) {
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
  std::optional<Vec3> resolve() const {
    if (!brain_)
      return std::nullopt;
    if (const auto v = brain_->getMemoryAs<Vec3>(MemoryModuleType::WalkTarget))
      return v;
    if (const auto p = brain_->getMemoryAs<Pos>(MemoryModuleType::WalkTarget))
      return Vec3{p->x + 0.5, static_cast<double>(p->y), p->z + 0.5};
    return std::nullopt;
  }
  void repath(World &world, LivingEntity &body) {
    auto *mob = dynamic_cast<Mob *>(&body);
    const auto wt = resolve();
    if (!mob || !wt || !brain_)
      return;
    const double speed = brain_->isActive(Activity::Fight) ? 1.0 : 0.4;
    if (!mob->navigation().moveTo(world, wt->x, wt->y, wt->z, speed))
      mob->moveControl().setWantedPosition(wt->x, wt->y, wt->z, speed);
  }
};

class ZoglinStartAttackingBehavior final : public Behavior {
public:
  ZoglinStartAttackingBehavior()
      : Behavior({{MemoryModuleType::AttackTarget, MemoryStatus::ValueAbsent}},
                 0, 0) {}

protected:
  bool checkExtraStartConditions(World &world, LivingEntity &body) override {
    auto *zoglin = dynamic_cast<Zoglin *>(&body);
    if (!zoglin || !brain_ || !brain_->isActive(Activity::Idle))
      return false;
    const auto vis = brain_->nearestVisibleLivingEntities();
    if (!vis)
      return false;
    auto found = vis->findClosest(world, body, [zoglin](const Entity &e) {
      if (!e.isLiving())
        return false;
      return isZoglinAttackable(*zoglin, static_cast<const LivingEntity &>(e));
    });
    if (!found)
      return false;
    pending_ = std::dynamic_pointer_cast<LivingEntity>(found);
    return !pending_.expired();
  }

  void start(World &, LivingEntity &, std::int64_t) override {
    if (auto sp = pending_.lock(); sp && brain_) {
      brain_->setMemoryWithExpiry(MemoryModuleType::AttackTarget,
                                  std::weak_ptr<Entity>(sp),
                                  Zoglin::kAttackDuration);
    }
    pending_.reset();
  }

private:
  std::weak_ptr<LivingEntity> pending_;
};

class ZoglinRandomStrollBehavior final : public Behavior {
public:
  ZoglinRandomStrollBehavior()
      : Behavior({{MemoryModuleType::WalkTarget, MemoryStatus::ValueAbsent}},
                 0, 0) {}

protected:
  bool checkExtraStartConditions(World &world, LivingEntity &) override {
    return brain_ && brain_->isActive(Activity::Idle) &&
           world.random.nextInt(120) == 0;
  }
  void start(World &world, LivingEntity &body, std::int64_t) override {
    auto *mob = dynamic_cast<PathfinderMob *>(&body);
    if (!mob || !brain_)
      return;
    if (auto pos = LandRandomPos::getPos(world, *mob, 10, 7))
      brain_->setMemory(MemoryModuleType::WalkTarget, *pos);
  }
};

class ZoglinSetWalkToTargetBehavior final : public Behavior {
public:
  ZoglinSetWalkToTargetBehavior()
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
    auto target =
        getZoglinMemoryLiving(*brain_, MemoryModuleType::AttackTarget);
    if (!target)
      return;
    if (mob->isWithinMeleeAttackRange(*target)) {
      brain_->eraseMemory(MemoryModuleType::WalkTarget);
    } else {
      brain_->setMemory(MemoryModuleType::WalkTarget, target->position);
    }
  }
};

class ZoglinMeleeAttackBehavior final : public Behavior {
public:
  ZoglinMeleeAttackBehavior()
      : Behavior({{MemoryModuleType::AttackTarget, MemoryStatus::ValuePresent},
                  {MemoryModuleType::AttackCoolingDown,
                   MemoryStatus::ValueAbsent}},
                 0, 0) {}

protected:
  bool checkExtraStartConditions(World &, LivingEntity &body) override {
    auto *mob = dynamic_cast<Mob *>(&body);
    if (!mob || !brain_ || !brain_->isActive(Activity::Fight))
      return false;
    auto target =
        getZoglinMemoryLiving(*brain_, MemoryModuleType::AttackTarget);
    return target && mob->isWithinMeleeAttackRange(*target);
  }
  void start(World &world, LivingEntity &body, std::int64_t) override {
    auto *mob = dynamic_cast<Mob *>(&body);
    if (!mob || !brain_)
      return;
    auto target =
        getZoglinMemoryLiving(*brain_, MemoryModuleType::AttackTarget);
    if (!target)
      return;
    brain_->setMemory(MemoryModuleType::LookTarget,
                      std::weak_ptr<Entity>(target));
    mob->lookControl().setLookAt(*target, 30.0f, 30.0f);
    mob->doHurtTarget(world, *target);
    const int cooldown = mob->isBaby() ? Zoglin::kBabyAttackInterval
                                       : Zoglin::kAttackInterval;
    brain_->setMemoryWithExpiry(MemoryModuleType::AttackCoolingDown, true,
                                cooldown);
  }
};

class ZoglinStopAttackingBehavior final : public Behavior {
public:
  ZoglinStopAttackingBehavior()
      : Behavior({{MemoryModuleType::AttackTarget, MemoryStatus::ValuePresent}},
                 0, 0) {}

protected:
  bool checkExtraStartConditions(World &, LivingEntity &body) override {
    auto *zoglin = dynamic_cast<Zoglin *>(&body);
    if (!zoglin || !brain_ || !brain_->isActive(Activity::Fight))
      return false;
    auto target =
        getZoglinMemoryLiving(*brain_, MemoryModuleType::AttackTarget);
    return !target || !isZoglinAttackable(*zoglin, *target);
  }
  void start(World &, LivingEntity &body, std::int64_t) override {
    if (brain_)
      brain_->eraseMemory(MemoryModuleType::AttackTarget);
    if (auto *mob = dynamic_cast<Mob *>(&body))
      mob->setTarget(nullptr);
  }
};

} // namespace

Zoglin::Zoglin(std::string_view typeId) : Monster(typeId) {
  entityData_.define(kDataBabyId, EntityDataSerializer::Boolean, false);
  attributes_.ensure(AttributeId::KnockbackResistance).setBaseValue(0.6);
  attributes_.ensure(AttributeId::AttackKnockback).setBaseValue(1.0);
  initBrain();
}

void Zoglin::initBrain() {
  brain_.registerMemory(MemoryModuleType::NearestLivingEntities);
  brain_.registerMemory(MemoryModuleType::NearestVisibleLivingEntities);
  brain_.registerMemory(MemoryModuleType::AttackTarget);
  brain_.registerMemory(MemoryModuleType::AttackCoolingDown);
  brain_.registerMemory(MemoryModuleType::WalkTarget);
  brain_.registerMemory(MemoryModuleType::LookTarget);

  brain_.addSensor(std::make_unique<ZoglinLivingSensor>(20));

  std::vector<std::pair<int, std::unique_ptr<Behavior>>> core;
  core.emplace_back(0, std::make_unique<ZoglinLookAtTargetSink>());
  core.emplace_back(0, std::make_unique<ZoglinMoveToTargetSink>());
  brain_.addActivity(Activity::Core, std::move(core));

  std::vector<std::pair<int, std::unique_ptr<Behavior>>> idle;
  idle.emplace_back(0, std::make_unique<ZoglinStartAttackingBehavior>());
  idle.emplace_back(2, std::make_unique<ZoglinRandomStrollBehavior>());
  brain_.addActivity(Activity::Idle, std::move(idle));

  std::vector<std::pair<int, std::unique_ptr<Behavior>>> fight;
  fight.emplace_back(0, std::make_unique<ZoglinSetWalkToTargetBehavior>());
  fight.emplace_back(1, std::make_unique<ZoglinMeleeAttackBehavior>());
  fight.emplace_back(2, std::make_unique<ZoglinStopAttackingBehavior>());
  brain_.addActivity(
      Activity::Fight, std::move(fight),
      {{MemoryModuleType::AttackTarget, MemoryStatus::ValuePresent}});

  brain_.setCoreActivities({Activity::Core});
  brain_.setDefaultActivity(Activity::Idle);
  brain_.useDefaultActivity();
}

void Zoglin::setBaby(bool baby) {
  const bool wasBaby = isBaby();
  age = baby ? kBabyStartAge : 0;
  entityData_.set(kDataBabyId, baby);
  attributes_.ensure(AttributeId::AttackDamage)
      .setBaseValue(baby ? 0.5 : 6.0);
  if (wasBaby != baby)
    refreshDimensions();
}

void Zoglin::aiStep(World &world) {
  if (attackAnimationRemainingTicks_ > 0)
    --attackAnimationRemainingTicks_;
  Monster::aiStep(world);
}

void Zoglin::customServerAiStep(World &world) {
  brain_.tick(world, *this);
  const std::optional<Activity> oldAct = brain_.getActiveNonCoreActivity();
  static constexpr std::array<Activity, 2> kActivities{Activity::Fight,
                                                       Activity::Idle};
  brain_.setActiveActivityToFirstValid(kActivities);
  const std::optional<Activity> newAct = brain_.getActiveNonCoreActivity();
  if (newAct == Activity::Fight && oldAct != Activity::Fight) {
    world.playEntitySound("minecraft:entity.zoglin.angry", SoundSource::Hostile,
                          *this, 1.0f, 1.0f);
  }
  setAggressive(brain_.hasMemoryValue(MemoryModuleType::AttackTarget));
  if (auto target =
          getZoglinMemoryLiving(brain_, MemoryModuleType::AttackTarget)) {
    setTarget(target);
  } else {
    setTarget(nullptr);
  }
}

bool Zoglin::doHurtTarget(World &world, Entity &target) {
  auto *living = dynamic_cast<LivingEntity *>(&target);
  if (!living)
    return false;
  attackAnimationRemainingTicks_ = 10;
  world.broadcastEntityEvent(*this, EntityEvent::StartAttacking);
  world.playEntitySound("minecraft:entity.zoglin.attack", SoundSource::Hostile,
                        *this, 1.0f, 1.0f);
  return hurtAndThrowHoglinTarget(world, *this, *living);
}

void Zoglin::blockedByItem(World &world, LivingEntity &defender) {
  if (!isBaby())
    throwHoglinTarget(world, *this, defender);
}

bool Zoglin::hurtServer(World &world, const DamageSource &source,
                        float damage) {
  const bool wasHurt = Monster::hurtServer(world, source, damage);
  if (wasHurt && source.causingEntity && source.causingEntity->isLiving()) {
    auto *attacker = static_cast<LivingEntity *>(source.causingEntity);
    const auto current =
        getZoglinMemoryLiving(brain_, MemoryModuleType::AttackTarget);
    if (isZoglinAttackable(*this, *attacker) &&
        (!current || distanceToSqr(*attacker) <= distanceToSqr(*current) + 16.0)) {
      if (auto sp = std::dynamic_pointer_cast<LivingEntity>(
              attacker->weak_from_this().lock())) {
        brain_.setMemoryWithExpiry(MemoryModuleType::AttackTarget,
                                    std::weak_ptr<Entity>(sp),
                                    kAttackDuration);
        brain_.eraseMemory(MemoryModuleType::CantReachWalkTargetSince);
      }
    }
  }
  return wasHurt;
}

SpawnGroupData Zoglin::finalizeSpawn(World &world, SpawnGroupData groupData,
                                     EntitySpawnReason reason) {
  return Monster::finalizeSpawn(world, groupData, reason);
}

SpawnGroupData Zoglin::finalizeSpawn(Random &random, float specialMultiplier,
                                     SpawnGroupData groupData,
                                     EntitySpawnReason reason) {
  if (random.nextFloat() < 0.2f)
    setBaby(true);
  return Monster::finalizeSpawn(random, specialMultiplier, groupData, reason);
}

void Zoglin::syncDataFields() {
  Monster::syncDataFields();
  entityData_.set(kDataBabyId, isBaby());
}

void Zoglin::addAdditionalSaveData(nbt::Tag &compound) const {
  Monster::addAdditionalSaveData(compound);
  if (isBaby())
    entity_nbt::addTag(compound, "IsBaby", entity_nbt::intTag(1, 1));
}

void Zoglin::readAdditionalSaveData(const nbt::Tag &compound) {
  Monster::readAdditionalSaveData(compound);
  if (const auto baby = entity_nbt::integerField(compound, "IsBaby")) {
    setBaby(*baby != 0);
  }
}

bool Zoglin::isAllowedAdditionalSaveField(std::string_view name) const {
  return name == "IsBaby" || Monster::isAllowedAdditionalSaveField(name);
}

} // namespace tuff
