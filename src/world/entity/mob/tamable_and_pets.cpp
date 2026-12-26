#include "universal_anger_goal.hpp"
#include "tuff/world/entity/mob/overworld_monsters.hpp"
#include "tuff/world/level/gameevent/game_event.hpp"
#include "tuff/world/entity/mob/tamable_and_pets.hpp"
#include "tuff/world/entity/mob/tamable_and_pets.hpp"
#include "tuff/world/entity/ai/goal/animal_goals.hpp"
#include "tuff/world/entity/ai/goal/combat_goals.hpp"
#include "tuff/world/entity/ai/goal/common_goals.hpp"
#include "tuff/world/entity/ai/goal/ranged_and_special_goals.hpp"
#include "tuff/world/entity/ai/goal/target_goals.hpp"
#include "tuff/world/entity/ai/pathfinder/walk_node_evaluator.hpp"
#include "tuff/world/entity/player.hpp"
#include "tuff/world/item/item.hpp"
#include "tuff/world/item/enchantment.hpp"
#include "tuff/world/level/world.hpp"
#include "world/entity/entity_nbt_helpers.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <memory>
#include <numbers>

namespace tuff {
namespace {

constexpr std::array<std::string_view, 16> kDyeItemNames{
    "minecraft:white_dye",      "minecraft:orange_dye",
    "minecraft:magenta_dye",    "minecraft:light_blue_dye",
    "minecraft:yellow_dye",     "minecraft:lime_dye",
    "minecraft:pink_dye",       "minecraft:gray_dye",
    "minecraft:light_gray_dye", "minecraft:cyan_dye",
    "minecraft:purple_dye",     "minecraft:blue_dye",
    "minecraft:brown_dye",      "minecraft:green_dye",
    "minecraft:red_dye",        "minecraft:black_dye",
};

constexpr std::string_view kEvilModifierId = "minecraft:evil";

std::optional<int> dyeColorIdFromItem(std::string_view itemId) {
  for (std::size_t i = 0; i < kDyeItemNames.size(); ++i) {
    if (kDyeItemNames[i] == itemId) {
      return static_cast<int>(i);
    }
  }
  return std::nullopt;
}

void consumeOneHeldItem(ServerPlayer &player, const ItemStack &held) {
  if (player.creative) {
    return;
  }
  ItemStack updated = held;
  --updated.count;
  player.setItemSlot(EquipmentSlot::MainHand,
                     updated.count > 0 ? std::move(updated) : ItemStack{});
}

bool isLeavesBlock(World &world, const BlockState &state) {
  return world.hasTag(state, BlockTag::Leaves);
}

bool isWolfPrey(const LivingEntity &target) {
  const std::string &name = target.typeName();
  return name == "minecraft:sheep" || name == "minecraft:rabbit" ||
         name == "minecraft:fox";
}

class TamableAnimalPanicGoal final : public PanicGoal {
public:
  TamableAnimalPanicGoal(TamableAnimal &mob, double speedModifier)
      : PanicGoal(mob, speedModifier), tamable_(mob) {}

  void tick(World &world) override {
    if (!tamable_.unableToMoveToOwner(world) &&
        tamable_.shouldTryTeleportToOwner(world)) {
      tamable_.tryToTeleportToOwner(world);
    }
    PanicGoal::tick(world);
  }

private:
  TamableAnimal &tamable_;
};

class WolfHurtByTargetGoal final : public HurtByTargetGoal {
public:
  explicit WolfHurtByTargetGoal(Wolf &wolf)
      : HurtByTargetGoal(wolf), wolf_(wolf) {}

  void start(World &world) override {
    HurtByTargetGoal::start(world);
    alertOthers(world);
  }

private:
  void alertOthers(World &world) {
    const auto attacker = wolf_.lastHurtByMob();
    if (!attacker) {
      return;
    }
    const double within = getFollowDistance();
    const Aabb searchBox = wolf_.boundingBox().inflate(within, 10.0, within);
    for (Entity *e : world.entitiesIn(searchBox)) {
      if (!e || e == &wolf_ || e->isRemoved() || !e->isAlive() ||
          e->isSpectator()) {
        continue;
      }
      auto *other = dynamic_cast<Wolf *>(e);
      if (!other || other->getTarget() != nullptr) {
        continue;
      }
      if (wolf_.isTame()) {
        if (!other->isTame() || wolf_.ownerUuid() != other->ownerUuid()) {
          continue;
        }
      } else if (other->isTame()) {
        continue;
      }
      if (other->typeName() == attacker->typeName() &&
          other->isOwnedBy(*attacker)) {
        continue;
      }
      other->setTarget(attacker);
    }
  }

  Wolf &wolf_;
};

class NonTameRandomTargetGoal final : public NearestAttackableTargetGoal {
public:
  NonTameRandomTargetGoal(TamableAnimal &mob, TargetClass targetClass,
                          bool mustSee,
                          TargetingConditions::Selector selector = {})
      : NearestAttackableTargetGoal(mob, targetClass, 10, mustSee, false,
                                    std::move(selector)),
        tamableMob_(mob) {}

  bool canUse(World &world) override {
    return !tamableMob_.isTame() && NearestAttackableTargetGoal::canUse(world);
  }

  bool canContinueToUse(World &world) override {
    if (tamableMob_.isTame()) {
      return false;
    }
    if (const auto t = target_.lock()) {
      return targetConditions_.test(world, &mob_, *t);
    }
    return NearestAttackableTargetGoal::canContinueToUse(world);
  }

private:
  TamableAnimal &tamableMob_;
};

class OcelotAttackGoal final : public Goal {
public:
  explicit OcelotAttackGoal(Mob &mob) : mob_(mob) {
    setFlags(Goal::Flag::Move | Goal::Flag::Look);
  }

  bool canUse(World &world) override {
    (void)world;
    const auto best = mob_.getTarget();
    if (!best) {
      return false;
    }
    target_ = best;
    return true;
  }

  bool canContinueToUse(World &world) override {
    const auto target = target_.lock();
    if (!target || !target->isAlive()) {
      return false;
    }
    if (mob_.distanceToSqr(*target) > 225.0) {
      return false;
    }
    return !mob_.navigation().isDone() || canUse(world);
  }

  void stop(World &world) override {
    (void)world;
    target_.reset();
    mob_.navigation().stop();
  }

  bool requiresUpdateEveryTick() const override { return true; }

  void tick(World &world) override {
    const auto target = target_.lock();
    if (!target) {
      return;
    }
    mob_.lookControl().setLookAt(*target, 30.0f, 30.0f);
    const double meleeRadius =
        static_cast<double>(mob_.dimensions().width) * 2.0;
    const double meleeRadiusSqr = meleeRadius * meleeRadius;
    const double distSqr = mob_.distanceToSqr(*target);
    double speedModifier = 0.8;
    if (distSqr > meleeRadiusSqr && distSqr < 16.0) {
      speedModifier = 1.33;
    } else if (distSqr < 225.0) {
      speedModifier = 0.6;
    }
    mob_.navigation().moveTo(world, *target, speedModifier);
    attackTime_ = std::max(attackTime_ - 1, 0);
    if (distSqr <= meleeRadiusSqr && attackTime_ <= 0) {
      attackTime_ = 20;
      mob_.doHurtTarget(world, *target);
    }
  }

private:
  Mob &mob_;
  std::weak_ptr<LivingEntity> target_;
  int attackTime_ = 0;
};

class CatAvoidEntityGoal final : public AvoidEntityGoal {
public:
  CatAvoidEntityGoal(Cat &cat, float maxDist, double walkSpeedModifier,
                     double sprintSpeedModifier)
      : AvoidEntityGoal(
            cat, std::initializer_list<EntityTypeId>{EntityTypeId::Player},
            maxDist, walkSpeedModifier, sprintSpeedModifier,
            [](const LivingEntity &e) {
              return e.isPlayer() && !e.isCrouching();
            }),
        cat_(cat) {}

  bool canUse(World &world) override {
    return !cat_.isTame() && AvoidEntityGoal::canUse(world);
  }

  bool canContinueToUse(World &world) override {
    return !cat_.isTame() && AvoidEntityGoal::canContinueToUse(world);
  }

private:
  Cat &cat_;
};

class CatTemptGoal final : public TemptGoal {
public:
  CatTemptGoal(Cat &cat, double speedModifier,
               std::function<bool(const ItemStack &)> items, bool canScare)
      : TemptGoal(cat, speedModifier, std::move(items), canScare), cat_(cat) {}

  bool canUse(World &world) override {
    return !cat_.isTame() && TemptGoal::canUse(world);
  }

