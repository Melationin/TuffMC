#ifdef TUFF_CARPET
#include "mods/carpet/gameplay.hpp"
#endif
#include "tuff/world/entity/mob/aquatic_mobs.hpp"
#include "tuff/world/entity/mob/aquatic_mobs.hpp"
#include "tuff/world/entity/ai/control/smooth_swimming_move_control.hpp"
#include "tuff/world/entity/ai/goal/animal_goals.hpp"
#include "tuff/world/entity/ai/goal/combat_goals.hpp"
#include "tuff/world/entity/ai/goal/common_goals.hpp"
#include "tuff/world/entity/ai/goal/ranged_and_special_goals.hpp"
#include "tuff/world/entity/ai/goal/target_goals.hpp"
#include "tuff/world/entity/ai/goal/water_goals.hpp"
#include "tuff/world/entity/ai/navigation/water_bound_path_navigation.hpp"
#include "tuff/world/entity/ai/util/random_pos.hpp"
#include "tuff/world/entity/player.hpp"
#include "tuff/world/fluid/fluid.hpp"
#include "tuff/world/item/item.hpp"
#include "tuff/world/level/world.hpp"
#include "tuff/world/level/world_observers.hpp"
#include "world/entity/entity_nbt_helpers.hpp"

#include <algorithm>
#include <array>
#include "world/entity/ai/control/rotation_math.hpp"
#include <cmath>
#include <memory>
#include <numbers>
#include <vector>

namespace tuff {
namespace {

constexpr double kPi = std::numbers::pi;
constexpr float kPiF = static_cast<float>(std::numbers::pi);
constexpr int kDrowningDamageIntervalStop = -20;

bool isScaryForPufferfish(const LivingEntity &self,
                          const LivingEntity &target) {
  if (&target == &self || !target.canBeSeenByAnyone())
    return false;
  if (target.isPlayer()) {
    const auto *player = static_cast<const ServerPlayer *>(&target);
    return !player->creative && !player->spectator;
  }
  return !self.tagBundle().hasTag(target.typeName(),
                                  EntityTypeTag::NotScaryForPufferfish);
}

// ---------------------------------------------------------------------------
// AbstractFish helpers: FishMoveControl & FishSwimGoal
// ---------------------------------------------------------------------------

class FishMoveControl final : public MoveControl {
public:
  explicit FishMoveControl(AbstractFish &fish)
      : MoveControl(fish), fish_(fish) {}

  void tick(World &world) override {
    (void)world;
    if (fish_.isEyeInWater()) {
      fish_.addDeltaMovement({0.0, 0.005, 0.0});
    }

    if (fish_.isInWater() && operation_ == Operation::MoveTo &&
        !fish_.navigation().isDone()) {
      const float targetSpeed = static_cast<float>(
          speedModifier_ * fish_.attributeValue(AttributeId::MovementSpeed));
      const float nextSpeed =
          fish_.speed() + 0.125f * (targetSpeed - fish_.speed());
      fish_.setSpeed(nextSpeed);
      const double xd = wantedX_ - fish_.position.x;
      const double yd = wantedY_ - fish_.position.y;
      const double zd = wantedZ_ - fish_.position.z;
      if (yd != 0.0) {
        const double dd = std::sqrt(xd * xd + yd * yd + zd * zd);
        if (dd > 1.0e-7) {
          fish_.addDeltaMovement(
              {0.0, static_cast<double>(fish_.speed()) * (yd / dd) * 0.1, 0.0});
          // 同步俯仰角与垂直意愿分量为 3D 游动提供姿态与 `yya` 一致性。
          const double horiz = std::sqrt(xd * xd + zd * zd);
          const float xRotD = -static_cast<float>(
              std::atan2(yd, horiz) * 180.0 / kPi);
          fish_.pitch = std::clamp(ai_control::wrapDegrees(xRotD), -85.0f, 85.0f);
          fish_.yya = static_cast<float>(static_cast<double>(fish_.speed()) *
                                         (yd / dd));
        }
      } else {
        fish_.yya = 0.0f;
      }

      if (xd != 0.0 || zd != 0.0) {
        const float yRotD =
            static_cast<float>(std::atan2(zd, xd) * 180.0 / kPi) - 90.0f;
        fish_.yaw = rotlerp(fish_.yaw, yRotD, 90.0f);
        fish_.yBodyRot = fish_.yaw;
        fish_.yHeadRot = fish_.yaw;
      }
    } else {
      fish_.setSpeed(0.0f);
      fish_.yya = 0.0f;
    }
  }

private:
  AbstractFish &fish_;
};

class FishSwimGoal final : public RandomSwimmingGoal {
public:
  explicit FishSwimGoal(AbstractFish &fish)
      : RandomSwimmingGoal(fish, 1.0, 40), fish_(fish) {}

  bool canUse(World &world) override {
    return fish_.canRandomSwim() && RandomSwimmingGoal::canUse(world);
  }

private:
  AbstractFish &fish_;
};

// ---------------------------------------------------------------------------
// AbstractSchoolingFish helper: FollowFlockLeaderGoal
// ---------------------------------------------------------------------------

class FollowFlockLeaderGoal final : public Goal {
public:
  explicit FollowFlockLeaderGoal(AbstractSchoolingFish &mob) : mob_(mob) {}

  bool canUse(World &world) override {
    if (mob_.hasFollowers())
      return false;
    if (mob_.isFollower())
      return true;
    if (nextStartTick_ < 0)
      nextStartTick_ = computeNextStartTick(world);
    if (nextStartTick_ > 0) {
      --nextStartTick_;
      return false;
    }
    nextStartTick_ = computeNextStartTick(world);

    const Aabb searchBox = mob_.boundingBox().inflate(8.0, 8.0, 8.0);
    std::vector<std::shared_ptr<AbstractSchoolingFish>> candidates;
    std::shared_ptr<AbstractSchoolingFish> chosenLeader;
    for (Entity *e : world.entitiesIn(searchBox)) {
      if (!e || e->isRemoved() || e->typeName() != mob_.typeName())
        continue;
      auto *fish = dynamic_cast<AbstractSchoolingFish *>(e);
      if (!fish || (!fish->canBeFollowed() && fish->isFollower()))
        continue;
      auto shared = std::dynamic_pointer_cast<AbstractSchoolingFish>(
          fish->weak_from_this().lock());
      if (!shared)
        continue;
      if (!chosenLeader && shared->canBeFollowed())
        chosenLeader = shared;
      candidates.push_back(std::move(shared));
    }

    if (!chosenLeader) {
      chosenLeader = std::dynamic_pointer_cast<AbstractSchoolingFish>(
          mob_.weak_from_this().lock());
    }
    if (!chosenLeader)
      return false;

    std::vector<std::shared_ptr<AbstractSchoolingFish>> nonFollowers;
    nonFollowers.reserve(candidates.size());
    for (auto &fish : candidates) {
      if (fish && !fish->isFollower()) {
        nonFollowers.push_back(fish);
      }
    }
    chosenLeader->addFollowers(nonFollowers);
    return mob_.isFollower();
  }

  bool canContinueToUse(World &world) override {
    (void)world;
    return mob_.isFollower() && mob_.inRangeOfLeader();
  }

  void start(World &world) override {
    (void)world;
    timeToRecalcPath_ = 0;
  }

  void stop(World &world) override {
    (void)world;
    mob_.stopFollowing();
  }

  void tick(World &world) override {
    if (--timeToRecalcPath_ <= 0) {
      timeToRecalcPath_ = adjustedTickDelay(10);
      mob_.pathToLeader(world);
    }
  }

private:
  static int computeNextStartTick(World &world) {
    return reducedTickDelay(200 + world.random.nextInt(200) % 20);
  }

  AbstractSchoolingFish &mob_;
  int timeToRecalcPath_ = 0;
  int nextStartTick_ = -1;
};

// ---------------------------------------------------------------------------
// Pufferfish helper: PufferfishPuffGoal
// ---------------------------------------------------------------------------

class PufferfishPuffGoal final : public Goal {
public:
  explicit PufferfishPuffGoal(Pufferfish &fish) : fish_(fish) {}

  bool canUse(World &world) override {
    const Aabb box = fish_.boundingBox().inflate(2.0);
    for (Entity *e : world.entitiesIn(box)) {
      if (!e || e == &fish_ || e->isRemoved() || !e->isLiving())
        continue;
      const auto *living = static_cast<const LivingEntity *>(e);
      if (isScaryForPufferfish(fish_, *living))
        return true;
    }
    return false;
  }

