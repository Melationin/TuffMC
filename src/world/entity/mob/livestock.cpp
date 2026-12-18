#include "tuff/world/entity/item/item_entity.hpp"
#include "tuff/world/entity/mob/livestock.hpp"
#include "tuff/world/entity/ai/goal/animal_goals.hpp"
#include "tuff/world/entity/ai/goal/common_goals.hpp"
#include "tuff/world/entity/player.hpp"
#include "tuff/world/item/item.hpp"
#include "tuff/world/level/gameevent/game_event.hpp"
#include "world/entity/entity_nbt_helpers.hpp"

#include <array>
#include <memory>

namespace tuff {
namespace {

enum class FarmAnimalClimate { Temperate, Warm, Cold };

FarmAnimalClimate farmAnimalClimate(const World &world, Pos pos) {
  const auto biome = world.getBiome(pos);
  if (world.hasTag(biome, BiomeTag::SpawnsWarmVariantFarmAnimals))
    return FarmAnimalClimate::Warm;
  if (world.hasTag(biome, BiomeTag::SpawnsColdVariantFarmAnimals))
    return FarmAnimalClimate::Cold;
  return FarmAnimalClimate::Temperate;
}

std::uint8_t rollSheepColor(Random &random, FarmAnimalClimate climate) {
  // Each row holds the three 5% colors, the 3% color and the common color.
  constexpr std::uint8_t colors[][5] = {
      {15, 7, 8, 12, 0},  // Temperate
      {7, 8, 0, 15, 12},  // Warm
      {8, 7, 0, 12, 15},  // Cold
  };
  const auto &palette = colors[static_cast<int>(climate)];
  const int roll = random.nextInt(100);
  if (roll < 15)
    return palette[roll / 5];
  if (roll < 18)
    return palette[3];
  return random.nextInt(500) == 499 ? 6 : palette[4]; // pink
}

constexpr std::array<std::string_view, 3> kChickenVariantNames{
    "minecraft:cold", "minecraft:temperate", "minecraft:warm"};

Chicken::Variant readChickenVariant(const nbt::Tag &compound) {
  const auto *tag = entity_nbt::field(compound, "variant");
  if (tag && tag->isString()) {
    const auto &name = tag->asString();
    if (name == "minecraft:cold" || name == "cold")
      return Chicken::Variant::Cold;
    if (name == "minecraft:warm" || name == "warm")
      return Chicken::Variant::Warm;
  }
  return Chicken::Variant::Temperate;
}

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
    if (!player.onItemPickup || player.onItemPickup(filled) == 0)
      world.spawnItemAt(player.position, filled);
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
      world.spawnItemAt(player.position, filled);
  }
}

