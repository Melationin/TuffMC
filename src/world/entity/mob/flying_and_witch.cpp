#include "tuff/world/level/gameevent/game_event.hpp"
#include "tuff/world/entity/mob/flying_and_witch.hpp"
#include "tuff/world/entity/mob/flying_and_witch.hpp"
#include "tuff/world/entity/ai/goal/common_goals.hpp"
#include "tuff/world/entity/ai/goal/target_goals.hpp"
#include "tuff/world/entity/player.hpp"
#include "tuff/world/entity/projectile/thrown_potion.hpp"
#include "tuff/world/item/item.hpp"
#include "tuff/world/item/potion.hpp"
#include "tuff/world/level/level_effects.hpp"
#include "world/entity/entity_nbt_helpers.hpp"

#include <algorithm>
#include <cmath>
#include <limits>
#include <memory>
#include <numbers>
#include <vector>

namespace tuff {
namespace {

constexpr float kDegToRadF = static_cast<float>(std::numbers::pi) / 180.0f;

float approachFloat(float current, float target, float delta) noexcept {
  delta = std::abs(delta);
  return current < target ? std::clamp(current + delta, current, target)
                          : std::clamp(current - delta, target, current);
}

float approachDegrees(float current, float target, float delta) noexcept {
  const float diff = ai_control::degreesDifference(current, target);
  return approachFloat(current, current + diff, delta);
}

float degreesDifferenceAbs(float a, float b) noexcept {
  return std::abs(ai_control::degreesDifference(a, b));
}

double signumDouble(double v) noexcept {
  return (v > 0.0) ? 1.0 : ((v < 0.0) ? -1.0 : 0.0);
}

// ===========================================================================
// Phantom AI Controls & Goals
// ===========================================================================

class PhantomBodyRotationControl final : public BodyRotationControl {
public:
  explicit PhantomBodyRotationControl(Phantom &phantom)
      : BodyRotationControl(phantom), phantom_(phantom) {}

  void clientTick() override {
    phantom_.yHeadRot = phantom_.yBodyRot;
    phantom_.yBodyRot = phantom_.yaw;
  }

private:
  Phantom &phantom_;
};

class PhantomLookControl final : public LookControl {
public:
  explicit PhantomLookControl(Phantom &phantom) : LookControl(phantom) {}
  void tick(World &world) override { (void)world; }
};

class PhantomMoveControl final : public MoveControl {
public:
  explicit PhantomMoveControl(Phantom &phantom)
      : MoveControl(phantom), phantom_(phantom) {}

  void tick(World &world) override {
    (void)world;
    if (phantom_.horizontalCollision) {
      phantom_.yaw += 180.0f;
      speed_ = 0.1f;
    }

    const Vec3 &target = phantom_.moveTargetPoint();
    double tdx = target.x - phantom_.position.x;
    const double tdy = target.y - phantom_.position.y;
    double tdz = target.z - phantom_.position.z;
    double sd = std::sqrt(tdx * tdx + tdz * tdz);
    if (std::abs(sd) > 1.0e-5) {
      const double yRelativeScale = 1.0 - std::abs(tdy * 0.7) / sd;
      tdx *= yRelativeScale;
      tdz *= yRelativeScale;
      sd = std::sqrt(tdx * tdx + tdz * tdz);
      const double sd2 = std::sqrt(tdx * tdx + tdz * tdz + tdy * tdy);
      if (sd2 <= 1.0e-7) {
        return;
      }

      const float prev = phantom_.yaw;
      const float angle = static_cast<float>(std::atan2(tdz, tdx));
      const float a = ai_control::wrapDegrees(phantom_.yaw + 90.0f);
      const float b = ai_control::wrapDegrees(angle / kDegToRadF);
      phantom_.yaw = approachDegrees(a, b, 4.0f) - 90.0f;
      phantom_.yBodyRot = phantom_.yaw;

      if (degreesDifferenceAbs(prev, phantom_.yaw) < 3.0f) {
        speed_ = approachFloat(speed_, 1.8f, 0.005f * (1.8f / speed_));
      } else {
        speed_ = approachFloat(speed_, 0.2f, 0.025f);
      }

      const float xRotD =
          static_cast<float>(-(std::atan2(-tdy, sd) / kDegToRadF));
      phantom_.pitch = xRotD;
      const float moveAngle = phantom_.yaw + 90.0f;
      const double txd = static_cast<double>(speed_) *
                         std::cos(moveAngle * kDegToRadF) *
                         std::abs(tdx / sd2);
      const double tzd = static_cast<double>(speed_) *
                         std::sin(moveAngle * kDegToRadF) *
                         std::abs(tdz / sd2);
      const double tyd = static_cast<double>(speed_) *
                         std::sin(xRotD * kDegToRadF) * std::abs(tdy / sd2);
      const Vec3 movement = phantom_.deltaMovement;
      phantom_.setDeltaMovement(movement +
                                (Vec3{txd, tyd, tzd} - movement) * 0.2);
    }
  }

private:
  Phantom &phantom_;
  float speed_ = 0.1f;
};

class PhantomMoveTargetGoal : public Goal {
public:
  explicit PhantomMoveTargetGoal(Phantom &phantom) : phantom_(phantom) {
    setFlags(Goal::Flag::Move);
  }

protected:
  bool touchingTarget() const {
    const Vec3 &target = phantom_.moveTargetPoint();
    return phantom_.distanceToSqr(target) < 4.0;
  }

