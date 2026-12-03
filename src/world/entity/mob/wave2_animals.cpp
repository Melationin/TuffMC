#include "tuff/world/entity/mob.hpp"
#include "tuff/world/entity/mob/wave2_animals.hpp"
#include "tuff/world/entity/ai/goal/common_goals.hpp"
#include "tuff/world/entity/entity_event.hpp"
#include "tuff/world/entity/player.hpp"
#include "tuff/world/item/item.hpp"
#include "tuff/world/item/item_use.hpp"
#include "tuff/world/level/world.hpp"
#include "world/entity/entity_nbt_helpers.hpp"

#include <algorithm>
#include <limits>
#include <memory>

namespace tuff {
namespace {

class DolphinSwimToTreasureGoal final : public Goal {
public:
  explicit DolphinSwimToTreasureGoal(Dolphin &dolphin) : dolphin_(dolphin) {}

  bool canUse(World &) override {
    return dolphin_.gotFish() && dolphin_.airSupply() >= 100;
  }

  bool canContinueToUse(World &) override {
    return !stuck_ && dolphin_.gotFish() && dolphin_.airSupply() >= 100 &&
           dolphin_.treasurePos().has_value();
  }

  void start(World &world) override {
    stuck_ = false;
    if (dolphin_.treasurePos().has_value()) {
      dolphin_.triggerTreasureSearch(world);
    } else {
      stuck_ = true;
    }
  }

  void stop(World &) override {
    if (stuck_ || !dolphin_.treasurePos().has_value()) {
      dolphin_.setGotFish(false);
    }
  }