  void start(World &world) override {
    (void)world;
    fish_.setInflateCounter(1);
    fish_.setDeflateTimer(0);
  }

  void stop(World &world) override {
    (void)world;
    fish_.setInflateCounter(0);
  }

private:
  Pufferfish &fish_;
};

// ---------------------------------------------------------------------------
// Squid helpers: SquidRandomMovementGoal & SquidFleeGoal
// ---------------------------------------------------------------------------

class SquidRandomMovementGoal final : public Goal {
public:
  explicit SquidRandomMovementGoal(Squid &squid) : squid_(squid) {}

  bool canUse(World &world) override {
    (void)world;
    return true;
  }

  void tick(World &world) override {
    if (squid_.noActionTime > 100) {
      squid_.setMovementVector({});
      return;
    }
    const int delay = reducedTickDelay(50);
    if ((delay <= 0 || world.random.nextInt(delay) == 0) ||
        !squid_.wasTouchingWater || !squid_.hasMovementVector()) {
      const float angle = world.random.nextFloat() * (2.0f * kPiF);
      squid_.setMovementVector(
          {static_cast<double>(std::cos(angle) * 0.2f),
           -0.1 + static_cast<double>(world.random.nextFloat() * 0.2f),
           static_cast<double>(std::sin(angle) * 0.2f)});
    }
  }

private:
  Squid &squid_;
};

class SquidFleeGoal final : public Goal {
public:
  explicit SquidFleeGoal(Squid &squid) : squid_(squid) {}

  bool canUse(World &world) override {
    (void)world;
    const auto attacker = squid_.lastHurtByMob();
    return squid_.isInWater() && attacker != nullptr &&
           squid_.distanceToSqr(*attacker) < 100.0;
  }

  void start(World &world) override {
    (void)world;
    fleeTicks_ = 0;
  }

  bool requiresUpdateEveryTick() const override { return true; }

  void tick(World &world) override {
    ++fleeTicks_;
    const auto lastHurt = squid_.lastHurtByMob();
    if (!lastHurt)
      return;
    Vec3 fleeTo = squid_.position - lastHurt->position;
    const Pos probe{static_cast<int>(std::floor(squid_.position.x + fleeTo.x)),
                    static_cast<int>(std::floor(squid_.position.y + fleeTo.y)),
                    static_cast<int>(std::floor(squid_.position.z + fleeTo.z))};
    const BlockState bs = world.getBlock(probe);
    const FluidState fs = fluidStateOf(bs);
    if (fluidHasTag(fs.getType(), FluidTag::Water) || bs.isAir()) {
      const double length = fleeTo.length();
      if (length > 0.0) {
        double avoidSpeed = 3.0;
        if (length > 5.0) {
          avoidSpeed -= (length - 5.0) / 5.0;
        }
        if (avoidSpeed > 0.0) {
          fleeTo = fleeTo * avoidSpeed;
        }
      }
      if (bs.isAir()) {
        fleeTo.y = 0.0;
      }
      squid_.setMovementVector(
          {fleeTo.x / 20.0, fleeTo.y / 20.0, fleeTo.z / 20.0});
    }
    (void)fleeTicks_;
  }

private:
  Squid &squid_;
  int fleeTicks_ = 0;
};

// ---------------------------------------------------------------------------
// Guardian helpers: MoveTowardsRestrictionGoal, GuardianAttackGoal,
// GuardianMoveControl
// ---------------------------------------------------------------------------

class MoveTowardsRestrictionGoal final : public Goal {
public:
  MoveTowardsRestrictionGoal(PathfinderMob &mob, double speedModifier)
      : mob_(mob), speedModifier_(speedModifier) {
    setFlags(Goal::Flag::Move);
  }

