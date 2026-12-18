#include "tuff/world/entity/mob/npc.hpp"
#include "tuff/world/entity/mob/equine.hpp"
#include "tuff/world/block/block.hpp"
#include "tuff/world/entity/ai/goal/animal_goals.hpp"
#include "tuff/world/entity/ai/goal/common_goals.hpp"
#include "tuff/world/entity/ai/util/random_pos.hpp"
#include "tuff/world/entity/item/item_entity.hpp"
#include "tuff/world/entity/player.hpp"
#include "tuff/world/entity/projectile/projectile.hpp"
#include "tuff/world/item/item.hpp"
#include "tuff/world/level/world.hpp"
#include "world/entity/entity_nbt_helpers.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <functional>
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

void consumeOne(ServerPlayer &player, const ItemStack &held) {
  if (player.creative)
    return;
  ItemStack next = held;
  --next.count;
  player.setItemSlot(EquipmentSlot::MainHand,
                     next.count > 0 ? std::move(next) : ItemStack{});
}

class UntamedHorseRidingGoal final : public Goal {
public:
  explicit UntamedHorseRidingGoal(AbstractHorse &horse) : horse_(horse) {
    setFlags(Flag::Move);
  }

  bool canUse(World &world) override {
    const auto *zombieHorse = dynamic_cast<const ZombieHorse *>(&horse_);
    if (horse_.isTamed() || !horse_.isVehicle() ||
        (zombieHorse && zombieHorse->isMobControlled()))
      return false;
    destination_ = DefaultRandomPos::getPos(world, horse_, 5, 4);
    return destination_.has_value();
  }

  void start(World &world) override {
    const auto &pos = *destination_;
    horse_.navigation().moveTo(world, pos.x, pos.y, pos.z, 1.2);
  }

  bool canContinueToUse(World &) override {
    return !horse_.isTamed() && horse_.isVehicle() &&
           horse_.navigation().isInProgress();
  }

  void tick(World &world) override {
    if (world.random.nextInt(adjustedTickDelay(50)) != 0)
      return;
    const auto passenger = horse_.getFirstPassenger();
    if (auto *player = dynamic_cast<ServerPlayer *>(passenger.get())) {
      if (world.random.nextInt(horse_.maxTemper()) < horse_.temper()) {
        horse_.tameWithName(*player);
        return;
      }
      horse_.setTemper(horse_.temper() + 5);
    }
    horse_.ejectPassengers();
    horse_.setStanding(20);
    world.broadcastEntityEvent(horse_, EntityEvent::TamingFailed);
  }

private:
  AbstractHorse &horse_;
  std::optional<Vec3> destination_;
};

} // namespace

// ===========================================================================
// AbstractHorse
// ===========================================================================

AbstractHorse::AbstractHorse(std::string_view typeId) : Animal(typeId) {
  entityData_.define(kDataHorseFlagsId, EntityDataSerializer::Byte,
                     static_cast<std::int8_t>(0));
}

bool AbstractHorse::getHorseFlag(std::int8_t bit) const {
  return (entityData_.get<std::int8_t>(kDataHorseFlagsId) & bit) != 0;
}

void AbstractHorse::setHorseFlag(std::int8_t bit, bool enabled) {
  std::int8_t flags = entityData_.get<std::int8_t>(kDataHorseFlagsId);
  flags = enabled ? static_cast<std::int8_t>(flags | bit)
                  : static_cast<std::int8_t>(flags & ~bit);
  entityData_.set(kDataHorseFlagsId, flags);
}

bool AbstractHorse::isTamed() const { return getHorseFlag(kFlagTame); }
void AbstractHorse::setTamed(bool value) { setHorseFlag(kFlagTame, value); }
bool AbstractHorse::isBred() const { return getHorseFlag(kFlagBred); }
void AbstractHorse::setBred(bool value) { setHorseFlag(kFlagBred, value); }
bool AbstractHorse::isEating() const { return getHorseFlag(kFlagEating); }
void AbstractHorse::setEating(bool value) { setHorseFlag(kFlagEating, value); }
bool AbstractHorse::isStanding() const { return getHorseFlag(kFlagStanding); }

void AbstractHorse::setStanding(int ticks) {
  setEating(false);
  setHorseFlag(kFlagStanding, true);
  standCounter_ = ticks;
}

void AbstractHorse::clearStanding() {
  setHorseFlag(kFlagStanding, false);
  standCounter_ = 0;
}

bool AbstractHorse::tameWithName(ServerPlayer &player) {
  setOwnerUuid(player.uuid);
  setTamed(true);
  if (lastWorld_)
    lastWorld_->broadcastEntityEvent(*this, EntityEvent::TamingSucceeded);
  return true;
}

bool AbstractHorse::isFood(const ItemStack &stack) const {
  return itemTagged(stack, "minecraft:horse_food");
}

bool AbstractHorse::canAddPassenger(const Entity &) const {
  return !isVehicle();
}

std::shared_ptr<Entity> AbstractHorse::getControllingPassenger() const {
  if (isSaddled() && !passengers_.empty()) {
    if (auto first = passengers_.front().lock(); first && first->isPlayer())
      return first;
  }
  return nullptr;
}

void AbstractHorse::doPlayerRide(ServerPlayer &player) {
  player.yaw = yaw;
  player.pitch = pitch;
  player.startRiding(*this);
}

void AbstractHorse::setTemper(int value) noexcept {
  temper_ = std::clamp(value, 0, maxTemper());
}

bool AbstractHorse::canParent() const {
  return isAlive() && !isVehicle() && !isPassenger() && isTamed() &&
         getAge() == 0 && health() >= maxHealth() && isInLove();
}

