#include "tuff/world/entity/mob/monster.hpp"
#include "tuff/world/entity/mob/golems.hpp"
#include "tuff/world/entity/mob/slime.hpp"
#include "tuff/world/entity/ai/goal/target_goals.hpp"
#include "world/entity/entity_nbt_helpers.hpp"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <memory>

namespace tuff {

namespace {

class SlimeFloatGoal final : public Goal {
public:
  explicit SlimeFloatGoal(Slime &slime) : slime_(slime) {
    setFlags(Goal::Flag::Jump | Goal::Flag::Move);
    slime.navigation().setCanFloat(true);
  }

  bool canUse(World &world) override {
    (void)world;
    return (slime_.isInWater() || slime_.isInLava()) &&
           dynamic_cast<SlimeMoveControl *>(&slime_.moveControl()) != nullptr;
  }

  bool requiresUpdateEveryTick() const override { return true; }

  void tick(World &world) override {
    if (world.random.nextFloat() < 0.8f) {
      slime_.jumpControl().jump();
    }
    if (auto *ctrl = dynamic_cast<SlimeMoveControl *>(&slime_.moveControl())) {
      ctrl->setWantedMovement(1.2);
    }
  }

private:
  Slime &slime_;
};

class SlimeAttackGoal final : public Goal {
public:
  explicit SlimeAttackGoal(Slime &slime) : slime_(slime) {
    setFlags(Goal::Flag::Look);
  }

  bool canUse(World &world) override {
    const auto target = slime_.getTarget();
    if (!target)
      return false;
    return slime_.canAttack(world, *target) &&
           dynamic_cast<SlimeMoveControl *>(&slime_.moveControl()) != nullptr;
  }

  void start(World &world) override {
    (void)world;
    growTiredTimer_ = reducedTickDelay(300);
  }

  bool canContinueToUse(World &world) override {
    const auto target = slime_.getTarget();
    if (!target)
      return false;
    return slime_.canAttack(world, *target) && --growTiredTimer_ > 0;
  }

  bool requiresUpdateEveryTick() const override { return true; }

  void tick(World &world) override {
    (void)world;
    if (const auto target = slime_.getTarget()) {
      slime_.lookAt(*target, 10.0f, 10.0f);
    }
    if (auto *ctrl = dynamic_cast<SlimeMoveControl *>(&slime_.moveControl())) {
      ctrl->setDirection(slime_.yaw, slime_.isDealsDamage());
    }
  }

private:
  Slime &slime_;
  int growTiredTimer_ = 0;
};

class SlimeRandomDirectionGoal final : public Goal {
public:
  explicit SlimeRandomDirectionGoal(Slime &slime) : slime_(slime) {
    setFlags(Goal::Flag::Look);
  }

  bool canUse(World &world) override {
    (void)world;
    return slime_.getTarget() == nullptr &&
           (slime_.onGround || slime_.isInWater() || slime_.isInLava() ||
            slime_.hasEffect(MobEffectId::Levitation)) &&
           dynamic_cast<SlimeMoveControl *>(&slime_.moveControl()) != nullptr;
  }

  void tick(World &world) override {
    if (--nextRandomizeTime_ <= 0) {
      nextRandomizeTime_ = adjustedTickDelay(40 + world.random.nextInt(60));
      chosenDegrees_ = static_cast<float>(world.random.nextInt(360));
    }
    if (auto *ctrl = dynamic_cast<SlimeMoveControl *>(&slime_.moveControl())) {
      ctrl->setDirection(chosenDegrees_, false);
    }
  }

private:
  Slime &slime_;
  float chosenDegrees_ = 0.0f;
  int nextRandomizeTime_ = 0;
};

class SlimeKeepOnJumpingGoal final : public Goal {
public:
  explicit SlimeKeepOnJumpingGoal(Slime &slime) : slime_(slime) {
    setFlags(Goal::Flag::Jump | Goal::Flag::Move);
  }

  bool canUse(World &world) override {
    (void)world;
    return !slime_.isPassenger();
  }