  void tick(World &world) override {
    TemptGoal::tick(world);
    const int selectDelay = adjustedTickDelay(600);
    const int resetDelay = adjustedTickDelay(500);
    if (selectedPlayer_.expired() &&
        (selectDelay <= 0 || world.random.nextInt(selectDelay) == 0)) {
      selectedPlayer_ = player_;
    } else if (resetDelay <= 0 || world.random.nextInt(resetDelay) == 0) {
      selectedPlayer_.reset();
    }
  }

protected:
  bool canScare() const noexcept override {
    const auto selected = selectedPlayer_.lock();
    const auto current = player_.lock();
    if (selected && current && selected.get() == current.get()) {
      return false;
    }
    return TemptGoal::canScare();
  }

private:
  Cat &cat_;
  std::weak_ptr<ServerPlayer> selectedPlayer_;
};

class OcelotAvoidEntityGoal final : public AvoidEntityGoal {
public:
  OcelotAvoidEntityGoal(Ocelot &ocelot, float maxDist, double walkSpeedModifier,
                        double sprintSpeedModifier)
      : AvoidEntityGoal(
            ocelot, std::initializer_list<EntityTypeId>{EntityTypeId::Player},
            maxDist, walkSpeedModifier, sprintSpeedModifier,
            [](const LivingEntity &e) {
              return e.isPlayer() && !e.isCrouching();
            }),
        ocelot_(ocelot) {}

  bool canUse(World &world) override {
    return !ocelot_.isTrusting() && AvoidEntityGoal::canUse(world);
  }

  bool canContinueToUse(World &world) override {
    return !ocelot_.isTrusting() && AvoidEntityGoal::canContinueToUse(world);
  }

private:
  Ocelot &ocelot_;
};

class OcelotTemptGoal final : public TemptGoal {
public:
  OcelotTemptGoal(Ocelot &ocelot, double speedModifier,
                  std::function<bool(const ItemStack &)> items, bool canScare)
      : TemptGoal(ocelot, speedModifier, std::move(items), canScare),
        ocelot_(ocelot) {}

protected:
  bool canScare() const noexcept override {
    return TemptGoal::canScare() && !ocelot_.isTrusting();
  }

private:
  Ocelot &ocelot_;
};

class RabbitPanicGoal final : public PanicGoal {
public:
  RabbitPanicGoal(Rabbit &rabbit, double speedModifier)
      : PanicGoal(rabbit, speedModifier), rabbit_(rabbit) {}

  void tick(World &world) override {
    PanicGoal::tick(world);
    rabbit_.setSpeedModifier(speedModifier_);
  }

private:
  Rabbit &rabbit_;
};

class RabbitAvoidEntityGoal final : public AvoidEntityGoal {
public:
  RabbitAvoidEntityGoal(Rabbit &rabbit,
                        std::function<bool(const LivingEntity &)> predicate,
                        float maxDist, double walkSpeedModifier,
                        double sprintSpeedModifier)
      : AvoidEntityGoal(rabbit, std::move(predicate), maxDist,
                        walkSpeedModifier, sprintSpeedModifier),
        rabbit_(rabbit) {}
  RabbitAvoidEntityGoal(Rabbit &rabbit,
                        std::initializer_list<EntityTypeId> targetTypes,
                        float maxDist, double walkSpeedModifier,
                        double sprintSpeedModifier)
      : AvoidEntityGoal(rabbit, targetTypes, maxDist, walkSpeedModifier,
                        sprintSpeedModifier),
        rabbit_(rabbit) {}