std::optional<nbt::Tag> flowerStewEffects(const ItemStack &flower) {
  struct Effect {
    std::string_view flower;
    std::string_view id;
    int ticks;
  };
  static constexpr Effect effects[] = {
      {"minecraft:dandelion", "minecraft:saturation", 7},
      {"minecraft:golden_dandelion", "minecraft:saturation", 7},
      {"minecraft:blue_orchid", "minecraft:saturation", 7},
      {"minecraft:poppy", "minecraft:night_vision", 100},
      {"minecraft:torchflower", "minecraft:night_vision", 100},
      {"minecraft:allium", "minecraft:fire_resistance", 60},
      {"minecraft:azure_bluet", "minecraft:blindness", 220},
      {"minecraft:open_eyeblossom", "minecraft:blindness", 220},
      {"minecraft:closed_eyeblossom", "minecraft:nausea", 140},
      {"minecraft:red_tulip", "minecraft:weakness", 140},
      {"minecraft:orange_tulip", "minecraft:weakness", 140},
      {"minecraft:white_tulip", "minecraft:weakness", 140},
      {"minecraft:pink_tulip", "minecraft:weakness", 140},
      {"minecraft:oxeye_daisy", "minecraft:regeneration", 140},
      {"minecraft:cornflower", "minecraft:jump_boost", 100},
      {"minecraft:wither_rose", "minecraft:wither", 140},
      {"minecraft:lily_of_the_valley", "minecraft:poison", 220},
  };
  for (const auto &effect : effects) {
    if (flower.id() == effect.flower) {
      auto entry = nbt::Tag::makeCompound();
      entity_nbt::addTag(entry, "id", entity_nbt::strTag(effect.id));
      entity_nbt::addTag(entry, "duration",
                         entity_nbt::intTag(3, effect.ticks));
      auto list = nbt::Tag::makeList();
      list.asList().push_back(std::move(entry));
      return list;
    }
  }
  return std::nullopt;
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
// Mooshroom
// ===========================================================================

Mooshroom::Mooshroom(std::string_view typeId) : Cow(typeId) {
  entityData_.define(kDataTypeId, EntityDataSerializer::Int,
                     static_cast<int>(Variant::Red));
}

Mooshroom::Variant Mooshroom::variant() const {
  return entityData_.get<int>(kDataTypeId) == static_cast<int>(Variant::Brown)
             ? Variant::Brown
             : Variant::Red;
}

void Mooshroom::setVariant(Variant v) {
  entityData_.set(kDataTypeId, static_cast<int>(v));
}

std::string_view Mooshroom::variantName() const {
  return variant() == Variant::Brown ? "brown" : "red";
}

void Mooshroom::setVariantName(std::string_view name) {
  if (name == "brown" || name == "minecraft:brown")
    setVariant(Variant::Brown);
  else
    setVariant(Variant::Red);
}

void Mooshroom::toggleVariant() {
  setVariant(variant() == Variant::Red ? Variant::Brown : Variant::Red);
}

void Mooshroom::shear(World &world, SoundSource source, const ItemStack &tool) {
  world.playSound("minecraft:entity.mooshroom.shear", source, position, 1.0f,
                  1.0f);
  const Vec3 dropPos = position + Vec3{0.0, dimensions().height, 0.0};
  dropFromShearingLootTable(
      world, "minecraft:shearing/mooshroom", tool, [&](ItemStack drop) {
        for (int i = 0; i < drop.count; ++i) {
          ItemStack single = drop;
          single.count = 1;
          auto itemEnt =
              std::make_shared<ItemEntity>(world, dropPos, std::move(single));
          world.addEntity(std::move(itemEnt));
        }
      });
  world.sendParticles(
      "minecraft:explosion",
      Vec3{position.x, position.y + dimensions().height * 0.5, position.z}, 1,
      Vec3{}, 0.0f);
  if (auto cow = createMob(world, "minecraft:cow")) {
    cow->setPos(position.x, position.y, position.z);
    cow->yaw = yaw;
    cow->pitch = pitch;
    cow->yBodyRot = yBodyRot;
    cow->yBodyRotO = yBodyRot;
    cow->setYHeadRot(yHeadRot);
    cow->setOldPosAndRot();
    cow->setHealth(health());
    cow->setAge(age);
    cow->setNoAi(isNoAi());
    if (persistenceRequired)
      cow->setPersistenceRequired();
    if (customName().has_value()) {
      cow->setCustomName(customName());
      cow->setCustomNameVisible(isCustomNameVisible());
    }
    world.addEntity(std::move(cow));
  }
  discard();
}

bool Mooshroom::interact(World &world, ServerPlayer &player) {
  const ItemStack &held = player.getItemBySlot(EquipmentSlot::MainHand);
  if (!isBaby() && held.is(Items::BOWL)) {
    const bool suspicious = stewEffects_.has_value();
    ItemStack stew(suspicious ? Items::SUSPICIOUS_STEW : Items::MUSHROOM_STEW,
                   1);
    if (suspicious) {
      ItemComponentData data;
      data.setExtra(ComponentId::SuspiciousStewEffects,
                    std::move(*stewEffects_));
      stew = withItemComponents(std::move(stew), std::move(data));
      stewEffects_.reset();
    }
    giveCowFilledResult(world, player, held, std::move(stew));
    world.playEntitySound(suspicious
                              ? "minecraft:entity.mooshroom.suspicious_milk"
                              : "minecraft:entity.mooshroom.milk",
                          SoundSource::Neutral, *this, 1.0f, 1.0f);
    return true;
  }
  if (!isBaby() && variant() == Variant::Brown) {
    if (auto effects = flowerStewEffects(held)) {
      if (!stewEffects_) {
        usePlayerItem(world, player, held);
        stewEffects_ = std::move(effects);
        world.playEntitySound("minecraft:entity.mooshroom.eat",
                              SoundSource::Neutral, *this, 2.0f, 1.0f);
      } else {
        world.sendParticles("minecraft:smoke", position, 2,
                            Vec3{0.25, 0.25, 0.25}, 0.0f);
      }
      return true;
    }
  }
  if (!held.empty() && held.is(Items::SHEARS) && readyForShearing()) {
    shear(world, SoundSource::Players, held);
    world.gameEvent(GameEventId::Shear, position,
                    GameEventContext::of(&player));
    ItemStack updated = held;
    if (updated.hurtAndBreak(1, player.creative, &world.random)) {
      player.broadcastBreakEvent(world, EquipmentSlot::MainHand);
    }
    player.setItemSlot(EquipmentSlot::MainHand, std::move(updated));
    return true;
  }
  return Cow::interact(world, player);
}

std::shared_ptr<AgeableMob>
Mooshroom::getBreedOffspring(World &world, const AgeableMob &partner) {
  auto offspring = std::dynamic_pointer_cast<Mooshroom>(
      createMob(world, "minecraft:mooshroom"));
  if (!offspring)
    return nullptr;
  const auto *mate = dynamic_cast<const Mooshroom *>(&partner);
  const Variant selfVar = variant();
  const Variant mateVar = mate ? mate->variant() : selfVar;
  Variant childVar = selfVar;
  if (selfVar == mateVar && world.random.nextInt(1024) == 0) {
    childVar = (selfVar == Variant::Brown) ? Variant::Red : Variant::Brown;
  } else {
    childVar = (world.random.nextInt(2) == 0) ? selfVar : mateVar;
  }
  offspring->setVariant(childVar);
  offspring->setSpawnReason(EntitySpawnReason::Breeding);
  return offspring;
}

void Mooshroom::syncDataFields() {
  Cow::syncDataFields();
  entityData_.set(kDataTypeId, static_cast<int>(variant()));
}

void Mooshroom::addAdditionalSaveData(nbt::Tag &compound) const {
  Cow::addAdditionalSaveData(compound);
  entity_nbt::addTag(compound, "Type", entity_nbt::strTag(variantName()));
  if (stewEffects_)
    entity_nbt::addTag(compound, "stew_effects", *stewEffects_);
}

void Mooshroom::readAdditionalSaveData(const nbt::Tag &compound) {
  Cow::readAdditionalSaveData(compound);
  stewEffects_.reset();
  if (const auto *effects = entity_nbt::field(compound, "stew_effects");
      effects && effects->isList()) {
    stewEffects_ = *effects;
  }
  if (const nbt::Tag *t = entity_nbt::field(compound, "Type");
      t && t->isString()) {
    setVariantName(t->asStringView());
  } else {
    setVariant(Variant::Red);
  }
}

bool Mooshroom::isAllowedAdditionalSaveField(std::string_view name) const {
  return name == "Type" || name == "stew_effects" ||
         Cow::isAllowedAdditionalSaveField(name);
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
  return rollSheepColor(random, FarmAnimalClimate::Temperate);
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

SpawnGroupData Sheep::finalizeSpawn(World &world, SpawnGroupData groupData,
                                    EntitySpawnReason reason) {
  const Pos pos = blockPosition();
  setColor(rollSheepColor(world.random, farmAnimalClimate(world, pos)));
  return Animal::finalizeSpawn(
      world.random, world.currentDifficultyAt(pos).getSpecialMultiplier(),
      groupData, reason);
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

Chicken::Chicken(std::string_view typeId)
    : Animal(typeId), eggTime_(6000 + getRandom().nextInt(6000)) {
  entityData_.define(kDataVariantId, EntityDataSerializer::ChickenVariant,
                     static_cast<int>(Variant::Temperate));
  setPathfindingMalus(PathType::WATER, 0.0f);
}

Chicken::Variant Chicken::variant() const {
  // Thrown eggs write the inherited variant into the chick's extra NBT.
  return extraNbt ? readChickenVariant(*extraNbt) : Variant::Temperate;
}

void Chicken::setVariant(Variant variant) {
  const int id = static_cast<int>(variant);
  if (!extraNbt || !extraNbt->isCompound())
    extraNbt = std::make_unique<nbt::Tag>(nbt::Tag::makeCompound());
  extraNbt->put("variant",
                nbt::Tag::makeString(std::string(kChickenVariantNames[id])));
  entityData_.set(kDataVariantId, id);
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
    constexpr std::array eggs{&Items::BLUE_EGG, &Items::EGG, &Items::BROWN_EGG};
    spawnAtLocation(world, ItemStack(*eggs[static_cast<int>(variant())]));
    eggTime_ = 6000 + getRandom().nextInt(6000);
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
  auto offspring =
      std::dynamic_pointer_cast<Chicken>(createMob(world, "minecraft:chicken"));
  if (offspring) {
    const auto *other = dynamic_cast<const Chicken *>(&partner);
    offspring->setVariant(other && getRandom().nextInt(2) == 0
                              ? other->variant()
                              : variant());
    offspring->setSpawnReason(EntitySpawnReason::Breeding);
  }
  return offspring;
}

SpawnGroupData Chicken::finalizeSpawn(World &world, SpawnGroupData groupData,
                                      EntitySpawnReason reason) {
  switch (farmAnimalClimate(world, blockPosition())) {
  case FarmAnimalClimate::Warm:
    setVariant(Variant::Warm);
    break;
  case FarmAnimalClimate::Cold:
    setVariant(Variant::Cold);
    break;
  case FarmAnimalClimate::Temperate:
    setVariant(Variant::Temperate);
    break;
  }
  return Animal::finalizeSpawn(world, groupData, reason);
}

void Chicken::syncDataFields() {
  Animal::syncDataFields();
  entityData_.set(kDataVariantId, static_cast<int>(variant()));
}

bool Chicken::isAllowedAdditionalSaveField(std::string_view name) const {
  return name == "EggLayTime" || name == "IsChickenJockey" || name == "variant" ||
         Animal::isAllowedAdditionalSaveField(name);
}

void Chicken::addAdditionalSaveData(nbt::Tag &compound) const {
  Animal::addAdditionalSaveData(compound);
  entity_nbt::addTag(compound, "IsChickenJockey",
                     entity_nbt::intTag(1, isChickenJockey_ ? 1 : 0));
  entity_nbt::addTag(compound, "EggLayTime", entity_nbt::intTag(3, eggTime_));
  const auto name = kChickenVariantNames[static_cast<int>(variant())];
  entity_nbt::addTag(compound, "variant", nbt::Tag::makeString(std::string(name)));
}

void Chicken::readAdditionalSaveData(const nbt::Tag &compound) {
  setVariant(readChickenVariant(compound));
  if (auto j = entity_nbt::integerField(compound, "IsChickenJockey"))
    isChickenJockey_ = (*j != 0);
  if (auto e = entity_nbt::integerField(compound, "EggLayTime"))
    eggTime_ = static_cast<int>(*e);
  Animal::readAdditionalSaveData(compound);
}

} // namespace tuff