  Phantom &phantom_;
};

class PhantomAttackPlayerTargetGoal final : public Goal {
public:
  explicit PhantomAttackPlayerTargetGoal(Phantom &phantom)
      : phantom_(phantom),
        attackTargeting_(TargetingConditions::forCombat().setRange(64.0)),
        nextScanTick_(reducedTickDelay(20)) {}

  bool canUse(World &world) override {
    if (nextScanTick_ > 0) {
      --nextScanTick_;
      return false;
    }
    nextScanTick_ = reducedTickDelay(60);
    const Aabb searchBox = phantom_.boundingBox().inflate(16.0, 64.0, 16.0);
    std::vector<ServerPlayer *> players;
    world.forEachNonSpectatorPlayer([&](Entity &e) {
      auto *sp = dynamic_cast<ServerPlayer *>(&e);
      if (!sp || sp->isRemoved() || sp->spectator || sp->creative) {
        return;
      }
      if (!searchBox.intersects(sp->boundingBox())) {
        return;
      }
      if (attackTargeting_.test(world, &phantom_, *sp)) {
        players.push_back(sp);
      }
    });
    if (players.empty()) {
      return false;
    }
    std::sort(players.begin(), players.end(),
              [](const ServerPlayer *a, const ServerPlayer *b) {
                return a->position.y > b->position.y;
              });
    const TargetingConditions combatDefault = TargetingConditions::forCombat();
    for (ServerPlayer *player : players) {
      if (combatDefault.test(world, &phantom_, *player)) {
        if (auto shared = std::dynamic_pointer_cast<LivingEntity>(
                player->weak_from_this().lock())) {
          phantom_.setTarget(std::move(shared));
          return true;
        }
      }
    }
    return false;
  }

  bool canContinueToUse(World &world) override {
    const auto target = phantom_.getTarget();
    if (!target) {
      return false;
    }
    return TargetingConditions::forCombat().test(world, &phantom_, *target);
  }

private:
  Phantom &phantom_;
  TargetingConditions attackTargeting_;
  int nextScanTick_ = 0;
};

class PhantomAttackStrategyGoal final : public Goal {
public:
  explicit PhantomAttackStrategyGoal(Phantom &phantom) : phantom_(phantom) {}

  bool canUse(World &world) override {
    const auto target = phantom_.getTarget();
    if (!target) {
      return false;
    }
    return TargetingConditions::forCombat().test(world, &phantom_, *target);
  }

  void start(World &world) override {
    nextSweepTick_ = adjustedTickDelay(10);
    phantom_.setAttackPhase(Phantom::AttackPhase::Circle);
    setAnchorAboveTarget(world);
  }

  void stop(World &world) override {
    if (const auto anchor = phantom_.anchorPoint()) {
      const int motionY =
          world.height(HeightmapType::MotionBlocking, anchor->x, anchor->z);
      phantom_.setAnchorPoint(
          Pos{anchor->x, motionY + 10 + world.random.nextInt(20), anchor->z});
    }
  }

  void tick(World &world) override {
    if (phantom_.attackPhase() == Phantom::AttackPhase::Circle) {
      if (--nextSweepTick_ <= 0) {
        phantom_.setAttackPhase(Phantom::AttackPhase::Swoop);
        setAnchorAboveTarget(world);
        nextSweepTick_ =
            adjustedTickDelay((8 + world.random.nextInt(4)) * 20);
      }
    }
  }

private:
  void setAnchorAboveTarget(World &world) {
    const auto target = phantom_.getTarget();
    if (!target) {
      return;
    }
    Pos pos = target->blockPosition();
    pos.y += 20 + world.random.nextInt(20);
    if (pos.y < world.seaLevel) {
      pos.y = world.seaLevel + 1;
    }
    phantom_.setAnchorPoint(pos);
  }