bool AbstractHorse::feedHorse(World &world, ServerPlayer &player,
                              const ItemStack &held) {
  struct Food {
    float healing = 0.0f;
    int growthSeconds = 0;
    int temper = 0;
    bool breeding = false;
  };
  Food food;
  if (dynamic_cast<const Llama *>(this)) {
    if (held.is(Items::WHEAT))
      food = {2.0f, 10, 3, false};
    else if (held.is(Items::HAY_BLOCK))
      food = {10.0f, 90, 6, true};
  } else if (held.is(Items::WHEAT)) {
    food = {2.0f, 20, 3, false};
  } else if (held.is(Items::SUGAR)) {
    food = {1.0f, 30, 3, false};
  } else if (held.is(Items::HAY_BLOCK)) {
    food = {20.0f, 180, 0, false};
  } else if (held.is(Items::APPLE) || held.is(Items::CARROT)) {
    food = {3.0f, 60, 3, false};
  } else if (held.is(Items::RED_MUSHROOM)) {
    food = {3.0f, 0, 3, false};
  } else if (held.is(Items::GOLDEN_CARROT)) {
    food = {4.0f, 60, 5, true};
  } else if (held.is(Items::GOLDEN_APPLE) ||
             held.is(Items::ENCHANTED_GOLDEN_APPLE)) {
    food = {10.0f, 240, 10, true};
  }

  bool used = false;
  if (food.breeding && isTamed() && getAge() == 0 && canFallInLove()) {
    setInLove(world, &player);
    used = true;
  }
  if (food.healing > 0.0f && health() < maxHealth()) {
    heal(food.healing);
    used = true;
  }
  if (food.growthSeconds > 0 && canAgeUp()) {
    ageUp(food.growthSeconds);
    used = true;
  }
  if (food.temper > 0 && (used || !isTamed()) && temper_ < maxTemper()) {
    setTemper(temper_ + food.temper);
    used = true;
  }
  if (used) {
    consumeOne(player, held);
    world.playEntitySound(dynamic_cast<const Llama *>(this)
                              ? "minecraft:entity.llama.eat"
                              : "minecraft:entity.horse.eat",
                          SoundSource::Neutral, *this, 1.0f, 1.0f);
  }
  return used;
}

bool AbstractHorse::interact(World &world, ServerPlayer &player) {
  if (isVehicle())
    return AgeableMob::interact(world, player);
  const ItemStack &held = player.getItemBySlot(EquipmentSlot::MainHand);
  if (isFood(held))
    return feedHorse(world, player, held);
  if (isBaby())
    return AgeableMob::interact(world, player);
  if (isTamed() && held.is(Items::SADDLE) && !isSaddled()) {
    setItemSlot(EquipmentSlot::Saddle, ItemStack(Items::SADDLE, 1));
    consumeOne(player, held);
    world.playEntitySound("minecraft:entity.horse.saddle", SoundSource::Neutral,
                          *this, 0.5f, 1.0f);
    return true;
  }
  if (!player.isShiftKeyDown()) {
    doPlayerRide(player);
    return true;
  }
  return AgeableMob::interact(world, player);
}

void AbstractHorse::inheritAttributes(World &world, const AgeableMob &partner,
                                      AbstractHorse &baby) const {
  const auto inherit = [&](AttributeId id, double min, double max) {
    const double a = std::clamp(attributes().getBaseValue(id), min, max);
    const double b =
        std::clamp(partner.attributes().getBaseValue(id), min, max);
    const double range = std::abs(a - b) + 0.30 * (max - min);
    const double quality =
        (world.random.nextDouble() + world.random.nextDouble() +
         world.random.nextDouble()) /
            3.0 -
        0.5;
    double value = (a + b) / 2.0 + range * quality;
    if (value > max)
      value = max - (value - max);
    else if (value < min)
      value = min + (min - value);
    baby.attributes().setBaseValue(id, value);
  };
  inherit(AttributeId::MaxHealth, 15.0, 30.0);
  inherit(AttributeId::JumpStrength, 0.4f, 1.0);
  inherit(AttributeId::MovementSpeed, 0.45f * 0.25, 1.35f * 0.25);
  baby.refreshDirtyAttributes();
  baby.setHealth(baby.maxHealth());
}

void AbstractHorse::registerGoals() {
  goalSelector().addGoal(4, std::make_unique<FollowParentGoal>(*this, 1.0));
  goalSelector().addGoal(
      6, std::make_unique<WaterAvoidingRandomStrollGoal>(*this, 0.7));
  goalSelector().addGoal(7, std::make_unique<LookAtPlayerGoal>(*this, 6.0f));
  goalSelector().addGoal(8, std::make_unique<RandomLookAroundGoal>(*this));
  addBehaviourGoals();
}

void AbstractHorse::addBehaviourGoals() {
  goalSelector().addGoal(0, std::make_unique<FloatGoal>(*this));
  goalSelector().addGoal(1, std::make_unique<PanicGoal>(*this, 1.2));
  goalSelector().addGoal(1, std::make_unique<UntamedHorseRidingGoal>(*this));
  goalSelector().addGoal(2, std::make_unique<BreedGoal>(*this, 1.0));
  std::function<bool(const ItemStack &)> pred = [](const ItemStack &s) {
    return itemTagged(s, "minecraft:horse_tempt_items");
  };
  goalSelector().addGoal(3, std::make_unique<TemptGoal>(*this, 1.25, pred));
}

void AbstractHorse::tick(World &world) {
  Animal::tick(world);
  if (standCounter_ > 0 && --standCounter_ <= 0)
    clearStanding();
  if (isEating() && ++eatingCounter_ > 50) {
    eatingCounter_ = 0;
    setEating(false);
  }
}

void AbstractHorse::syncDataFields() { Animal::syncDataFields(); }