  void tick(World &world) override {
    (void)world;
    if (auto *ctrl = dynamic_cast<SlimeMoveControl *>(&slime_.moveControl())) {
      ctrl->setWantedMovement(1.0);
    }
  }

private:
  Slime &slime_;
};

} // namespace

// ===========================================================================
// SlimeMoveControl
// ===========================================================================

SlimeMoveControl::SlimeMoveControl(Slime &slime)
    : MoveControl(slime), yRot_(slime.yaw), slime_(slime) {}

void SlimeMoveControl::setDirection(float yRot, bool isAggressive) noexcept {
  yRot_ = yRot;
  isAggressive_ = isAggressive;
}

void SlimeMoveControl::setWantedMovement(double speedModifier) noexcept {
  speedModifier_ = speedModifier;
  operation_ = Operation::MoveTo;
}

void SlimeMoveControl::tick(World &world) {
  mob_.yaw = rotlerp(mob_.yaw, yRot_, 90.0f);
  mob_.yHeadRot = mob_.yaw;
  mob_.yBodyRot = mob_.yaw;
  if (operation_ != Operation::MoveTo) {
    mob_.zza = 0.0f;
    return;
  }

  operation_ = Operation::Wait;
  const float speed = static_cast<float>(
      speedModifier_ * mob_.attributeValue(AttributeId::MovementSpeed));
  if (mob_.onGround) {
    mob_.setSpeed(speed);
    if (jumpDelay_-- <= 0) {
      jumpDelay_ = slime_.getJumpDelay(world);
      if (isAggressive_) {
        jumpDelay_ /= 3;
      }
      slime_.jumpControl().jump();
    } else {
      slime_.xxa = 0.0f;
      slime_.zza = 0.0f;
      mob_.setSpeed(0.0f);
    }
  } else {
    mob_.setSpeed(speed);
  }
}

// ===========================================================================
// Slime & MagmaCube
// ===========================================================================

Slime::Slime(std::string_view typeId) : Mob(typeId) {
  entityData_.define(kDataSizeId, EntityDataSerializer::Int, 1);
}

std::unique_ptr<MoveControl> Slime::createMoveControl() {
  return std::make_unique<SlimeMoveControl>(*this);
}

void Slime::registerGoals() {
  goalSelector().addGoal(1, std::make_unique<SlimeFloatGoal>(*this));
  goalSelector().addGoal(2, std::make_unique<SlimeAttackGoal>(*this));
  goalSelector().addGoal(3, std::make_unique<SlimeRandomDirectionGoal>(*this));
  goalSelector().addGoal(5, std::make_unique<SlimeKeepOnJumpingGoal>(*this));
  targetSelector().addGoal(
      1, std::make_unique<NearestAttackableTargetGoal>(
             *this, NearestAttackableTargetGoal::TargetClass::Player, 10, true,
             false, [this](const LivingEntity &target, World &) {
               return std::abs(target.position.y - position.y) <= 4.0;
             }));
  targetSelector().addGoal(
      3, std::make_unique<NearestAttackableTargetGoal>(
             *this, NearestAttackableTargetGoal::TargetClass::Living, 10, true,
             false, [](const LivingEntity &target, World &) {
               return target.typeName() == "minecraft:iron_golem";
             }));
}

int Slime::getJumpDelay(World &world) const {
  return world.random.nextInt(20) + 10;
}

void Slime::tick(World &world) {
  // LivingEntity::tickDeath clears active effects before discarding the mob
  // on its 20th death tick. Split while those effects can still be copied.
  if (!didSplit_ && !isRemoved() && size > 1 && isDeadOrDying() &&
      deathTime >= 19 && !activeEffects().empty()) {
    didSplit_ = true;
    splitOnDeath(world);
  }
  Mob::tick(world);
}

void Slime::push(Entity &other) {
  Mob::push(other);
  if (auto *golem = dynamic_cast<IronGolem *>(&other);
      golem && isDealsDamage()) {
    if (World *world = lastWorldPtr())
      dealDamage(*world, *golem);
  }
}

void Slime::pushEntities(World &world) {
  Mob::pushEntities(world);
  if (!isDealsDamage() || !isPushable() || noPhysics)
    return;
  // The ordinary living-entity push path batches impulses without calling
  // Entity::push(Entity &) on the slime.
  for (Entity *other : world.entitiesIn(boundingBox())) {
    if (auto *golem = dynamic_cast<IronGolem *>(other);
        golem && golem->isPushable() && !golem->noPhysics &&
        world.isEntityPushableBy(*golem, *this)) {
      dealDamage(world, *golem);
    }
  }
}

void Slime::playerTouch(World &world, ServerPlayer &player) {
  if (isDealsDamage()) {
    dealDamage(world, player);
  }
}

void Slime::dealDamage(World &world, LivingEntity &target) {
  if (isAlive() && isWithinMeleeAttackRange(target) &&
      hasLineOfSight(world, target)) {
    target.hurtServer(
        world, DamageSource::fromKind(DamageKind::MobAttack, this, this),
        getAttackDamage());
  }
}

void Slime::onRemovedFromWorld(World &world) {
  if (!didSplit_ && size > 1 && isDeadOrDying()) {
    didSplit_ = true;
    splitOnDeath(world);
  }
  Mob::onRemovedFromWorld(world);
}

void Slime::splitOnDeath(World &world) {
  const float width = dimensions().width;
  const float xzOffset = width / 2.0f;
  const int halfSize = size / 2;
  const int count = 2 + world.random.nextInt(3);
  if (auto rider = getFirstPassenger())
    rider->stopRiding();
  if (getLeashHolder())
    dropLeash(world);
  for (int i = 0; i < count; ++i) {
    const float xd = (static_cast<float>(i % 2) - 0.5f) * xzOffset;
    const float zd = (static_cast<float>(i / 2) - 0.5f) * xzOffset;
    if (auto child = createMob(world, typeName())) {
      mob_conversion::copyCommonState(*this, *child, false);
      child->setSize(halfSize, true);
      snapToMob(*child, position.x + xd, position.y + 0.5, position.z + zd,
                world.random.nextFloat() * 360.0f);
      world.addEntity(child);
      mob_conversion::copyTeam(world, *this, *child);
    }
  }
  mob_conversion::removeTeamMembership(world, *this);
}

void Slime::setSize(int newSize, bool updateHealth) {
  const int actual = std::clamp(newSize, 1, 127);
  size = actual;
  entityData_.set(kDataSizeId, actual);
  refreshDimensions();
  attributes_.setBaseValue(AttributeId::MaxHealth,
                           static_cast<double>(actual) * actual);
  attributes_.setBaseValue(AttributeId::MovementSpeed,
                           0.2 + 0.1 * static_cast<double>(actual));
  attributes_.setBaseValue(AttributeId::AttackDamage,
                           static_cast<double>(actual));
  xpReward_ = actual;
  if (updateHealth)
    setHealth(maxHealth());
}

EntityDimensions Slime::getDimensions(Pose pose) const {
  (void)pose;
  return type()
      .dimensions()
      .scale(static_cast<float>(size))
      .scale(static_cast<float>(attributes_.getValue(AttributeId::Scale)));
}

void Slime::syncDataFields() {
  Mob::syncDataFields();
  entityData_.set(kDataSizeId, size);
}

SpawnGroupData Slime::finalizeSpawn(Random &random, float specialMultiplier,
                                    SpawnGroupData groupData,
                                    EntitySpawnReason reason) {
  int sizeScale = random.nextInt(3);
  if (sizeScale < 2 && random.nextFloat() < 0.5f * specialMultiplier)
    ++sizeScale;
  setSize(1 << sizeScale, true);
  return Mob::finalizeSpawn(random, specialMultiplier, groupData, reason);
}

void Slime::addAdditionalSaveData(nbt::Tag &compound) const {
  Mob::addAdditionalSaveData(compound);
  entity_nbt::addTag(compound, "Size", entity_nbt::intTag(3, size - 1));
}

void Slime::readAdditionalSaveData(const nbt::Tag &compound) {
  if (const auto rawSize = entity_nbt::integerField(compound, "Size"))
    setSize(static_cast<std::int32_t>(static_cast<std::uint32_t>(*rawSize) + 1u),
            false);
  Mob::readAdditionalSaveData(compound);
}

MagmaCube::MagmaCube(std::string_view typeId) : Slime(typeId) {}

void MagmaCube::setSize(int newSize, bool updateHealth) {
  Slime::setSize(newSize, updateHealth);
  attributes_.setBaseValue(AttributeId::Armor,
                           static_cast<double>(size) * 3.0);
}

} // namespace tuff