  bool canUse(World &world) override {
    return rabbit_.rabbitVariant() != Rabbit::kVariantEvil &&
           AvoidEntityGoal::canUse(world);
  }

private:
  Rabbit &rabbit_;
};

} // namespace

// ===========================================================================
// TamableAnimal
// ===========================================================================

TamableAnimal::TamableAnimal(std::string_view typeId) : Animal(typeId) {
  entityData_.define(kDataFlagsId, EntityDataSerializer::Byte, std::int8_t{0});
  entityData_.define(kDataOwnerUuidId,
                     EntityDataSerializer::OptionalLivingEntityReference,
                     std::optional<EntityUuid>{});
}

bool TamableAnimal::isTame() const {
  return (entityData_.get<std::int8_t>(kDataFlagsId) & kFlagTamed) != 0;
}

void TamableAnimal::setTame(bool tame, bool applySideEffects) {
  const std::int8_t current = entityData_.get<std::int8_t>(kDataFlagsId);
  const std::int8_t next =
      tame ? static_cast<std::int8_t>(current | kFlagTamed)
           : static_cast<std::int8_t>(current & ~kFlagTamed);
  entityData_.set(kDataFlagsId, next);
  if (applySideEffects) {
    applyTamingSideEffects();
  }
}

bool TamableAnimal::isInSittingPose() const {
  return (entityData_.get<std::int8_t>(kDataFlagsId) & kFlagSitting) != 0;
}

void TamableAnimal::setInSittingPose(bool sitting) {
  const std::int8_t current = entityData_.get<std::int8_t>(kDataFlagsId);
  const std::int8_t next =
      sitting ? static_cast<std::int8_t>(current | kFlagSitting)
              : static_cast<std::int8_t>(current & ~kFlagSitting);
  entityData_.set(kDataFlagsId, next);
}

void TamableAnimal::setOwnerUuid(std::optional<EntityUuid> uuid) {
  ownerUuid_ = std::move(uuid);
  entityData_.set(kDataOwnerUuidId, ownerUuid_);
}

void TamableAnimal::setOwner(const LivingEntity *owner) {
  if (owner) {
    setOwnerUuid(owner->uuid);
  } else {
    setOwnerUuid(std::nullopt);
  }
}

void TamableAnimal::tame(const ServerPlayer &player) {
  setTame(true, true);
  setOwnerUuid(player.uuid);
}

std::shared_ptr<LivingEntity> TamableAnimal::getOwner(World &world) const {
  if (!ownerUuid_.has_value()) {
    return nullptr;
  }
  for (const auto &entity : world.entities) {
    if (!entity || entity->isRemoved() || !entity->isLiving()) {
      continue;
    }
    if (entity->uuid == *ownerUuid_) {
      return std::dynamic_pointer_cast<LivingEntity>(entity);
    }
  }
  return nullptr;
}

bool TamableAnimal::isOwnedBy(const LivingEntity &entity) const {
  return ownerUuid_.has_value() && entity.uuid == *ownerUuid_;
}

bool TamableAnimal::canAttack(World &world, const LivingEntity &target) const {
  if (isOwnedBy(target)) {
    return false;
  }
  return Animal::canAttack(world, target);
}

bool TamableAnimal::canAttack(const LivingEntity &target) const {
  if (isOwnedBy(target)) {
    return false;
  }
  return Animal::canAttack(target);
}

bool TamableAnimal::unableToMoveToOwner(World &world) const {
  if (isOrderedToSit() || isPassenger() || isLeashed()) {
    return true;
  }
  const auto owner = getOwner(world);
  return owner != nullptr && owner->isSpectator();
}

bool TamableAnimal::shouldTryTeleportToOwner(World &world) const {
  const auto owner = getOwner(world);
  return owner != nullptr &&
         distanceToSqr(*owner) >= static_cast<double>(kTeleportWhenDistanceIsSq);
}

void TamableAnimal::tryToTeleportToOwner(World &world) {
  const auto owner = getOwner(world);
  if (!owner) {
    return;
  }
  const Pos targetPos = owner->blockPosition();
  for (int attempt = 0; attempt < 10; ++attempt) {
    const int xd = world.random.nextInt(7) - 3;
    const int zd = world.random.nextInt(7) - 3;
    if (std::abs(xd) >= 2 || std::abs(zd) >= 2) {
      const int yd = world.random.nextInt(3) - 1;
      if (maybeTeleportTo(world, targetPos.x + xd, targetPos.y + yd,
                          targetPos.z + zd)) {
        return;
      }
    }
  }
}

bool TamableAnimal::maybeTeleportTo(World &world, int x, int y, int z) {
  if (!canTeleportTo(world, Pos{x, y, z})) {
    return false;
  }
  snapToMob(*this, static_cast<double>(x) + 0.5, static_cast<double>(y),
            static_cast<double>(z) + 0.5, yaw);
  navigation().stop();
  return true;
}

bool TamableAnimal::canTeleportTo(World &world, Pos pos) const {
  if (WalkNodeEvaluator::getPathTypeStatic(world, *this, pos) !=
      PathType::WALKABLE) {
    return false;
  }
  const BlockState below = world.getBlock(pos.relative(Direction::Down));
  if (!canFlyToOwner() && isLeavesBlock(world, below)) {
    return false;
  }
  const Pos cur = blockPosition();
  const Vec3 delta{static_cast<double>(pos.x - cur.x),
                   static_cast<double>(pos.y - cur.y),
                   static_cast<double>(pos.z - cur.z)};
  return world.noCollision(this, boundingBox().move(delta));
}

void TamableAnimal::feed(ServerPlayer &player, const ItemStack &stack,
                         float healingFactor, float defaultHeal) {
  const Item *item = stack.item();
  const float amount = (item != nullptr && item->isFood())
                           ? healingFactor * static_cast<float>(item->nutrition())
                           : defaultHeal;
  consumeOneHeldItem(player, stack);
  heal(amount);
}

void TamableAnimal::syncDataFields() {
  Animal::syncDataFields();
  entityData_.set(kDataOwnerUuidId, ownerUuid_);
}

bool TamableAnimal::isAllowedAdditionalSaveField(std::string_view name) const {
  return name == "Owner" || name == "Sitting" ||
         Animal::isAllowedAdditionalSaveField(name);
}

void TamableAnimal::addAdditionalSaveData(nbt::Tag &compound) const {
  Animal::addAdditionalSaveData(compound);
  if (ownerUuid_.has_value()) {
    const auto &u = *ownerUuid_;
    entity_nbt::addTag(compound, "Owner",
                       entity_nbt::makeIntArray({u[0], u[1], u[2], u[3]}));
  }
  entity_nbt::addTag(compound, "Sitting",
                     entity_nbt::intTag(1, orderedToSit_ ? 1 : 0));
}

void TamableAnimal::readAdditionalSaveData(const nbt::Tag &compound) {
  Animal::readAdditionalSaveData(compound);
  const nbt::Tag *ownerTag = entity_nbt::field(compound, "Owner");
  if (ownerTag && ownerTag->isIntArray() && ownerTag->asInts().size() == 4) {
    const auto &ints = ownerTag->asInts();
    setOwnerUuid(EntityUuid{ints[0], ints[1], ints[2], ints[3]});
    setTame(true, false);
  } else {
    setOwnerUuid(std::nullopt);
    setTame(false, true);
  }
  if (auto sit = entity_nbt::integerField(compound, "Sitting")) {
    orderedToSit_ = (*sit != 0);
  } else {
    orderedToSit_ = false;
  }
  setInSittingPose(orderedToSit_);
}

// ===========================================================================
// Shared Tame Goals
// ===========================================================================

SitWhenOrderedToGoal::SitWhenOrderedToGoal(TamableAnimal &mob) : mob_(mob) {
  setFlags(Goal::Flag::Jump | Goal::Flag::Move);
}

bool SitWhenOrderedToGoal::canContinueToUse(World &world) {
  (void)world;
  return mob_.isOrderedToSit();
}

bool SitWhenOrderedToGoal::canUse(World &world) {
  const bool ordered = mob_.isOrderedToSit();
  if (!ordered && !mob_.isTame()) {
    return false;
  }
  if (mob_.isInWater() || !mob_.onGround) {
    return false;
  }
  const auto owner = mob_.getOwner(world);
  if (!owner) {
    return true;
  }
  if (mob_.distanceToSqr(*owner) < 144.0 &&
      owner->lastHurtByMob() != nullptr) {
    return false;
  }
  return ordered;
}

void SitWhenOrderedToGoal::start(World &world) {
  (void)world;
  mob_.navigation().stop();
  mob_.setInSittingPose(true);
}

void SitWhenOrderedToGoal::stop(World &world) {
  (void)world;
  mob_.setInSittingPose(false);
}

FollowOwnerGoal::FollowOwnerGoal(TamableAnimal &tamable, double speedModifier,
                                 float startDistance, float stopDistance)
    : tamable_(tamable), speedModifier_(speedModifier),
      startDistance_(startDistance), stopDistance_(stopDistance) {
  setFlags(Goal::Flag::Move | Goal::Flag::Look);
}

bool FollowOwnerGoal::canUse(World &world) {
  const auto owner = tamable_.getOwner(world);
  if (!owner) {
    return false;
  }
  if (tamable_.unableToMoveToOwner(world)) {
    return false;
  }
  if (tamable_.distanceToSqr(*owner) <
      static_cast<double>(startDistance_ * startDistance_)) {
    return false;
  }
  owner_ = owner;
  return true;
}

bool FollowOwnerGoal::canContinueToUse(World &world) {
  const auto owner = owner_.lock();
  if (!owner || !owner->isAlive() || tamable_.navigation().isDone()) {
    return false;
  }
  if (tamable_.unableToMoveToOwner(world)) {
    return false;
  }
  return tamable_.distanceToSqr(*owner) >
         static_cast<double>(stopDistance_ * stopDistance_);
}

void FollowOwnerGoal::start(World &world) {
  (void)world;
  timeToRecalcPath_ = 0;
  oldWaterCost_ = tamable_.getPathfindingMalus(PathType::WATER);
  tamable_.setPathfindingMalus(PathType::WATER, 0.0f);
}

void FollowOwnerGoal::stop(World &world) {
  (void)world;
  owner_.reset();
  tamable_.navigation().stop();
  tamable_.setPathfindingMalus(PathType::WATER, oldWaterCost_);
}

void FollowOwnerGoal::tick(World &world) {
  const auto owner = owner_.lock();
  if (!owner || !owner->isAlive()) {
    return;
  }
  const bool isOwnerFarAway = tamable_.shouldTryTeleportToOwner(world);
  if (!isOwnerFarAway) {
    tamable_.lookControl().setLookAt(
        *owner, 10.0f, static_cast<float>(tamable_.getMaxHeadXRot()));
  }
  if (--timeToRecalcPath_ <= 0) {
    timeToRecalcPath_ = adjustedTickDelay(10);
    if (isOwnerFarAway) {
      tamable_.tryToTeleportToOwner(world);
    } else {
      tamable_.navigation().moveTo(world, *owner, speedModifier_);
    }
  }
}

OwnerHurtByTargetGoal::OwnerHurtByTargetGoal(TamableAnimal &tameAnimal)
    : TargetGoal(tameAnimal, false), tameAnimal_(tameAnimal) {
  setFlags(Goal::Flag::Target);
}

bool OwnerHurtByTargetGoal::canUse(World &world) {
  if (!tameAnimal_.isTame() || tameAnimal_.isOrderedToSit()) {
    return false;
  }
  const auto owner = tameAnimal_.getOwner(world);
  if (!owner) {
    return false;
  }
  const auto lastHurtBy = owner->lastHurtByMob();
  const int ts = owner->lastHurtByMobTimestamp();
  if (ts == timestamp_ || !lastHurtBy) {
    return false;
  }
  if (!canAttack(world, lastHurtBy.get(), TargetingConditions::forCombat()) ||
      !tameAnimal_.wantsToAttack(*lastHurtBy, *owner)) {
    return false;
  }
  ownerLastHurtBy_ = lastHurtBy;
  return true;
}

void OwnerHurtByTargetGoal::start(World &world) {
  const auto target = ownerLastHurtBy_.lock();
  mob_.setTarget(target);
  targetMob_ = target;
  if (const auto owner = tameAnimal_.getOwner(world)) {
    timestamp_ = owner->lastHurtByMobTimestamp();
  }
  TargetGoal::start(world);
}

OwnerHurtTargetGoal::OwnerHurtTargetGoal(TamableAnimal &tameAnimal)
    : TargetGoal(tameAnimal, false), tameAnimal_(tameAnimal) {
  setFlags(Goal::Flag::Target);
}

bool OwnerHurtTargetGoal::canUse(World &world) {
  if (!tameAnimal_.isTame() || tameAnimal_.isOrderedToSit()) {
    return false;
  }
  const auto owner = tameAnimal_.getOwner(world);
  if (!owner) {
    return false;
  }
  const double range = getFollowDistance();
  const Aabb searchBox = owner->boundingBox().inflate(range, 8.0, range);
  const TargetingConditions cond = TargetingConditions::forCombat()
                                       .ignoreLineOfSight()
                                       .ignoreInvisibilityTesting();

  std::shared_ptr<LivingEntity> bestTarget;
  int bestTimestamp = -1;
  for (Entity *e : world.entitiesIn(searchBox)) {
    if (!e || e == &tameAnimal_ || e == owner.get() || e->isRemoved() ||
        !e->isLiving() || !e->isAlive()) {
      continue;
    }
    auto *living = static_cast<LivingEntity *>(e);
    const auto hurtBy = living->lastHurtByMob();
    if (!hurtBy || hurtBy.get() != owner.get()) {
      continue;
    }
    const int ts = living->lastHurtByMobTimestamp();
    if (living->id == lastTargetId_ && ts == timestamp_) {
      continue;
    }
    if (!canAttack(world, living, cond) ||
        !tameAnimal_.wantsToAttack(*living, *owner)) {
      continue;
    }
    if (!bestTarget || ts > bestTimestamp) {
      if (auto shared = std::dynamic_pointer_cast<LivingEntity>(
              living->weak_from_this().lock())) {
        bestTarget = std::move(shared);
        bestTimestamp = ts;
      }
    }
  }

  if (!bestTarget) {
    if (const auto *ownerMob = dynamic_cast<const Mob *>(owner.get())) {
      if (auto ownerTarget = ownerMob->getTarget()) {
        if (canAttack(world, ownerTarget.get(), cond) &&
            tameAnimal_.wantsToAttack(*ownerTarget, *owner)) {
          bestTarget = std::move(ownerTarget);
          bestTimestamp = owner->tickCount;
        }
      }
    }
  }

  if (!bestTarget) {
    return false;
  }
  ownerLastHurt_ = bestTarget;
  pendingTimestamp_ = bestTimestamp;
  return true;
}

void OwnerHurtTargetGoal::start(World &world) {
  const auto target = ownerLastHurt_.lock();
  mob_.setTarget(target);
  targetMob_ = target;
  timestamp_ = pendingTimestamp_;
  lastTargetId_ = target ? target->id : 0;
  TargetGoal::start(world);
}

// ===========================================================================
// BegGoal
// ===========================================================================

BegGoal::BegGoal(Wolf &wolf, float lookDistance)
    : wolf_(wolf), lookDistance_(lookDistance) {
  setFlags(Goal::Flag::Look);
}

bool BegGoal::playerHoldingInteresting(const ServerPlayer &player) const {
  for (const EquipmentSlot slot :
       {EquipmentSlot::MainHand, EquipmentSlot::OffHand}) {
    const ItemStack &stack = player.getItemBySlot(slot);
    if (!stack.empty() &&
        (stack.is(Items::BONE) || wolf_.isFood(stack))) {
      return true;
    }
  }
  return false;
}

bool BegGoal::canUse(World &world) {
  double bestDistSqr = static_cast<double>(lookDistance_ * lookDistance_);
  std::shared_ptr<ServerPlayer> best;
  world.forEachNonSpectatorPlayerInRadius(
      wolf_.position, static_cast<double>(lookDistance_), [&](Entity &e) {
        auto *sp = dynamic_cast<ServerPlayer *>(&e);
        if (!sp || sp->isRemoved() || !sp->isAlive() || sp->spectator) {
          return;
        }
        const double dSqr = wolf_.distanceToSqr(*sp);
        if (dSqr <= bestDistSqr) {
          if (auto shared = std::dynamic_pointer_cast<ServerPlayer>(
                  sp->weak_from_this().lock())) {
            bestDistSqr = dSqr;
            best = std::move(shared);
          }
        }
      });
  if (!best || !playerHoldingInteresting(*best)) {
    player_.reset();
    return false;
  }
  player_ = best;
  return true;
}

bool BegGoal::canContinueToUse(World &world) {
  (void)world;
  const auto p = player_.lock();
  if (!p || !p->isAlive()) {
    return false;
  }
  if (wolf_.distanceToSqr(*p) >
      static_cast<double>(lookDistance_ * lookDistance_)) {
    return false;
  }
  return lookTime_ > 0 && playerHoldingInteresting(*p);
}

void BegGoal::start(World &world) {
  wolf_.setIsInterested(true);
  lookTime_ = adjustedTickDelay(40 + world.random.nextInt(40));
}

void BegGoal::stop(World &world) {
  (void)world;
  wolf_.setIsInterested(false);
  player_.reset();
}

void BegGoal::tick(World &world) {
  (void)world;
  if (const auto p = player_.lock()) {
    wolf_.lookControl().setLookAt(p->position.x, p->eyePosition().y,
                                  p->position.z, 10.0f,
                                  static_cast<float>(wolf_.getMaxHeadXRot()));
  }
  --lookTime_;
}

// ===========================================================================
// Wolf
// ===========================================================================

Wolf::Wolf(std::string_view typeId) : TamableAnimal(typeId) {
  entityData_.define(kDataVariantId, EntityDataSerializer::WolfVariant, int{0});
  entityData_.define(kDataSoundVariantId,
                     EntityDataSerializer::WolfSoundVariant, int{0});
  entityData_.define(kDataInterestedId, EntityDataSerializer::Boolean, false);
  entityData_.define(kDataCollarColor, EntityDataSerializer::Int,
                     kDefaultCollarColor);
  entityData_.define(kDataAngerEndTime, EntityDataSerializer::Long,
                     std::int64_t{-1});
  setTame(false, false);
  setPathfindingMalus(PathType::POWDER_SNOW, -1.0f);
  setPathfindingMalus(PathType::ON_TOP_OF_POWDER_SNOW, -1.0f);
}

void Wolf::registerGoals() {
  goalSelector().addGoal(1, std::make_unique<FloatGoal>(*this));
  goalSelector().addGoal(1, std::make_unique<TamableAnimalPanicGoal>(*this, 1.5));
  goalSelector().addGoal(2, std::make_unique<SitWhenOrderedToGoal>(*this));
  goalSelector().addGoal(4, std::make_unique<LeapAtTargetGoal>(*this, 0.4f));
  goalSelector().addGoal(5, std::make_unique<MeleeAttackGoal>(*this, 1.0, true));
  goalSelector().addGoal(
      6, std::make_unique<FollowOwnerGoal>(*this, 1.0, 10.0f, 2.0f));
  goalSelector().addGoal(7, std::make_unique<BreedGoal>(*this, 1.0));
  goalSelector().addGoal(
      8, std::make_unique<WaterAvoidingRandomStrollGoal>(*this, 1.0));
  goalSelector().addGoal(9, std::make_unique<BegGoal>(*this, 8.0f));
  goalSelector().addGoal(10, std::make_unique<LookAtPlayerGoal>(*this, 8.0f));
  goalSelector().addGoal(10, std::make_unique<RandomLookAroundGoal>(*this));

  targetSelector().addGoal(1, std::make_unique<OwnerHurtByTargetGoal>(*this));
  targetSelector().addGoal(2, std::make_unique<OwnerHurtTargetGoal>(*this));
  targetSelector().addGoal(3, std::make_unique<WolfHurtByTargetGoal>(*this));
  targetSelector().addGoal(
      4, std::make_unique<NearestAttackableTargetGoal>(
             *this, NearestAttackableTargetGoal::TargetClass::Player, 10, true,
             false, [this](const LivingEntity &target, World &world) {
               return anger_.isAngryAt(target, world);
             }));
  targetSelector().addGoal(
      5, std::make_unique<NonTameRandomTargetGoal>(
             *this, NearestAttackableTargetGoal::TargetClass::Living, false,
             [](const LivingEntity &target, World &) {
               return isWolfPrey(target);
             }));
  targetSelector().addGoal(
      7, std::make_unique<NearestAttackableTargetGoal>(
             *this, NearestAttackableTargetGoal::TargetClass::Living, 10, false,
             false, [](const LivingEntity &target, World &) {
               return dynamic_cast<const AbstractSkeleton *>(&target) != nullptr;
             }));
  targetSelector().addGoal(
      8, std::make_unique<ResetUniversalAngerGoal<Wolf>>(*this, true));
}

bool Wolf::isInterested() const {
  return entityData_.get<bool>(kDataInterestedId);
}

void Wolf::setIsInterested(bool value) {
  entityData_.set(kDataInterestedId, value);
}

int Wolf::collarColor() const {
  return entityData_.get<int>(kDataCollarColor);
}

void Wolf::setCollarColor(int colorId) {
  entityData_.set(kDataCollarColor, std::clamp(colorId, 0, 15));
}

int Wolf::getMaxHeadXRot() const {
  return isInSittingPose() ? 20 : TamableAnimal::getMaxHeadXRot();
}

bool Wolf::requiresCustomPersistence() const {
  return isTame() || TamableAnimal::requiresCustomPersistence();
}

void Wolf::applyTamingSideEffects() {
  if (isTame()) {
    attributes_.setBaseValue(AttributeId::MaxHealth, 40.0);
    attributes_.setBaseValue(AttributeId::AttackDamage, 4.0);
    refreshDirtyAttributes();
    setHealth(40.0f);
  } else {
    attributes_.setBaseValue(AttributeId::MaxHealth, 8.0);
    refreshDirtyAttributes();
  }
}

void Wolf::onAddedToWorld(World &world) {
  TamableAnimal::onAddedToWorld(world);
  anger_.resolveClock(world);
  entityData_.set(kDataAngerEndTime, anger_.angerEndTime());
}

void Wolf::aiStep(World &world) {
  TamableAnimal::aiStep(world);
  if (isWet_ && !isShaking_ && !navigation().isInProgress() && onGround) {
    isShaking_ = true;
    shakeAnim_ = 0.0f;
    shakeAnimO_ = 0.0f;
    world.broadcastEntityEvent(*this, EntityEvent::ShakeWetness);
  }
  anger_.updatePersistentAnger(*this, world, true);
  entityData_.set(kDataAngerEndTime, anger_.angerEndTime());
}

void Wolf::tick(World &world) {
  TamableAnimal::tick(world);
  if (isAlive()) {
    const Pos bp = blockPosition();
    const bool inWaterOrRain =
        isInWater(world) ||
        (world.isRainingAt(bp) && !world.getBlock(bp).is(Blocks::BUBBLE_COLUMN));
    if (inWaterOrRain) {
      isWet_ = true;
      if (isShaking_) {
        world.broadcastEntityEvent(*this, EntityEvent::CancelShakeWetness);
        cancelShake();
      }
    } else if ((isWet_ || isShaking_) && isShaking_) {
      if (shakeAnim_ == 0.0f) {
        world.playSound("minecraft:entity.wolf.shake", SoundSource::Neutral,
                        position, 0.4f,
                        (world.random.nextFloat() - world.random.nextFloat()) *
                                0.2f +
                            1.0f);
        world.gameEvent(GameEventId::EntityAction, position,
                        GameEventContext::of(this));
      }
      shakeAnimO_ = shakeAnim_;
      shakeAnim_ += 0.05f;
      if (shakeAnimO_ >= 2.0f) {
        isWet_ = false;
        isShaking_ = false;
        shakeAnimO_ = 0.0f;
        shakeAnim_ = 0.0f;
      }
    }
  }
}

bool Wolf::hurtServer(World &world, const DamageSource &source, float amount) {
  if (isDeadOrDying()) {
    return false;
  }
  setOrderedToSit(false);
  return TamableAnimal::hurtServer(world, source, amount);
}

void Wolf::actuallyHurt(World &world, const DamageSource &source,
                        float damage) {
  ItemStack armor = getItemBySlot(EquipmentSlot::Body);
  bool bypass = source.bypassesInvulnerability;
  switch (source.kind) {
  case DamageKind::FellOutOfWorld:
  case DamageKind::GenericKill:
  case DamageKind::Cramming:
  case DamageKind::Drown:
  case DamageKind::DryOut:
  case DamageKind::Freeze:
  case DamageKind::InWall:
  case DamageKind::IndirectMagic:
  case DamageKind::Magic:
  case DamageKind::OutOfBorder:
  case DamageKind::Starve:
  case DamageKind::Thorns:
  case DamageKind::Wither:
    bypass = true;
    break;
  default:
    break;
  }
  if (!armor.is(Items::WOLF_ARMOR) || bypass) {
    TamableAnimal::actuallyHurt(world, source, damage);
    return;
  }
  if (damage > 0.0f) {
    const int wear = static_cast<int>(
        std::min(std::ceil(damage), static_cast<float>(armor.maxDamage())));
    const auto crackiness = [](const ItemStack &stack) {
      const float remaining =
          1.0f - static_cast<float>(stack.damageValue()) /
                     static_cast<float>(std::max(1, stack.maxDamage()));
      if (stack.empty() || remaining >= 0.95f)
        return 0;
      if (remaining >= 0.69f)
        return 1;
      return remaining >= 0.32f ? 2 : 3;
    };
    const int before = crackiness(armor);
    if (armor.hurtAndBreak(wear, false, &world.random))
      world.broadcastEntityEvent(
          *this, entityEventForEquipmentBreak(EquipmentSlot::Body));
    if (crackiness(armor) != before) {
      world.playEntitySound("minecraft:item.wolf_armor.crack",
                            SoundSource::Neutral, *this, 1.0f, 1.0f);
    }
    setItemSlot(EquipmentSlot::Body, std::move(armor));
  }
}

bool Wolf::isFood(const ItemStack &stack) const {
  if (stack.empty()) {
    return false;
  }
  const Item *item = stack.item();
  return item != nullptr && item->hasTag("minecraft:wolf_food");
}

bool Wolf::interact(World &world, ServerPlayer &player) {
  const ItemStack &held = player.getItemBySlot(EquipmentSlot::MainHand);
  if (isTame()) {
    if (isFood(held) && health() < maxHealth()) {
      feed(player, held, 2.0f, 2.0f);
      return true;
    }
    if (isOwnedBy(player)) {
      const ItemStack armor = getItemBySlot(EquipmentSlot::Body);
      if (!isBaby() && armor.empty() && held.is(Items::WOLF_ARMOR)) {
        ItemStack equipped = held;
        equipped.count = 1;
        setItemSlot(EquipmentSlot::Body, std::move(equipped));
        consumeOneHeldItem(player, held);
        return true;
      }
      if (armor.is(Items::WOLF_ARMOR) && held.is(Items::SHEARS) &&
          (player.creative || !EnchantmentHelper::hasBindingCurse(armor))) {
        ItemStack shears = held;
        if (shears.hurtAndBreak(1, player.creative, &world.random))
          player.broadcastBreakEvent(world, EquipmentSlot::MainHand);
        player.setItemSlot(EquipmentSlot::MainHand, std::move(shears));
        setItemSlot(EquipmentSlot::Body, {});
        spawnAtLocation(world, armor);
        world.playEntitySound("minecraft:item.wolf_armor.unequip",
                              SoundSource::Neutral, *this, 1.0f, 1.0f);
        return true;
      }
      if (isInSittingPose() && armor.is(Items::WOLF_ARMOR) &&
          armor.isDamaged() && held.is(Items::ARMADILLO_SCUTE)) {
        setItemSlot(
            EquipmentSlot::Body,
            withItemDamage(armor, std::max(0, armor.damageValue() -
                                                  armor.maxDamage() / 8)));
        consumeOneHeldItem(player, held);
        world.playEntitySound("minecraft:item.wolf_armor.repair",
                              SoundSource::Neutral, *this, 1.0f, 1.0f);
        return true;
      }
      if (!held.empty()) {
        if (const auto dye = dyeColorIdFromItem(held.id());
            dye.has_value() && *dye != collarColor()) {
          setCollarColor(*dye);
          consumeOneHeldItem(player, held);
          return true;
        }
      }
      const bool parentResult = TamableAnimal::interact(world, player);
      if (!parentResult) {
        setOrderedToSit(!isOrderedToSit());
        jumping = false;
        navigation().stop();
        setTarget(nullptr);
        return true;
      }
      return parentResult;
    }
  } else if (!held.empty() && held.is(Items::BONE) && !anger_.isAngry(world)) {
    consumeOneHeldItem(player, held);
    if (world.random.nextInt(3) == 0) {
      tame(player);
      navigation().stop();
      setTarget(nullptr);
      setOrderedToSit(true);
      world.broadcastEntityEvent(*this, EntityEvent::TamingSucceeded);
    } else {
      world.broadcastEntityEvent(*this, EntityEvent::TamingFailed);
    }
    return true;
  }
  return TamableAnimal::interact(world, player);
}

bool Wolf::canMate(const Animal &other) const {
  if (&other == this || !isTame()) {
    return false;
  }
  const auto *partnerWolf = dynamic_cast<const Wolf *>(&other);
  if (!partnerWolf || !partnerWolf->isTame() ||
      partnerWolf->isInSittingPose()) {
    return false;
  }
  return isInLove() && partnerWolf->isInLove();
}

std::shared_ptr<AgeableMob>
Wolf::getBreedOffspring(World &world, const AgeableMob &partner) {
  auto baby = std::dynamic_pointer_cast<Wolf>(createMob(world, "minecraft:wolf"));
  if (!baby) {
    return nullptr;
  }
  baby->setSpawnReason(EntitySpawnReason::Breeding);
  if (isTame()) {
    baby->setOwnerUuid(ownerUuid_);
    baby->setTame(true, true);
    if (const auto *partnerWolf = dynamic_cast<const Wolf *>(&partner)) {
      baby->setCollarColor(world.random.nextInt(2) == 0
                               ? collarColor()
                               : partnerWolf->collarColor());
    } else {
      baby->setCollarColor(collarColor());
    }
  }
  return baby;
}

bool Wolf::wantsToAttack(const LivingEntity &target,
                         const LivingEntity &owner) const {
  if (target.typeName() == "minecraft:creeper" ||
      target.typeName() == "minecraft:ghast" ||
      target.typeName() == "minecraft:armor_stand") {
    return false;
  }
  if (const auto *wolfTarget = dynamic_cast<const Wolf *>(&target)) {
    return !wolfTarget->isTame() || !wolfTarget->isOwnedBy(owner);
  }
  if (const auto *tamableTarget =
          dynamic_cast<const TamableAnimal *>(&target)) {
    if (tamableTarget->isTame()) {
      return false;
    }
  }
  return true;
}

void Wolf::syncDataFields() {
  TamableAnimal::syncDataFields();
  entityData_.set(kDataCollarColor, collarColor());
}

bool Wolf::isAllowedAdditionalSaveField(std::string_view name) const {
  return name == "CollarColor" || name == "AngerTime" || name == "AngryAt" ||
         name == "anger_end_time" || name == "angry_at" ||
         TamableAnimal::isAllowedAdditionalSaveField(name);
}

void Wolf::addAdditionalSaveData(nbt::Tag &compound) const {
  TamableAnimal::addAdditionalSaveData(compound);
  entity_nbt::addTag(
      compound, "CollarColor",
      entity_nbt::intTag(1, static_cast<std::int8_t>(collarColor())));
  anger_.addPersistentAngerSaveData(compound);
}

void Wolf::readAdditionalSaveData(const nbt::Tag &compound) {
  TamableAnimal::readAdditionalSaveData(compound);
  if (isTame()) {
    attributes_.setBaseValue(AttributeId::MaxHealth, 40.0);
    attributes_.setBaseValue(AttributeId::AttackDamage, 4.0);
    refreshDirtyAttributes();
    if (auto h = entity_nbt::realField(compound, "Health")) {
      setHealth(static_cast<float>(*h));
    }
  }
  if (auto color = entity_nbt::integerField(compound, "CollarColor")) {
    setCollarColor(static_cast<int>(*color));
  } else {
    setCollarColor(kDefaultCollarColor);
  }
  anger_.readPersistentAngerSaveData(nullptr, compound);
}

// ===========================================================================
// Cat
// ===========================================================================

Cat::Cat(std::string_view typeId) : TamableAnimal(typeId) {
  entityData_.define(kDataVariantId, EntityDataSerializer::CatVariant, int{0});
  entityData_.define(kDataSoundVariantId,
                     EntityDataSerializer::CatSoundVariant, int{0});
  entityData_.define(kDataIsLyingId, EntityDataSerializer::Boolean, false);
  entityData_.define(kDataRelaxStateOneId, EntityDataSerializer::Boolean,
                     false);
  entityData_.define(kDataCollarColor, EntityDataSerializer::Int,
                     kDefaultCollarColor);
}

void Cat::registerGoals() {
  goalSelector().addGoal(1, std::make_unique<FloatGoal>(*this));
  goalSelector().addGoal(1, std::make_unique<TamableAnimalPanicGoal>(*this, 1.5));
  goalSelector().addGoal(2, std::make_unique<SitWhenOrderedToGoal>(*this));
  goalSelector().addGoal(
      3, std::make_unique<CatTemptGoal>(
             *this, 0.6, [this](const ItemStack &s) { return isFood(s); },
             true));
  goalSelector().addGoal(
      4, std::make_unique<CatAvoidEntityGoal>(*this, 16.0f, 0.8, 1.33));
  goalSelector().addGoal(
      6, std::make_unique<FollowOwnerGoal>(*this, 1.0, 10.0f, 5.0f));
  goalSelector().addGoal(7, std::make_unique<LeapAtTargetGoal>(*this, 0.3f));
  goalSelector().addGoal(7, std::make_unique<OcelotAttackGoal>(*this));
  goalSelector().addGoal(8, std::make_unique<BreedGoal>(*this, 0.8));
  goalSelector().addGoal(9, std::make_unique<WaterAvoidingRandomStrollGoal>(
                                *this, 0.8, 1.0000001e-5f));
  goalSelector().addGoal(10, std::make_unique<LookAtPlayerGoal>(*this, 10.0f));

  targetSelector().addGoal(
      1, std::make_unique<NonTameRandomTargetGoal>(
             *this, NearestAttackableTargetGoal::TargetClass::Living, false,
             [](const LivingEntity &target, World &) {
               return target.typeName() == "minecraft:rabbit";
             }));
}

bool Cat::isLying() const { return entityData_.get<bool>(kDataIsLyingId); }

void Cat::setLying(bool value) { entityData_.set(kDataIsLyingId, value); }

int Cat::collarColor() const { return entityData_.get<int>(kDataCollarColor); }

void Cat::setCollarColor(int colorId) {
  entityData_.set(kDataCollarColor, std::clamp(colorId, 0, 15));
}

bool Cat::causeFallDamage(World &world, double distance, float damageMultiplier,
                          DamageKind kind) {
  (void)world;
  (void)distance;
  (void)damageMultiplier;
  (void)kind;
  return false;
}

bool Cat::removeWhenFarAway(double distSqr) const {
  (void)distSqr;
  return !isTame() && tickCount > 2400;
}

void Cat::customServerAiStep(World &world) {
  (void)world;
  if (moveControl().hasWanted()) {
    const double speed = moveControl().getSpeedModifier();
    if (speed == 0.6) {
      setPose(Pose::Crouching);
      setSprinting(false);
    } else if (speed == 1.33) {
      setPose(Pose::Standing);
      setSprinting(true);
    } else {
      setPose(Pose::Standing);
      setSprinting(false);
    }
  } else {
    setPose(Pose::Standing);
    setSprinting(false);
  }
}

bool Cat::isFood(const ItemStack &stack) const {
  if (stack.empty()) {
    return false;
  }
  const Item *item = stack.item();
  return item != nullptr && item->hasTag("minecraft:cat_food");
}

bool Cat::interact(World &world, ServerPlayer &player) {
  const ItemStack &held = player.getItemBySlot(EquipmentSlot::MainHand);
  if (isTame()) {
    if (isOwnedBy(player)) {
      if (!held.empty()) {
        if (const auto dye = dyeColorIdFromItem(held.id());
            dye.has_value() && *dye != collarColor()) {
          setCollarColor(*dye);
          consumeOneHeldItem(player, held);
          setPersistenceRequired();
          return true;
        }
      }
      if (isFood(held) && health() < maxHealth()) {
        feed(player, held, 1.0f, 1.0f);
        return true;
      }
      const bool parentResult = TamableAnimal::interact(world, player);
      if (!parentResult) {
        setOrderedToSit(!isOrderedToSit());
        return true;
      }
      return parentResult;
    }
  } else if (isFood(held)) {
    consumeOneHeldItem(player, held);
    if (world.random.nextInt(3) == 0) {
      tame(player);
      setOrderedToSit(true);
      world.broadcastEntityEvent(*this, EntityEvent::TamingSucceeded);
    } else {
      world.broadcastEntityEvent(*this, EntityEvent::TamingFailed);
    }
    setPersistenceRequired();
    return true;
  }

  const bool result = TamableAnimal::interact(world, player);
  if (result) {
    setPersistenceRequired();
  }
  return result;
}

bool Cat::canMate(const Animal &other) const {
  if (!isTame()) {
    return false;
  }
  const auto *partnerCat = dynamic_cast<const Cat *>(&other);
  return partnerCat != nullptr && partnerCat->isTame() &&
         TamableAnimal::canMate(other);
}

std::shared_ptr<AgeableMob>
Cat::getBreedOffspring(World &world, const AgeableMob &partner) {
  auto baby = std::dynamic_pointer_cast<Cat>(createMob(world, "minecraft:cat"));
  if (!baby) {
    return nullptr;
  }
  baby->setSpawnReason(EntitySpawnReason::Breeding);
  if (isTame()) {
    baby->setOwnerUuid(ownerUuid_);
    baby->setTame(true, true);
    if (const auto *partnerCat = dynamic_cast<const Cat *>(&partner)) {
      baby->setCollarColor(world.random.nextInt(2) == 0
                               ? collarColor()
                               : partnerCat->collarColor());
    } else {
      baby->setCollarColor(collarColor());
    }
  }
  return baby;
}

void Cat::syncDataFields() {
  TamableAnimal::syncDataFields();
  entityData_.set(kDataCollarColor, collarColor());
}

bool Cat::isAllowedAdditionalSaveField(std::string_view name) const {
  return name == "CollarColor" ||
         TamableAnimal::isAllowedAdditionalSaveField(name);
}

void Cat::addAdditionalSaveData(nbt::Tag &compound) const {
  TamableAnimal::addAdditionalSaveData(compound);
  entity_nbt::addTag(
      compound, "CollarColor",
      entity_nbt::intTag(1, static_cast<std::int8_t>(collarColor())));
}

void Cat::readAdditionalSaveData(const nbt::Tag &compound) {
  TamableAnimal::readAdditionalSaveData(compound);
  if (auto color = entity_nbt::integerField(compound, "CollarColor")) {
    setCollarColor(static_cast<int>(*color));
  } else {
    setCollarColor(kDefaultCollarColor);
  }
}

// ===========================================================================
// Ocelot
// ===========================================================================

Ocelot::Ocelot(std::string_view typeId) : Animal(typeId) {
  entityData_.define(kDataTrusting, EntityDataSerializer::Boolean, false);
}

void Ocelot::registerGoals() {
  goalSelector().addGoal(1, std::make_unique<FloatGoal>(*this));
  auto tempt = std::make_unique<OcelotTemptGoal>(
      *this, 0.6, [this](const ItemStack &s) { return isFood(s); }, true);
  temptGoal_ = tempt.get();
  goalSelector().addGoal(3, std::move(tempt));
  goalSelector().addGoal(
      4, std::make_unique<OcelotAvoidEntityGoal>(*this, 16.0f, 0.8, 1.33));
  goalSelector().addGoal(7, std::make_unique<LeapAtTargetGoal>(*this, 0.3f));
  goalSelector().addGoal(8, std::make_unique<OcelotAttackGoal>(*this));
  goalSelector().addGoal(9, std::make_unique<BreedGoal>(*this, 0.8));
  goalSelector().addGoal(10, std::make_unique<WaterAvoidingRandomStrollGoal>(
                                 *this, 0.8, 1.0000001e-5f));
  goalSelector().addGoal(11, std::make_unique<LookAtPlayerGoal>(*this, 10.0f));

  targetSelector().addGoal(
      1, std::make_unique<NearestAttackableTargetGoal>(
             *this, NearestAttackableTargetGoal::TargetClass::Living, 10, false,
             false, [](const LivingEntity &target, World &) {
               return target.typeName() == "minecraft:chicken";
             }));
}

bool Ocelot::isTrusting() const { return entityData_.get<bool>(kDataTrusting); }

void Ocelot::setTrusting(bool trusting) {
  entityData_.set(kDataTrusting, trusting);
}

bool Ocelot::causeFallDamage(World &world, double distance,
                             float damageMultiplier, DamageKind kind) {
  (void)world;
  (void)distance;
  (void)damageMultiplier;
  (void)kind;
  return false;
}

bool Ocelot::removeWhenFarAway(double distSqr) const {
  (void)distSqr;
  return !isTrusting() && tickCount > 2400;
}

void Ocelot::customServerAiStep(World &world) {
  (void)world;
  if (moveControl().hasWanted()) {
    const double speed = moveControl().getSpeedModifier();
    if (speed == 0.6) {
      setPose(Pose::Crouching);
      setSprinting(false);
    } else if (speed == 1.33) {
      setPose(Pose::Standing);
      setSprinting(true);
    } else {
      setPose(Pose::Standing);
      setSprinting(false);
    }
  } else {
    setPose(Pose::Standing);
    setSprinting(false);
  }
}

bool Ocelot::isFood(const ItemStack &stack) const {
  if (stack.empty()) {
    return false;
  }
  const Item *item = stack.item();
  return item != nullptr && item->hasTag("minecraft:ocelot_food");
}

bool Ocelot::interact(World &world, ServerPlayer &player) {
  const ItemStack &held = player.getItemBySlot(EquipmentSlot::MainHand);
  if (!isTrusting() && isFood(held) && temptGoal_ && temptGoal_->isRunning() &&
      distanceToSqr(player) < 9.0) {
    consumeOneHeldItem(player, held);
    if (world.random.nextInt(3) == 0) {
      setTrusting(true);
      world.broadcastEntityEvent(*this, EntityEvent::TrustingSucceeded);
    } else {
      world.broadcastEntityEvent(*this, EntityEvent::TrustingFailed);
    }
    return true;
  }
  return Animal::interact(world, player);
}

std::shared_ptr<AgeableMob>
Ocelot::getBreedOffspring(World &world, const AgeableMob &partner) {
  (void)partner;
  auto offspring =
      std::dynamic_pointer_cast<AgeableMob>(createMob(world, "minecraft:ocelot"));
  if (offspring) {
    offspring->setSpawnReason(EntitySpawnReason::Breeding);
  }
  return offspring;
}

void Ocelot::syncDataFields() {
  Animal::syncDataFields();
  entityData_.set(kDataTrusting, isTrusting());
}

bool Ocelot::isAllowedAdditionalSaveField(std::string_view name) const {
  return name == "Trusting" || Animal::isAllowedAdditionalSaveField(name);
}

void Ocelot::addAdditionalSaveData(nbt::Tag &compound) const {
  Animal::addAdditionalSaveData(compound);
  entity_nbt::addTag(compound, "Trusting",
                     entity_nbt::intTag(1, isTrusting() ? 1 : 0));
}

void Ocelot::readAdditionalSaveData(const nbt::Tag &compound) {
  if (auto t = entity_nbt::integerField(compound, "Trusting")) {
    setTrusting(*t != 0);
  } else {
    setTrusting(false);
  }
  Animal::readAdditionalSaveData(compound);
}

// ===========================================================================
// RabbitJumpControl & RabbitMoveControl
// ===========================================================================

RabbitJumpControl::RabbitJumpControl(Rabbit &rabbit)
    : JumpControl(rabbit), rabbit_(rabbit) {}

void RabbitJumpControl::tick() {
  if (jump_) {
    rabbit_.startJumping();
    jump_ = false;
  }
}

RabbitMoveControl::RabbitMoveControl(Rabbit &rabbit)
    : MoveControl(rabbit), rabbit_(rabbit) {}

void RabbitMoveControl::tick(World &world) {
  const auto &jc = static_cast<const RabbitJumpControl &>(rabbit_.jumpControl());
  if (rabbit_.onGround && !rabbit_.jumping && !jc.wantJump()) {
    rabbit_.setSpeedModifier(0.0);
  } else if (hasWanted() || operation_ == Operation::Jump) {
    rabbit_.setSpeedModifier(nextJumpSpeed_);
  }
  MoveControl::tick(world);
}

void RabbitMoveControl::setWantedPosition(double x, double y, double z,
                                          double speedModifier) {
  if (rabbit_.isInWater()) {
    speedModifier = 1.5;
  }
  MoveControl::setWantedPosition(x, y, z, speedModifier);
  if (speedModifier > 0.0) {
    nextJumpSpeed_ = speedModifier;
  }
}

// ===========================================================================
// Rabbit
// ===========================================================================

Rabbit::Rabbit(std::string_view typeId) : Animal(typeId) {
  entityData_.define(kDataTypeId, EntityDataSerializer::Int, kVariantBrown);
}

std::unique_ptr<JumpControl> Rabbit::createJumpControl() {
  return std::make_unique<RabbitJumpControl>(*this);
}

std::unique_ptr<MoveControl> Rabbit::createMoveControl() {
  return std::make_unique<RabbitMoveControl>(*this);
}

void Rabbit::registerGoals() {
  goalSelector().addGoal(1, std::make_unique<FloatGoal>(*this));
  goalSelector().addGoal(1, std::make_unique<RabbitPanicGoal>(*this, 2.2));
  goalSelector().addGoal(2, std::make_unique<BreedGoal>(*this, 0.8));
  goalSelector().addGoal(
      3, std::make_unique<TemptGoal>(
             *this, 1.0, [this](const ItemStack &s) { return isFood(s); },
             false));
  goalSelector().addGoal(
      4, std::make_unique<RabbitAvoidEntityGoal>(
             *this, std::initializer_list<EntityTypeId>{EntityTypeId::Player},
             8.0f, 2.2, 2.2));
  goalSelector().addGoal(
      4, std::make_unique<RabbitAvoidEntityGoal>(
             *this, std::initializer_list<EntityTypeId>{EntityTypeId::Wolf},
             10.0f, 2.2, 2.2));
  goalSelector().addGoal(
      4, std::make_unique<RabbitAvoidEntityGoal>(
             *this,
             [](const LivingEntity &e) {
               return dynamic_cast<const Monster *>(&e) != nullptr;
             },
             4.0f, 2.2, 2.2));
  goalSelector().addGoal(
      6, std::make_unique<WaterAvoidingRandomStrollGoal>(*this, 0.6));
  goalSelector().addGoal(11, std::make_unique<LookAtPlayerGoal>(*this, 10.0f));
}

int Rabbit::rabbitVariant() const { return entityData_.get<int>(kDataTypeId); }

void Rabbit::setRabbitVariant(int variant) {
  if (variant == kVariantEvil) {
    attributes_.setBaseValue(AttributeId::Armor, 8.0);
    AttributeInstance &atk = attributes_.ensure(AttributeId::AttackDamage);
    if (!atk.hasModifier(kEvilModifierId)) {
      atk.addTransientModifier(AttributeModifier{
          std::string(kEvilModifierId), 5.0, AttributeOp::AddValue, false});
    }
    if (!evilGoalsInstalled_) {
      goalSelector().addGoal(
          4, std::make_unique<MeleeAttackGoal>(*this, 1.4, true));
      targetSelector().addGoal(1, std::make_unique<HurtByTargetGoal>(*this));
      using TargetClass = NearestAttackableTargetGoal::TargetClass;
      targetSelector().addGoal(2, std::make_unique<NearestAttackableTargetGoal>(
                                      *this, TargetClass::Player, true));
      targetSelector().addGoal(
          2, std::make_unique<NearestAttackableTargetGoal>(
                 *this, TargetClass::Living,
                 NearestAttackableTargetGoal::kDefaultRandomInterval, true,
                 false, [](const LivingEntity &target, World &) {
                   return dynamic_cast<const Wolf *>(&target) != nullptr;
                 }));
      evilGoalsInstalled_ = true;
    }
    if (!customName())
      setCustomName(std::string("The Killer Bunny"));
    refreshDirtyAttributes();
  } else {
    attributes_.ensure(AttributeId::AttackDamage).removeModifier(kEvilModifierId);
    refreshDirtyAttributes();
  }
  entityData_.set(kDataTypeId, variant);
}

void Rabbit::setJumpingState(bool jump) { jumping = jump; }

void Rabbit::startJumping() {
  setJumpingState(true);
  jumpDuration_ = 15;
  jumpTicks_ = 0;
}

void Rabbit::setSpeedModifier(double speed) {
  navigation().setSpeedModifier(speed);
  moveControl().setWantedPosition(moveControl().getWantedX(),
                                  moveControl().getWantedY(),
                                  moveControl().getWantedZ(), speed);
}

void Rabbit::facePoint(double faceX, double faceZ) {
  yaw = static_cast<float>(std::atan2(faceZ - position.z, faceX - position.x) *
                           180.0 / std::numbers::pi) -
        90.0f;
}

void Rabbit::checkLandingDelay() {
  jumpDelayTicks_ = moveControl().getSpeedModifier() < 2.2 ? 10 : 3;
  static_cast<RabbitJumpControl &>(jumpControl()).setCanJump(false);
}

void Rabbit::customServerAiStep(World &world) {
  if (jumpDelayTicks_ > 0) {
    --jumpDelayTicks_;
  }
  if (moreCarrotTicks_ > 0) {
    moreCarrotTicks_ -= world.random.nextInt(3);
    if (moreCarrotTicks_ < 0) {
      moreCarrotTicks_ = 0;
    }
  }
  if (onGround) {
    if (!wasOnGround_) {
      setJumpingState(false);
      checkLandingDelay();
    }
    if (rabbitVariant() == kVariantEvil && jumpDelayTicks_ == 0) {
      if (const auto target = getTarget();
          target && distanceToSqr(*target) < 16.0) {
        facePoint(target->position.x, target->position.z);
        moveControl().setWantedPosition(target->position.x, target->position.y,
                                        target->position.z,
                                        moveControl().getSpeedModifier());
        startJumping();
        wasOnGround_ = true;
      }
    }
    auto &jc = static_cast<RabbitJumpControl &>(jumpControl());
    if (!jc.wantJump()) {
      if (moveControl().hasWanted() && jumpDelayTicks_ == 0) {
        Vec3 targetPos{moveControl().getWantedX(), moveControl().getWantedY(),
                       moveControl().getWantedZ()};
        if (const Path *path = navigation().getPath();
            path != nullptr && !path->isDone()) {
          targetPos = path->getNextEntityPos(*this);
        }
        facePoint(targetPos.x, targetPos.z);
        startJumping();
      }
    } else if (!jc.canJump()) {
      jc.setCanJump(true);
    }
  }
  wasOnGround_ = onGround;
}

void Rabbit::aiStep(World &world) {
  const double prevJumpBase = attributes_.getBaseValue(AttributeId::JumpStrength);
  const double fluidH = isInLava() ? fluidHeight(true) : fluidHeight(false);
  const bool inWaterWithH = isInWater() && fluidH > 0.0;
  const bool willJump =
      jumping && isAffectedByFluids() && !isInLava() &&
      !(inWaterWithH && (!onGround || fluidH > getFluidJumpThreshold())) &&
      (onGround || (inWaterWithH && fluidH <= getFluidJumpThreshold())) &&
      noJumpDelay == 0;

  if (willJump) {
    float baseJumpPower = 0.3f;
    if (moveControl().getSpeedModifier() <= 0.6) {
      baseJumpPower = 0.2f;
    }
    if (const Path *path = navigation().getPath();
        path != nullptr && !path->isDone()) {
      const Vec3 nextPos = path->getNextEntityPos(*this);
      if (nextPos.y > position.y + 0.5) {
        baseJumpPower = 0.5f;
      }
    }
    if (horizontalCollision ||
        (jumping && moveControl().getWantedY() > position.y + 0.5)) {
      baseJumpPower = 0.5f;
    }
    attributes_.setBaseValue(AttributeId::JumpStrength,
                             static_cast<double>(baseJumpPower));
    refreshDirtyAttributes();
  }

  Animal::aiStep(world);

  if (willJump) {
    attributes_.setBaseValue(AttributeId::JumpStrength, prevJumpBase);
    refreshDirtyAttributes();
    if (moveControl().getSpeedModifier() > 0.0 &&
        deltaMovement.horizontalDistanceSqr() < 0.01) {
      moveRelative(0.1f, Vec3{0.0, isBaby() ? 0.5 : 1.5, 1.0});
    }
    world.broadcastEntityEvent(*this, EntityEvent::Jump);
  }

  if (jumpTicks_ != jumpDuration_) {
    ++jumpTicks_;
  } else if (jumpDuration_ != 0) {
    jumpTicks_ = 0;
    jumpDuration_ = 0;
    setJumpingState(false);
  }
}

bool Rabbit::isFood(const ItemStack &stack) const {
  if (stack.empty()) {
    return false;
  }
  const Item *item = stack.item();
  return item != nullptr && item->hasTag("minecraft:rabbit_food");
}

std::shared_ptr<AgeableMob>
Rabbit::getBreedOffspring(World &world, const AgeableMob &partner) {
  auto offspring =
      std::dynamic_pointer_cast<Rabbit>(createMob(world, "minecraft:rabbit"));
  if (!offspring) {
    return nullptr;
  }
  offspring->setSpawnReason(EntitySpawnReason::Breeding);
  int variant = kVariantBrown;
  const int roll = world.random.nextInt(100);
  if (roll >= 90) {
    variant = kVariantBlack;
  } else if (roll >= 50) {
    variant = kVariantSalt;
  }
  if (world.random.nextInt(20) != 0) {
    if (const auto *rabbitPartner = dynamic_cast<const Rabbit *>(&partner);
        rabbitPartner != nullptr && world.random.nextInt(2) == 0) {
      variant = rabbitPartner->rabbitVariant();
    } else {
      variant = rabbitVariant();
    }
  }
  offspring->setRabbitVariant(variant);
  return offspring;
}

SpawnGroupData Rabbit::finalizeSpawn(Random &random, float specialMultiplier,
                                     SpawnGroupData groupData,
                                     EntitySpawnReason reason) {
  const int roll = random.nextInt(100);
  const int variant = roll < 50   ? kVariantBrown
                      : roll < 90 ? kVariantSalt
                                  : kVariantBlack;
  setRabbitVariant(variant);
  return Animal::finalizeSpawn(random, specialMultiplier, groupData, reason);
}

void Rabbit::syncDataFields() {
  Animal::syncDataFields();
  entityData_.set(kDataTypeId, rabbitVariant());
}

bool Rabbit::isAllowedAdditionalSaveField(std::string_view name) const {
  return name == "RabbitType" || name == "MoreCarrotTicks" ||
         Animal::isAllowedAdditionalSaveField(name);
}

void Rabbit::addAdditionalSaveData(nbt::Tag &compound) const {
  Animal::addAdditionalSaveData(compound);
  entity_nbt::addTag(compound, "RabbitType",
                     entity_nbt::intTag(3, rabbitVariant()));
  entity_nbt::addTag(compound, "MoreCarrotTicks",
                     entity_nbt::intTag(3, moreCarrotTicks_));
}

void Rabbit::readAdditionalSaveData(const nbt::Tag &compound) {
  if (auto variant = entity_nbt::integerField(compound, "RabbitType")) {
    setRabbitVariant(static_cast<int>(*variant));
  } else {
    setRabbitVariant(kVariantBrown);
  }
  if (auto carrots = entity_nbt::integerField(compound, "MoreCarrotTicks")) {
    moreCarrotTicks_ = static_cast<int>(*carrots);
  } else {
    moreCarrotTicks_ = 0;
  }
  Animal::readAdditionalSaveData(compound);
}

bool Mob::checkOcelotSpawnObstruction(World &world) const {
  // 对应 Ocelot.java:236-250 (`checkSpawnObstruction`)。
  if (!isSpawnUnobstructed(world) || world.containsAnyLiquid(boundingBox()))
    return false;
  const Pos pos = blockPosition();
  if (pos.y < world.seaLevel)
    return false;
  const BlockState below = world.getBlock(Pos{pos.x, pos.y - 1, pos.z});
  return below.is(Blocks::GRASS_BLOCK) || isLeavesBlock(world, below);
}

} // namespace tuff