void AbstractHorse::addAdditionalSaveData(nbt::Tag &compound) const {
  Animal::addAdditionalSaveData(compound);
  entity_nbt::addTag(compound, "EatingHaystack",
                     entity_nbt::intTag(1, isEating() ? 1 : 0));
  entity_nbt::addTag(compound, "Bred",
                     entity_nbt::intTag(1, isBred() ? 1 : 0));
  entity_nbt::addTag(compound, "Temper", entity_nbt::intTag(3, temper_));
  entity_nbt::addTag(compound, "Tame",
                     entity_nbt::intTag(1, isTamed() ? 1 : 0));
  if (ownerUuid_.has_value()) {
    entity_nbt::addTag(compound, "Owner",
                       entity_nbt::makeIntArray({(*ownerUuid_)[0],
                                                 (*ownerUuid_)[1],
                                                 (*ownerUuid_)[2],
                                                 (*ownerUuid_)[3]}));
  }
}

void AbstractHorse::readAdditionalSaveData(const nbt::Tag &compound) {
  Animal::readAdditionalSaveData(compound);
  if (auto eh = entity_nbt::integerField(compound, "EatingHaystack"))
    setEating(*eh != 0);
  if (auto b = entity_nbt::integerField(compound, "Bred"))
    setBred(*b != 0);
  if (auto t = entity_nbt::integerField(compound, "Temper"))
    setTemper(static_cast<int>(std::clamp(
        *t, std::int64_t{0}, static_cast<std::int64_t>(maxTemper()))));
  if (auto tame = entity_nbt::integerField(compound, "Tame"))
    setTamed(*tame != 0);
  if (const nbt::Tag *ow = entity_nbt::field(compound, "Owner");
      ow && ow->isIntArray() && ow->asInts().size() == 4) {
    const auto &ints = ow->asInts();
    ownerUuid_ =
        std::array<std::int32_t, 4>{ints[0], ints[1], ints[2], ints[3]};
  }
}

bool AbstractHorse::isAllowedAdditionalSaveField(std::string_view name) const {
  return name == "EatingHaystack" || name == "Bred" || name == "Temper" ||
         name == "Tame" || name == "Owner" ||
         Animal::isAllowedAdditionalSaveField(name);
}

// ===========================================================================
// AbstractChestedHorse
// ===========================================================================

AbstractChestedHorse::AbstractChestedHorse(std::string_view typeId)
    : AbstractHorse(typeId), inventory_(kChestInventorySize) {
  entityData_.define(kDataHasChestId, EntityDataSerializer::Boolean, false);
}

bool AbstractChestedHorse::hasChest() const {
  return entityData_.get<bool>(kDataHasChestId);
}

void AbstractChestedHorse::setChest(bool chest) {
  entityData_.set(kDataHasChestId, chest);
  inventory_.resize(chestInventorySize());
  if (!chest) {
    for (auto &slot : inventory_)
      slot = ItemStack{};
  }
}

bool AbstractChestedHorse::interact(World &world, ServerPlayer &player) {
  const ItemStack &held = player.getItemBySlot(EquipmentSlot::MainHand);
  if (!isBaby() && isTamed() && !hasChest() && held.is(Items::CHEST)) {
    setChest(true);
    consumeOne(player, held);
    world.playEntitySound("minecraft:entity.mule.chest", SoundSource::Neutral,
                          *this, 1.0f, 1.0f);
    return true;
  }
  return AbstractHorse::interact(world, player);
}

void AbstractChestedHorse::die(World &world, const DamageSource &source) {
  if (hasChest()) {
    auto chestDrop = std::make_shared<ItemEntity>(world, position,
                                                  ItemStack(Items::CHEST, 1));
    chestDrop->pickupDelay = 10;
    world.addEntity(std::move(chestDrop));
    for (auto &stack : inventory_) {
      if (!stack.empty()) {
        auto drop = std::make_shared<ItemEntity>(world, position, stack);
        drop->pickupDelay = 10;
        world.addEntity(std::move(drop));
      }
    }
    setChest(false);
  }
  AbstractHorse::die(world, source);
}

void AbstractChestedHorse::syncDataFields() { AbstractHorse::syncDataFields(); }

void AbstractChestedHorse::addAdditionalSaveData(nbt::Tag &compound) const {
  AbstractHorse::addAdditionalSaveData(compound);
  entity_nbt::addTag(compound, "ChestedHorse",
                     entity_nbt::intTag(1, hasChest() ? 1 : 0));
  if (hasChest()) {
    nbt::Tag list = nbt::Tag::makeList(10);
    auto &entries = list.asList();
    for (int i = 0; i < static_cast<int>(inventory_.size()); ++i) {
      if (inventory_[static_cast<std::size_t>(i)].empty())
        continue;
      nbt::Tag itemTag = entity_nbt::encodeItemStackTag(
          inventory_[static_cast<std::size_t>(i)]);
      entity_nbt::addTag(itemTag, "Slot", entity_nbt::intTag(1, i));
      entries.push_back(std::move(itemTag));
    }
    entity_nbt::addTag(compound, "Items", std::move(list));
  }
}

void AbstractChestedHorse::readAdditionalSaveData(const nbt::Tag &compound) {
  AbstractHorse::readAdditionalSaveData(compound);
  const bool chested =
      entity_nbt::integerField(compound, "ChestedHorse").value_or(0) != 0;
  setChest(chested);
  if (chested) {
    std::fill(inventory_.begin(), inventory_.end(), ItemStack{});
    if (const nbt::Tag *list = entity_nbt::field(compound, "Items");
        list && list->isList()) {
      for (const nbt::Tag &entry : list->asList()) {
        const auto slot = entity_nbt::integerField(entry, "Slot");
        ItemStack stack;
        if (slot && *slot >= 0 &&
            *slot < static_cast<std::int64_t>(inventory_.size()) &&
            entity_nbt::decodeItemStackTag(entry, stack)) {
          inventory_[static_cast<std::size_t>(*slot)] = std::move(stack);
        }
      }
    }
  }
}

bool AbstractChestedHorse::isAllowedAdditionalSaveField(
    std::string_view name) const {
  return name == "ChestedHorse" || name == "Items" ||
         AbstractHorse::isAllowedAdditionalSaveField(name);
}