  Phantom &phantom_;
  int nextSweepTick_ = 0;
};

class PhantomSweepAttackGoal final : public PhantomMoveTargetGoal {
public:
  explicit PhantomSweepAttackGoal(Phantom &phantom)
      : PhantomMoveTargetGoal(phantom) {}

  bool canUse(World &world) override {
    (void)world;
    return phantom_.getTarget() != nullptr &&
           phantom_.attackPhase() == Phantom::AttackPhase::Swoop;
  }

  bool canContinueToUse(World &world) override {
    const auto target = phantom_.getTarget();
    if (!target || !target->isAlive()) {
      return false;
    }
    if (const auto *player = dynamic_cast<const ServerPlayer *>(target.get())) {
      if (player->spectator || player->creative) {
        return false;
      }
    }
    if (!canUse(world)) {
      return false;
    }
    if (phantom_.tickCount > catSearchTick_) {
      catSearchTick_ = phantom_.tickCount + 20;
      const Aabb catSearch = phantom_.boundingBox().inflate(16.0);
      bool foundCat = false;
      for (const Entity *e : world.entitiesIn(catSearch)) {
        if (e && !e->isRemoved() && e->isAlive() &&
            e->typeName() == "minecraft:cat") {
          foundCat = true;
          if (!e->isSilent()) {
            world.playEntitySound("minecraft:entity.cat.hiss",
                                  SoundSource::Neutral, *e);
          }
        }
      }
      isScaredOfCat_ = foundCat;
    }
    return !isScaredOfCat_;
  }

  void stop(World &world) override {
    (void)world;
    phantom_.setTarget(nullptr);
    phantom_.setAttackPhase(Phantom::AttackPhase::Circle);
  }

  void tick(World &world) override {
    const auto target = phantom_.getTarget();
    if (!target) {
      return;
    }
    phantom_.setMoveTargetPoint(Vec3{
        target->position.x,
        target->position.y + static_cast<double>(target->dimensions().height) * 0.5,
        target->position.z});
    if (phantom_.boundingBox().inflate(0.2).intersects(target->boundingBox())) {
      phantom_.doHurtTarget(world, *target);
      phantom_.setAttackPhase(Phantom::AttackPhase::Circle);
      if (!phantom_.isSilent()) {
        world.levelEvent(LevelEvents::SOUND_PHANTOM_BITE,
                         phantom_.blockPosition(), 0);
      }
    } else if (phantom_.horizontalCollision || phantom_.hurtTime > 0) {
      phantom_.setAttackPhase(Phantom::AttackPhase::Circle);
    }
  }

private:
  bool isScaredOfCat_ = false;
  int catSearchTick_ = 0;
};

class PhantomCircleAroundAnchorGoal final : public PhantomMoveTargetGoal {
public:
  explicit PhantomCircleAroundAnchorGoal(Phantom &phantom)
      : PhantomMoveTargetGoal(phantom) {}

  bool canUse(World &world) override {
    (void)world;
    return phantom_.getTarget() == nullptr ||
           phantom_.attackPhase() == Phantom::AttackPhase::Circle;
  }

  void start(World &world) override {
    distance_ = 5.0f + world.random.nextFloat() * 10.0f;
    height_ = -4.0f + world.random.nextFloat() * 9.0f;
    clockwise_ = (world.random.nextInt(2) == 0) ? 1.0f : -1.0f;
    selectNext();
  }

