#include "tuff/world/entity/mob.hpp"
#include "tuff/world/entity/ai/goal/animal_goals.hpp"
#include "tuff/world/entity/ai/goal/common_goals.hpp"
#include "tuff/world/entity/player.hpp"
#include "tuff/world/item/item.hpp"
#include "world/entity/entity_nbt_helpers.hpp"

#include <array>
#include <memory>

namespace tuff {
namespace {

constexpr std::array<std::string_view, 16> kWoolItemNames{
    "minecraft:white_wool",      "minecraft:orange_wool",
    "minecraft:magenta_wool",    "minecraft:light_blue_wool",
    "minecraft:yellow_wool",     "minecraft:lime_wool",
    "minecraft:pink_wool",       "minecraft:gray_wool",
    "minecraft:light_gray_wool", "minecraft:cyan_wool",
    "minecraft:purple_wool",     "minecraft:blue_wool",
    "minecraft:brown_wool",      "minecraft:green_wool",
    "minecraft:red_wool",        "minecraft:black_wool",
};

void giveCowFilledResult(World &world, ServerPlayer &player,
                         const ItemStack &held, ItemStack filled) {
  if (player.creative) {
    if (player.onItemPickup)
      (void)player.onItemPickup(filled);
    return;
  }
  ItemStack updated = held;
  --updated.count;
  if (updated.count <= 0) {
    player.setItemSlot(EquipmentSlot::MainHand, std::move(filled));
  } else {
    player.setItemSlot(EquipmentSlot::MainHand, std::move(updated));
    const int accepted =
        player.onItemPickup ? player.onItemPickup(filled) : 0;
    if (accepted <= 0)
      world.spawnItemAt(player.position, std::string(filled.id()),
                        filled.count);
  }
}

} // namespace

// ===========================================================================
// Pig
// ===========================================================================

Pig::Pig(std::string_view typeId) : Animal(typeId) {}

bool Pig::isFood(const ItemStack &stack) const {
  if (stack.empty()) {
    return false;
  }
  const Item *item = stack.item();
  return item != nullptr && item->hasTag("minecraft:pig_food");
}

void Pig::registerGoals() {
  goalSelector().addGoal(0, std::make_unique<FloatGoal>(*this));
  goalSelector().addGoal(1, std::make_unique<PanicGoal>(*this, 1.25));
  goalSelector().addGoal(3, std::make_unique<BreedGoal>(*this, 1.0));
  goalSelector().addGoal(
      4, std::make_unique<TemptGoal>(
             *this, 1.2,
             [](const ItemStack &stack) {
               return !stack.empty() && stack.is(Items::CARROT_ON_A_STICK);
             },
             false));
  goalSelector().addGoal(
      4, std::make_unique<TemptGoal>(
             *this, 1.2, [this](const ItemStack &stack) { return isFood(stack); },
             false));
  goalSelector().addGoal(5, std::make_unique<FollowParentGoal>(*this, 1.1));
  goalSelector().addGoal(
      6, std::make_unique<WaterAvoidingRandomStrollGoal>(*this, 1.0));
  goalSelector().addGoal(7, std::make_unique<LookAtPlayerGoal>(*this, 6.0f));
  goalSelector().addGoal(8, std::make_unique<RandomLookAroundGoal>(*this));
}

std::shared_ptr<AgeableMob>
Pig::getBreedOffspring(World &world, const AgeableMob &partner) {
  (void)partner;
  auto offspring =
      std::dynamic_pointer_cast<AgeableMob>(createMob(world, "minecraft:pig"));
  if (offspring) {
    offspring->setSpawnReason(EntitySpawnReason::Breeding);
  }
  return offspring;
}

// ===========================================================================
// Cow
// ===========================================================================

Cow::Cow(std::string_view typeId) : Animal(typeId) {}

bool Cow::interact(World &world, ServerPlayer &player) {
  const ItemStack &held = player.getItemBySlot(EquipmentSlot::MainHand);
  if (!isBaby() && !held.empty() && held.is(Items::BUCKET)) {
    giveCowFilledResult(world, player, held,
                        itemStack(Items::MILK_BUCKET, 1));
    return true;
  }
  if (typeName() == "minecraft:mooshroom" && !isBaby() && !held.empty() &&
      held.is(Items::BOWL)) {
    giveCowFilledResult(world, player, held,
                        itemStack(Items::MUSHROOM_STEW, 1));
    return true;
  }
  return Animal::interact(world, player);
}

bool Cow::isFood(const ItemStack &stack) const {
  if (stack.empty()) {
    return false;
  }
  const Item *item = stack.item();
  return item != nullptr && item->hasTag("minecraft:cow_food");
}

void Cow::registerGoals() {
  goalSelector().addGoal(0, std::make_unique<FloatGoal>(*this));
  goalSelector().addGoal(1, std::make_unique<PanicGoal>(*this, 2.0));
  goalSelector().addGoal(2, std::make_unique<BreedGoal>(*this, 1.0));
  goalSelector().addGoal(
      3, std::make_unique<TemptGoal>(
             *this, 1.25, [this](const ItemStack &stack) { return isFood(stack); },
             false));
  goalSelector().addGoal(4, std::make_unique<FollowParentGoal>(*this, 1.25));
  goalSelector().addGoal(
      5, std::make_unique<WaterAvoidingRandomStrollGoal>(*this, 1.0));
  goalSelector().addGoal(6, std::make_unique<LookAtPlayerGoal>(*this, 6.0f));
  goalSelector().addGoal(7, std::make_unique<RandomLookAroundGoal>(*this));
}

std::shared_ptr<AgeableMob>
Cow::getBreedOffspring(World &world, const AgeableMob &partner) {
  (void)partner;
  auto offspring =
      std::dynamic_pointer_cast<AgeableMob>(createMob(world, typeName()));
  if (offspring) {
    offspring->setSpawnReason(EntitySpawnReason::Breeding);
  }
  return offspring;
}

// ===========================================================================
// Sheep
// ===========================================================================

Sheep::Sheep(std::string_view typeId) : Animal(typeId) {
  entityData_.define(kDataWoolId, EntityDataSerializer::Byte, std::int8_t{0});
}

std::uint8_t Sheep::color() const {
  return static_cast<std::uint8_t>(entityData_.get<std::int8_t>(kDataWoolId) &
                                   0x0F);
}

void Sheep::setColor(std::uint8_t colorId) {
  const std::uint8_t current =
      static_cast<std::uint8_t>(entityData_.get<std::int8_t>(kDataWoolId));
  entityData_.set(
      kDataWoolId,
      static_cast<std::int8_t>((current & 0xF0u) | (colorId & 0x0Fu)));
}

bool Sheep::isSheared() const {
  return (entityData_.get<std::int8_t>(kDataWoolId) & 0x10) != 0;
}

void Sheep::setSheared(bool sheared) {
  const std::uint8_t current =
      static_cast<std::uint8_t>(entityData_.get<std::int8_t>(kDataWoolId));
  const std::uint8_t next =
      sheared ? static_cast<std::uint8_t>(current | 0x10u)
              : static_cast<std::uint8_t>(current & ~0x10u);
  entityData_.set(kDataWoolId, static_cast<std::int8_t>(next));
}

std::uint8_t Sheep::getRandomSheepColor(Random &random) {
  const int roll = random.nextInt(100);
  if (roll < 5)
    return 15; // black
  if (roll < 10)
    return 7;  // gray
  if (roll < 15)
    return 8;  // light_gray
  if (roll < 18)
    return 12; // brown
  if (random.nextInt(500) == 0)
    return 6;  // pink
  return 0;    // white
}

std::string_view Sheep::woolItemNameForColor(std::uint8_t colorId) {
  return kWoolItemNames[colorId & 0x0Fu];
}

SpawnGroupData Sheep::finalizeSpawn(Random &random, float specialMultiplier,
                                    SpawnGroupData groupData,
                                    EntitySpawnReason reason) {
  setColor(getRandomSheepColor(random));
  return Animal::finalizeSpawn(random, specialMultiplier, groupData, reason);
}

bool Sheep::isFood(const ItemStack &stack) const {
  if (stack.empty()) {
    return false;
  }
  const Item *item = stack.item();
  return item != nullptr && item->hasTag("minecraft:sheep_food");
}

void Sheep::registerGoals() {
  auto eatGoal = std::make_unique<EatBlockGoal>(*this);
  eatBlockGoal_ = eatGoal.get();
  goalSelector().addGoal(0, std::make_unique<FloatGoal>(*this));
  goalSelector().addGoal(1, std::make_unique<PanicGoal>(*this, 1.25));
  goalSelector().addGoal(2, std::make_unique<BreedGoal>(*this, 1.0));
  goalSelector().addGoal(
      3, std::make_unique<TemptGoal>(
             *this, 1.1, [this](const ItemStack &stack) { return isFood(stack); },
             false));
  goalSelector().addGoal(4, std::make_unique<FollowParentGoal>(*this, 1.1));
  goalSelector().addGoal(5, std::move(eatGoal));
  goalSelector().addGoal(
      6, std::make_unique<WaterAvoidingRandomStrollGoal>(*this, 1.0));
  goalSelector().addGoal(7, std::make_unique<LookAtPlayerGoal>(*this, 6.0f));
  goalSelector().addGoal(8, std::make_unique<RandomLookAroundGoal>(*this));
}

void Sheep::customServerAiStep(World &world) {
  if (eatBlockGoal_) {
    eatAnimationTick_ = eatBlockGoal_->getEatAnimationTick();
  }
  Animal::customServerAiStep(world);
}

void Sheep::ate(World &world) {
  Animal::ate(world);
  setSheared(false);
  if (isBaby()) {
    ageUp(60);
  }
}

bool Sheep::interact(World &world, ServerPlayer &player) {
  const ItemStack &held = player.getItemBySlot(EquipmentSlot::MainHand);
  if (!held.empty() && held.is(Items::SHEARS)) {
    if (isAlive() && !isSheared() && !isBaby()) {
      const Vec3 spawnPos = position + Vec3{0.0, 0.5, 0.0};
      // Evaluate 26.1 `minecraft:shearing/sheep` while `sheared` is still false
      // (matching `Sheep.shear` condition checks on entity components/state).
      dropFromShearingLootTable(
          world, "minecraft:shearing/sheep", held, [&](ItemStack drop) {
            for (int i = 0; i < drop.count; ++i) {
              ItemStack single = drop;
              single.count = 1;
              const Vec3 vel{
                  (world.random.nextFloat() - world.random.nextFloat()) * 0.1,
                  0.2 + world.random.nextFloat() * 0.05,
                  (world.random.nextFloat() - world.random.nextFloat()) * 0.1};
              auto itemEnt = std::make_shared<ItemEntity>(
                  world, spawnPos, std::move(single), vel);
              itemEnt->pickupDelay = 10;
              world.addEntity(std::move(itemEnt));
            }
          });
      setSheared(true);
      ItemStack updated = held;
      if (updated.hurtAndBreak(1, player.creative, &world.random)) {
        player.broadcastBreakEvent(world, EquipmentSlot::MainHand);
      }
      player.setItemSlot(EquipmentSlot::MainHand, std::move(updated));
      return true;
    }
    return false;
  }
  return Animal::interact(world, player);
}

std::shared_ptr<AgeableMob>
Sheep::getBreedOffspring(World &world, const AgeableMob &partner) {
  auto child =
      std::dynamic_pointer_cast<Sheep>(createMob(world, "minecraft:sheep"));
  if (!child) {
    return nullptr;
  }
  child->setSpawnReason(EntitySpawnReason::Breeding);
  if (const auto *partnerSheep = dynamic_cast<const Sheep *>(&partner)) {
    // TODO: DyeColor::getMixedColor dye-crafting recipe mix.
    child->setColor(world.random.nextInt(2) == 0 ? color()
                                                 : partnerSheep->color());
  } else {
    child->setColor(color());
  }
  return child;
}

bool Sheep::isAllowedAdditionalSaveField(std::string_view name) const {
  return name == "Sheared" || name == "Color" ||
         Animal::isAllowedAdditionalSaveField(name);
}

void Sheep::addAdditionalSaveData(nbt::Tag &compound) const {
  Animal::addAdditionalSaveData(compound);
  entity_nbt::addTag(compound, "Sheared",
                     entity_nbt::intTag(1, isSheared() ? 1 : 0));
  entity_nbt::addTag(compound, "Color",
                     entity_nbt::intTag(1, static_cast<std::int8_t>(color())));
}

void Sheep::readAdditionalSaveData(const nbt::Tag &compound) {
  if (auto s = entity_nbt::integerField(compound, "Sheared"))
    setSheared(*s != 0);
  if (auto c = entity_nbt::integerField(compound, "Color"))
    setColor(static_cast<std::uint8_t>(*c));
  Animal::readAdditionalSaveData(compound);
}

// ===========================================================================
// Chicken
// ===========================================================================

Chicken::Chicken(std::string_view typeId) : Animal(typeId) {
  setPathfindingMalus(PathType::WATER, 0.0f);
}

void Chicken::registerGoals() {
  goalSelector().addGoal(0, std::make_unique<FloatGoal>(*this));
  goalSelector().addGoal(1, std::make_unique<PanicGoal>(*this, 1.4));
  goalSelector().addGoal(2, std::make_unique<BreedGoal>(*this, 1.0));
  goalSelector().addGoal(
      3, std::make_unique<TemptGoal>(
             *this, 1.0, [this](const ItemStack &stack) { return isFood(stack); },
             false));
  goalSelector().addGoal(4, std::make_unique<FollowParentGoal>(*this, 1.1));
  goalSelector().addGoal(
      5, std::make_unique<WaterAvoidingRandomStrollGoal>(*this, 1.0));
  goalSelector().addGoal(6, std::make_unique<LookAtPlayerGoal>(*this, 6.0f));
  goalSelector().addGoal(7, std::make_unique<RandomLookAroundGoal>(*this));
}

void Chicken::aiStep(World &world) {
  Animal::aiStep(world);
  flapSpeed = std::clamp(
      flapSpeed + (onGround ? -1.0f : 4.0f) * 0.3f, 0.0f, 1.0f);
  if (!onGround && deltaMovement.y < 0.0) {
    deltaMovement.y *= 0.6;
  }
  if (isAlive() && !isBaby() && !isChickenJockey_ && --eggTime_ <= 0) {
    spawnAtLocation(world, itemStack("minecraft:egg", 1));
    eggTime_ = world.random.nextInt(6000) + 6000;
  }
}

bool Chicken::isFood(const ItemStack &stack) const {
  if (stack.empty()) {
    return false;
  }
  const Item *item = stack.item();
  return item != nullptr && item->hasTag("minecraft:chicken_food");
}

int Chicken::getBaseExperienceReward(World &world) const {
  return isChickenJockey_ ? 10 : Animal::getBaseExperienceReward(world);
}

std::shared_ptr<AgeableMob>
Chicken::getBreedOffspring(World &world, const AgeableMob &partner) {
  (void)partner;
  auto offspring =
      std::dynamic_pointer_cast<AgeableMob>(createMob(world, "minecraft:chicken"));
  if (offspring) {
    offspring->setSpawnReason(EntitySpawnReason::Breeding);
  }
  return offspring;
}

SpawnGroupData Chicken::finalizeSpawn(Random &random, float specialMultiplier,
                                      SpawnGroupData groupData,
                                      EntitySpawnReason reason) {
  eggTime_ = random.nextInt(6000) + 6000;
  return Animal::finalizeSpawn(random, specialMultiplier, groupData, reason);
}

bool Chicken::isAllowedAdditionalSaveField(std::string_view name) const {
  return name == "EggLayTime" || name == "IsChickenJockey" ||
         Animal::isAllowedAdditionalSaveField(name);
}

void Chicken::addAdditionalSaveData(nbt::Tag &compound) const {
  Animal::addAdditionalSaveData(compound);
  entity_nbt::addTag(compound, "IsChickenJockey",
                     entity_nbt::intTag(1, isChickenJockey_ ? 1 : 0));
  entity_nbt::addTag(compound, "EggLayTime", entity_nbt::intTag(3, eggTime_));
}

void Chicken::readAdditionalSaveData(const nbt::Tag &compound) {
  if (auto j = entity_nbt::integerField(compound, "IsChickenJockey"))
    isChickenJockey_ = (*j != 0);
  if (auto e = entity_nbt::integerField(compound, "EggLayTime"))
    eggTime_ = static_cast<int>(*e);
  Animal::readAdditionalSaveData(compound);
}

} // namespace tuff