// ===========================================================================
// Mule
// ===========================================================================

Mule::Mule(std::string_view typeId) : AbstractChestedHorse(typeId) {}

std::shared_ptr<AgeableMob> Mule::getBreedOffspring(World &,
                                                    const AgeableMob &) {
  return std::make_shared<Mule>();
}

// ===========================================================================
// SkeletonHorse
// ===========================================================================

SkeletonHorse::SkeletonHorse(std::string_view typeId) : AbstractHorse(typeId) {}

bool SkeletonHorse::interact(World &world, ServerPlayer &player) {
  if (!isTamed())
    return false;
  return AbstractHorse::interact(world, player);
}

void SkeletonHorse::aiStep(World &world) {
  AbstractHorse::aiStep(world);
  if (!isPersistenceRequired() && isTrap() && trapTime_++ >= kTrapMaxLifeTicks) {
    discard();
  }
}

void SkeletonHorse::triggerSkeletonTrap(World &world) {
  setTrap(false);
  setTamed(true);
  setAge(0);

  auto bolt = std::make_shared<LightningBolt>();
  bolt->setPos(position.x, position.y, position.z);
  bolt->setVisualOnly(true);
  world.addEntity(std::move(bolt));

  auto attachRider = [&](const std::shared_ptr<SkeletonHorse> &horse) {
    auto rider = std::dynamic_pointer_cast<Mob>(
        createMob(world, "minecraft:skeleton"));
    if (!rider)
      return;
    rider->setPos(horse->position.x, horse->position.y, horse->position.z);
    rider->finalizeSpawn(world, EntitySpawnReason::Triggered);
    rider->invulnerableTime = 60;
    rider->setPersistenceRequired();
    if (rider->getItemBySlot(EquipmentSlot::Head).empty()) {
      rider->setItemSlot(EquipmentSlot::Head, ItemStack(Items::IRON_HELMET, 1));
    }
    rider->startRiding(*horse, true, false);
    world.addEntity(std::move(rider));
  };

  if (auto selfPtr = std::dynamic_pointer_cast<SkeletonHorse>(
          weak_from_this().lock())) {
    attachRider(selfPtr);
  }

  for (int i = 0; i < 3; ++i) {
    auto extra = std::make_shared<SkeletonHorse>();
    extra->setPos(position.x, position.y, position.z);
    extra->finalizeSpawn(world, EntitySpawnReason::Triggered);
    extra->invulnerableTime = 60;
    extra->setPersistenceRequired();
    extra->setTamed(true);
    extra->setAge(0);
    const double dx =
        (world.random.nextDouble() - world.random.nextDouble()) * 1.1485;
    const double dz =
        (world.random.nextDouble() - world.random.nextDouble()) * 1.1485;
    extra->push(dx, 0.0, dz);
    world.addEntity(extra);
    attachRider(extra);
  }
}

void SkeletonHorse::customServerAiStep(World &world) {
  if (isTrap()) {
    constexpr double kRangeSq = kTrapTriggerRadius * kTrapTriggerRadius;
    bool playerNear = false;
    for (Entity *e : world.players()) {
      auto *sp = dynamic_cast<ServerPlayer *>(e);
      if (!sp || sp->isRemoved() || sp->spectator || !sp->isAlive())
        continue;
      if (distanceToSqr(*sp) <= kRangeSq) {
        playerNear = true;
        break;
      }
    }
    if (playerNear)
      triggerSkeletonTrap(world);
  }
  AbstractHorse::customServerAiStep(world);
}

std::shared_ptr<AgeableMob>
SkeletonHorse::getBreedOffspring(World &, const AgeableMob &) {
  return std::make_shared<SkeletonHorse>();
}

void SkeletonHorse::addAdditionalSaveData(nbt::Tag &compound) const {
  AbstractHorse::addAdditionalSaveData(compound);
  entity_nbt::addTag(compound, "SkeletonTrap",
                     entity_nbt::intTag(1, isTrap_ ? 1 : 0));
  entity_nbt::addTag(compound, "SkeletonTrapTime",
                     entity_nbt::intTag(3, trapTime_));
}

void SkeletonHorse::readAdditionalSaveData(const nbt::Tag &compound) {
  AbstractHorse::readAdditionalSaveData(compound);
  isTrap_ =
      entity_nbt::integerField(compound, "SkeletonTrap").value_or(0) != 0;
  trapTime_ =
      static_cast<int>(entity_nbt::integerField(compound, "SkeletonTrapTime")
                           .value_or(0));
}

bool SkeletonHorse::isAllowedAdditionalSaveField(std::string_view name) const {
  return name == "SkeletonTrap" || name == "SkeletonTrapTime" ||
         AbstractHorse::isAllowedAdditionalSaveField(name);
}

// ===========================================================================
// CamelHusk
// ===========================================================================

CamelHusk::CamelHusk(std::string_view typeId) : AbstractHorse(typeId) {
  entityData_.define(kDataDashId, EntityDataSerializer::Boolean, false);
  entityData_.define(kDataLastPoseChangeTickId, EntityDataSerializer::Long,
                     std::int64_t{0});
}

bool CamelHusk::isMobControlled() const {
  if (passengers_.empty())
    return false;
  auto first = passengers_.front().lock();
  return first && dynamic_cast<const Mob *>(first.get()) != nullptr;
}

bool CamelHusk::isDashing() const { return entityData_.get<bool>(kDataDashId); }

void CamelHusk::setDashing(bool dashing) {
  entityData_.set(kDataDashId, dashing);
}

std::int64_t CamelHusk::lastPoseChangeTick() const {
  return entityData_.get<std::int64_t>(kDataLastPoseChangeTickId);
}

void CamelHusk::setLastPoseChangeTick(std::int64_t tick) {
  entityData_.set(kDataLastPoseChangeTickId, tick);
}