  void tick(World &world) override {
    if (const int d = adjustedTickDelay(350);
        d <= 0 || world.random.nextInt(d) == 0) {
      height_ = -4.0f + world.random.nextFloat() * 9.0f;
    }
    if (const int d = adjustedTickDelay(250);
        d <= 0 || world.random.nextInt(d) == 0) {
      distance_ += 1.0f;
      if (distance_ > 15.0f) {
        distance_ = 5.0f;
        clockwise_ = -clockwise_;
      }
    }
    if (const int d = adjustedTickDelay(450);
        d <= 0 || world.random.nextInt(d) == 0) {
      angle_ = world.random.nextFloat() * 2.0f *
               static_cast<float>(std::numbers::pi);
      selectNext();
    }
    if (touchingTarget()) {
      selectNext();
    }
    const Pos bp = phantom_.blockPosition();
    if (phantom_.moveTargetPoint().y < phantom_.position.y &&
        !world.getBlock(Pos{bp.x, bp.y - 1, bp.z}).isAir()) {
      height_ = std::max(1.0f, height_);
      selectNext();
    }
    if (phantom_.moveTargetPoint().y > phantom_.position.y &&
        !world.getBlock(Pos{bp.x, bp.y + 1, bp.z}).isAir()) {
      height_ = std::min(-1.0f, height_);
      selectNext();
    }
  }

private:
  void selectNext() {
    if (!phantom_.anchorPoint().has_value()) {
      phantom_.setAnchorPoint(phantom_.blockPosition());
    }
    angle_ += clockwise_ * 15.0f * kDegToRadF;
    const Pos anchor = *phantom_.anchorPoint();
    phantom_.setMoveTargetPoint(Vec3{
        static_cast<double>(anchor.x) +
            static_cast<double>(distance_ * std::cos(angle_)),
        static_cast<double>(anchor.y) + static_cast<double>(-4.0f + height_),
        static_cast<double>(anchor.z) +
            static_cast<double>(distance_ * std::sin(angle_))});
  }