  bool canUse(World &world) override {
    if (mob_.isWithinHome(mob_.position))
      return false;
    const Pos home = mob_.homePosition();
    const Vec3 targetCenter{static_cast<double>(home.x) + 0.5,
                            static_cast<double>(home.y),
                            static_cast<double>(home.z) + 0.5};
    const auto pos = DefaultRandomPos::getPosTowards(
        world, mob_, 16, 7, targetCenter, kPi / 2.0);
    if (!pos.has_value())
      return false;
    wantedX_ = pos->x;
    wantedY_ = pos->y;
    wantedZ_ = pos->z;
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

class GuardianMoveControl final : public MoveControl {
public:
  explicit GuardianMoveControl(Guardian &guardian)
      : MoveControl(guardian), guardian_(guardian) {}

  void tick(World &world) override {
    (void)world;
    if (operation_ == Operation::MoveTo && !guardian_.navigation().isDone()) {
      const Vec3 delta{wantedX_ - guardian_.position.x,
                       wantedY_ - guardian_.position.y,
                       wantedZ_ - guardian_.position.z};
      const double length = delta.length();
      if (length < 1.0e-7) {
        guardian_.setSpeed(0.0f);
        guardian_.setMoving(false);
        return;
      }
      const double xd = delta.x / length;
      const double yd = delta.y / length;
      const double zd = delta.z / length;
      const float yRotD = ai_control::atan2Degrees(delta.z, delta.x) - 90.0f;
      guardian_.yaw = rotlerp(guardian_.yaw, yRotD, 90.0f);
      guardian_.yBodyRot = guardian_.yaw;
      const float targetSpeed = static_cast<float>(
          speedModifier_ *
          guardian_.attributeValue(AttributeId::MovementSpeed));
      const float newSpeed =
          guardian_.speed() + 0.125f * (targetSpeed - guardian_.speed());
      guardian_.setSpeed(newSpeed);
      const double push =
          std::sin(static_cast<double>(guardian_.tickCount + guardian_.id) *
                   0.5) *
          0.05;
      const float heading = guardian_.yaw * static_cast<float>(kPi / 180.0);
      const double cosY = std::cos(static_cast<double>(heading));
      const double sinY = std::sin(static_cast<double>(heading));
      const double yPush =
          std::sin(static_cast<double>(guardian_.tickCount + guardian_.id) *
                   0.75) *
          0.05;
      guardian_.addDeltaMovement(
          {push * cosY,
           yPush * (sinY + cosY) * 0.25 +
               static_cast<double>(newSpeed) * yd * 0.1,
           push * sinY});

      LookControl &control = guardian_.lookControl();
      const double newLookX = guardian_.position.x + xd * 2.0;
      const double newLookY = guardian_.eyePosition().y + yd / length;
      const double newLookZ = guardian_.position.z + zd * 2.0;
      double oldLookX = control.wantedX();
      double oldLookY = control.wantedY();
      double oldLookZ = control.wantedZ();
      if (!control.isLookingAtTarget()) {
        oldLookX = newLookX;
        oldLookY = newLookY;
        oldLookZ = newLookZ;
      }
      control.setLookAt(oldLookX + 0.125 * (newLookX - oldLookX),
                        oldLookY + 0.125 * (newLookY - oldLookY),
                        oldLookZ + 0.125 * (newLookZ - oldLookZ), 10.0f, 40.0f);
      guardian_.setMoving(true);
    } else {
      guardian_.setSpeed(0.0f);
      guardian_.setMoving(false);
    }
  }

private:
  Guardian &guardian_;
};

class GuardianAttackGoal final : public Goal {
public:
  explicit GuardianAttackGoal(Guardian &guardian,
                              RandomStrollGoal *strollGoal = nullptr)
      : guardian_(guardian),
        elder_(guardian.typeName() == "minecraft:elder_guardian"),
        strollGoal_(strollGoal) {
    setFlags(Goal::Flag::Move | Goal::Flag::Look);
  }

  bool canUse(World &world) override {
    (void)world;
    const auto target = guardian_.getTarget();
    return target != nullptr && target->isAlive();
  }

  bool canContinueToUse(World &world) override {
    if (!canUse(world))
      return false;
    const auto target = guardian_.getTarget();
    return elder_ || (target != nullptr && guardian_.distanceToSqr(*target) > 9.0);
  }

  void start(World &world) override {
    (void)world;
    attackTime_ = -10;
    guardian_.navigation().stop();
    if (const auto target = guardian_.getTarget()) {
      guardian_.lookControl().setLookAt(*target, 90.0f, 90.0f);
    }
  }

  void stop(World &world) override {
    (void)world;
    guardian_.setActiveAttackTarget(0);
    guardian_.setTarget(nullptr);
    if (strollGoal_ != nullptr) {
      strollGoal_->trigger();
    }
  }

  bool requiresUpdateEveryTick() const override { return true; }

  void tick(World &world) override {
    const auto target = guardian_.getTarget();
    if (!target)
      return;
    guardian_.navigation().stop();
    guardian_.lookControl().setLookAt(*target, 90.0f, 90.0f);
    if (!guardian_.hasLineOfSight(world, *target)) {
      guardian_.setTarget(nullptr);
      return;
    }

    ++attackTime_;
    if (attackTime_ == 0) {
      guardian_.setActiveAttackTarget(target->id);
      if (!guardian_.isSilent()) {
        world.broadcastEntityEvent(guardian_,
                                   EntityEvent::GuardianAttackSound);
      }
    } else if (attackTime_ >= guardian_.getAttackDuration()) {
      float magicDamage = 1.0f;
      if (world.difficulty == Difficulty::Hard) {
        magicDamage += 2.0f;
      }
      if (elder_) {
        magicDamage += 2.0f;
      }
      // ServerPlayer::hurtServer applies difficulty once for each hit.
      target->hurtServer(
          world, DamageSource::fromKind(DamageKind::IndirectMagic,
                                        &guardian_, &guardian_),
          magicDamage);
      guardian_.doHurtTarget(world, *target);
      guardian_.setTarget(nullptr);
    }
  }

private:
  Guardian &guardian_;
  bool elder_ = false;
  RandomStrollGoal *strollGoal_ = nullptr;
  int attackTime_ = -10;
};

// ---------------------------------------------------------------------------
// TropicalFish constants
// ---------------------------------------------------------------------------

constexpr int packTropicalFishVariant(int base, int patternIndex, int baseColor,
                                      int patternColor) noexcept {
  const int patternPacked = (base & 1) | ((patternIndex & 0x7F) << 8);
  return (patternPacked & 0xFFFF) | ((baseColor & 0xFF) << 16) |
         ((patternColor & 0xFF) << 24);
}

// 对应 26.1 `TropicalFish.COMMON_VARIANTS`（共 22 项）：
// Small (base=0): KOB=0, SUNSTREAK=1, SNOOPER=2, DASHER=3, BRINELY=4, SPOTTY=5
// Large (base=1): FLOPPER=0, STRIPEY=1, GLITTER=2, BLOCKFISH=3, BETTY=4, CLAYFISH=5
// DyeColor: WHITE=0, ORANGE=1, MAGENTA=2, LIGHT_BLUE=3, YELLOW=4, LIME=5,
//           PINK=6, GRAY=7, LIGHT_GRAY=8, CYAN=9, PURPLE=10, BLUE=11,
//           BROWN=12, GREEN=13, RED=14, BLACK=15
constexpr std::array<int, 22> kCommonTropicalVariants{{
    packTropicalFishVariant(1, 1, 1, 7),   // STRIPEY, ORANGE, GRAY
    packTropicalFishVariant(1, 0, 7, 7),   // FLOPPER, GRAY, GRAY
    packTropicalFishVariant(1, 0, 7, 11),  // FLOPPER, GRAY, BLUE
    packTropicalFishVariant(1, 5, 0, 7),   // CLAYFISH, WHITE, GRAY
    packTropicalFishVariant(0, 1, 11, 7),  // SUNSTREAK, BLUE, GRAY
    packTropicalFishVariant(0, 0, 1, 0),   // KOB, ORANGE, WHITE
    packTropicalFishVariant(0, 5, 6, 3),   // SPOTTY, PINK, LIGHT_BLUE
    packTropicalFishVariant(1, 3, 10, 4),  // BLOCKFISH, PURPLE, YELLOW
    packTropicalFishVariant(1, 5, 0, 14),  // CLAYFISH, WHITE, RED
    packTropicalFishVariant(0, 5, 0, 4),   // SPOTTY, WHITE, YELLOW
    packTropicalFishVariant(1, 2, 0, 7),   // GLITTER, WHITE, GRAY
    packTropicalFishVariant(1, 5, 0, 1),   // CLAYFISH, WHITE, ORANGE
    packTropicalFishVariant(0, 3, 9, 6),   // DASHER, CYAN, PINK
    packTropicalFishVariant(0, 4, 5, 3),   // BRINELY, LIME, LIGHT_BLUE
    packTropicalFishVariant(1, 4, 14, 0),  // BETTY, RED, WHITE
    packTropicalFishVariant(0, 2, 7, 14),  // SNOOPER, GRAY, RED
    packTropicalFishVariant(1, 3, 14, 0),  // BLOCKFISH, RED, WHITE
    packTropicalFishVariant(1, 0, 0, 4),   // FLOPPER, WHITE, YELLOW
    packTropicalFishVariant(0, 0, 14, 0),  // KOB, RED, WHITE
    packTropicalFishVariant(0, 1, 7, 0),   // SUNSTREAK, GRAY, WHITE
    packTropicalFishVariant(0, 3, 9, 4),   // DASHER, CYAN, YELLOW
    packTropicalFishVariant(1, 0, 4, 4),   // FLOPPER, YELLOW, YELLOW
}};

float salmonScaleForVariant(int id) noexcept {
  switch (id) {
  case 0:
    return 0.5f;
  case 2:
    return 1.5f;
  default:
    return 1.0f;
  }
}

std::string_view salmonNameForVariant(int id) noexcept {
  switch (id) {
  case 0:
    return "small";
  case 2:
    return "large";
  default:
    return "medium";
  }
}

int salmonVariantFromName(std::string_view name) noexcept {
  if (name == "small")
    return 0;
  if (name == "large")
    return 2;
  return 1;
}

Vec3 rotateSquidVector(Vec3 vec, float xBodyRotO, float yBodyRotO) noexcept {
  const float xRad = xBodyRotO * (kPiF / 180.0f);
  const float xCos = std::cos(xRad);
  const float xSin = std::sin(xRad);
  const double x1 = vec.x;
  const double y1 = vec.y * xCos + vec.z * xSin;
  const double z1 = vec.z * xCos - vec.y * xSin;

  const float yRad = -yBodyRotO * (kPiF / 180.0f);
  const float yCos = std::cos(yRad);
  const float ySin = std::sin(yRad);
  return Vec3{x1 * yCos + z1 * ySin, y1, z1 * yCos - x1 * ySin};
}

} // namespace

// ===========================================================================
// AbstractFish
// ===========================================================================

AbstractFish::AbstractFish(std::string_view typeId) : WaterAnimal(typeId) {
  entityData_.define(kDataFromBucketId, EntityDataSerializer::Boolean, false);
  setPathfindingMalus(PathType::WATER, 0.0f);
}

bool AbstractFish::fromBucket() const {
  return entityData_.get<bool>(kDataFromBucketId);
}

void AbstractFish::setFromBucket(bool fromBucket) {
  entityData_.set(kDataFromBucketId, fromBucket);
}

bool AbstractFish::requiresCustomPersistence() const {
  return WaterAnimal::requiresCustomPersistence() || fromBucket();
}

bool AbstractFish::removeWhenFarAway(double distSqr) const {
  (void)distSqr;
  return !fromBucket() && !customName().has_value();
}

std::unique_ptr<PathNavigation> AbstractFish::createNavigation() {
  return std::make_unique<WaterBoundPathNavigation>(*this, false);
}

std::unique_ptr<MoveControl> AbstractFish::createMoveControl() {
  return std::make_unique<FishMoveControl>(*this);
}

void AbstractFish::registerGoals() {
  WaterAnimal::registerGoals();
  goalSelector().addGoal(0, std::make_unique<PanicGoal>(*this, 1.25));
  goalSelector().addGoal(
      2, std::make_unique<AvoidEntityGoal>(
             *this, std::initializer_list<EntityTypeId>{EntityTypeId::Player},
             8.0f, 1.6, 1.4));
  goalSelector().addGoal(4, std::make_unique<FishSwimGoal>(*this));
}

void AbstractFish::travel(World &world, Vec3 input) {
  if (isInWater()) {
    moveRelative(0.01f, input);
    move(world, MoverType::Self, deltaMovement);
    deltaMovement = deltaMovement * 0.9;
    if (getTarget() == nullptr) {
      deltaMovement.y -= 0.005;
    }
    return;
  }
  WaterAnimal::travel(world, input);
}

void AbstractFish::aiStep(World &world) {
  if (!isInWater() && onGround && verticalCollision) {
    addDeltaMovement(
        {static_cast<double>((world.random.nextFloat() * 2.0f - 1.0f) * 0.05f),
         0.4,
         static_cast<double>((world.random.nextFloat() * 2.0f - 1.0f) * 0.05f)});
    onGround = false;
  }
  WaterAnimal::aiStep(world);
}

bool AbstractFish::interact(World &world, ServerPlayer &player) {
  const ItemStack &held = player.getItemBySlot(EquipmentSlot::MainHand);
  if (!held.empty() && held.is(Items::WATER_BUCKET) && isAlive()) {
    std::string_view bucketId;
    const std::string_view type = typeName();
    if (type == "minecraft:cod")
      bucketId = "minecraft:cod_bucket";
    else if (type == "minecraft:salmon")
      bucketId = "minecraft:salmon_bucket";
    else if (type == "minecraft:tropical_fish")
      bucketId = "minecraft:tropical_fish_bucket";
    else if (type == "minecraft:pufferfish")
      bucketId = "minecraft:pufferfish_bucket";
    if (bucketId.empty())
      return WaterAnimal::interact(world, player);

    ItemComponentData components;
    if (const auto *salmon = dynamic_cast<const Salmon *>(this)) {
      components.setExtra(
          ComponentId::SalmonSize,
          entity_nbt::strTag(salmonNameForVariant(salmon->variantId())));
    } else if (const auto *tropical =
                   dynamic_cast<const TropicalFish *>(this)) {
      static constexpr std::string_view patterns[]{
          "kob",     "sunstreak", "snooper", "dasher",
          "brinely", "spotty",    "flopper", "stripey",
          "glitter", "blockfish", "betty",   "clayfish"};
      static constexpr std::string_view colors[]{
          "white", "orange", "magenta",    "light_blue", "yellow", "lime",
          "pink",  "gray",   "light_gray", "cyan",       "purple", "blue",
          "brown", "green",  "red",        "black"};
      const auto packed =
          static_cast<std::uint32_t>(tropical->getPackedVariant());
      const auto patternIndex = std::min((packed >> 8) & 0xffU, 5U);
      components.setExtra(
          ComponentId::TropicalFishPattern,
          entity_nbt::strTag(patterns[(packed & 1U) * 6U + patternIndex]));
      components.setExtra(
          ComponentId::TropicalFishBaseColor,
          entity_nbt::strTag(colors[(packed >> 16) & 0x0fU]));
      components.setExtra(
          ComponentId::TropicalFishPatternColor,
          entity_nbt::strTag(colors[(packed >> 24) & 0x0fU]));
    }
    auto bucket =
        withItemComponents(itemStack(bucketId), std::move(components));
    giveAquaticMobBucket(world, player,
                         makeAquaticMobBucket(*this, std::move(bucket),
                                              nbt::Tag::makeCompound()));
    world.playEntitySound("minecraft:item.bucket.fill_fish",
                          SoundSource::Neutral, *this, 1.0f, 1.0f);
    discard();
    return true;
  }
  return WaterAnimal::interact(world, player);
}

void AbstractFish::syncDataFields() {
  WaterAnimal::syncDataFields();
  entityData_.set(kDataFromBucketId, fromBucket());
}

bool AbstractFish::isAllowedAdditionalSaveField(std::string_view name) const {
  return name == "FromBucket" || WaterAnimal::isAllowedAdditionalSaveField(name);
}

void AbstractFish::addAdditionalSaveData(nbt::Tag &compound) const {
  WaterAnimal::addAdditionalSaveData(compound);
  entity_nbt::addTag(compound, "FromBucket",
                     entity_nbt::intTag(1, fromBucket() ? 1 : 0));
}

void AbstractFish::readAdditionalSaveData(const nbt::Tag &compound) {
  if (auto fb = entity_nbt::integerField(compound, "FromBucket")) {
    setFromBucket(*fb != 0);
  } else {
    setFromBucket(false);
  }
  WaterAnimal::readAdditionalSaveData(compound);
}

// ===========================================================================
// AbstractSchoolingFish
// ===========================================================================

AbstractSchoolingFish::AbstractSchoolingFish(std::string_view typeId)
    : AbstractFish(typeId) {}

void AbstractSchoolingFish::registerGoals() {
  AbstractFish::registerGoals();
  goalSelector().addGoal(5, std::make_unique<FollowFlockLeaderGoal>(*this));
}

bool AbstractSchoolingFish::isFollower() const {
  const auto leader = leader_.lock();
  return leader != nullptr && leader->isAlive();
}

std::shared_ptr<AbstractSchoolingFish> AbstractSchoolingFish::startFollowing(
    const std::shared_ptr<AbstractSchoolingFish> &leader) {
  if (!leader || leader.get() == this)
    return leader;
  if (isFollower()) {
    stopFollowing();
  }
  leader_ = leader;
  leader->addFollower();
  return leader;
}

AbstractSchoolingFish &
AbstractSchoolingFish::startFollowing(AbstractSchoolingFish &leader) {
  if (&leader == this)
    return leader;
  if (auto shared = std::dynamic_pointer_cast<AbstractSchoolingFish>(
          leader.weak_from_this().lock())) {
    startFollowing(shared);
  }
  return leader;
}

void AbstractSchoolingFish::stopFollowing() {
  if (const auto leader = leader_.lock()) {
    leader->removeFollower();
  }
  leader_.reset();
}

bool AbstractSchoolingFish::canBeFollowed() const {
  return hasFollowers() && schoolSize_ < getMaxSchoolSize();
}

bool AbstractSchoolingFish::inRangeOfLeader() const {
  const auto leader = leader_.lock();
  return leader != nullptr && distanceToSqr(*leader) <= 121.0;
}

void AbstractSchoolingFish::pathToLeader(World &world) {
  if (const auto leader = leader_.lock(); leader && leader->isAlive()) {
    navigation().moveTo(world, *leader, 1.0);
  }
}

void AbstractSchoolingFish::addFollowers(
    const std::vector<std::shared_ptr<AbstractSchoolingFish>> &candidates) {
  for (const auto &other : candidates) {
    if (schoolSize_ >= getMaxSchoolSize())
      break;
    if (!other || other.get() == this || other->isFollower())
      continue;
    other->startFollowing(std::dynamic_pointer_cast<AbstractSchoolingFish>(
        weak_from_this().lock()));
  }
}

void AbstractSchoolingFish::tick(World &world) {
  AbstractFish::tick(world);
  if (hasFollowers() && world.random.nextInt(200) == 1) {
    const Aabb box = boundingBox().inflate(8.0, 8.0, 8.0);
    int neighborCount = 0;
    for (const Entity *e : world.entitiesIn(box)) {
      if (e && !e->isRemoved() && e->typeName() == typeName()) {
        ++neighborCount;
        if (neighborCount > 1)
          break;
      }
    }
    if (neighborCount <= 1) {
      schoolSize_ = 1;
    }
  }
}

SpawnGroupData AbstractSchoolingFish::finalizeSpawn(
    Random &random, float specialMultiplier, SpawnGroupData groupData,
    EntitySpawnReason reason) {
  return AbstractFish::finalizeSpawn(random, specialMultiplier, groupData,
                                     reason);
}

// ===========================================================================
// Cod
// ===========================================================================

Cod::Cod(std::string_view typeId) : AbstractSchoolingFish(typeId) {}

// ===========================================================================
// Salmon
// ===========================================================================

Salmon::Salmon(std::string_view typeId) : AbstractSchoolingFish(typeId) {
  entityData_.define(kDataTypeId, EntityDataSerializer::Int, 1);
  refreshDimensions();
}

int Salmon::variantId() const {
  return std::clamp(entityData_.get<int>(kDataTypeId), 0, 2);
}

void Salmon::setVariantId(int id) {
  entityData_.set(kDataTypeId, std::clamp(id, 0, 2));
}

float Salmon::getSalmonScale() const {
  return salmonScaleForVariant(variantId());
}

EntityDimensions Salmon::getDimensions(Pose pose) const {
  return AbstractSchoolingFish::getDimensions(pose).scale(getSalmonScale());
}

void Salmon::onSyncedDataUpdated(std::uint8_t id) {
  AbstractSchoolingFish::onSyncedDataUpdated(id);
  if (id == kDataTypeId) {
    refreshDimensions();
  }
}

void Salmon::syncDataFields() {
  AbstractSchoolingFish::syncDataFields();
  refreshDimensions();
}

SpawnGroupData Salmon::finalizeSpawn(Random &random, float specialMultiplier,
                                     SpawnGroupData groupData,
                                     EntitySpawnReason reason) {
  const int roll = random.nextInt(95);
  if (roll < 30) {
    setVariantId(0);
  } else if (roll < 80) {
    setVariantId(1);
  } else {
    setVariantId(2);
  }
  return AbstractSchoolingFish::finalizeSpawn(random, specialMultiplier,
                                              groupData, reason);
}

bool Salmon::isAllowedAdditionalSaveField(std::string_view name) const {
  return name == "type" ||
         AbstractSchoolingFish::isAllowedAdditionalSaveField(name);
}

void Salmon::addAdditionalSaveData(nbt::Tag &compound) const {
  AbstractSchoolingFish::addAdditionalSaveData(compound);
  entity_nbt::addTag(
      compound, "type",
      entity_nbt::strTag(std::string(salmonNameForVariant(variantId()))));
}

void Salmon::readAdditionalSaveData(const nbt::Tag &compound) {
  if (const nbt::Tag *typeTag = entity_nbt::field(compound, "type");
      typeTag && typeTag->isString()) {
    setVariantId(salmonVariantFromName(typeTag->asStringView()));
  } else {
    setVariantId(1);
  }
  AbstractSchoolingFish::readAdditionalSaveData(compound);
}

// ===========================================================================
// TropicalFish
// ===========================================================================

TropicalFish::TropicalFish(std::string_view typeId)
    : AbstractSchoolingFish(typeId) {
  entityData_.define(kDataVariantId, EntityDataSerializer::Int, 0);
}

int TropicalFish::getPackedVariant() const {
  return entityData_.get<int>(kDataVariantId);
}

void TropicalFish::setPackedVariant(int packedVariant) {
  entityData_.set(kDataVariantId, packedVariant);
}

void TropicalFish::syncDataFields() {
  AbstractSchoolingFish::syncDataFields();
  entityData_.set(kDataVariantId, getPackedVariant());
}

SpawnGroupData TropicalFish::finalizeSpawn(Random &random,
                                           float specialMultiplier,
                                           SpawnGroupData groupData,
                                           EntitySpawnReason reason) {
  groupData = AbstractSchoolingFish::finalizeSpawn(random, specialMultiplier,
                                                   groupData, reason);
  if (random.nextFloat() < 0.9f) {
    const int idx =
        random.nextInt(static_cast<int>(kCommonTropicalVariants.size()));
    setPackedVariant(kCommonTropicalVariants[static_cast<std::size_t>(idx)]);
  } else {
    isSchool_ = false;
    const int base = random.nextInt(2);
    const int patternIndex = random.nextInt(6);
    const int baseColor = random.nextInt(16);
    const int patternColor = random.nextInt(16);
    setPackedVariant(
        packTropicalFishVariant(base, patternIndex, baseColor, patternColor));
  }
  return groupData;
}

bool TropicalFish::isAllowedAdditionalSaveField(std::string_view name) const {
  return name == "Variant" ||
         AbstractSchoolingFish::isAllowedAdditionalSaveField(name);
}

void TropicalFish::addAdditionalSaveData(nbt::Tag &compound) const {
  AbstractSchoolingFish::addAdditionalSaveData(compound);
  entity_nbt::addTag(compound, "Variant",
                     entity_nbt::intTag(3, getPackedVariant()));
}

void TropicalFish::readAdditionalSaveData(const nbt::Tag &compound) {
  if (auto v = entity_nbt::integerField(compound, "Variant")) {
    setPackedVariant(static_cast<int>(*v));
  } else {
    setPackedVariant(0);
  }
  AbstractSchoolingFish::readAdditionalSaveData(compound);
}

// ===========================================================================
// Pufferfish
// ===========================================================================

Pufferfish::Pufferfish(std::string_view typeId) : AbstractFish(typeId) {
  entityData_.define(kDataPuffStateId, EntityDataSerializer::Int, 0);
  refreshDimensions();
}

int Pufferfish::getPuffState() const {
  return entityData_.get<int>(kDataPuffStateId);
}

void Pufferfish::setPuffState(int state) {
  entityData_.set(kDataPuffStateId, std::clamp(state, 0, 2));
}

float Pufferfish::getScale(int state) noexcept {
  switch (state) {
  case 0:
    return 0.5f;
  case 1:
    return 0.7f;
  default:
    return 1.0f;
  }
}

EntityDimensions Pufferfish::getDimensions(Pose pose) const {
  return AbstractFish::getDimensions(pose).scale(getScale(getPuffState()));
}

void Pufferfish::onSyncedDataUpdated(std::uint8_t id) {
  if (id == kDataPuffStateId) {
    refreshDimensions();
  }
  AbstractFish::onSyncedDataUpdated(id);
}

void Pufferfish::syncDataFields() {
  AbstractFish::syncDataFields();
  refreshDimensions();
}

void Pufferfish::registerGoals() {
  AbstractFish::registerGoals();
  goalSelector().addGoal(1, std::make_unique<PufferfishPuffGoal>(*this));
}

void Pufferfish::tick(World &world) {
  if (isAlive() && isEffectiveAi()) {
    if (inflateCounter_ > 0) {
      if (getPuffState() == kStateSmall) {
        setPuffState(kStateMid);
        refreshDimensions(world);
      } else if (inflateCounter_ > 40 && getPuffState() == kStateMid) {
        setPuffState(kStateFull);
        refreshDimensions(world);
      }
      ++inflateCounter_;
    } else if (getPuffState() != kStateSmall) {
      if (deflateTimer_ > 60 && getPuffState() == kStateFull) {
        setPuffState(kStateMid);
        refreshDimensions(world);
      } else if (deflateTimer_ > 100 && getPuffState() == kStateMid) {
        setPuffState(kStateSmall);
        refreshDimensions(world);
      }
      ++deflateTimer_;
    }
  }
  AbstractFish::tick(world);
}

void Pufferfish::touch(World &world, LivingEntity &target) {
  const int puffState = getPuffState();
  if (puffState <= 0)
    return;
  if (target.hurtServer(
          world, DamageSource::fromKind(DamageKind::MobAttack, this, this),
          static_cast<float>(1 + puffState))) {
    target.addEffect(MobEffectInstance{MobEffectId::Poison, 60 * puffState, 0},
                     this);
  }
}

void Pufferfish::aiStep(World &world) {
  AbstractFish::aiStep(world);
  if (isAlive() && getPuffState() > 0) {
    const Aabb box = boundingBox().inflate(0.3);
    for (Entity *e : world.entitiesIn(box)) {
      if (auto *mob = dynamic_cast<Mob *>(e);
          mob && isScaryForPufferfish(*this, *mob)) {
        touch(world, *mob);
      }
    }
  }
}

void Pufferfish::playerTouch(World &world, ServerPlayer &player) {
  const int puffState = getPuffState();
  if (puffState > 0 && !player.creative && !player.spectator) {
    touch(world, player);
  }
}

bool Pufferfish::isAllowedAdditionalSaveField(std::string_view name) const {
  return name == "PuffState" || AbstractFish::isAllowedAdditionalSaveField(name);
}

void Pufferfish::addAdditionalSaveData(nbt::Tag &compound) const {
  AbstractFish::addAdditionalSaveData(compound);
  entity_nbt::addTag(compound, "PuffState",
                     entity_nbt::intTag(3, getPuffState()));
}

void Pufferfish::readAdditionalSaveData(const nbt::Tag &compound) {
  if (auto ps = entity_nbt::integerField(compound, "PuffState")) {
    setPuffState(std::clamp(static_cast<int>(*ps), 0, 2));
  } else {
    setPuffState(0);
  }
  AbstractFish::readAdditionalSaveData(compound);
}

// ===========================================================================
// Squid
// ===========================================================================

Squid::Squid(std::string_view typeId) : AgeableWaterCreature(typeId) {
  setPathfindingMalus(PathType::WATER, 0.0f);
  tentacleSpeed_ = 0.1f;
}

void Squid::registerGoals() {
  goalSelector().addGoal(0, std::make_unique<SquidRandomMovementGoal>(*this));
  goalSelector().addGoal(1, std::make_unique<SquidFleeGoal>(*this));
}

void Squid::aiStep(World &world) {
  AgeableWaterCreature::aiStep(world);
  xBodyRotO = xBodyRot;
  zBodyRotO = zBodyRot;
  oldTentacleMovement = tentacleMovement;
  oldTentacleAngle = tentacleAngle;
  tentacleMovement += tentacleSpeed_;
  if (tentacleMovement > 2.0f * kPiF) {
    tentacleMovement -= 2.0f * kPiF;
    if (world.random.nextInt(10) == 0) {
      tentacleSpeed_ = 1.0f / (world.random.nextFloat() + 1.0f) * 0.2f;
    }
    world.broadcastEntityEvent(*this, EntityEvent::SquidAnimSynch);
  }

  if (isInWater()) {
    if (tentacleMovement < kPiF) {
      const float tentacleScale = tentacleMovement / kPiF;
      tentacleAngle =
          std::sin(tentacleScale * tentacleScale * kPiF) * kPiF * 0.25f;
      if (tentacleScale > 0.75f) {
        setDeltaMovement(movementVector_);
        rotateSpeed_ = 1.0f;
      } else {
        rotateSpeed_ *= 0.8f;
      }
    } else {
      tentacleAngle = 0.0f;
      setDeltaMovement(deltaMovement * 0.9);
      rotateSpeed_ *= 0.99f;
    }

    const Vec3 movement = deltaMovement;
    const double horizontalMovement = movement.horizontalDistance();
    yBodyRot +=
        (-static_cast<float>(std::atan2(movement.x, movement.z)) *
             (180.0f / kPiF) -
         yBodyRot) *
        0.1f;
    yaw = yBodyRot;
    zBodyRot += kPiF * rotateSpeed_ * 1.5f;
    xBodyRot +=
        (-static_cast<float>(std::atan2(horizontalMovement, movement.y)) *
             (180.0f / kPiF) -
         xBodyRot) *
        0.1f;
  } else {
    tentacleAngle = std::abs(std::sin(tentacleMovement)) * kPiF * 0.25f;
    double yd = deltaMovement.y;
    if (const auto *lev = getEffect(MobEffectId::Levitation)) {
      yd = 0.05 * static_cast<double>(lev->amplifier + 1);
    } else {
      yd -= getEffectiveGravity();
    }
    setDeltaMovement(0.0, yd * 0.98, 0.0);
    xBodyRot += (-90.0f - xBodyRot) * 0.02f;
  }
}

void Squid::travel(World &world, Vec3 input) {
  (void)input;
  move(world, MoverType::Self, deltaMovement);
}

void Squid::spawnInk(World &world) {
  const bool isGlow = dynamic_cast<const GlowSquid *>(this) != nullptr;
  if (!isSilent()) {
    const float pitch =
        (getRandom().nextFloat() - getRandom().nextFloat()) * 0.2f +
        (isBaby() ? 1.5f : 1.0f);
    world.playSound(
        isGlow ? "minecraft:entity.glow_squid.squirt"
               : "minecraft:entity.squid.squirt",
        SoundSource::Neutral, position, 0.4f, pitch);
  }
  const Vec3 pos =
      rotateSquidVector(Vec3{0.0, -1.0, 0.0}, xBodyRotO, yBodyRotO) + position;
  const std::string_view inkParticle =
      isGlow ? "minecraft:glow_squid_ink" : "minecraft:squid_ink";
  const float inkPosOffsetScale = isBaby() ? 0.1f : 0.3f;
  for (int i = 0; i < 30; ++i) {
    const double rx = static_cast<double>(getRandom().nextFloat()) * 0.6 - 0.3;
    const double rz = static_cast<double>(getRandom().nextFloat()) * 0.6 - 0.3;
    const Vec3 dir =
        rotateSquidVector(Vec3{rx, -1.0, rz}, xBodyRotO, yBodyRotO);
    const Vec3 dirOffset =
        dir * (static_cast<double>(inkPosOffsetScale) +
               static_cast<double>(getRandom().nextFloat()) * 2.0);
    world.sendParticles(inkParticle, Vec3{pos.x, pos.y + 0.5, pos.z}, 0,
                        dirOffset, 0.1f);
  }
}

bool Squid::hurtServer(World &world, const DamageSource &source, float amount) {
  if (AgeableWaterCreature::hurtServer(world, source, amount) &&
      lastHurtByMob() != nullptr) {
    spawnInk(world);
    return true;
  }
  return false;
}

EntityDimensions Squid::getDimensions(Pose pose) const {
  if (isBaby()) {
    return EntityDimensions::scalable(0.5f, 0.63f)
        .withEyeHeight(0.37f)
        .scale(static_cast<float>(attributeValue(AttributeId::Scale)));
  }
  return AgeableWaterCreature::getDimensions(pose);
}

void Squid::syncDataFields() {
  AgeableWaterCreature::syncDataFields();
  refreshDimensions();
}

std::shared_ptr<AgeableMob>
Squid::getBreedOffspring(World &world, const AgeableMob &partner) {
  (void)partner;
  auto child =
      std::dynamic_pointer_cast<AgeableMob>(createMob(world, typeName()));
  if (child) {
    child->setSpawnReason(EntitySpawnReason::Breeding);
  }
  return child;
}

// ===========================================================================
// GlowSquid
// ===========================================================================

GlowSquid::GlowSquid(std::string_view typeId) : Squid(typeId) {
  entityData_.define(kDataDarkTicksRemainingId, EntityDataSerializer::Int, 0);
}

int GlowSquid::getDarkTicksRemaining() const {
  return entityData_.get<int>(kDataDarkTicksRemainingId);
}

void GlowSquid::setDarkTicks(int ticks) {
  entityData_.set(kDataDarkTicksRemainingId, std::max(0, ticks));
}

void GlowSquid::aiStep(World &world) {
  Squid::aiStep(world);
  const int darkTicks = getDarkTicksRemaining();
  if (darkTicks > 0) {
    setDarkTicks(darkTicks - 1);
  }
}

bool GlowSquid::hurtServer(World &world, const DamageSource &source,
                           float amount) {
  const bool hurt = Squid::hurtServer(world, source, amount);
  if (hurt) {
    setDarkTicks(100);
  }
  return hurt;
}

std::shared_ptr<AgeableMob>
GlowSquid::getBreedOffspring(World &world, const AgeableMob &partner) {
  (void)partner;
  auto child =
      std::dynamic_pointer_cast<AgeableMob>(createMob(world, "minecraft:glow_squid"));
  if (child) {
    child->setSpawnReason(EntitySpawnReason::Breeding);
  }
  return child;
}

void GlowSquid::syncDataFields() {
  Squid::syncDataFields();
  entityData_.set(kDataDarkTicksRemainingId, getDarkTicksRemaining());
}

bool GlowSquid::isAllowedAdditionalSaveField(std::string_view name) const {
  return name == "DarkTicksRemaining" ||
         Squid::isAllowedAdditionalSaveField(name);
}

void GlowSquid::addAdditionalSaveData(nbt::Tag &compound) const {
  Squid::addAdditionalSaveData(compound);
  entity_nbt::addTag(compound, "DarkTicksRemaining",
                     entity_nbt::intTag(3, getDarkTicksRemaining()));
}

void GlowSquid::readAdditionalSaveData(const nbt::Tag &compound) {
  if (auto ticks = entity_nbt::integerField(compound, "DarkTicksRemaining")) {
    setDarkTicks(static_cast<int>(*ticks));
  } else {
    setDarkTicks(0);
  }
  Squid::readAdditionalSaveData(compound);
}

// ===========================================================================
// Guardian
// ===========================================================================

Guardian::Guardian(std::string_view typeId) : Monster(typeId) {
  xpReward_ = 10;
  setPathfindingMalus(PathType::WATER, 0.0f);
  entityData_.define(kDataIdMoving, EntityDataSerializer::Boolean, false);
  entityData_.define(kDataIdAttackTarget, EntityDataSerializer::Int, 0);
}

bool Guardian::isMoving() const {
  return entityData_.get<bool>(kDataIdMoving);
}

void Guardian::setMoving(bool value) {
  entityData_.set(kDataIdMoving, value);
}

void Guardian::setActiveAttackTarget(int entityId) {
  entityData_.set(kDataIdAttackTarget, entityId);
}

bool Guardian::hasActiveAttackTarget() const {
  return entityData_.get<int>(kDataIdAttackTarget) != 0;
}

int Guardian::activeAttackTargetId() const {
  return entityData_.get<int>(kDataIdAttackTarget);
}

std::shared_ptr<LivingEntity> Guardian::getActiveAttackTarget() const {
  if (!hasActiveAttackTarget())
    return nullptr;
  return getTarget();
}

void Guardian::onSyncedDataUpdated(std::uint8_t id) {
  Monster::onSyncedDataUpdated(id);
  if (id == kDataIdAttackTarget) {
    clientSideAttackTime_ = 0;
  }
}

std::unique_ptr<PathNavigation> Guardian::createNavigation() {
  return std::make_unique<WaterBoundPathNavigation>(*this, false);
}

std::unique_ptr<MoveControl> Guardian::createMoveControl() {
  return std::make_unique<GuardianMoveControl>(*this);
}

void Guardian::registerGoals() {
  auto moveHome = std::make_unique<MoveTowardsRestrictionGoal>(*this, 1.0);
  moveHome->setFlags(Goal::Flag::Move | Goal::Flag::Look);
  auto stroll = std::make_unique<RandomStrollGoal>(*this, 1.0, 80);
  stroll->setFlags(Goal::Flag::Move | Goal::Flag::Look);
  randomStrollGoal_ = stroll.get();

  goalSelector().addGoal(
      4, std::make_unique<GuardianAttackGoal>(*this, randomStrollGoal_));
  goalSelector().addGoal(5, std::move(moveHome));
  goalSelector().addGoal(7, std::move(stroll));
  goalSelector().addGoal(8, std::make_unique<LookAtPlayerGoal>(*this, 8.0f));
  goalSelector().addGoal(
      8, std::make_unique<LookAtPlayerGoal>(
             *this, 12.0f, 0.01f, false, false, [](const LivingEntity &entity) {
               return dynamic_cast<const Guardian *>(&entity) != nullptr;
             }));
  goalSelector().addGoal(9, std::make_unique<RandomLookAroundGoal>(*this));

  targetSelector().addGoal(
      1, std::make_unique<NearestAttackableTargetGoal>(
             *this, NearestAttackableTargetGoal::TargetClass::Living, 10, true,
             false, [this](const LivingEntity &target, World &) {
               const bool validType =
                   target.isPlayer() ||
                   dynamic_cast<const Squid *>(&target) != nullptr ||
                   target.typeName() == "minecraft:axolotl";
               return validType && target.distanceToSqr(*this) > 9.0;
             }));
}

float Guardian::getWalkTargetValue(World &world, Pos pos) const {
  if (fluidHasTag(fluidStateOf(world.getBlock(pos)).getType(), FluidTag::Water)) {
    const float v = static_cast<float>(world.maxLocalRawBrightness(pos)) / 15.0f;
    const float curved = v / (4.0f - 3.0f * v);
    return 10.0f + (curved + world.dimension().ambientLight * (1.0f - curved) -
                    0.5f);
  }
  return Monster::getWalkTargetValue(world, pos);
}

void Guardian::aiStep(World &world) {
  if (isAlive()) {
    if (hasActiveAttackTarget() &&
        clientSideAttackTime_ < getAttackDuration()) {
      ++clientSideAttackTime_;
    }
    if (isInWater()) {
      setAirSupply(300);
    } else if (onGround) {
      addDeltaMovement(
          {static_cast<double>((getRandom().nextFloat() * 2.0f - 1.0f) * 0.4f),
           0.5,
           static_cast<double>((getRandom().nextFloat() * 2.0f - 1.0f) *
                               0.4f)});
      yaw = getRandom().nextFloat() * 360.0f;
      onGround = false;
    }
    if (hasActiveAttackTarget()) {
      yaw = yHeadRot;
    }
  }
  Monster::aiStep(world);
}

void Guardian::travel(World &world, Vec3 input) {
  if (isInWater()) {
    moveRelative(0.1f, input);
    move(world, MoverType::Self, deltaMovement);
    deltaMovement = deltaMovement * 0.9;
    if (!isMoving() && getTarget() == nullptr) {
      deltaMovement.y -= 0.005;
    }
    return;
  }
  Monster::travel(world, input);
}

bool Guardian::hurtServer(World &world, const DamageSource &source,
                          float amount) {
#ifdef TUFF_CARPET
  if (carpet::renewableSponges && source.kind == DamageKind::LightningBolt &&
      source.directEntity && source.directEntity->typeName() == "minecraft:lightning_bolt" &&
      !isRemoved() && !dynamic_cast<ElderGuardian *>(this)) {
    auto elder = std::make_shared<ElderGuardian>();
    elder->setPos(position.x, position.y, position.z);
    elder->yaw = yaw;
    elder->pitch = pitch;
    elder->setYHeadRot(yaw);
    elder->finalizeSpawn(world, SpawnGroupData{}, EntitySpawnReason::Conversion);
    elder->setNoAi(isNoAi());
    if (customName()) {
      elder->setCustomNameComponent(customNameComponent());
      elder->setCustomNameVisible(isCustomNameVisible());
    }
    world.addEntity(std::move(elder));
    discard();
    return true;
  }
#endif
  static thread_local int thornsDepth = 0;
  if (thornsDepth == 0 && !isMoving() && source.kind != DamageKind::Magic &&
      !source.isExplosion) {
    if (auto *cause = dynamic_cast<LivingEntity *>(source.directEntity);
        cause != nullptr && cause != this) {
      ++thornsDepth;
      cause->hurtServer(
          world, DamageSource::fromKind(DamageKind::Generic, this, this), 2.0f);
      --thornsDepth;
    }
  }

  if (randomStrollGoal_ != nullptr) {
    randomStrollGoal_->trigger();
  }
  return Monster::hurtServer(world, source, amount);
}

void Guardian::syncDataFields() {
  Monster::syncDataFields();
  entityData_.set(kDataIdMoving, isMoving());
  entityData_.set(kDataIdAttackTarget, activeAttackTargetId());
}

// ===========================================================================
// ElderGuardian
// ===========================================================================

ElderGuardian::ElderGuardian(std::string_view typeId) : Guardian(typeId) {
  setPersistenceRequired();
}

void ElderGuardian::registerGoals() {
  Guardian::registerGoals();
  if (randomStrollGoal() != nullptr) {
    randomStrollGoal()->setInterval(400);
  }
}

void ElderGuardian::customServerAiStep(World &world) {
  Guardian::customServerAiStep(world);
  if ((tickCount + id) % kEffectInterval == 0) {
    constexpr double kRadiusSq = kEffectRadius * kEffectRadius;
    const MobEffectInstance miningFatigue(MobEffectId::MiningFatigue,
                                          kEffectDuration, kEffectAmplifier);
    world.forEachNonSpectatorPlayer([&](Entity &e) {
      auto *player = dynamic_cast<ServerPlayer *>(&e);
      if (!player || player->creative || player->spectator || !player->isAlive())
        return true;
      if ((player->position - position).lengthSqr() >= kRadiusSq)
        return true;
      const MobEffectInstance *existing =
          player->getEffect(MobEffectId::MiningFatigue);
      if (!existing || existing->amplifier < kEffectAmplifier ||
          (!existing->isInfiniteDuration() &&
           existing->duration <= (kEffectDisplayLimit - 1))) {
        if (player->addEffect(miningFatigue, this)) {
          if (world.observers().weatherEventObserver) {
            world.observers().weatherEventObserver(
                10, isSilent() ? 0.0f : 1.0f, true);
          }
          if (!isSilent()) {
            world.playSound("minecraft:entity.elder_guardian.curse",
                            SoundSource::Hostile, player->position, 1.0f, 1.0f);
          }
        }
      }
      return true;
    });
  }

  if (!hasHome()) {
    setHomeTo(blockPosition(), 16);
  }
}

// ===========================================================================
// Axolotl
// ===========================================================================

Axolotl::Axolotl(std::string_view typeId) : Animal(typeId) {
  entityData_.define(kDataVariantId, EntityDataSerializer::Int, 0);
  entityData_.define(kDataPlayingDeadId, EntityDataSerializer::Boolean, false);
  entityData_.define(kDataFromBucketId, EntityDataSerializer::Boolean, false);
  setAirSupply(kTotalAirSupply);
}

Axolotl::Variant Axolotl::variant() const {
  const int v = entityData_.get<int>(kDataVariantId);
  if (v < 0 || v > 4)
    return Variant::Lucy;
  return static_cast<Variant>(v);
}

void Axolotl::setVariant(Variant variant) {
  entityData_.set(kDataVariantId, static_cast<int>(variant));
}

bool Axolotl::isPlayingDead() const {
  return entityData_.get<bool>(kDataPlayingDeadId);
}

void Axolotl::setPlayingDead(bool playingDead) {
  entityData_.set(kDataPlayingDeadId, playingDead);
}

bool Axolotl::fromBucket() const {
  return entityData_.get<bool>(kDataFromBucketId);
}

void Axolotl::setFromBucket(bool fromBucket) {
  entityData_.set(kDataFromBucketId, fromBucket);
}

bool Axolotl::checkSpawnObstruction(World &world) const {
  return isSpawnUnobstructed(world);
}

std::unique_ptr<MoveControl> Axolotl::createMoveControl() {
  return std::make_unique<SmoothSwimmingMoveControl>(*this, 85, 10, 0.1f, 0.5f,
                                                     false);
}

void Axolotl::registerGoals() {
  goalSelector().addGoal(1, std::make_unique<BreedGoal>(*this, 1.0));
  goalSelector().addGoal(2, std::make_unique<MeleeAttackGoal>(*this, 1.2, true));
  goalSelector().addGoal(3, std::make_unique<RandomSwimmingGoal>(*this, 1.0, 20));
  goalSelector().addGoal(4, std::make_unique<LookAtPlayerGoal>(*this, 6.0f));
}

bool Axolotl::isFood(const ItemStack &stack) const {
  return (!stack.empty() && stack.item() &&
          stack.item()->hasTag("minecraft:axolotl_food")) ||
         stack.is(Items::TROPICAL_FISH_BUCKET);
}

std::shared_ptr<AgeableMob> Axolotl::getBreedOffspring(World &world,
                                                       const AgeableMob &partner) {
  auto baby = std::make_shared<Axolotl>();
  baby->setBaby(true);
  if (world.random.nextInt(1200) == 0) {
    baby->setVariant(Variant::Blue);
  } else {
    const auto *other = dynamic_cast<const Axolotl *>(&partner);
    baby->setVariant(
        (world.random.nextInt(2) == 0 || !other) ? variant() : other->variant());
  }
  return baby;
}

bool Axolotl::interact(World &world, ServerPlayer &player) {
  const ItemStack &held = player.getItemBySlot(EquipmentSlot::MainHand);
  if (isAlive() && !held.empty() && held.is(Items::WATER_BUCKET)) {
    auto data = nbt::Tag::makeCompound();
    entity_nbt::addTag(data, "Age", entity_nbt::intTag(3, getAge()));
    entity_nbt::addTag(data, "AgeLocked", entity_nbt::intTag(1, isAgeLocked()));
    static constexpr std::string_view variants[]{"lucy", "wild", "gold", "cyan",
                                                 "blue"};
    const int variantId = std::clamp(static_cast<int>(variant()), 0, 4);
    entity_nbt::addTag(data, "Variant", entity_nbt::intTag(3, variantId));
    ItemComponentData components;
    components.setExtra(
        ComponentId::AxolotlVariant,
        entity_nbt::strTag(variants[static_cast<std::size_t>(variantId)]));
    auto bucket = withItemComponents(ItemStack(Items::AXOLOTL_BUCKET, 1),
                                     std::move(components));
    giveAquaticMobBucket(
        world, player,
        makeAquaticMobBucket(*this, std::move(bucket), std::move(data)));
    world.playSound("minecraft:item.bucket.fill_axolotl", SoundSource::Neutral,
                    position, 1.0f, 1.0f);
    discard();
    return true;
  }
  return Animal::interact(world, player);
}

void Axolotl::usePlayerItem(World &world, ServerPlayer &player,
                            const ItemStack &held) {
  if (!held.is(Items::TROPICAL_FISH_BUCKET)) {
    Animal::usePlayerItem(world, player, held);
  } else if (!player.creative) {
    giveAquaticMobBucket(world, player, ItemStack(Items::WATER_BUCKET, 1));
  }
}

void Axolotl::serverAiStep(World &world) {
  if (isPlayingDead()) {
    navigation().stop();
    moveControl().setWait();
    setTarget(nullptr);
    setSpeed(0.0f);
    xxa = yya = zza = 0.0f;
    jumping = false;
    return;
  }
  Animal::serverAiStep(world);
}

bool Axolotl::doHurtTarget(World &world, Entity &target) {
  return !isPlayingDead() && Animal::doHurtTarget(world, target);
}

bool Axolotl::hurtServer(World &world, const DamageSource &source,
                         float damage) {
  const float currentHp = health();
  const bool shouldPlayDead =
      !isNoAi() && !isPlayingDead() && damage > 0.0f && damage < currentHp &&
      isInWater(world) &&
      (source.causingEntity != nullptr || source.directEntity != nullptr) &&
      world.random.nextInt(3) == 0 &&
      (static_cast<float>(world.random.nextInt(3)) < damage ||
       currentHp / maxHealth() < 0.5f);
  const bool hurt = Animal::hurtServer(world, source, damage);
  if (hurt && isAlive() && shouldPlayDead) {
    playDeadTicks_ = kTotalPlayDeadTime;
    setPlayingDead(true);
    navigation().stop();
    setTarget(nullptr);
    addEffect(
        MobEffectInstance{MobEffectId::Regeneration, kTotalPlayDeadTime, 0});
  }
  return hurt;
}

void Axolotl::tick(World &world) {
  // Matches Axolotl.java:183-188 & 255-265: capture air supply before
  // LivingEntity::baseTick (which refills air on land) and apply dry-out only
  // when AI is active.
  const int preTickAirSupply = airSupply();
  Animal::tick(world);
  if (!isRemoved() && !isNoAi()) {
    if (isAlive() && !(isInWater() || world.isRainingAt(blockPosition()))) {
      const int nextAir = preTickAirSupply - 1;
      setAirSupply(nextAir);
      if (nextAir <= kDrowningDamageIntervalStop) {
        setAirSupply(0);
        hurt(world, DamageKind::Drown, 2.0f);
      }
    } else if (isAlive()) {
      setAirSupply(kTotalAirSupply);
    }
  }
}

void Axolotl::aiStep(World &world) {
  if (isNoAi() || !isInWater(world)) {
    playDeadTicks_ = 0;
    setPlayingDead(false);
  } else if (playDeadTicks_ > 0) {
    --playDeadTicks_;
    if (playDeadTicks_ == 0)
      setPlayingDead(false);
  }
  Animal::aiStep(world);
}

void Axolotl::travel(World &world, Vec3 input) {
  if (isPlayingDead())
    input = {};
  if (isEffectiveAi() && isInWater()) {
    moveRelative(static_cast<float>(attributeValue(AttributeId::MovementSpeed)) *
                     0.1f,
                 input);
    move(world, MoverType::Self, deltaMovement);
    deltaMovement = deltaMovement * 0.9;
  } else {
    Animal::travel(world, input);
  }
}

SpawnGroupData Axolotl::finalizeSpawn(World &world, SpawnGroupData groupData,
                                      EntitySpawnReason reason) {
  if (reason != EntitySpawnReason::Bucket) {
    setVariant(static_cast<Variant>(world.random.nextInt(4)));
  }
  return Animal::finalizeSpawn(world, groupData, reason);
}

void Axolotl::syncDataFields() { Animal::syncDataFields(); }

void Axolotl::addAdditionalSaveData(nbt::Tag &compound) const {
  Animal::addAdditionalSaveData(compound);
  entity_nbt::addTag(compound, "Variant",
                     entity_nbt::intTag(3, static_cast<int>(variant())));
  entity_nbt::addTag(compound, "FromBucket",
                     entity_nbt::intTag(1, fromBucket() ? 1 : 0));
}

void Axolotl::readAdditionalSaveData(const nbt::Tag &compound) {
  Animal::readAdditionalSaveData(compound);
  if (auto v = entity_nbt::integerField(compound, "Variant")) {
    setVariant(static_cast<Variant>(std::clamp<int>(static_cast<int>(*v), 0, 4)));
  }
  if (auto fb = entity_nbt::integerField(compound, "FromBucket")) {
    setFromBucket(*fb != 0);
  }
}

bool Axolotl::isAllowedAdditionalSaveField(std::string_view name) const {
  return name == "Variant" || name == "FromBucket" ||
         Animal::isAllowedAdditionalSaveField(name);
}

} // namespace tuff