void CamelHusk::sitDown(World &world) {
  if (isCamelSitting())
    return;
  setLastPoseChangeTick(-world.gameTime());
  setPose(Pose::Sitting);
  world.playEntitySound("minecraft:entity.camel_husk.sit", SoundSource::Neutral,
                        *this, 1.0f, 1.0f);
}

void CamelHusk::standUp(World &world) {
  if (!isCamelSitting())
    return;
  setLastPoseChangeTick(world.gameTime());
  setPose(Pose::Standing);
  world.playEntitySound("minecraft:entity.camel_husk.stand",
                        SoundSource::Neutral, *this, 1.0f, 1.0f);
}

void CamelHusk::standUpInstantly(World &world) {
  setLastPoseChangeTick(world.gameTime() - 52);
  setPose(Pose::Standing);
}

void CamelHusk::executeDashJump(float amount) {
  if (!isSaddled() || dashCooldown_ > 0 || !onGround)
    return;
  const double rad = static_cast<double>(yaw) * (kPi / 180.0);
  const Vec3 horiz{-std::sin(rad), 0.0, std::cos(rad)};
  const double mult = 22.2222 * static_cast<double>(amount) *
                      attributeValue(AttributeId::MovementSpeed);
  push(horiz.x * mult, 1.4285 * static_cast<double>(amount) * 0.42,
       horiz.z * mult);
  dashCooldown_ = kDashCooldownTicks;
  setDashing(true);
}

bool CamelHusk::canAddPassenger(const Entity &) const {
  return passengers_.size() < 2;
}

bool CamelHusk::isFood(const ItemStack &stack) const {
  return itemTagged(stack, "minecraft:camel_husk_food");
}

bool CamelHusk::interact(World &world, ServerPlayer &player) {
  setPersistenceRequired();
  const ItemStack &held = player.getItemBySlot(EquipmentSlot::MainHand);
  if (!held.empty()) {
    if (held.is(Items::SADDLE) && !isSaddled()) {
      setItemSlot(EquipmentSlot::Saddle, ItemStack(Items::SADDLE, 1));
      consumeOne(player, held);
      world.playEntitySound("minecraft:entity.camel_husk.saddle",
                            SoundSource::Neutral, *this, 0.5f, 1.0f);
      return true;
    }
    if (isFood(held)) {
      if (health() < maxHealth()) {
        consumeOne(player, held);
        heal(2.0f);
        world.playEntitySound("minecraft:entity.camel_husk.eat",
                              SoundSource::Neutral, *this, 1.0f, 1.0f);
        return true;
      }
      return false;
    }
  }
  if (passengers_.size() < 2 && !isBaby() && !player.isShiftKeyDown()) {
    doPlayerRide(player);
    return true;
  }
  return false;
}

void CamelHusk::actuallyHurt(World &world, const DamageSource &source,
                             float damage) {
  standUpInstantly(world);
  AbstractHorse::actuallyHurt(world, source, damage);
}

void CamelHusk::tick(World &world) {
  AbstractHorse::tick(world);
  if (isDashing() && dashCooldown_ < 50 &&
      (onGround || isInWater() || isPassenger())) {
    setDashing(false);
  }
  if (dashCooldown_ > 0)
    --dashCooldown_;
  if (isCamelSitting() && isInWater())
    standUpInstantly(world);
}

void CamelHusk::syncDataFields() { AbstractHorse::syncDataFields(); }

void CamelHusk::addAdditionalSaveData(nbt::Tag &compound) const {
  AbstractHorse::addAdditionalSaveData(compound);
  entity_nbt::addTag(compound, "LastPoseTick",
                     entity_nbt::intTag(4, lastPoseChangeTick()));
}

void CamelHusk::readAdditionalSaveData(const nbt::Tag &compound) {
  AbstractHorse::readAdditionalSaveData(compound);
  if (auto pt = entity_nbt::integerField(compound, "LastPoseTick")) {
    setLastPoseChangeTick(*pt);
    setPose(*pt < 0 ? Pose::Sitting : Pose::Standing);
  }
}

bool CamelHusk::isAllowedAdditionalSaveField(std::string_view name) const {
  return name == "LastPoseTick" ||
         AbstractHorse::isAllowedAdditionalSaveField(name);
}

// ===========================================================================
// Horse
// ===========================================================================

Horse::Horse(std::string_view typeId) : AbstractHorse(typeId) {
  entityData_.define(kDataTypeVariantId, EntityDataSerializer::Int, 0);
}

int Horse::typeVariant() const {
  return entityData_.get<int>(kDataTypeVariantId);
}

void Horse::setTypeVariant(int value) {
  entityData_.set(kDataTypeVariantId, value);
}

bool Horse::canMate(const Animal &partner) const {
  if (&partner == this)
    return false;
  const auto *horse = dynamic_cast<const AbstractHorse *>(&partner);
  if (!horse)
    return false;
  if (!dynamic_cast<const Horse *>(&partner) &&
      !dynamic_cast<const Donkey *>(&partner)) {
    return false;
  }
  return canParent() && horse->canParent();
}

std::shared_ptr<AgeableMob> Horse::getBreedOffspring(World &world,
                                                     const AgeableMob &partner) {
  if (dynamic_cast<const Donkey *>(&partner) != nullptr) {
    auto baby = std::make_shared<Mule>();
    inheritAttributes(world, partner, *baby);
    baby->setBaby(true);
    return baby;
  }
  const auto *horsePartner = dynamic_cast<const Horse *>(&partner);
  auto baby = std::make_shared<Horse>();
  baby->setBaby(true);
  const int vRoll = world.random.nextInt(9);
  Variant v = Variant::White;
  if (vRoll < 4)
    v = variant();
  else if (vRoll < 8 && horsePartner)
    v = horsePartner->variant();
  else
    v = static_cast<Variant>(world.random.nextInt(7));

  const int mRoll = world.random.nextInt(5);
  Markings m = Markings::None;
  if (mRoll < 2)
    m = markings();
  else if (mRoll < 4 && horsePartner)
    m = horsePartner->markings();
  else
    m = static_cast<Markings>(world.random.nextInt(5));

  baby->setVariantAndMarkings(v, m);
  inheritAttributes(world, partner, *baby);
  return baby;
}