  float angle_ = 0.0f;
  float distance_ = 5.0f;
  float height_ = 0.0f;
  float clockwise_ = 1.0f;
};

} // namespace

// ===========================================================================
// Bat
// ===========================================================================

Bat::Bat(std::string_view typeId) : Mob(typeId) {
  entityData_.define(kDataIdFlags, EntityDataSerializer::Byte, std::int8_t{0});
  setResting(true);
}

void Bat::setResting(bool value) {
  const std::int8_t current = entityData_.get<std::int8_t>(kDataIdFlags);
  if (value) {
    entityData_.set(kDataIdFlags, static_cast<std::int8_t>(current | kFlagResting));
  } else {
    entityData_.set(kDataIdFlags,
                    static_cast<std::int8_t>(current & ~kFlagResting));
  }
}

void Bat::syncDataFields() {
  Mob::syncDataFields();
  entityData_.set(kDataIdFlags, entityData_.get<std::int8_t>(kDataIdFlags));
}

void Bat::tick(World &world) {
  Mob::tick(world);
  if (isResting()) {
    setDeltaMovement(0.0, 0.0, 0.0);
    setPos(position.x,
           std::floor(position.y) + 1.0 -
               static_cast<double>(dimensions().height),
           position.z);
  } else {
    setDeltaMovement(deltaMovement.x, deltaMovement.y * 0.6, deltaMovement.z);
  }
}

void Bat::customServerAiStep(World &world) {
  Mob::customServerAiStep(world);
  const Pos pos = blockPosition();
  const Pos above = pos.relative(Direction::Up);
  if (isResting()) {
    if (isRedstoneConductor(world.getBlock(above))) {
      if (world.random.nextInt(200) == 0) {
        yHeadRot = static_cast<float>(world.random.nextInt(360));
      }
      bool wakeUp = false;
      const TargetingConditions restingTargeting =
          TargetingConditions::forNonCombat().setRange(4.0);
      world.forEachNonSpectatorPlayerInRadius(position, 4.0, [&](Entity &e) {
        if (wakeUp) {
          return;
        }
        auto *sp = dynamic_cast<ServerPlayer *>(&e);
        if (!sp || sp->isRemoved() || sp->spectator || sp->creative) {
          return;
        }
        if (restingTargeting.test(world, this, *sp)) {
          wakeUp = true;
        }
      });
      if (wakeUp) {
        setResting(false);
      }
    } else {
      setResting(false);
    }
    return;
  }

  if (targetPosition_.has_value() &&
      (!world.getBlock(*targetPosition_).isAir() ||
       targetPosition_->y <= world.minY())) {
    targetPosition_.reset();
  }

  if (!targetPosition_.has_value() || world.random.nextInt(30) == 0 ||
      (Vec3{static_cast<double>(targetPosition_->x) + 0.5,
            static_cast<double>(targetPosition_->y) + 0.5,
            static_cast<double>(targetPosition_->z) + 0.5} -
       position)
              .lengthSqr() < 4.0) {
    targetPosition_ = Pos{
        static_cast<int>(std::floor(
            position.x +
            static_cast<double>(world.random.nextInt(7) -
                                world.random.nextInt(7)))),
        static_cast<int>(std::floor(
            position.y + static_cast<double>(world.random.nextInt(6)) - 2.0)),
        static_cast<int>(std::floor(
            position.z +
            static_cast<double>(world.random.nextInt(7) -
                                world.random.nextInt(7))))};
  }

  const double dx = static_cast<double>(targetPosition_->x) + 0.5 - position.x;
  const double dy = static_cast<double>(targetPosition_->y) + 0.1 - position.y;
  const double dz = static_cast<double>(targetPosition_->z) + 0.5 - position.z;
  const Vec3 movement = deltaMovement;
  const Vec3 newMovement{
      movement.x + (signumDouble(dx) * 0.5 - movement.x) * 0.1,
      movement.y + (signumDouble(dy) * 0.7 - movement.y) * 0.1,
      movement.z + (signumDouble(dz) * 0.5 - movement.z) * 0.1,
  };
  setDeltaMovement(newMovement);
  const float yRotD =
      static_cast<float>(std::atan2(newMovement.z, newMovement.x) /
                         kDegToRadF) -
      90.0f;
  const float rotDiff = ai_control::wrapDegrees(yRotD - yaw);
  zza = 0.5f;
  yaw += rotDiff;
  if (world.random.nextInt(100) == 0 &&
      isRedstoneConductor(world.getBlock(above))) {
    setResting(true);
  }
}

bool Bat::hurtServer(World &world, const DamageSource &source, float amount) {
  if (isDeadOrDying()) {
    return false;
  }
  if (isResting()) {
    setResting(false);
  }
  return Mob::hurtServer(world, source, amount);
}

bool Bat::isAllowedAdditionalSaveField(std::string_view name) const {
  return name == "BatFlags" || Mob::isAllowedAdditionalSaveField(name);
}

void Bat::addAdditionalSaveData(nbt::Tag &compound) const {
  Mob::addAdditionalSaveData(compound);
  entity_nbt::addTag(
      compound, "BatFlags",
      entity_nbt::intTag(1, entityData_.get<std::int8_t>(kDataIdFlags)));
}

void Bat::readAdditionalSaveData(const nbt::Tag &compound) {
  if (auto flags = entity_nbt::integerField(compound, "BatFlags")) {
    entityData_.set(kDataIdFlags, static_cast<std::int8_t>(*flags));
  }
  Mob::readAdditionalSaveData(compound);
}

// ===========================================================================
// Phantom
// ===========================================================================

Phantom::Phantom(std::string_view typeId) : Mob(typeId) {
  xpReward_ = 5;
  entityData_.define(kDataIdSize, EntityDataSerializer::Int, 0);
  updatePhantomSizeInfo();
}

void Phantom::setPhantomSize(int size) {
  const int clamped = std::clamp(size, 0, 64);
  entityData_.set(kDataIdSize, clamped);
  updatePhantomSizeInfo();
}

void Phantom::updatePhantomSizeInfo() {
  refreshDimensions();
  attributes_.setBaseValue(AttributeId::AttackDamage,
                           static_cast<double>(6 + getPhantomSize()));
  refreshDirtyAttributes();
}

void Phantom::onSyncedDataUpdated(std::uint8_t id) {
  Mob::onSyncedDataUpdated(id);
  if (id == kDataIdSize) {
    updatePhantomSizeInfo();
  }
}

void Phantom::syncDataFields() {
  Mob::syncDataFields();
  updatePhantomSizeInfo();
}

std::unique_ptr<MoveControl> Phantom::createMoveControl() {
  return std::make_unique<PhantomMoveControl>(*this);
}

std::unique_ptr<LookControl> Phantom::createLookControl() {
  return std::make_unique<PhantomLookControl>(*this);
}

std::unique_ptr<BodyRotationControl> Phantom::createBodyControl() {
  return std::make_unique<PhantomBodyRotationControl>(*this);
}

void Phantom::registerGoals() {
  goalSelector().addGoal(1,
                         std::make_unique<PhantomAttackStrategyGoal>(*this));
  goalSelector().addGoal(2, std::make_unique<PhantomSweepAttackGoal>(*this));
  goalSelector().addGoal(
      3, std::make_unique<PhantomCircleAroundAnchorGoal>(*this));
  targetSelector().addGoal(
      1, std::make_unique<PhantomAttackPlayerTargetGoal>(*this));
}

void Phantom::aiStep(World &world) {
  Mob::aiStep(world);
  if (isAlive()) {
    burnUndeadIfSunBurn(world);
  }
}

void Phantom::travel(World &world, Vec3 input) {
  if (isInWater()) {
    moveRelative(0.02f, input);
    move(world, MoverType::Self, deltaMovement);
    deltaMovement = deltaMovement * 0.8;
  } else if (isInLava()) {
    moveRelative(0.02f, input);
    move(world, MoverType::Self, deltaMovement);
    deltaMovement = deltaMovement * 0.5;
  } else {
    moveRelative(0.2f, input);
    move(world, MoverType::Self, deltaMovement);
    deltaMovement = deltaMovement * 0.91;
  }
}

EntityDimensions Phantom::getDimensions(Pose pose) const {
  const int phantomSize = getPhantomSize();
  return Mob::getDimensions(pose).scale(1.0f + 0.15f * static_cast<float>(phantomSize));
}

SpawnGroupData Phantom::finalizeSpawn(Random &random, float specialMultiplier,
                                      SpawnGroupData groupData,
                                      EntitySpawnReason reason) {
  const Pos bp = blockPosition();
  anchorPoint_ = Pos{bp.x, bp.y + 5, bp.z};
  setPhantomSize(0);
  return Mob::finalizeSpawn(random, specialMultiplier, groupData, reason);
}

SpawnGroupData Phantom::finalizeSpawn(World &world, SpawnGroupData groupData,
                                      EntitySpawnReason reason) {
  const Pos bp = blockPosition();
  anchorPoint_ = Pos{bp.x, bp.y + 5, bp.z};
  setPhantomSize(0);
  return Mob::finalizeSpawn(world, groupData, reason);
}

bool Phantom::isAllowedAdditionalSaveField(std::string_view name) const {
  return name == "anchor_pos" || name == "size" || name == "Size" ||
         name == "AX" || name == "AY" || name == "AZ" ||
         Mob::isAllowedAdditionalSaveField(name);
}

void Phantom::addAdditionalSaveData(nbt::Tag &compound) const {
  Mob::addAdditionalSaveData(compound);
  if (anchorPoint_.has_value()) {
    entity_nbt::addTag(
        compound, "anchor_pos",
        entity_nbt::makeIntArray(
            {anchorPoint_->x, anchorPoint_->y, anchorPoint_->z}));
  }
  entity_nbt::addTag(compound, "size",
                     entity_nbt::intTag(3, getPhantomSize()));
}

void Phantom::readAdditionalSaveData(const nbt::Tag &compound) {
  if (const nbt::Tag *ap = entity_nbt::field(compound, "anchor_pos")) {
    if (ap->isIntArray() && ap->asInts().size() == 3) {
      const auto &ints = ap->asInts();
      anchorPoint_ = Pos{ints[0], ints[1], ints[2]};
    }
  } else {
    const auto ax = entity_nbt::integerField(compound, "AX");
    const auto ay = entity_nbt::integerField(compound, "AY");
    const auto az = entity_nbt::integerField(compound, "AZ");
    if (ax.has_value() && ay.has_value() && az.has_value()) {
      anchorPoint_ = Pos{static_cast<int>(*ax), static_cast<int>(*ay),
                         static_cast<int>(*az)};
    }
  }
  if (const auto s = entity_nbt::integerField(compound, "size")) {
    setPhantomSize(static_cast<int>(*s));
  } else if (const auto legacy = entity_nbt::integerField(compound, "Size")) {
    setPhantomSize(static_cast<int>(*legacy));
  }
  Mob::readAdditionalSaveData(compound);
}

// ===========================================================================
// Witch
// ===========================================================================

namespace {

class NearestHealableRaiderGoal final : public NearestAttackableTargetGoal {
public:
  NearestHealableRaiderGoal(Witch &witch, std::int64_t &cooldownUntilTick)
      : NearestAttackableTargetGoal(
            witch, TargetClass::Living, 500, true, false,
            [&witch](const LivingEntity &e, World &) {
              return witch.hasActiveRaid() &&
                     dynamic_cast<const Raider *>(&e) != nullptr &&
                     e.typeName() != "minecraft:witch";
            }),
        witch_(witch), cooldownUntilTick_(cooldownUntilTick) {}

