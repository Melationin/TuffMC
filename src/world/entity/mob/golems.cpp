#include "tuff/world/entity/mob.hpp"
#include "tuff/world/entity/mob/golems.hpp"
#include "tuff/core/shapes.hpp"
#include "tuff/world/entity/ai/goal/combat_goals.hpp"
#include "tuff/world/entity/ai/goal/common_goals.hpp"
#include "tuff/world/entity/ai/goal/ranged_and_special_goals.hpp"
#include "tuff/world/entity/ai/goal/target_goals.hpp"
#include "tuff/world/entity/player.hpp"
#include "tuff/world/entity/projectile/projectile.hpp"
#include "tuff/world/item/item.hpp"
#include "tuff/world/level/world.hpp"
#include "tuff/world/levelgen/noise_router.hpp"
#include "world/entity/entity_nbt_helpers.hpp"

#include <algorithm>
#include <cmath>
#include <memory>

namespace tuff {
namespace {

bool isFallbackHotBiomeForSnowGolem(std::string_view biomeId) {
  return biomeId == "minecraft:desert" || biomeId == "minecraft:savanna" ||
         biomeId == "minecraft:savanna_plateau" ||
         biomeId == "minecraft:windswept_savanna" ||
         biomeId == "minecraft:badlands" ||
         biomeId == "minecraft:eroded_badlands" ||
         biomeId == "minecraft:wooded_badlands" ||
         biomeId == "minecraft:nether_wastes" ||
         biomeId == "minecraft:crimson_forest" ||
         biomeId == "minecraft:warped_forest" ||
         biomeId == "minecraft:soul_sand_valley" ||
         biomeId == "minecraft:basalt_deltas";
}

bool shouldSnowGolemMelt(const World &world, Pos pos) {
  if (world.dimension().waterEvaporates) {
    return true;
  }
  const std::string_view biomeId = world.getBiome(pos);
  if (world.spawnRegistries != nullptr) {
    if (const auto *climate = world.spawnRegistries->findBiomeClimate(biomeId)) {
      return climate->temperature > 1.0f;
    }
  }
  return isFallbackHotBiomeForSnowGolem(biomeId);
}

bool canSnowLayerSurvive(World &world, Pos snowPos) {
  const Pos belowPos = snowPos.relative(Direction::Down);
  if (belowPos.y < world.minY()) {
    return false;
  }
  const BlockState supportState = world.getBlock(belowPos);
  if (world.hasBlockTag(supportState, "minecraft:cannot_support_snow_layer")
          .value_or(false)) {
    return false;
  }
  return world.hasBlockTag(supportState, "minecraft:support_override_snow_layer")
             .value_or(false) ||
         faceSturdy(world, belowPos, supportState, Direction::Up,
                    SupportType::Full) ||
         (supportState.is(Blocks::SNOW) &&
          supportState.getView("layers") == "8");
}

} // namespace

// ===========================================================================
// IronGolem
// ===========================================================================

IronGolem::IronGolem(std::string_view typeId) : PathfinderMob(typeId) {
  entityData_.define(kDataFlagsId, EntityDataSerializer::Byte, std::int8_t{0});
  attributes_.setBaseValue(AttributeId::KnockbackResistance, 1.0);
}

void IronGolem::registerGoals() {
  goalSelector().addGoal(1, std::make_unique<MeleeAttackGoal>(*this, 1.0, true));
  goalSelector().addGoal(
      2, std::make_unique<WaterAvoidingRandomStrollGoal>(*this, 0.6));
  goalSelector().addGoal(7, std::make_unique<LookAtPlayerGoal>(*this, 6.0f));
  goalSelector().addGoal(8, std::make_unique<RandomLookAroundGoal>(*this));

  targetSelector().addGoal(2, std::make_unique<HurtByTargetGoal>(*this));
  targetSelector().addGoal(
      3, std::make_unique<NearestAttackableTargetGoal>(
             *this, NearestAttackableTargetGoal::TargetClass::Player, 10, true,
             false, [this](const LivingEntity &target, World &world) {
               return anger_.isAngryAt(target, world);
             }));
  targetSelector().addGoal(
      3, std::make_unique<NearestAttackableTargetGoal>(
             *this, NearestAttackableTargetGoal::TargetClass::Living, 5, false,
             false, [](const LivingEntity &target, World &) {
               return dynamic_cast<const Monster *>(&target) != nullptr &&
                      dynamic_cast<const Creeper *>(&target) == nullptr;
             }));
}

bool IronGolem::isPlayerCreated() const {
  return (entityData_.get<std::int8_t>(kDataFlagsId) & kFlagPlayerCreated) != 0;
}

void IronGolem::setPlayerCreated(bool value) {
  const std::int8_t current = entityData_.get<std::int8_t>(kDataFlagsId);
  const std::int8_t next =
      value ? static_cast<std::int8_t>(current | kFlagPlayerCreated)
            : static_cast<std::int8_t>(current & ~kFlagPlayerCreated);
  entityData_.set(kDataFlagsId, next);
}

bool IronGolem::causeFallDamage(World &world, double distance,
                                float damageMultiplier, DamageKind kind) {
  (void)world;
  (void)distance;
  (void)damageMultiplier;
  (void)kind;
  return false;
}

bool IronGolem::canAttack(World &world, const LivingEntity &target) const {
  if (isPlayerCreated() && target.isPlayer()) {
    return false;
  }
  if (target.typeName() == "minecraft:creeper") {
    return false;
  }
  return PathfinderMob::canAttack(world, target);
}

bool IronGolem::canAttack(const LivingEntity &target) const {
  if (isPlayerCreated() && target.isPlayer()) {
    return false;
  }
  if (target.typeName() == "minecraft:creeper") {
    return false;
  }
  return PathfinderMob::canAttack(target);
}

void IronGolem::doPush(Entity &other) {
  if (auto *monster = dynamic_cast<Monster *>(&other);
      monster != nullptr && dynamic_cast<const Creeper *>(&other) == nullptr &&
      tickCount % 20 == 0) {
    if (auto shared = std::dynamic_pointer_cast<LivingEntity>(
            monster->weak_from_this().lock())) {
      setTarget(std::move(shared));
    }
  }
  PathfinderMob::doPush(other);
}

void IronGolem::aiStep(World &world) {
  PathfinderMob::aiStep(world);
  if (attackAnimationTick_ > 0) {
    --attackAnimationTick_;
  }
  if (offerFlowerTick_ > 0) {
    --offerFlowerTick_;
  }
  anger_.updatePersistentAnger(*this, world, true);
}

void IronGolem::offerFlower(World &world, bool offer) {
  if (offer) {
    offerFlowerTick_ = 400;
    world.broadcastEntityEvent(*this, EntityEvent::OfferFlower);
  } else {
    offerFlowerTick_ = 0;
    world.broadcastEntityEvent(*this, EntityEvent::StopOfferFlower);
  }
}

bool IronGolem::doHurtTarget(World &world, Entity &target) {
  attackAnimationTick_ = 10;
  world.broadcastEntityEvent(*this, EntityEvent::StartAttacking);
  const float attackDamage =
      static_cast<float>(attributeValue(AttributeId::AttackDamage));
  const int attackInt = static_cast<int>(attackDamage);
  const float damage = attackInt > 0
                           ? attackDamage / 2.0f +
                                 static_cast<float>(world.random.nextInt(attackInt))
                           : attackDamage;
  const DamageSource damageSource =
      DamageSource::fromKind(DamageKind::MobAttack, this, this);
  const bool hurt = target.hurtServer(world, damageSource, damage);
  if (hurt) {
    double knockbackResistance = 0.0;
    if (const auto *living = dynamic_cast<const LivingEntity *>(&target)) {
      knockbackResistance =
          living->attributeValue(AttributeId::KnockbackResistance);
    }
    const double scale = std::max(0.0, 1.0 - knockbackResistance);
    target.addDeltaMovement(Vec3{0.0, static_cast<double>(0.4f) * scale, 0.0});
  }
  return hurt;
}

bool IronGolem::interact(World &world, ServerPlayer &player) {
  (void)world;
  const ItemStack &held = player.getItemBySlot(EquipmentSlot::MainHand);
  if (held.empty() || !held.is(Items::IRON_INGOT)) {
    return false;
  }
  const float healthBefore = health();
  heal(kIronIngotHealAmount);
  if (health() == healthBefore) {
    return false;
  }
  if (!player.creative) {
    ItemStack updated = held;
    --updated.count;
    player.setItemSlot(EquipmentSlot::MainHand,
                       updated.count > 0 ? std::move(updated) : ItemStack{});
  }
  return true;
}

void IronGolem::syncDataFields() {
  PathfinderMob::syncDataFields();
  entityData_.set(kDataFlagsId,
                  static_cast<std::int8_t>(isPlayerCreated() ? kFlagPlayerCreated
                                                             : 0));
}

bool IronGolem::isAllowedAdditionalSaveField(std::string_view name) const {
  return name == "PlayerCreated" || name == "AngerTime" || name == "AngryAt" ||
         name == "angry_at" || PathfinderMob::isAllowedAdditionalSaveField(name);
}

void IronGolem::addAdditionalSaveData(nbt::Tag &compound) const {
  PathfinderMob::addAdditionalSaveData(compound);
  entity_nbt::addTag(compound, "PlayerCreated",
                     entity_nbt::intTag(1, isPlayerCreated() ? 1 : 0));
  anger_.addPersistentAngerSaveData(compound);
}

void IronGolem::readAdditionalSaveData(const nbt::Tag &compound) {
  if (auto pc = entity_nbt::integerField(compound, "PlayerCreated")) {
    setPlayerCreated(*pc != 0);
  } else {
    setPlayerCreated(false);
  }
  anger_.readPersistentAngerSaveData(nullptr, compound);
  PathfinderMob::readAdditionalSaveData(compound);
}

// ===========================================================================
// SnowGolem
// ===========================================================================

SnowGolem::SnowGolem(std::string_view typeId) : PathfinderMob(typeId) {
  entityData_.define(kDataPumpkinId, EntityDataSerializer::Byte,
                     kFlagPumpkin);
}

void SnowGolem::registerGoals() {
  goalSelector().addGoal(
      1, std::make_unique<RangedAttackGoal>(*this, *this, 1.25, 20, 10.0f));
  goalSelector().addGoal(2, std::make_unique<WaterAvoidingRandomStrollGoal>(
                                *this, 1.0, 1.0000001e-5f));
  goalSelector().addGoal(3, std::make_unique<LookAtPlayerGoal>(*this, 6.0f));
  goalSelector().addGoal(4, std::make_unique<RandomLookAroundGoal>(*this));

  targetSelector().addGoal(
      1, std::make_unique<NearestAttackableTargetGoal>(
             *this, NearestAttackableTargetGoal::TargetClass::Living, 10, true,
             false, [](const LivingEntity &target, World &) {
               return dynamic_cast<const Monster *>(&target) != nullptr;
             }));
}

bool SnowGolem::hasPumpkin() const {
  return (entityData_.get<std::int8_t>(kDataPumpkinId) & kFlagPumpkin) != 0;
}

void SnowGolem::setPumpkin(bool pumpkin) {
  const std::int8_t current = entityData_.get<std::int8_t>(kDataPumpkinId);
  const std::int8_t next =
      pumpkin ? static_cast<std::int8_t>(current | kFlagPumpkin)
              : static_cast<std::int8_t>(current & ~kFlagPumpkin);
  entityData_.set(kDataPumpkinId, next);
}

void SnowGolem::aiStep(World &world) {
  PathfinderMob::aiStep(world);
  if (shouldSnowGolemMelt(world, blockPosition())) {
    hurtServer(world, DamageSource::fromKind(DamageKind::Fire), 1.0f);
  }
  if (!world.rules.mobGriefing) {
    return;
  }
  const BlockState snow = Blocks::SNOW.defaultState();
  for (int i = 0; i < 4; ++i) {
    const int xx = static_cast<int>(std::floor(
        position.x + static_cast<double>((i % 2 * 2 - 1) * 0.25f)));
    const int yy = static_cast<int>(std::floor(position.y));
    const int zz = static_cast<int>(std::floor(
        position.z + static_cast<double>((i / 2 % 2 * 2 - 1) * 0.25f)));
    const Pos snowPos{xx, yy, zz};
    if (world.isLoaded(snowPos) && world.getBlock(snowPos).isAir() &&
        canSnowLayerSurvive(world, snowPos)) {
      world.setBlock(snowPos, snow, 3);
    }
  }
}

void SnowGolem::performRangedAttack(World &world, LivingEntity &target,
                                    float distanceFactor) {
  (void)distanceFactor;
  auto snowball = std::make_shared<Snowball>();
  snowball->setOwner(this);
  snowball->setPos(position.x, eyePosition().y - 0.1, position.z);
  const double xd = target.position.x - position.x;
  const double yd = target.eyePosition().y - 1.1 - snowball->position.y;
  const double zd = target.position.z - position.z;
  const double yo = std::sqrt(xd * xd + zd * zd) * 0.2;
  snowball->shoot(world, xd, yd + yo, zd, 1.6f, 12.0f);
  world.addEntity(std::move(snowball));
}

bool SnowGolem::interact(World &world, ServerPlayer &player) {
  const ItemStack &held = player.getItemBySlot(EquipmentSlot::MainHand);
  if (!held.empty() && held.is(Items::SHEARS) && isAlive() &&
      hasPumpkin()) {
    dropFromShearingLootTable(
        world, "minecraft:shearing/snow_golem", held, [&](ItemStack drop) {
          world.spawnItemAt(position + Vec3{0.0, eyeHeight(), 0.0}, drop);
        });
    setPumpkin(false);
    ItemStack updated = held;
    if (updated.hurtAndBreak(1, player.creative, &world.random)) {
      player.broadcastBreakEvent(world, EquipmentSlot::MainHand);
    }
    player.setItemSlot(EquipmentSlot::MainHand, std::move(updated));
    return true;
  }
  return false;
}

void SnowGolem::syncDataFields() {
  PathfinderMob::syncDataFields();
  entityData_.set(kDataPumpkinId,
                  static_cast<std::int8_t>(hasPumpkin() ? kFlagPumpkin : 0));
}

bool SnowGolem::isAllowedAdditionalSaveField(std::string_view name) const {
  return name == "Pumpkin" || PathfinderMob::isAllowedAdditionalSaveField(name);
}

void SnowGolem::addAdditionalSaveData(nbt::Tag &compound) const {
  PathfinderMob::addAdditionalSaveData(compound);
  entity_nbt::addTag(compound, "Pumpkin",
                     entity_nbt::intTag(1, hasPumpkin() ? 1 : 0));
}

void SnowGolem::readAdditionalSaveData(const nbt::Tag &compound) {
  if (auto p = entity_nbt::integerField(compound, "Pumpkin")) {
    setPumpkin(*p != 0);
  } else {
    setPumpkin(true);
  }
  PathfinderMob::readAdditionalSaveData(compound);
}

} // namespace tuff