SpawnGroupData Horse::finalizeSpawn(World &world, SpawnGroupData groupData,
                                    EntitySpawnReason reason) {
  const int v = world.random.nextInt(7);
  const int m = world.random.nextInt(5);
  setVariantAndMarkings(static_cast<Variant>(v), static_cast<Markings>(m));
  return AbstractHorse::finalizeSpawn(world, groupData, reason);
}

void Horse::syncDataFields() { AbstractHorse::syncDataFields(); }

void Horse::addAdditionalSaveData(nbt::Tag &compound) const {
  AbstractHorse::addAdditionalSaveData(compound);
  entity_nbt::addTag(compound, "Variant", entity_nbt::intTag(3, typeVariant()));
}

void Horse::readAdditionalSaveData(const nbt::Tag &compound) {
  AbstractHorse::readAdditionalSaveData(compound);
  setTypeVariant(
      static_cast<int>(entity_nbt::integerField(compound, "Variant").value_or(0)));
}

bool Horse::isAllowedAdditionalSaveField(std::string_view name) const {
  return name == "Variant" || AbstractHorse::isAllowedAdditionalSaveField(name);
}

// ===========================================================================
// Donkey
// ===========================================================================

Donkey::Donkey(std::string_view typeId) : AbstractChestedHorse(typeId) {}

bool Donkey::canMate(const Animal &partner) const {
  if (&partner == this)
    return false;
  const auto *horse = dynamic_cast<const AbstractHorse *>(&partner);
  if (!horse)
    return false;
  if (!dynamic_cast<const Donkey *>(&partner) &&
      !dynamic_cast<const Horse *>(&partner)) {
    return false;
  }
  return canParent() && horse->canParent();
}

std::shared_ptr<AgeableMob>
Donkey::getBreedOffspring(World &world, const AgeableMob &partner) {
  std::shared_ptr<AbstractHorse> baby;
  if (dynamic_cast<const Horse *>(&partner) != nullptr)
    baby = std::make_shared<Mule>();
  else
    baby = std::make_shared<Donkey>();
  inheritAttributes(world, partner, *baby);
  baby->setBaby(true);
  return baby;
}

// ===========================================================================
// Camel
// ===========================================================================

Camel::Camel(std::string_view typeId) : AbstractHorse(typeId) {
  entityData_.define(kDataDashId, EntityDataSerializer::Boolean, false);
  entityData_.define(kDataLastPoseChangeTickId, EntityDataSerializer::Long,
                     std::int64_t{0});
}

bool Camel::isDashing() const { return entityData_.get<bool>(kDataDashId); }

void Camel::setDashing(bool dashing) { entityData_.set(kDataDashId, dashing); }

std::int64_t Camel::lastPoseChangeTick() const {
  return entityData_.get<std::int64_t>(kDataLastPoseChangeTickId);
}

void Camel::setLastPoseChangeTick(std::int64_t tick) {
  entityData_.set(kDataLastPoseChangeTickId, tick);
}

void Camel::sitDown(World &world) {
  if (isCamelSitting())
    return;
  setLastPoseChangeTick(-world.gameTime());
  setPose(Pose::Sitting);
  world.playEntitySound("minecraft:entity.camel.sit", SoundSource::Neutral,
                        *this, 1.0f, 1.0f);
}

void Camel::standUp(World &world) {
  if (!isCamelSitting())
    return;
  setLastPoseChangeTick(world.gameTime());
  setPose(Pose::Standing);
  world.playEntitySound("minecraft:entity.camel.stand", SoundSource::Neutral,
                        *this, 1.0f, 1.0f);
}

void Camel::standUpInstantly(World &world) {
  setLastPoseChangeTick(world.gameTime() - 52);
  setPose(Pose::Standing);
}

void Camel::executeDashJump(float amount) {
  if (!isSaddled() || dashCooldown_ > 0 || !onGround)
    return;
  const double rad = static_cast<double>(yaw) * (kPi / 180.0);
  const Vec3 horiz{-std::sin(rad), 0.0, std::cos(rad)};
  const double mult = 22.2222 * static_cast<double>(amount) *
                      attributeValue(AttributeId::MovementSpeed);
  push(horiz.x * mult, 1.4285 * static_cast<double>(amount) * 0.42,
       horiz.z * mult);
  dashCooldown_ = kDashCooldownTicks;
  setDashing(true);
}

bool Camel::canAddPassenger(const Entity &) const {
  return passengers_.size() < 2;
}

bool Camel::isFood(const ItemStack &stack) const {
  return itemTagged(stack, "minecraft:camel_food") || stack.is(Items::CACTUS);
}

bool Camel::canMate(const Animal &partner) const {
  if (&partner == this)
    return false;
  const auto *other = dynamic_cast<const Camel *>(&partner);
  return other && canParent() && other->canParent();
}

std::shared_ptr<AgeableMob> Camel::getBreedOffspring(World &,
                                                     const AgeableMob &) {
  auto baby = std::make_shared<Camel>();
  baby->setBaby(true);
  return baby;
}

bool Camel::handleEating(World &world, ServerPlayer &player) {
  const bool canHeal = health() < maxHealth();
  const bool canBreed = isTamed() && getAge() == 0 && canFallInLove();
  const bool canGrow = canAgeUp();
  if (canHeal)
    heal(2.0f);
  if (canBreed)
    setInLove(world, &player);
  if (canGrow)
    ageUp(10, false);
  if (!canHeal && !canBreed && !canGrow)
    return false;
  if (!isSilent()) {
    world.playEntitySound("minecraft:entity.camel.eat", SoundSource::Neutral,
                          *this, 1.0f, 1.0f);
  }
  return true;
}