  void tick(World &world) override {
    if (dolphin_.treasurePos().has_value() && world.random.nextInt(80) == 0) {
      dolphin_.triggerTreasureSearch(world);
    }
  }

private:
  Dolphin &dolphin_;
  bool stuck_ = false;
};

void consumeOnePlayerHandItem(ServerPlayer &player, const ItemStack &held) {
  if (player.creative || held.empty())
    return;
  ItemStack updated = held;
  --updated.count;
  player.setItemSlot(EquipmentSlot::MainHand,
                     updated.count > 0 ? std::move(updated) : ItemStack{});
}

} // namespace

// ===========================================================================
// Dolphin
// ===========================================================================

Dolphin::Dolphin(std::string_view typeId) : AgeableWaterCreature(typeId) {
  entityData_.define(kDataGotFishId, EntityDataSerializer::Boolean, false);
  entityData_.define(kDataMoistnessLevelId, EntityDataSerializer::Int,
                     kTotalMoistnessLevel);
  setCanPickUpLoot(true);
}

bool Dolphin::gotFish() const { return entityData_.get<bool>(kDataGotFishId); }

void Dolphin::setGotFish(bool gotFish) {
  entityData_.set(kDataGotFishId, gotFish);
}

int Dolphin::moistnessLevel() const {
  return entityData_.get<int>(kDataMoistnessLevelId);
}

void Dolphin::setMoistnessLevel(int level) {
  entityData_.set(kDataMoistnessLevelId, level);
}

void Dolphin::triggerTreasureSearch(World &world) {
  world.broadcastEntityEvent(*this, EntityEvent::DolphinLookingForTreasure);
}

void Dolphin::registerGoals() {
  goalSelector().addGoal(
      1, std::make_unique<DolphinSwimToTreasureGoal>(*this));
  goalSelector().addGoal(4, std::make_unique<RandomLookAroundGoal>(*this));
  goalSelector().addGoal(5, std::make_unique<LookAtPlayerGoal>(*this, 6.0f));
}

std::shared_ptr<AgeableMob>
Dolphin::getBreedOffspring(World &world, const AgeableMob &partner) {
  (void)partner;
  auto baby = std::dynamic_pointer_cast<AgeableMob>(
      createMob(world, "minecraft:dolphin"));
  if (baby)
    baby->setSpawnReason(EntitySpawnReason::Breeding);
  return baby;
}

bool Dolphin::isAllowedAdditionalSaveField(std::string_view name) const {
  return name == "GotFish" || name == "Moistness" ||
         AgeableWaterCreature::isAllowedAdditionalSaveField(name);
}

void Dolphin::addAdditionalSaveData(nbt::Tag &compound) const {
  AgeableWaterCreature::addAdditionalSaveData(compound);
  entity_nbt::addTag(compound, "GotFish",
                     nbt_util::byteTag(gotFish() ? 1 : 0));
  entity_nbt::addTag(compound, "Moistness",
                     nbt_util::int32Tag(moistnessLevel()));
}

void Dolphin::readAdditionalSaveData(const nbt::Tag &compound) {
  AgeableWaterCreature::readAdditionalSaveData(compound);
  if (auto g = entity_nbt::integerField(compound, "GotFish"))
    setGotFish(*g != 0);
  if (auto m = entity_nbt::integerField(compound, "Moistness"))
    setMoistnessLevel(static_cast<int>(*m));
}

// ===========================================================================
// Fox
// ===========================================================================

Fox::Fox(std::string_view typeId) : Animal(typeId) {
  entityData_.define(kDataTypeId, EntityDataSerializer::Int, 0);
  entityData_.define(kDataFlagsId, EntityDataSerializer::Byte, std::int8_t{0});
  entityData_.define(kDataTrustedId0,
                     EntityDataSerializer::OptionalLivingEntityReference,
                     std::optional<EntityUuid>{});
  entityData_.define(kDataTrustedId1,
                     EntityDataSerializer::OptionalLivingEntityReference,
                     std::optional<EntityUuid>{});
  setCanPickUpLoot(true);
}

int Fox::variantId() const { return entityData_.get<int>(kDataTypeId); }

void Fox::setVariantId(int variantId) {
  entityData_.set(kDataTypeId, std::clamp(variantId, 0, 1));
}

void Fox::registerGoals() {
  goalSelector().addGoal(0, std::make_unique<FloatGoal>(*this));
  goalSelector().addGoal(
      11, std::make_unique<WaterAvoidingRandomStrollGoal>(*this, 1.0));
  goalSelector().addGoal(12, std::make_unique<LookAtPlayerGoal>(*this, 24.0f));
}

void Fox::aiStep(World &world) {
  if (isAlive() && isEffectiveAi()) {
    ++ticksSinceEaten_;
    ItemStack inMouth = getItemBySlot(EquipmentSlot::MainHand);
    const bool canEat =
        !inMouth.empty() && inMouth.item() && inMouth.item()->isFood();
    if (canEat) {
      if (ticksSinceEaten_ > 600) {
        ItemUseParams params;
        params.eyePos = eyePosition();
        params.yaw = yaw;
        params.pitch = pitch;
        (void)finishUsingItem(world, inMouth, params);
        setItemSlot(EquipmentSlot::MainHand,
                    inMouth.empty() ? ItemStack{} : std::move(inMouth));
        ticksSinceEaten_ = 0;
      } else if (ticksSinceEaten_ > 560 && world.random.nextFloat() < 0.1f) {
        world.playSound("minecraft:entity.fox.eat", SoundSource::Neutral,
                        position, 1.0f, 1.0f);
        world.broadcastEntityEvent(*this, EntityEvent::FoxEat);
      }
    }
  }
  Animal::aiStep(world);
}

bool Fox::isFood(const ItemStack &stack) const {
  return !stack.empty() && stack.item() &&
         stack.item()->hasTag("minecraft:fox_food");
}

std::shared_ptr<AgeableMob>
Fox::getBreedOffspring(World &world, const AgeableMob &partner) {
  (void)partner;
  auto baby =
      std::dynamic_pointer_cast<AgeableMob>(createMob(world, "minecraft:fox"));
  if (baby)
    baby->setSpawnReason(EntitySpawnReason::Breeding);
  return baby;
}

bool Fox::isAllowedAdditionalSaveField(std::string_view name) const {
  return name == "Type" || name == "Sitting" || name == "Crouching" ||
         name == "Sleeping" || Animal::isAllowedAdditionalSaveField(name);
}

void Fox::addAdditionalSaveData(nbt::Tag &compound) const {
  Animal::addAdditionalSaveData(compound);
  entity_nbt::addTag(
      compound, "Type",
      nbt_util::strTag(variantId() == 1 ? "snow" : "red"));
}

void Fox::readAdditionalSaveData(const nbt::Tag &compound) {
  Animal::readAdditionalSaveData(compound);
  if (const nbt::Tag *t = nbt_util::getField(compound, "Type");
      t && t->isString()) {
    setVariantId(t->asString() == "snow" ? 1 : 0);
  }
}

// ===========================================================================
// Parrot
// ===========================================================================

Parrot::Parrot(std::string_view typeId) : TamableAnimal(typeId) {
  entityData_.define(kDataVariantId, EntityDataSerializer::Int, 0);
}

int Parrot::variantId() const { return entityData_.get<int>(kDataVariantId); }

void Parrot::setVariantId(int variantId) {
  entityData_.set(kDataVariantId, std::clamp(variantId, 0, 4));
}

void Parrot::aiStep(World &world) {
  TamableAnimal::aiStep(world);
  flapSpeed = std::clamp(
      flapSpeed + (!onGround && !isPassenger() ? 4.0f : -1.0f) * 0.3f, 0.0f,
      1.0f);
  if (!onGround && deltaMovement.y < 0.0) {
    deltaMovement.y *= 0.6;
  }
}

void Parrot::registerGoals() {
  goalSelector().addGoal(0, std::make_unique<FloatGoal>(*this));
  goalSelector().addGoal(1, std::make_unique<LookAtPlayerGoal>(*this, 8.0f));
  goalSelector().addGoal(2, std::make_unique<SitWhenOrderedToGoal>(*this));
  goalSelector().addGoal(
      2, std::make_unique<FollowOwnerGoal>(*this, 1.0, 5.0f, 1.0f));
}

bool Parrot::hurtServer(World &world, const DamageSource &source,
                        float amount) {
  if (isDeadOrDying())
    return false;
  setOrderedToSit(false);
  return TamableAnimal::hurtServer(world, source, amount);
}

bool Parrot::interact(World &world, ServerPlayer &player) {
  const ItemStack &held = player.getItemBySlot(EquipmentSlot::MainHand);
  if (!isTame() && !held.empty() && held.item() &&
      held.item()->hasTag("minecraft:parrot_food")) {
    consumeOnePlayerHandItem(player, held);
    world.playSound("minecraft:entity.parrot.eat", SoundSource::Neutral,
                    position, 1.0f,
                    1.0f +
                        (world.random.nextFloat() - world.random.nextFloat()) *
                            0.2f);
    if (world.random.nextInt(10) == 0) {
      tame(player);
      world.broadcastEntityEvent(*this, EntityEvent::TamingSucceeded);
    } else {
      world.broadcastEntityEvent(*this, EntityEvent::TamingFailed);
    }
    return true;
  }
  if (!held.empty() && held.item() &&
      held.item()->hasTag("minecraft:parrot_poisonous_food")) {
    consumeOnePlayerHandItem(player, held);
    addEffect(MobEffectInstance{MobEffectId::Poison, 900, 0}, &player);
    if (player.creative || !isInvulnerable()) {
      hurtServer(world,
                 DamageSource::fromKind(DamageKind::PlayerAttack, &player,
                                        &player),
                 std::numeric_limits<float>::max());
    }
    return true;
  }
  if (isTame() && isOwnedBy(player)) {
    setOrderedToSit(!isOrderedToSit());
    return true;
  }
  return TamableAnimal::interact(world, player);
}

bool Parrot::isAllowedAdditionalSaveField(std::string_view name) const {
  return name == "Variant" || TamableAnimal::isAllowedAdditionalSaveField(name);
}

void Parrot::addAdditionalSaveData(nbt::Tag &compound) const {
  TamableAnimal::addAdditionalSaveData(compound);
  entity_nbt::addTag(compound, "Variant", nbt_util::int32Tag(variantId()));
}

void Parrot::readAdditionalSaveData(const nbt::Tag &compound) {
  TamableAnimal::readAdditionalSaveData(compound);
  if (auto v = entity_nbt::integerField(compound, "Variant"))
    setVariantId(static_cast<int>(*v));
}

// ===========================================================================
// Goat
// ===========================================================================

Goat::Goat(std::string_view typeId) : Animal(typeId) {
  entityData_.define(kDataIsScreamingGoatId, EntityDataSerializer::Boolean,
                     false);
  entityData_.define(kDataHasLeftHornId, EntityDataSerializer::Boolean, true);
  entityData_.define(kDataHasRightHornId, EntityDataSerializer::Boolean, true);
}

bool Goat::isScreamingGoat() const {
  return entityData_.get<bool>(kDataIsScreamingGoatId);
}

void Goat::setScreamingGoat(bool screaming) {
  entityData_.set(kDataIsScreamingGoatId, screaming);
}

bool Goat::hasLeftHorn() const {
  return entityData_.get<bool>(kDataHasLeftHornId);
}

bool Goat::hasRightHorn() const {
  return entityData_.get<bool>(kDataHasRightHornId);
}

void Goat::startRam(World &world) {
  isLoweringHead_ = true;
  world.broadcastEntityEvent(*this, EntityEvent::StartRam);
}

void Goat::endRam(World &world) {
  isLoweringHead_ = false;
  world.broadcastEntityEvent(*this, EntityEvent::EndRam);
}

void Goat::registerGoals() {
  goalSelector().addGoal(0, std::make_unique<FloatGoal>(*this));
  goalSelector().addGoal(
      4, std::make_unique<WaterAvoidingRandomStrollGoal>(*this, 1.0));
  goalSelector().addGoal(5, std::make_unique<LookAtPlayerGoal>(*this, 6.0f));
}

void Goat::aiStep(World &world) {
  if (isLoweringHead_) {
    ++lowerHeadTick_;
  } else {
    lowerHeadTick_ -= 2;
  }
  lowerHeadTick_ = std::clamp(lowerHeadTick_, 0, 20);
  Animal::aiStep(world);
}

bool Goat::isFood(const ItemStack &stack) const {
  return !stack.empty() && stack.item() &&
         stack.item()->hasTag("minecraft:goat_food");
}

std::shared_ptr<AgeableMob>
Goat::getBreedOffspring(World &world, const AgeableMob &partner) {
  (void)partner;
  auto baby =
      std::dynamic_pointer_cast<AgeableMob>(createMob(world, "minecraft:goat"));
  if (baby)
    baby->setSpawnReason(EntitySpawnReason::Breeding);
  return baby;
}

bool Goat::isAllowedAdditionalSaveField(std::string_view name) const {
  return name == "IsScreamingGoat" || name == "HasLeftHorn" ||
         name == "HasRightHorn" || Animal::isAllowedAdditionalSaveField(name);
}

void Goat::addAdditionalSaveData(nbt::Tag &compound) const {
  Animal::addAdditionalSaveData(compound);
  entity_nbt::addTag(compound, "IsScreamingGoat",
                     nbt_util::byteTag(isScreamingGoat() ? 1 : 0));
  entity_nbt::addTag(compound, "HasLeftHorn",
                     nbt_util::byteTag(hasLeftHorn() ? 1 : 0));
  entity_nbt::addTag(compound, "HasRightHorn",
                     nbt_util::byteTag(hasRightHorn() ? 1 : 0));
}

void Goat::readAdditionalSaveData(const nbt::Tag &compound) {
  Animal::readAdditionalSaveData(compound);
  if (auto s = entity_nbt::integerField(compound, "IsScreamingGoat"))
    setScreamingGoat(*s != 0);
  if (auto l = entity_nbt::integerField(compound, "HasLeftHorn"))
    entityData_.set(kDataHasLeftHornId, *l != 0);
  if (auto r = entity_nbt::integerField(compound, "HasRightHorn"))
    entityData_.set(kDataHasRightHornId, *r != 0);
}

// ===========================================================================
// Armadillo
// ===========================================================================

Armadillo::Armadillo(std::string_view typeId) : Animal(typeId) {
  entityData_.define(kDataArmadilloStateId,
                     EntityDataSerializer::ArmadilloState,
                     static_cast<int>(ArmadilloState::Idle));
}

Armadillo::ArmadilloState Armadillo::state() const {
  return static_cast<ArmadilloState>(
      entityData_.get<int>(kDataArmadilloStateId));
}

void Armadillo::switchToState(ArmadilloState state) {
  entityData_.set(kDataArmadilloStateId, static_cast<int>(state));
  inStateTicks_ = 0;
}

void Armadillo::triggerPeek(World &world) {
  world.broadcastEntityEvent(*this, EntityEvent::ArmadilloPeek);
}

void Armadillo::registerGoals() {
  goalSelector().addGoal(0, std::make_unique<FloatGoal>(*this));
  goalSelector().addGoal(
      4, std::make_unique<WaterAvoidingRandomStrollGoal>(*this, 1.0));
  goalSelector().addGoal(5, std::make_unique<LookAtPlayerGoal>(*this, 6.0f));
}

void Armadillo::aiStep(World &world) {
  ++inStateTicks_;
  if (state() == ArmadilloState::Scared) {
    if (nextPeekTimer_ > 0)
      --nextPeekTimer_;
    if (nextPeekTimer_ == 0 && onGround && dangerDetected_) {
      triggerPeek(world);
      nextPeekTimer_ = 53 + 100 + world.random.nextInt(301);
    }
  }
  Animal::aiStep(world);
}

bool Armadillo::isFood(const ItemStack &stack) const {
  return !stack.empty() && stack.item() &&
         stack.item()->hasTag("minecraft:armadillo_food");
}

std::shared_ptr<AgeableMob>
Armadillo::getBreedOffspring(World &world, const AgeableMob &partner) {
  (void)partner;
  auto baby = std::dynamic_pointer_cast<AgeableMob>(
      createMob(world, "minecraft:armadillo"));
  if (baby)
    baby->setSpawnReason(EntitySpawnReason::Breeding);
  return baby;
}

bool Armadillo::isAllowedAdditionalSaveField(std::string_view name) const {
  return name == "state" || Animal::isAllowedAdditionalSaveField(name);
}

void Armadillo::addAdditionalSaveData(nbt::Tag &compound) const {
  Animal::addAdditionalSaveData(compound);
  std::string_view stateStr = "idle";
  switch (state()) {
  case ArmadilloState::Rolling:
    stateStr = "rolling";
    break;
  case ArmadilloState::Scared:
    stateStr = "scared";
    break;
  case ArmadilloState::Unrolling:
    stateStr = "unrolling";
    break;
  case ArmadilloState::Idle:
    break;
  }
  entity_nbt::addTag(compound, "state", nbt_util::strTag(stateStr));
}

void Armadillo::readAdditionalSaveData(const nbt::Tag &compound) {
  Animal::readAdditionalSaveData(compound);
  if (const nbt::Tag *s = nbt_util::getField(compound, "state");
      s && s->isString()) {
    const auto &sv = s->asString();
    if (sv == "rolling")
      switchToState(ArmadilloState::Rolling);
    else if (sv == "scared")
      switchToState(ArmadilloState::Scared);
    else if (sv == "unrolling")
      switchToState(ArmadilloState::Unrolling);
    else
      switchToState(ArmadilloState::Idle);
  }
}

} // namespace tuff
