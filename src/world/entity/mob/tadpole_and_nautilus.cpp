#include "tuff/world/entity/mob.hpp"
#include "tuff/world/block/block.hpp"
#include "tuff/world/entity/ai/control/smooth_swimming_move_control.hpp"
#include "tuff/world/entity/ai/goal/animal_goals.hpp"
#include "tuff/world/entity/ai/goal/combat_goals.hpp"
#include "tuff/world/entity/ai/goal/common_goals.hpp"
#include "tuff/world/entity/ai/goal/water_goals.hpp"
#include "tuff/world/entity/ai/navigation/water_bound_path_navigation.hpp"
#include "tuff/world/entity/item/item_entity.hpp"
#include "tuff/world/entity/player.hpp"
#include "tuff/world/item/item.hpp"
#include "tuff/world/level/gameevent/game_event.hpp"
#include "tuff/world/level/world.hpp"
#include "tuff/world/loot/loot_table_registry.hpp"
#include "world/entity/entity_nbt_helpers.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <memory>
#include <numbers>
#include <string>
#include <utility>

namespace tuff {
namespace {

constexpr double kPi = std::numbers::pi;

std::string frogVariantForBiome(const World &world, std::string_view biomeId) {
  if (world.hasTag(biomeId, BiomeTag::SpawnsColdVariantFrogs))
    return "minecraft:cold";
  if (world.hasTag(biomeId, BiomeTag::SpawnsWarmVariantFrogs))
    return "minecraft:warm";
  return "minecraft:temperate";
}

bool isNautilusArmorItem(const Item &item) noexcept {
  return &item == &Items::COPPER_NAUTILUS_ARMOR ||
         &item == &Items::IRON_NAUTILUS_ARMOR ||
         &item == &Items::GOLDEN_NAUTILUS_ARMOR ||
         &item == &Items::DIAMOND_NAUTILUS_ARMOR ||
         &item == &Items::NETHERITE_NAUTILUS_ARMOR;
}

void consumePlayerHeldItem(ServerPlayer &player, const ItemStack &held) {
  if (player.creative)
    return;
  ItemStack next = held;
  --next.count;
  player.setItemSlot(EquipmentSlot::MainHand,
                     next.count > 0 ? std::move(next) : ItemStack{});
}

} // namespace

// ===========================================================================
// Tadpole
// ===========================================================================

Tadpole::Tadpole(std::string_view typeId) : WaterAnimal(typeId) {
  entityData_.define(kDataAgeLockedId, EntityDataSerializer::Boolean, false);
}

std::unique_ptr<PathNavigation> Tadpole::createNavigation() {
  return std::make_unique<WaterBoundPathNavigation>(*this, false);
}

std::unique_ptr<MoveControl> Tadpole::createMoveControl() {
  return std::make_unique<SmoothSwimmingMoveControl>(*this, 85, 10, 0.02f,
                                                     0.1f, true);
}

void Tadpole::registerGoals() {
  goalSelector().addGoal(0, std::make_unique<PanicGoal>(*this, 1.5));
  goalSelector().addGoal(1,
                         std::make_unique<RandomSwimmingGoal>(*this, 1.0, 40));
}

bool Tadpole::isAgeLocked() const {
  return entityData_.get<bool>(kDataAgeLockedId);
}

void Tadpole::setAgeLocked(bool locked) {
  entityData_.set(kDataAgeLockedId, locked);
}

void Tadpole::setTadpoleAge(World *world, int newAge) {
  tadpoleAge_ = newAge;
  if (tadpoleAge_ >= kTicksToBeFrog && world != nullptr) {
    growIntoFrog(*world);
  }
}

void Tadpole::ageUp(World *world, int seconds) {
  setTadpoleAge(world, tadpoleAge_ + seconds * 20);
}

std::string Tadpole::determineFrogVariantForBiome(std::string_view biomeId) {
  const auto &tags = *vanillaTagBundle();
  if (tags.hasTag(biomeId, BiomeTag::SpawnsColdVariantFrogs))
    return "minecraft:cold";
  if (tags.hasTag(biomeId, BiomeTag::SpawnsWarmVariantFrogs))
    return "minecraft:warm";
  return "minecraft:temperate";
}

void Tadpole::growIntoFrog(World &world) {
  if (isRemoved())
    return;
  auto frog = createMob(world, "minecraft:frog");
  if (!frog)
    return;
  frog->setPos(position.x, position.y, position.z);
  frog->yaw = yaw;
  frog->pitch = pitch;
  frog->setYHeadRot(yaw);
  frog->setOldPosAndRot();
  frog->setPersistenceRequired();
  frog->setNoAi(isNoAi());
  frog->setAge(0);
  if (customName().has_value()) {
    frog->setCustomName(customName());
    frog->setCustomNameVisible(isCustomNameVisible());
  }
  const std::string biomeVariant =
      frogVariantForBiome(world, world.getBiome(blockPosition()));
  if (auto *frogEntity = dynamic_cast<Frog *>(frog.get())) {
    frogEntity->setVariant(biomeVariant);
  }
  world.playEntitySound("minecraft:entity.tadpole.grow_up", SoundSource::Neutral,
                        *this, 0.15f, 1.0f);
  world.addEntity(std::move(frog));
  discard();
}

bool Tadpole::isFood(const ItemStack &stack) const {
  if (stack.empty() || stack.item() == nullptr)
    return false;
  return lastWorld_ != nullptr
             ? lastWorld_->hasTag(*stack.item(), ItemTag::FrogFood)
             : vanillaTagBundle()->hasTag(*stack.item(), ItemTag::FrogFood);
}

bool Tadpole::interact(World &world, ServerPlayer &player) {
  lastWorld_ = &world;
  const ItemStack &held = player.getItemBySlot(EquipmentSlot::MainHand);
  if (isFood(held) && !isAgeLocked()) {
    consumePlayerHeldItem(player, held);
    ageUp(&world,
          AgeableMob::getSpeedUpSecondsWhenFeeding(ticksLeftUntilAdult()));
    world.sendParticles("minecraft:happy_villager",
                        Vec3{position.x, position.y + 0.5, position.z}, 4,
                        Vec3{0.25, 0.25, 0.25}, 0.0f);
    return true;
  }
  if (held.is(Items::GOLDEN_DANDELION) && ageLockParticleTimer_ == 0) {
    setAgeLocked(!isAgeLocked());
    tadpoleAge_ = 0;
    ageLockParticleTimer_ = 40;
    if (isAgeLocked())
      setPersistenceRequired();
    consumePlayerHeldItem(player, held);
    world.playEntitySound(isAgeLocked()
                              ? "minecraft:item.golden_dandelion.use"
                              : "minecraft:item.golden_dandelion.unuse",
                          SoundSource::Players, *this, 1.0f, 1.0f);
    return true;
  }
  if (held.is(Items::WATER_BUCKET) && isAlive()) {
    auto data = nbt::Tag::makeCompound();
    entity_nbt::addTag(data, "Age", entity_nbt::intTag(3, tadpoleAge_));
    entity_nbt::addTag(data, "AgeLocked", entity_nbt::intTag(1, isAgeLocked()));
    giveAquaticMobBucket(
        world, player,
        makeAquaticMobBucket(*this, ItemStack(Items::TADPOLE_BUCKET, 1),
                             std::move(data)));
    world.playEntitySound("minecraft:item.bucket.fill_tadpole",
                          SoundSource::Neutral, *this, 1.0f, 1.0f);
    discard();
    return true;
  }
  return WaterAnimal::interact(world, player);
}

void Tadpole::aiStep(World &world) {
  WaterAnimal::aiStep(world);
  if (ageLockParticleTimer_ > 0)
    --ageLockParticleTimer_;
  if (!isAgeLocked() && isAlive()) {
    setTadpoleAge(&world, tadpoleAge_ + 1);
  }
}

void Tadpole::tick(World &world) { WaterAnimal::tick(world); }

void Tadpole::travel(World &world, Vec3 input) {
  if (isEffectiveAi() && isInWater()) {
    moveRelative(static_cast<float>(attributeValue(AttributeId::MovementSpeed)),
                 input);
    move(world, MoverType::Self, deltaMovement);
    deltaMovement = deltaMovement * 0.9;
  } else {
    WaterAnimal::travel(world, input);
  }
}

void Tadpole::syncDataFields() { WaterAnimal::syncDataFields(); }

void Tadpole::addAdditionalSaveData(nbt::Tag &compound) const {
  WaterAnimal::addAdditionalSaveData(compound);
  entity_nbt::addTag(compound, "Age", entity_nbt::intTag(3, tadpoleAge_));
  if (isAgeLocked())
    entity_nbt::addTag(compound, "AgeLocked", entity_nbt::intTag(1, 1));
}

void Tadpole::readAdditionalSaveData(const nbt::Tag &compound) {
  WaterAnimal::readAdditionalSaveData(compound);
  if (auto age = entity_nbt::integerField(compound, "Age"))
    tadpoleAge_ = static_cast<int>(*age);
  if (auto locked = entity_nbt::integerField(compound, "AgeLocked"))
    setAgeLocked(*locked != 0);
}

bool Tadpole::isAllowedAdditionalSaveField(std::string_view name) const {
  return name == "Age" || name == "AgeLocked" ||
         WaterAnimal::isAllowedAdditionalSaveField(name);
}

// ===========================================================================
// AbstractNautilus
// ===========================================================================

AbstractNautilus::AbstractNautilus(std::string_view typeId)
    : AgeableWaterCreature(typeId) {
  entityData_.define(kDataTameFlagsId, EntityDataSerializer::Byte,
                     static_cast<std::int8_t>(0));
  entityData_.define(kDataDashId, EntityDataSerializer::Boolean, false);
}

std::unique_ptr<PathNavigation> AbstractNautilus::createNavigation() {
  return std::make_unique<WaterBoundPathNavigation>(*this, false);
}

std::unique_ptr<MoveControl> AbstractNautilus::createMoveControl() {
  return std::make_unique<SmoothSwimmingMoveControl>(*this, 85, 10, 0.011f,
                                                     0.0f, false);
}

void AbstractNautilus::registerGoals() {
  goalSelector().addGoal(1,
                         std::make_unique<RandomSwimmingGoal>(*this, 1.0, 40));
}

bool AbstractNautilus::isTamed() const {
  return (entityData_.get<std::int8_t>(kDataTameFlagsId) & 0x04) != 0;
}

void AbstractNautilus::setTamed(bool tamed) {
  std::int8_t flags = entityData_.get<std::int8_t>(kDataTameFlagsId);
  flags = tamed ? static_cast<std::int8_t>(flags | 0x04)
                : static_cast<std::int8_t>(flags & ~0x04);
  entityData_.set(kDataTameFlagsId, flags);
}

bool AbstractNautilus::isDashing() const {
  return entityData_.get<bool>(kDataDashId);
}

void AbstractNautilus::setDashing(bool dashing) {
  entityData_.set(kDataDashId, dashing);
}

bool AbstractNautilus::canBeAffected(MobEffectId id) const {
  if (id == MobEffectId::Poison)
    return false;
  return AgeableWaterCreature::canBeAffected(id);
}

bool AbstractNautilus::canAddPassenger(const Entity &) const {
  return !isVehicle();
}

std::shared_ptr<Entity> AbstractNautilus::getControllingPassenger() const {
  if (isSaddled() && !passengers_.empty()) {
    if (auto first = passengers_.front().lock(); first && first->isPlayer())
      return first;
  }
  return nullptr;
}

bool AbstractNautilus::removeWhenFarAway(double) const { return true; }

void AbstractNautilus::executeRidersJump(float amount,
                                         const ServerPlayer &controller) {
  if (!isSaddled() || dashCooldown_ > 0)
    return;
  const double pitchRad = static_cast<double>(controller.pitch) * (kPi / 180.0);
  const double yawRad = static_cast<double>(controller.yaw) * (kPi / 180.0);
  const Vec3 look{-std::sin(yawRad) * std::cos(pitchRad), -std::sin(pitchRad),
                  std::cos(yawRad) * std::cos(pitchRad)};
  const double mult = (isInWater() ? 1.2 : 0.5) * static_cast<double>(amount) *
                      attributeValue(AttributeId::MovementSpeed);
  push(look.x * mult, look.y * mult, look.z * mult);
  dashCooldown_ = kDashCooldownTicks;
  setDashing(true);
}

bool AbstractNautilus::interact(World &world, ServerPlayer &player) {
  setPersistenceRequired();
  const ItemStack &held = player.getItemBySlot(EquipmentSlot::MainHand);
  if (!held.empty() && held.item() != nullptr) {
    if (!isTamed() &&
        (world.hasTag(*held.item(), ItemTag::NautilusTamingItems) ||
         world.hasTag(*held.item(), ItemTag::NautilusFood))) {
      consumePlayerHeldItem(player, held);
      if (world.random.nextInt(3) == 0) {
        setTamed(true);
        navigation().stop();
        world.broadcastEntityEvent(*this, EntityEvent::TamingSucceeded);
      } else {
        world.broadcastEntityEvent(*this, EntityEvent::TamingFailed);
      }
      return true;
    }
    if (isTamed() && !isBaby() && held.is(Items::SADDLE) && !isSaddled()) {
      setItemSlot(EquipmentSlot::Saddle, ItemStack(Items::SADDLE, 1));
      consumePlayerHeldItem(player, held);
      return true;
    }
    if (isTamed() && !isBaby() && isNautilusArmorItem(*held.item()) &&
        getItemBySlot(EquipmentSlot::Body).empty()) {
      ItemStack single = held;
      single.count = 1;
      setItemSlot(EquipmentSlot::Body, std::move(single));
      consumePlayerHeldItem(player, held);
      return true;
    }
    if (world.hasTag(*held.item(), ItemTag::NautilusFood) &&
        health() < maxHealth()) {
      consumePlayerHeldItem(player, held);
      heal(2.0f);
      return true;
    }
  }
  if (isTamed() && !player.isShiftKeyDown()) {
    return player.startRiding(*this);
  }
  return AgeableWaterCreature::interact(world, player);
}

void AbstractNautilus::tick(World &world) {
  AgeableWaterCreature::tick(world);
  if (isVehicle()) {
    for (const auto &wp : passengers_) {
      if (auto sp = std::dynamic_pointer_cast<ServerPlayer>(wp.lock())) {
        if (!sp->hasEffect(MobEffectId::BreathOfTheNautilus) ||
            world.gameTime() % kEffectRefreshRate == 0) {
          sp->addEffect(MobEffectInstance(MobEffectId::BreathOfTheNautilus,
                                          kEffectDuration, 0));
        }
      }
    }
  }
  if (isDashing() && dashCooldown_ < 35)
    setDashing(false);
  if (dashCooldown_ > 0)
    --dashCooldown_;
}

void AbstractNautilus::travel(World &world, Vec3 input) {
  if (isEffectiveAi() && isInWater()) {
    const float speed =
        isVehicle()
            ? 0.0325f * static_cast<float>(attributeValue(AttributeId::MovementSpeed))
            : static_cast<float>(attributeValue(AttributeId::MovementSpeed));
    moveRelative(speed, input);
    move(world, MoverType::Self, deltaMovement);
    deltaMovement = deltaMovement * 0.9;
  } else {
    AgeableWaterCreature::travel(world, input);
  }
}

void AbstractNautilus::syncDataFields() {
  AgeableWaterCreature::syncDataFields();
}

void AbstractNautilus::addAdditionalSaveData(nbt::Tag &compound) const {
  AgeableWaterCreature::addAdditionalSaveData(compound);
  entity_nbt::addTag(compound, "Tame",
                     entity_nbt::intTag(1, isTamed() ? 1 : 0));
}

void AbstractNautilus::readAdditionalSaveData(const nbt::Tag &compound) {
  AgeableWaterCreature::readAdditionalSaveData(compound);
  if (auto tame = entity_nbt::integerField(compound, "Tame"))
    setTamed(*tame != 0);
}

bool AbstractNautilus::isAllowedAdditionalSaveField(
    std::string_view name) const {
  return name == "Tame" ||
         AgeableWaterCreature::isAllowedAdditionalSaveField(name);
}

// ===========================================================================
// Nautilus
// ===========================================================================

Nautilus::Nautilus(std::string_view typeId) : AbstractNautilus(typeId) {
  setAirSupply(kNautilusAirSupply);
}

void Nautilus::handleAirSupply(World &world, int preTickAirSupply) {
  if (isNoAi())
    return;
  if (isAlive() && !isInWater()) {
    if (preTickAirSupply <= -19) {
      setAirSupply(0);
      hurtServer(world, DamageSource::fromKind(DamageKind::DryOut), 2.0f);
    } else {
      setAirSupply(preTickAirSupply - 1);
    }
  } else {
    setAirSupply(maxAirSupply());
  }
}

std::shared_ptr<AgeableMob> Nautilus::getBreedOffspring(World &,
                                                        const AgeableMob &) {
  auto baby = std::make_shared<Nautilus>();
  baby->setBaby(true);
  if (isTamed())
    baby->setTamed(true);
  return baby;
}

// ===========================================================================
// ZombieNautilus
// ===========================================================================

ZombieNautilus::ZombieNautilus(std::string_view typeId)
    : AbstractNautilus(typeId) {
  entityData_.define(kDataVariantId, EntityDataSerializer::String, variant_);
}

void ZombieNautilus::setVariant(std::string variant) {
  variant_ = std::move(variant);
  entityData_.set(kDataVariantId, variant_);
}

void ZombieNautilus::aiStep(World &world) {
  if (isAlive() && isSunBurnTick(world) &&
      getItemBySlot(EquipmentSlot::Body).empty()) {
    igniteForTicks(160);
  }
  AbstractNautilus::aiStep(world);
}

SpawnGroupData ZombieNautilus::finalizeSpawn(Random &random,
                                             float specialMultiplier,
                                             SpawnGroupData groupData,
                                             EntitySpawnReason reason) {
  setVariant("minecraft:temperate");
  return AbstractNautilus::finalizeSpawn(random, specialMultiplier, groupData,
                                         reason);
}

void ZombieNautilus::addAdditionalSaveData(nbt::Tag &compound) const {
  AbstractNautilus::addAdditionalSaveData(compound);
  if (!variant_.empty())
    entity_nbt::addTag(compound, "variant", entity_nbt::strTag(variant_));
}

void ZombieNautilus::readAdditionalSaveData(const nbt::Tag &compound) {
  AbstractNautilus::readAdditionalSaveData(compound);
  if (const nbt::Tag *v = entity_nbt::field(compound, "variant");
      v && v->isString()) {
    setVariant(std::string(v->asStringView()));
  }
}

bool ZombieNautilus::isAllowedAdditionalSaveField(std::string_view name) const {
  return name == "variant" ||
         AbstractNautilus::isAllowedAdditionalSaveField(name);
}

// ===========================================================================
// Frog
// ===========================================================================

Frog::Frog(std::string_view typeId) : Animal(typeId) {
  entityData_.define(kDataVariantId, EntityDataSerializer::FrogVariant,
                     variantId_);
  entityData_.define(kDataTongueTargetId,
                     EntityDataSerializer::OptionalUnsignedInt,
                     std::optional<std::uint32_t>{});
}

int Frog::variantIdFromName(std::string_view variant) noexcept {
  if (variant == "minecraft:cold" || variant == "cold")
    return kVariantCold;
  if (variant == "minecraft:warm" || variant == "warm")
    return kVariantWarm;
  return kVariantTemperate;
}

std::string_view Frog::variantNameFromId(int id) noexcept {
  switch (id) {
  case kVariantCold:
    return "minecraft:cold";
  case kVariantWarm:
    return "minecraft:warm";
  default:
    return "minecraft:temperate";
  }
}

int Frog::variantId() const { return variantId_; }

void Frog::setVariantId(int id) {
  if (id != kVariantCold && id != kVariantWarm)
    id = kVariantTemperate;
  variantId_ = id;
  entityData_.set(kDataVariantId, variantId_);
}

std::string_view Frog::variantName() const noexcept {
  return variantNameFromId(variantId_);
}

void Frog::setVariant(std::string_view variant) {
  setVariantId(variantIdFromName(variant));
}

bool Frog::isFood(const ItemStack &stack) const {
  if (stack.empty() || stack.item() == nullptr)
    return false;
  return lastWorld_ != nullptr
             ? lastWorld_->hasTag(*stack.item(), ItemTag::FrogFood)
             : vanillaTagBundle()->hasTag(*stack.item(), ItemTag::FrogFood);
}

bool Frog::causeFallDamage(World &world, double distance, float damageMultiplier,
                           DamageKind kind) {
  return Animal::causeFallDamage(world, std::max(0.0, distance - 5.0),
                                 damageMultiplier, kind);
}

std::shared_ptr<AgeableMob> Frog::getBreedOffspring(World &world,
                                                   const AgeableMob &) {
  auto child = createMob(world, "minecraft:frog");
  if (auto *frogChild = dynamic_cast<Frog *>(child.get())) {
    frogChild->setVariantId(variantId_);
    frogChild->setSpawnReason(EntitySpawnReason::Breeding);
  }
  return std::dynamic_pointer_cast<AgeableMob>(child);
}

void Frog::spawnChildFromBreeding(World &world, Animal &partner) {
  pregnant_ = true;
  finishBreeding(world, partner);
}

void Frog::tryLaySpawn(World &world) {
  static constexpr Direction horizontal[]{Direction::North, Direction::South,
                                          Direction::West, Direction::East};
  const auto spawnPosition = [&](Pos shore) -> std::optional<Pos> {
    if (!world.isLoaded(shore) || !world.getBlock(shore).isAir())
      return std::nullopt;
    const Pos support = shore.relative(Direction::Down);
    if (world.getBlock(support).isAir() ||
        world.getBlock(support).is(Blocks::WATER))
      return std::nullopt;
    for (auto direction : horizontal) {
      const Pos water = support.relative(direction);
      const Pos spawn = water.relative(Direction::Up);
      if (!world.isLoaded(water) || !world.getBlock(spawn).isAir())
        continue;
      const auto state = world.getBlock(water);
      if (!blocksMotion(state) &&
          ((state.is(Blocks::WATER) && fluidStateOf(state).isSource()) ||
           world.hasBlockTag(state, "minecraft:supports_frogspawn")
               .value_or(false))) {
        return spawn;
      }
    }
    return std::nullopt;
  };

  const Pos here = blockPosition();
  if (!isInWater(world) && onGround) {
    if (const auto spawn = spawnPosition(here);
        spawn && world.setBlock(*spawn, Blocks::FROGSPAWN.defaultState(), 3) &&
        world.getBlock(*spawn).is(Blocks::FROGSPAWN)) {
      world.gameEvent(GameEventId::BlockPlace, *spawn,
                      GameEventContext::of(this));
      world.playEntitySound("minecraft:entity.frog.lay_spawn",
                            SoundSource::Blocks, *this, 1.0f, 1.0f);
      pregnant_ = false;
      navigation().stop();
      return;
    }
  }

  if (tickCount >= nextShoreSearchTick_ && !navigation().isInProgress()) {
    nextShoreSearchTick_ = tickCount + 20;
    std::vector<Pos> shores;
    for (int x = -8; x <= 8; ++x) {
      for (int y = -2; y <= 2; ++y) {
        for (int z = -8; z <= 8; ++z) {
          const Pos candidate{here.x + x, here.y + y, here.z + z};
          if (spawnPosition(candidate))
            shores.push_back(candidate);
        }
      }
    }
    if (!shores.empty()) {
      auto path = navigation().createPath(world, shores, 0);
      if (path && path->canReach())
        navigation().moveTo(world, std::move(path), 1.0);
    }
  }
}

SpawnGroupData Frog::finalizeSpawn(World &world, SpawnGroupData groupData,
                                   EntitySpawnReason reason) {
  lastWorld_ = &world;
  setVariant(frogVariantForBiome(world, world.getBiome(blockPosition())));
  return Animal::finalizeSpawn(world, groupData, reason);
}

bool Frog::canEat(const LivingEntity &target) noexcept {
  if (!target.isAlive() || target.isRemoved())
    return false;
  if (const auto *slime = dynamic_cast<const Mob *>(&target)) {
    const std::string_view type = slime->typeName();
    if ((type == "minecraft:slime" || type == "minecraft:magma_cube") &&
        slime->getSize() == 1) {
      return true;
    }
  }
  return false;
}

std::optional<std::uint32_t> Frog::tongueTargetId() const {
  return entityData_.get<std::optional<std::uint32_t>>(kDataTongueTargetId);
}

void Frog::setTongueTarget(const Entity *target) {
  if (target != nullptr && target->id > 0) {
    entityData_.set(
        kDataTongueTargetId,
        std::optional<std::uint32_t>(static_cast<std::uint32_t>(target->id)));
  } else {
    eraseTongueTarget();
  }
}

void Frog::eraseTongueTarget() {
  entityData_.set(kDataTongueTargetId, std::optional<std::uint32_t>{});
}

bool Frog::eatEntity(World &world, LivingEntity &target) {
  if (!canEat(target))
    return false;
  world.playSound("minecraft:entity.frog.eat", SoundSource::Neutral, position,
                  2.0f, 1.0f);
  const std::string targetType = target.typeName();
  const Vec3 dropPos = target.position;
  (void)doHurtTarget(world, target);
  if (target.isAlive() && !target.isRemoved()) {
    const DamageSource src =
        DamageSource::fromKind(DamageKind::MobAttack, this, this);
    (void)target.hurtServer(world, src, target.health() + 10.0f);
  }
  if (!target.isAlive()) {
    target.discard();
    if (world.rules.mobDrops) {
      if (targetType == "minecraft:slime" &&
          defaultLootTableRegistry().find("minecraft:entities/slime") ==
              nullptr) {
        world.spawnItemAt(dropPos, "minecraft:slime_ball", 1);
      } else if (targetType == "minecraft:magma_cube" &&
                 defaultLootTableRegistry().find(
                     "minecraft:entities/magma_cube") == nullptr) {
        std::string_view froglight = "minecraft:ochre_froglight";
        if (variantId_ == kVariantCold)
          froglight = "minecraft:verdant_froglight";
        else if (variantId_ == kVariantWarm)
          froglight = "minecraft:pearlescent_froglight";
        world.spawnItemAt(dropPos, std::string(froglight), 1);
      }
    }
  }
  return true;
}

void Frog::aiStep(World &world) {
  Animal::aiStep(world);
  if (!isAlive() || !isEffectiveAi())
    return;
  if (isPregnant()) {
    tongueTarget_.reset();
    eraseTongueTarget();
    if (pose() == Pose::UsingTongue)
      setPose(Pose::Standing);
    tryLaySpawn(world);
    return;
  }
  if (eatCooldown_ > 0)
    --eatCooldown_;

  auto activeTarget = tongueTarget_.lock();
  if (activeTarget && (!activeTarget->isAlive() || !canEat(*activeTarget))) {
    tongueTarget_.reset();
    eraseTongueTarget();
    setPose(Pose::Standing);
    tongueTimer_ = 0;
    activeTarget.reset();
  }

  if (!activeTarget && eatCooldown_ <= 0) {
    double bestDistSq = 100.0;
    std::shared_ptr<LivingEntity> best;
    const Aabb scan = boundingBox().inflate(10.0, 4.0, 10.0);
    for (Entity *ent : world.entitiesIn(scan)) {
      if (!ent || ent == this)
        continue;
      auto *living = dynamic_cast<LivingEntity *>(ent);
      if (!living || !canEat(*living))
        continue;
      const double d2 = distanceToSqr(*living);
      if (d2 < bestDistSq) {
        bestDistSq = d2;
        best = std::dynamic_pointer_cast<LivingEntity>(
            living->weak_from_this().lock());
      }
    }
    if (best) {
      tongueTarget_ = best;
      setTongueTarget(best.get());
      tongueTimer_ = 0;
      activeTarget = std::move(best);
    }
  }

  if (activeTarget) {
    lookAt(*activeTarget, 30.0f, 30.0f);
    setTongueTarget(activeTarget.get());
    const double dist = std::sqrt(distanceToSqr(*activeTarget));
    if (dist < 1.75) {
      if (pose() != Pose::UsingTongue) {
        world.playSound("minecraft:entity.frog.tongue", SoundSource::Neutral,
                        position, 2.0f, 1.0f);
        setPose(Pose::UsingTongue);
        const Vec3 pull =
            (position - activeTarget->position).normalize() * 0.75;
        activeTarget->deltaMovement = pull;
      }
      ++tongueTimer_;
      if (tongueTimer_ >= 6) {
        eatEntity(world, *activeTarget);
        tongueTarget_.reset();
        eraseTongueTarget();
        setPose(Pose::Standing);
        tongueTimer_ = 0;
        eatCooldown_ = 10;
      }
    } else {
      navigation().moveTo(world, activeTarget->position.x,
                          activeTarget->position.y, activeTarget->position.z,
                          2.0);
    }
  }
}

void Frog::registerGoals() {
  goalSelector().addGoal(0, std::make_unique<FloatGoal>(*this));
  goalSelector().addGoal(1, std::make_unique<BreedGoal>(*this, 1.0));
  goalSelector().addGoal(2, std::make_unique<RandomStrollGoal>(*this, 1.0));
  goalSelector().addGoal(3, std::make_unique<LookAtPlayerGoal>(*this, 6.0f));
  goalSelector().addGoal(4, std::make_unique<RandomLookAroundGoal>(*this));
}

void Frog::syncDataFields() {
  Animal::syncDataFields();
  entityData_.set(kDataVariantId, variantId_);
}

void Frog::addAdditionalSaveData(nbt::Tag &compound) const {
  Animal::addAdditionalSaveData(compound);
  entity_nbt::addTag(compound, "variant",
                     entity_nbt::strTag(variantNameFromId(variantId_)));
  if (isPregnant())
    entity_nbt::addTag(compound, "is_pregnant", entity_nbt::intTag(1, 1));
}

void Frog::readAdditionalSaveData(const nbt::Tag &compound) {
  Animal::readAdditionalSaveData(compound);
  pregnant_ =
      entity_nbt::integerField(compound, "is_pregnant").value_or(0) != 0;
  if (const nbt::Tag *v = entity_nbt::field(compound, "variant");
      v && v->isString()) {
    setVariant(v->asStringView());
  } else {
    setVariantId(kVariantTemperate);
  }
}

bool Frog::isAllowedAdditionalSaveField(std::string_view name) const {
  return name == "variant" || name == "is_pregnant" ||
         Animal::isAllowedAdditionalSaveField(name);
}

} // namespace tuff