bool Camel::interact(World &world, ServerPlayer &player) {
  const ItemStack &held = player.getItemBySlot(EquipmentSlot::MainHand);
  if (!held.empty() && held.is(Items::SADDLE) && !isSaddled() && !isBaby()) {
    setItemSlot(EquipmentSlot::Saddle, ItemStack(Items::SADDLE, 1));
    consumeOne(player, held);
    world.playEntitySound("minecraft:entity.camel.saddle", SoundSource::Neutral,
                          *this, 0.5f, 1.0f);
    return true;
  }
  if (!held.empty() && isFood(held)) {
    if (handleEating(world, player)) {
      consumeOne(player, held);
      return true;
    }
    return false;
  }
  if (passengers_.size() < 2 && !isBaby() && !player.isShiftKeyDown()) {
    doPlayerRide(player);
    return true;
  }
  return false;
}

void Camel::actuallyHurt(World &world, const DamageSource &source,
                         float damage) {
  standUpInstantly(world);
  AbstractHorse::actuallyHurt(world, source, damage);
}

void Camel::tick(World &world) {
  AbstractHorse::tick(world);
  if (isDashing() && dashCooldown_ < 50 &&
      (onGround || isInWater() || isPassenger())) {
    setDashing(false);
  }
  if (dashCooldown_ > 0)
    --dashCooldown_;
  if (isCamelSitting() && isInWater())
    standUpInstantly(world);
}

void Camel::syncDataFields() { AbstractHorse::syncDataFields(); }

void Camel::addAdditionalSaveData(nbt::Tag &compound) const {
  AbstractHorse::addAdditionalSaveData(compound);
  entity_nbt::addTag(compound, "LastPoseTick",
                     entity_nbt::intTag(4, lastPoseChangeTick()));
}

void Camel::readAdditionalSaveData(const nbt::Tag &compound) {
  AbstractHorse::readAdditionalSaveData(compound);
  if (auto pt = entity_nbt::integerField(compound, "LastPoseTick")) {
    setLastPoseChangeTick(*pt);
    setPose(*pt < 0 ? Pose::Sitting : Pose::Standing);
  }
}

bool Camel::isAllowedAdditionalSaveField(std::string_view name) const {
  return name == "LastPoseTick" ||
         AbstractHorse::isAllowedAdditionalSaveField(name);
}

// ===========================================================================
// Llama
// ===========================================================================

Llama::Llama(std::string_view typeId) : AbstractChestedHorse(typeId) {
  entityData_.define(kDataStrengthId, EntityDataSerializer::Int, 1);
  entityData_.define(kDataVariantId, EntityDataSerializer::Int, 0);
  inventory_.clear();
}

int Llama::strength() const { return entityData_.get<int>(kDataStrengthId); }

void Llama::setStrength(int strength) {
  entityData_.set(kDataStrengthId, std::clamp(strength, 1, kMaxStrength));
  inventory_.resize(chestInventorySize());
}

int Llama::chestInventorySize() const {
  return hasChest() ? 3 * strength() : 0;
}

Llama::Variant Llama::variant() const {
  const int v = entityData_.get<int>(kDataVariantId);
  if (v < 0 || v > 3)
    return Variant::Creamy;
  return static_cast<Variant>(v);
}

void Llama::setVariant(Variant variant) {
  entityData_.set(kDataVariantId, static_cast<int>(variant));
}

void Llama::joinCaravan(const std::shared_ptr<Llama> &head) {
  leaveCaravan();
  if (!head || head.get() == this)
    return;
  caravanHead_ = head;
  if (auto self = std::dynamic_pointer_cast<Llama>(weak_from_this().lock())) {
    head->caravanTail_ = self;
  }
}

void Llama::leaveCaravan() {
  if (auto head = caravanHead_.lock()) {
    if (head->caravanTail_.lock().get() == this)
      head->caravanTail_.reset();
  }
  caravanHead_.reset();
}

void Llama::performRangedAttack(World &world, LivingEntity &target, float) {
  auto spit = std::make_shared<LlamaSpitEntity>(world, *this);
  const double xd = target.position.x - position.x;
  const double yd =
      (target.position.y + target.dimensions().height / 3.0) - spit->position.y;
  const double zd = target.position.z - position.z;
  const double yo = std::sqrt(xd * xd + zd * zd) * 0.2;
  spit->shoot(world, xd, yd + yo, zd, 1.5f, 10.0f);
  world.addEntity(std::move(spit));
  if (!isSilent()) {
    world.playEntitySound("minecraft:entity.llama.spit", SoundSource::Neutral,
                          *this, 1.0f, 1.0f);
  }
  didSpit_ = true;
}

bool Llama::isFood(const ItemStack &stack) const {
  return itemTagged(stack, "minecraft:llama_food") || stack.is(Items::WHEAT) ||
         stack.is(Items::HAY_BLOCK);
}

bool Llama::canMate(const Animal &partner) const {
  if (&partner == this)
    return false;
  const auto *other = dynamic_cast<const Llama *>(&partner);
  return other && canParent() && other->canParent();
}

std::shared_ptr<Llama> Llama::makeNewLlama() {
  return std::make_shared<Llama>();
}

std::shared_ptr<AgeableMob> Llama::getBreedOffspring(World &world,
                                                     const AgeableMob &partner) {
  auto baby = makeNewLlama();
  if (!baby)
    return nullptr;
  baby->setBaby(true);
  inheritAttributes(world, partner, *baby);
  const auto *otherLlama = dynamic_cast<const Llama *>(&partner);
  int babyStrength = world.random.nextInt(
                         std::max(strength(), otherLlama ? otherLlama->strength() : 1)) +
                     1;
  if (world.random.nextFloat() < 0.03f)
    ++babyStrength;
  baby->setStrength(babyStrength);
  baby->setVariant(
      (world.random.nextInt(2) == 0 || !otherLlama) ? variant() : otherLlama->variant());
  return baby;
}