  bool canUse(World &world) override {
    if (world.gameTime() < cooldownUntilTick_ || !witch_.hasActiveRaid())
      return false;
    if (world.random.nextInt(2) != 0)
      return false;
    findTarget(world);
    return !target_.expired();
  }

  void start(World &world) override {
    cooldownUntilTick_ = world.gameTime() + 200;
    NearestAttackableTargetGoal::start(world);
  }

private:
  Witch &witch_;
  std::int64_t &cooldownUntilTick_;
};

class WitchAttackPlayerGoal final : public NearestAttackableTargetGoal {
public:
  WitchAttackPlayerGoal(Witch &witch, const std::int64_t &cooldownUntilTick)
      : NearestAttackableTargetGoal(witch, TargetClass::Player, true),
        cooldownUntilTick_(cooldownUntilTick) {}

  bool canUse(World &world) override {
    return world.gameTime() >= cooldownUntilTick_ &&
           NearestAttackableTargetGoal::canUse(world);
  }

private:
  const std::int64_t &cooldownUntilTick_;
};

float witchPotionDurationScale(const ItemStack &stack) {
  constexpr std::string_view key = "minecraft:potion_duration_scale";
  if (!stack.components || itemIsComponentRemoved(stack, key))
    return 1.0f;
  const nbt::Tag *tag = stack.components->getExtra(ComponentId::PotionDurationScale);
  if (!tag || !tag->isNumeric())
    return 1.0f;
  const double scale = tag->isInteger()
                           ? static_cast<double>(tag->asNumber())
                           : tag->asReal();
  return scale >= 0.0 && scale <= std::numeric_limits<float>::max()
             ? static_cast<float>(scale)
             : 1.0f;
}

} // namespace

Witch::Witch(std::string_view typeId) : Raider(typeId) {
  entityData_.define(kDataUsingItem, EntityDataSerializer::Boolean, false);
}

SpawnGroupData Witch::finalizeSpawn(World &world, SpawnGroupData groupData,
                                    EntitySpawnReason reason) {
  SpawnGroupData out = Raider::finalizeSpawn(world, groupData, reason);
  setCanJoinRaid(reason != EntitySpawnReason::Natural);
  return out;
}

void Witch::registerGoals() {
  Raider::registerGoals();
  // Replace the generic monster targets so player acquisition uses the heal cooldown.
  targetSelector().clear();
  goalSelector().addGoal(1, std::make_unique<FloatGoal>(*this));
  goalSelector().addGoal(
      2, std::make_unique<RangedAttackGoal>(*this, *this, 1.0, 60, 10.0f));
  goalSelector().addGoal(
      2, std::make_unique<WaterAvoidingRandomStrollGoal>(*this, 1.0));
  goalSelector().addGoal(3, std::make_unique<LookAtPlayerGoal>(*this, 8.0f));
  goalSelector().addGoal(3, std::make_unique<RandomLookAroundGoal>(*this));
  targetSelector().addGoal(1, std::make_unique<HurtByTargetGoal>(*this));
  targetSelector().addGoal(
      2, std::make_unique<NearestHealableRaiderGoal>(*this,
                                                    healCooldownUntilTick_));
  targetSelector().addGoal(
      3, std::make_unique<WitchAttackPlayerGoal>(*this,
                                                healCooldownUntilTick_));
}

void Witch::syncDataFields() {
  Raider::syncDataFields();
  entityData_.set(kDataUsingItem, isUsingItem());
}

void Witch::aiStep(World &world) {
  if (isAlive()) {
    if (isUsingItem()) {
      if (usingTime_-- <= 0) {
        usingTime_ = 0;
        setUsingItem(false);
        const ItemStack held = getItemBySlot(EquipmentSlot::MainHand);
        setItemSlot(EquipmentSlot::MainHand, ItemStack{});
        if (held.is(Items::POTION) &&
            !itemIsComponentRemoved(held, "minecraft:potion_contents")) {
          const float scale = witchPotionDurationScale(held);
          for (MobEffectInstance effect : collectPotionEffects(held)) {
            if (!effect.isInfiniteDuration() && effect.duration != 0) {
              const double scaled = static_cast<float>(effect.duration) * scale;
              effect.duration = static_cast<int>(std::clamp(
                  scaled, 1.0,
                  static_cast<double>(std::numeric_limits<int>::max())));
            }
            addEffect(std::move(effect));
          }
        }
        world.gameEvent(GameEventId::Drink, position,
                        GameEventContext::of(this));
        if (auto *speedAttr =
                attributes_.getInstance(AttributeId::MovementSpeed)) {
          speedAttr->removeModifier(kSpeedModifierDrinkingId);
          refreshDirtyAttributes();
        }
      }
    } else {
      std::string_view potionId;
      const auto currentTarget = getTarget();
      const bool recentFireDamage =
          lastDamageWasFire_ && (tickCount - lastFireDamageTick_ <= 40);

      if (world.random.nextFloat() < 0.15f && isEyeInWater() &&
          !hasEffect(MobEffectId::WaterBreathing)) {
        potionId = "minecraft:water_breathing";
      } else if (world.random.nextFloat() < 0.15f &&
                 (isOnFire() || recentFireDamage) &&
                 !hasEffect(MobEffectId::FireResistance)) {
        potionId = "minecraft:fire_resistance";
      } else if (world.random.nextFloat() < 0.05f && health() < maxHealth()) {
        potionId = "minecraft:healing";
      } else if (world.random.nextFloat() < 0.5f && currentTarget != nullptr &&
                 !hasEffect(MobEffectId::Speed) &&
                 currentTarget->distanceToSqr(*this) > 121.0) {
        potionId = "minecraft:swiftness";
      }

      if (!potionId.empty()) {
        setItemSlot(EquipmentSlot::MainHand,
                    makePotionStack("minecraft:potion", potionId));
        usingTime_ = 32;
        setUsingItem(true);

        AttributeInstance &speedAttr =
            attributes_.ensure(AttributeId::MovementSpeed);
        speedAttr.removeModifier(kSpeedModifierDrinkingId);
        speedAttr.addTransientModifier(AttributeModifier{
            std::string(kSpeedModifierDrinkingId), -0.25,
            AttributeOp::AddValue, false});
        refreshDirtyAttributes();
      }
    }

    if (world.random.nextFloat() < 7.5e-4f) {
      world.broadcastEntityEvent(*this, EntityEvent::WitchHatMagic);
    }
  }

  Raider::aiStep(world);
}

bool Witch::hurtServer(World &world, const DamageSource &source, float amount) {
  const bool result = Raider::hurtServer(world, source, amount);
  if (result) {
    lastDamageWasFire_ = source.isFire || source.kind == DamageKind::Fire ||
                         source.kind == DamageKind::Lava;
    lastFireDamageTick_ = tickCount;
  }
  return result;
}

float Witch::getDamageAfterMagicAbsorb(const DamageSource &source,
                                       float damage) {
  damage = Raider::getDamageAfterMagicAbsorb(source, damage);
  if (source.causingEntity == this) {
    damage = 0.0f;
  }
  if (source.kind == DamageKind::Magic ||
      source.kind == DamageKind::IndirectMagic ||
      source.kind == DamageKind::SonicBoom || source.kind == DamageKind::Thorns) {
    damage *= 0.15f;
  }
  return damage;
}

void Witch::performRangedAttack(World &world, LivingEntity &target,
                                float distanceFactor) {
  (void)distanceFactor;
  if (isUsingItem()) {
    return;
  }
  const Vec3 targetMovement = target.deltaMovement;
  const double xd = target.position.x + targetMovement.x - position.x;
  const double yd = target.eyePosition().y - 1.1 - position.y;
  const double zd = target.position.z + targetMovement.z - position.z;
  const double dist = std::sqrt(xd * xd + zd * zd);

  MobEffectInstance effect{MobEffectId::InstantDamage, 1, 0};
  std::string potionId = "minecraft:harming";

  if (world.hasTag(target.typeName(), EntityTypeTag::Raiders)) {
    if (target.health() <= 4.0f) {
      effect = MobEffectInstance{MobEffectId::InstantHealth, 1, 0};
      potionId = "minecraft:healing";
    } else {
      effect = MobEffectInstance{MobEffectId::Regeneration, 900, 0};
      potionId = "minecraft:regeneration";
    }
    setTarget(nullptr);
  } else if (dist >= 8.0 && !target.hasEffect(MobEffectId::Slowness)) {
    effect = MobEffectInstance{MobEffectId::Slowness, 1800, 0};
    potionId = "minecraft:slowness";
  } else if (target.health() >= 8.0f &&
             !target.hasEffect(MobEffectId::Poison)) {
    effect = MobEffectInstance{MobEffectId::Poison, 900, 0};
    potionId = "minecraft:poison";
  } else if (dist <= 3.0 && !target.hasEffect(MobEffectId::Weakness) &&
             world.random.nextFloat() < 0.25f) {
    effect = MobEffectInstance{MobEffectId::Weakness, 1800, 0};
    potionId = "minecraft:weakness";
  }

  ItemComponentData comp;
  PotionContentsData pc;
  pc.potionId = std::move(potionId);
  comp.set<ComponentId::PotionContents>(std::move(pc));
  auto potion = std::make_shared<ThrownPotion>(withItemComponents(
      itemStack("minecraft:splash_potion", 1), std::move(comp)));
  potion->setOwner(this);
  potion->setPos(position.x, eyePosition().y - 0.1, position.z);
  potion->addEffect(std::move(effect));
  const float speed = dist <= 2.0 ? 0.45f : 0.75f;
  potion->shoot(world, xd, yd + dist * 0.2, zd, speed, 8.0f);
  world.addEntity(std::move(potion));
}

} // namespace tuff