void Llama::registerGoals() {
  AbstractChestedHorse::registerGoals();
  goalSelector().addGoal(
      3, std::make_unique<RangedAttackGoal>(*this, *this, 1.25, 40, 20.0f));
}

SpawnGroupData Llama::finalizeSpawn(World &world, SpawnGroupData groupData,
                                    EntitySpawnReason reason) {
  const int maxStr = world.random.nextFloat() < 0.04f ? 5 : 3;
  setStrength(1 + world.random.nextInt(maxStr));
  setVariant(static_cast<Variant>(world.random.nextInt(4)));
  return AbstractChestedHorse::finalizeSpawn(world, groupData, reason);
}

void Llama::syncDataFields() { AbstractChestedHorse::syncDataFields(); }

void Llama::addAdditionalSaveData(nbt::Tag &compound) const {
  AbstractChestedHorse::addAdditionalSaveData(compound);
  entity_nbt::addTag(compound, "Variant",
                     entity_nbt::intTag(3, static_cast<int>(variant())));
  entity_nbt::addTag(compound, "Strength", entity_nbt::intTag(3, strength()));
}

void Llama::readAdditionalSaveData(const nbt::Tag &compound) {
  setStrength(
      static_cast<int>(entity_nbt::integerField(compound, "Strength").value_or(1)));
  AbstractChestedHorse::readAdditionalSaveData(compound);
  if (auto v = entity_nbt::integerField(compound, "Variant")) {
    setVariant(static_cast<Variant>(std::clamp<int>(static_cast<int>(*v), 0, 3)));
  } else if (const nbt::Tag *vt = entity_nbt::field(compound, "Variant");
             vt && vt->isString()) {
    const auto s = vt->asStringView();
    if (s == "white")
      setVariant(Variant::White);
    else if (s == "brown")
      setVariant(Variant::Brown);
    else if (s == "gray")
      setVariant(Variant::Gray);
    else
      setVariant(Variant::Creamy);
  }
}

bool Llama::isAllowedAdditionalSaveField(std::string_view name) const {
  return name == "Variant" || name == "Strength" ||
         AbstractChestedHorse::isAllowedAdditionalSaveField(name);
}

// ===========================================================================
// TraderLlama
// ===========================================================================

TraderLlama::TraderLlama(std::string_view typeId) : Llama(typeId) {}

std::shared_ptr<Llama> TraderLlama::makeNewLlama() {
  auto baby = std::make_shared<TraderLlama>();
  baby->setPersistenceRequired();
  return baby;
}

void TraderLlama::aiStep(World &world) {
  Llama::aiStep(world);
  if (!isAlive() || isTamed() || isPersistenceRequired() || isAgeLocked()) {
    return;
  }
  const auto passengers = getPassengers();
  if (passengers.size() == 1 && passengers.front()->isPlayer())
    return;
  const auto holder = getLeashHolder();
  const auto *trader = dynamic_cast<const WanderingTrader *>(holder.get());
  if (!trader && (holder || hasLeash() || Mob::isLeashed()))
    return;
  if (trader) {
    despawnDelay_ = std::max(1, trader->getDespawnDelay()) - 1;
  } else if (despawnDelay_ > 0) {
    --despawnDelay_;
  }
  if (despawnDelay_ <= 0) {
    removeLeash(world);
    setLeashed(false);
    discard();
  }
}

void TraderLlama::addAdditionalSaveData(nbt::Tag &compound) const {
  Llama::addAdditionalSaveData(compound);
  entity_nbt::addTag(compound, "DespawnDelay",
                     entity_nbt::intTag(3, despawnDelay_));
}

void TraderLlama::readAdditionalSaveData(const nbt::Tag &compound) {
  Llama::readAdditionalSaveData(compound);
  despawnDelay_ = static_cast<int>(
      entity_nbt::integerField(compound, "DespawnDelay")
          .value_or(kDefaultDespawnDelay));
}

bool TraderLlama::isAllowedAdditionalSaveField(std::string_view name) const {
  return name == "DespawnDelay" || Llama::isAllowedAdditionalSaveField(name);
}

// ===========================================================================
// ZombieHorse
// ===========================================================================

ZombieHorse::ZombieHorse(std::string_view typeId) : AbstractHorse(typeId) {}

bool ZombieHorse::isMobControlled() const {
  if (passengers_.empty())
    return false;
  auto first = passengers_.front().lock();
  return first && dynamic_cast<const Mob *>(first.get()) != nullptr;
}

bool ZombieHorse::isFood(const ItemStack &stack) const {
  return itemTagged(stack, "minecraft:zombie_horse_food") ||
         stack.is(Items::RED_MUSHROOM);
}

bool ZombieHorse::interact(World &world, ServerPlayer &player) {
  setPersistenceRequired();
  return AbstractHorse::interact(world, player);
}

SpawnGroupData ZombieHorse::finalizeSpawn(World &world, SpawnGroupData groupData,
                                          EntitySpawnReason reason) {
  if (reason == EntitySpawnReason::Natural) {
    if (auto zombie =
            std::dynamic_pointer_cast<Mob>(createMob(world, "minecraft:zombie"))) {
      zombie->setPos(position);
      zombie->oldPosition = position;
      zombie->yaw = yaw;
      zombie->finalizeSpawn(world, SpawnGroupData{}, reason);
      zombie->setItemSlot(EquipmentSlot::MainHand,
                          ItemStack(Items::IRON_SPEAR, 1));
      zombie->startRiding(*this, true, false);
      world.addEntity(std::move(zombie));
    }
  }
  return AbstractHorse::finalizeSpawn(world, groupData, reason);
}

} // namespace tuff
