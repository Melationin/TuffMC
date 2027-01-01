#ifdef TUFF_PLUGIN_LOADER
#include "mods/plugin_loader/bridge/action.hpp"
#endif
#include "tuff/world/entity/entity_section_manager.hpp"
#include "tuff/world/entity/mob/piglin.hpp"
#include "tuff/world/block/block.hpp"
#include "tuff/world/entity/item/item_entity.hpp"
#include "tuff/world/entity/player.hpp"
#include "tuff/world/entity/projectile/projectile.hpp"
#include "tuff/world/item/enchantment.hpp"
#include "tuff/world/item/item.hpp"
#include "tuff/world/item/item_tags.hpp"
#include "tuff/world/level/world.hpp"
#include "world/entity/entity_nbt_helpers.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <memory>
#include <utility>

namespace tuff {
namespace {

EquipmentSlot equipmentSlotFromItem(const Item &item) {
  switch (item.equipSlot()) {
  case EquipSlotKind::Feet:
    return EquipmentSlot::Feet;
  case EquipSlotKind::Legs:
    return EquipmentSlot::Legs;
  case EquipSlotKind::Chest:
    return EquipmentSlot::Chest;
  case EquipSlotKind::Head:
    return EquipmentSlot::Head;
  case EquipSlotKind::OffHand:
    return EquipmentSlot::OffHand;
  default:
    return EquipmentSlot::MainHand;
  }
}

bool isArmorSlot(EquipmentSlot slot) noexcept {
  return slot == EquipmentSlot::Feet || slot == EquipmentSlot::Legs ||
         slot == EquipmentSlot::Chest || slot == EquipmentSlot::Head;
}

std::shared_ptr<LivingEntity> resolveLivingAttacker(World &world,
                                                    Entity *causingEntity) {
  if (!causingEntity || !causingEntity->isLiving())
    return nullptr;
  if (auto locked = std::dynamic_pointer_cast<LivingEntity>(
          causingEntity->weak_from_this().lock())) {
    return locked;
  }
  auto entity = world.entitySectionManager().findById(causingEntity->id);
  return entity.get() == causingEntity
             ? std::dynamic_pointer_cast<LivingEntity>(entity)
             : nullptr;
}

void dropItemWithComponents(World &world, const Vec3 &pos,
                            const ItemStack &stack) {
  if (stack.empty())
    return;
  auto drop = std::make_shared<ItemEntity>(world, pos, stack);
  drop->pickupDelay = 10;
  world.addEntity(std::move(drop));
}

} // namespace

// ===========================================================================
// AbstractPiglin
// ===========================================================================

AbstractPiglin::AbstractPiglin(std::string_view typeId) : Monster(typeId) {
  entityData_.define(kDataImmuneToZombification, EntityDataSerializer::Boolean,
                     false);
  setCanPickUpLoot(true);
  setPathfindingMalus(PathType::FIRE_IN_NEIGHBOR, 16.0f);
  setPathfindingMalus(PathType::FIRE, -1.0f);
}

bool AbstractPiglin::isImmuneToZombification() const {
  return entityData_.get<bool>(kDataImmuneToZombification);
}

void AbstractPiglin::setImmuneToZombification(bool immune) {
  entityData_.set(kDataImmuneToZombification, immune);
}

bool AbstractPiglin::isConverting(World &world) const {
  return !isImmuneToZombification() && !isNoAi() &&
         mob_conversion::piglinsZombifyAt(world, blockPosition());
}

bool AbstractPiglin::isHoldingMeleeWeapon() const {
  const ItemStack &mainHand = getItemBySlot(EquipmentSlot::MainHand);
  if (mainHand.empty())
    return false;
  const Item *item = mainHand.item();
  if (!item)
    return false;
  switch (item->behavior()) {
  case ItemBehaviorKind::Sword:
  case ItemBehaviorKind::Axe:
  case ItemBehaviorKind::Pickaxe:
  case ItemBehaviorKind::Shovel:
  case ItemBehaviorKind::Hoe:
  case ItemBehaviorKind::Spear:
  case ItemBehaviorKind::Mace:
    return true;
  default:
    return item->toolDamagePerBlock() > 0;
  }
}

std::shared_ptr<LivingEntity> AbstractPiglin::getAttackTargetFromBrain() const {
  const auto targetOpt =
      brain().getMemoryAs<std::weak_ptr<Entity>>(MemoryModuleType::AttackTarget);
  if (!targetOpt.has_value())
    return nullptr;
  auto locked = targetOpt->lock();
  if (!locked || locked->isRemoved() || !locked->isLiving())
    return nullptr;
  return std::dynamic_pointer_cast<LivingEntity>(locked);
}

void AbstractPiglin::customServerAiStep(World &world) {
  Monster::customServerAiStep(world);
  if (isConverting(world)) {
    ++timeInOverworld_;
  } else {
    timeInOverworld_ = 0;
  }
  if (timeInOverworld_ > kConversionTime) {
    finishConversion(world);
  }
}

void AbstractPiglin::finishConversion(World &world) {
  if (auto zombified =
          mob_conversion::replace(world, *this, "minecraft:zombified_piglin",
                                  true)) {
    zombified->addEffect(MobEffectInstance{MobEffectId::Nausea, 200, 0}, this);
  }
}

void AbstractPiglin::syncDataFields() {
  Monster::syncDataFields();
  entityData_.set(kDataImmuneToZombification, isImmuneToZombification());
}

bool AbstractPiglin::isAllowedAdditionalSaveField(std::string_view name) const {
  return name == "IsImmuneToZombification" || name == "TimeInOverworld" ||
         Monster::isAllowedAdditionalSaveField(name);
}

void AbstractPiglin::addAdditionalSaveData(nbt::Tag &compound) const {
  Monster::addAdditionalSaveData(compound);
  entity_nbt::addTag(compound, "IsImmuneToZombification",
                     entity_nbt::intTag(1, isImmuneToZombification() ? 1 : 0));
  entity_nbt::addTag(compound, "TimeInOverworld",
                     entity_nbt::intTag(3, timeInOverworld_));
}

void AbstractPiglin::readAdditionalSaveData(const nbt::Tag &compound) {
  Monster::readAdditionalSaveData(compound);
  if (!entity_nbt::field(compound, "CanPickUpLoot"))
    setCanPickUpLoot(true);
  if (const auto imm =
          entity_nbt::integerField(compound, "IsImmuneToZombification")) {
    setImmuneToZombification(*imm != 0);
  }
  if (const auto time = entity_nbt::integerField(compound, "TimeInOverworld")) {
    timeInOverworld_ = static_cast<int>(*time);
  }
}

// ===========================================================================
// Piglin
// ===========================================================================

Piglin::Piglin(std::string_view typeId)
    : AbstractPiglin(typeId), inventory_(kInventorySize) {
  entityData_.define(kDataBabyId, EntityDataSerializer::Boolean, false);
  entityData_.define(kDataIsChargingCrossbow, EntityDataSerializer::Boolean,
                     false);
  entityData_.define(kDataIsDancing, EntityDataSerializer::Boolean, false);
}

void Piglin::registerGoals() {
  navigation().setCanOpenDoors(true);
  PiglinAi::initBrain(*this, brain_);
}

bool Piglin::isChargingCrossbow() const {
  return entityData_.get<bool>(kDataIsChargingCrossbow);
}

void Piglin::setChargingCrossbow(bool charging) {
  entityData_.set(kDataIsChargingCrossbow, charging);
}

bool Piglin::isDancing() const {
  return entityData_.get<bool>(kDataIsDancing);
}

void Piglin::setDancing(bool dancing) {
  entityData_.set(kDataIsDancing, dancing);
}

bool Piglin::isAdmiringItem() const {
  return brain_.hasMemoryValue(MemoryModuleType::AdmiringItem);
}

PiglinArmPose Piglin::getArmPose() const {
  if (isDancing())
    return PiglinArmPose::Dancing;
  if (PiglinAi::isLovedItem(getItemBySlot(EquipmentSlot::OffHand)))
    return PiglinArmPose::AdmiringItem;
  if (isAggressive() && isHoldingMeleeWeapon())
    return PiglinArmPose::AttackingWithMeleeWeapon;
  if (isChargingCrossbow())
    return PiglinArmPose::CrossbowCharge;
  const ItemStack &mainHand = getItemBySlot(EquipmentSlot::MainHand);
  if (!mainHand.empty() && mainHand.is(Items::CROSSBOW) &&
      mainHand.components) {
    const auto *cp = mainHand.components->get<ComponentId::ChargedProjectiles>();
    if (cp && !cp->empty())
      return PiglinArmPose::CrossbowHold;
  }
  return PiglinArmPose::Default;
}

ItemStack Piglin::addToInventory(ItemStack stack) {
  if (stack.empty())
    return {};
  const int maxStack = std::max(1, stack.maxStackSize());
  for (ItemStack &slot : inventory_) {
    if (!slot.empty() && slot.isSameItemSameComponents(stack) &&
        slot.count < maxStack) {
      const int add = std::min(stack.count, maxStack - slot.count);
      slot.count += add;
      stack.count -= add;
      if (stack.count <= 0)
        return {};
    }
  }
  for (ItemStack &slot : inventory_) {
    if (slot.empty()) {
      const int put = std::min(stack.count, maxStack);
      slot = stack;
      slot.count = put;
      stack.count -= put;
      if (stack.count <= 0)
        return {};
    }
  }
  return stack;
}

bool Piglin::canAddToInventory(const ItemStack &stack) const {
  if (stack.empty())
    return false;
  const int maxStack = std::max(1, stack.maxStackSize());
  for (const ItemStack &slot : inventory_) {
    if (slot.empty())
      return true;
    if (slot.isSameItemSameComponents(stack) && slot.count < maxStack)
      return true;
  }
  return false;
}

bool Piglin::canReplaceCurrentItem(const ItemStack &newItem,
                                   const ItemStack &currentItem,
                                   EquipmentSlot slot) const {
  if (newItem.empty())
    return false;
  if (currentItem.empty())
    return true;
  // Piglin.canReplaceCurrentItem checks PREVENT_ARMOR_CHANGE before preferences.
  if (EnchantmentHelper::hasBindingCurse(currentItem))
    return false;
  const bool newPreferred =
      PiglinAi::isLovedItem(newItem) ||
      itemHasTag(newItem.id(), "minecraft:piglin_preferred_weapons")
          .value_or(false);
  const bool curPreferred =
      PiglinAi::isLovedItem(currentItem) ||
      itemHasTag(currentItem.id(), "minecraft:piglin_preferred_weapons")
          .value_or(false);
  if (newPreferred && !curPreferred)
    return true;
  if (!newPreferred && curPreferred)
    return false;
  const Item *newDef = newItem.item();
  const Item *curDef = currentItem.item();
  if (!newDef || !curDef)
    return false;
  if (isArmorSlot(slot)) {
    if (newDef->armorValue() != curDef->armorValue())
      return newDef->armorValue() > curDef->armorValue();
    if (newDef->armorToughness() != curDef->armorToughness())
      return newDef->armorToughness() > curDef->armorToughness();
  } else if (slot == EquipmentSlot::MainHand) {
    if (newDef->attackDamageBonus() != curDef->attackDamageBonus())
      return newDef->attackDamageBonus() > curDef->attackDamageBonus();
  }
  const auto *newEnchMap =
      newItem.components ? newItem.components->get<ComponentId::Enchantments>() : nullptr;
  const auto *curEnchMap =
      currentItem.components ? currentItem.components->get<ComponentId::Enchantments>() : nullptr;
  const bool newEnch = newEnchMap && !newEnchMap->empty();
  const bool curEnch = curEnchMap && !curEnchMap->empty();
  if (newEnch != curEnch)
    return newEnch;
  return newItem.damageValue() < currentItem.damageValue();
}

ItemStack Piglin::equipItemIfPossible(World &world, const ItemStack &stack) {
  if (stack.empty())
    return {};
  const Item *item = stack.item();
  if (!item)
    return {};
  EquipmentSlot slot = equipmentSlotFromItem(*item);
  if (!isArmorSlot(slot) && slot != EquipmentSlot::OffHand &&
      !isPiglinWeaponItem(*item)) {
    return {};
  }
  // Mob.equipItemIfPossible uses the final slot for both drop chances.
  ItemStack current = getItemBySlot(slot);
  bool canReplace = canReplaceCurrentItem(stack, current, slot);
  if (isArmorSlot(slot) && !canReplace) {
    slot = EquipmentSlot::MainHand;
    current = getItemBySlot(slot);
    canReplace = current.empty();
  }
  if (!canReplace || !canHoldItem(stack))
    return {};
  if (!current.empty() &&
      std::max(getRandom().nextFloat() - 0.1f, 0.0f) < dropChance(slot))
    spawnAtLocation(world, current);
  ItemStack toEquip = stack;
  if (isArmorSlot(slot))
    toEquip.count = 1;
  setItemSlotAndDropWhenKilled(slot, toEquip);
  return toEquip;
}

bool Piglin::wantsToPickUp(World &world, const ItemStack &stack) const {
  return world.rules.mobGriefing && canPickUpLoot() &&
         PiglinAi::wantsToPickup(*this, stack);
}

void Piglin::setAge(int newAge) {
  const bool wasBaby = isBaby();
  age = newAge;
  const bool nowBaby = isBaby();
  if (wasBaby != nowBaby)
    refreshDimensions();
  entityData_.set(kDataBabyId, nowBaby);
  AttributeInstance &speed = attributes_.ensure(AttributeId::MovementSpeed);
  if (nowBaby) {
    if (!speed.hasModifier(kSpeedModifierBabyId)) {
      speed.addTransientModifier(AttributeModifier{
          std::string(kSpeedModifierBabyId), 0.2,
          AttributeOp::AddMultipliedBase, false});
      refreshDirtyAttributes();
    }
  } else if (speed.hasModifier(kSpeedModifierBabyId)) {
    speed.removeModifier(kSpeedModifierBabyId);
    refreshDirtyAttributes();
  }
}

EntityDimensions Piglin::getDimensions(Pose pose) const {
  if (isBaby()) {
    const float scale =
        static_cast<float>(attributes_.getValue(AttributeId::Scale));
    return EntityDimensions{0.49f, 0.99f, 0.78f, false}.scale(scale);
  }
  return AbstractPiglin::getDimensions(pose);
}

bool Piglin::removeWhenFarAway(double distSqr) const {
  (void)distSqr;
  return !isPersistenceRequired();
}

bool Piglin::checkSpawnRules(World &world, EntitySpawnReason reason) const {
  (void)reason;
  return !world.getBlock(blockPosition().relative(Direction::Down))
              .is(Blocks::NETHER_WART_BLOCK);
}

void Piglin::aiStep(World &world) {
  AbstractPiglin::aiStep(world);
  if (!isAlive() || isNoAi() || !world.rules.mobGriefing || !canPickUpLoot())
    return;
  const Aabb searchBox = boundingBox().inflate(1.0, 0.0, 1.0);
  for (Entity *e : world.entitiesIn(searchBox)) {
    if (!e || e->isRemoved() || !e->isItemEntity())
      continue;
    auto *itemEnt = static_cast<ItemEntity *>(e);
    if (itemEnt->item.empty() || itemEnt->pickupDelay != 0)
      continue;
    if (wantsToPickUp(world, itemEnt->item)) {
      PiglinAi::pickUpItem(world, *this, *itemEnt);
    }
  }
}

void Piglin::customServerAiStep(World &world) {
  brain_.tick(world, *this);
  PiglinAi::updateActivity(*this);
  AbstractPiglin::customServerAiStep(world);
}

void Piglin::finishConversion(World &world) {
  PiglinAi::cancelAdmiring(world, *this);
  dropInventory(world);
  AbstractPiglin::finishConversion(world);
}

bool Piglin::interact(World &world, ServerPlayer &player) {
  return interact(world, player, false);
}

bool Piglin::interact(World &world, ServerPlayer &player, bool offhand) {
  ensureAiInitialized();
  return PiglinAi::mobInteract(world, *this, player, offhand);
}

bool Piglin::hurtServer(World &world, const DamageSource &source,
                        float damage) {
  ensureAiInitialized();
  const bool wasHurt = AbstractPiglin::hurtServer(world, source, damage);
  if (wasHurt && source.causingEntity) {
    if (auto attacker = resolveLivingAttacker(world, source.causingEntity)) {
      PiglinAi::wasHurtBy(world, *this, *attacker);
    }
  }
  return wasHurt;
}

void Piglin::dropCustomDeathLoot(World &world, const DamageSource &source,
                                bool killedByPlayer) {
  AbstractPiglin::dropCustomDeathLoot(world, source, killedByPlayer);
  dropInventory(world);
}

void Piglin::dropInventory(World &world) {
  for (ItemStack &slot : inventory_) {
    if (!slot.empty()) {
      dropItemWithComponents(world, position, slot);
      slot = ItemStack{};
    }
  }
}

void Piglin::performRangedAttack(World &world, LivingEntity &target,
                                 float distanceFactor) {
  (void)distanceFactor;
  auto arrow = std::make_shared<Arrow>();
  arrow->setOwner(this);
  arrow->setPos(position.x, eyePosition().y - 0.1, position.z);
  const double xd = target.position.x - position.x;
  const double yd =
      target.position.y + static_cast<double>(target.dimensions().height) / 3.0 -
      arrow->position.y;
  const double zd = target.position.z - position.z;
  const double horiz = std::sqrt(xd * xd + zd * zd);
  const float inaccuracy =
      static_cast<float>(14 - static_cast<int>(world.difficulty) * 4);
  arrow->shoot(world, xd, yd + horiz * 0.2, zd, 1.6f, inaccuracy);
  world.addEntity(std::move(arrow));
  noActionTime = 0;
}

SpawnGroupData Piglin::finalizeSpawn(Random &random, float specialMultiplier,
                                     SpawnGroupData groupData,
                                     EntitySpawnReason reason) {
  if (reason != EntitySpawnReason::Structure) {
    if (random.nextFloat() < 0.2f) {
      setBaby(true);
    } else if (isAdult()) {
      setItemSlot(EquipmentSlot::MainHand,
                  random.nextFloat() < 0.5f
                      ? itemStack("minecraft:crossbow", 1)
                      : itemStack("minecraft:golden_sword", 1));
    }
  }
  PiglinAi::initMemories(*this, random);
  if (isAdult()) {
    if (random.nextFloat() < 0.1f)
      setItemSlot(EquipmentSlot::Head, itemStack("minecraft:golden_helmet", 1));
    if (random.nextFloat() < 0.1f)
      setItemSlot(EquipmentSlot::Chest,
                  itemStack("minecraft:golden_chestplate", 1));
    if (random.nextFloat() < 0.1f)
      setItemSlot(EquipmentSlot::Legs,
                  itemStack("minecraft:golden_leggings", 1));
    if (random.nextFloat() < 0.1f)
      setItemSlot(EquipmentSlot::Feet, itemStack("minecraft:golden_boots", 1));
  }
  return AbstractPiglin::finalizeSpawn(random, specialMultiplier, groupData,
                                       reason);
}

void Piglin::syncDataFields() {
  AbstractPiglin::syncDataFields();
  entityData_.set(kDataBabyId, isBaby());
  entityData_.set(kDataIsChargingCrossbow, isChargingCrossbow());
  entityData_.set(kDataIsDancing, isDancing());
}

bool Piglin::isAllowedAdditionalSaveField(std::string_view name) const {
  return name == "IsBaby" || name == "CannotHunt" || name == "Inventory" ||
         AbstractPiglin::isAllowedAdditionalSaveField(name);
}

void Piglin::addAdditionalSaveData(nbt::Tag &compound) const {
  AbstractPiglin::addAdditionalSaveData(compound);
  entity_nbt::addTag(compound, "IsBaby",
                     entity_nbt::intTag(1, isBaby() ? 1 : 0));
  entity_nbt::addTag(compound, "CannotHunt",
                     entity_nbt::intTag(1, cannotHunt_ ? 1 : 0));
  nbt::Tag invList = nbt::Tag::makeList(10);
  auto &invItems = invList.asList();
  for (const ItemStack &slot : inventory_) {
    if (!slot.empty())
      invItems.push_back(encodeItemStackNbt(slot, true));
  }
  entity_nbt::addTag(compound, "Inventory", std::move(invList));
}

void Piglin::readAdditionalSaveData(const nbt::Tag &compound) {
  if (const auto baby = entity_nbt::integerField(compound, "IsBaby"))
    setBaby(*baby != 0);
  if (const auto hunt = entity_nbt::integerField(compound, "CannotHunt"))
    cannotHunt_ = (*hunt != 0);
  std::fill(inventory_.begin(), inventory_.end(), ItemStack{});
  if (const nbt::Tag *inv = entity_nbt::field(compound, "Inventory")) {
    if (inv->isList()) {
      for (const nbt::Tag &entry : inv->asList()) {
        if (auto decoded = decodeItemStackNbt(entry)) {
          (void)addToInventory(std::move(*decoded));
        } else {
          ItemStack legacy;
          if (entity_nbt::decodeItemStackTag(entry, legacy))
            (void)addToInventory(std::move(legacy));
        }
      }
    }
  }
  AbstractPiglin::readAdditionalSaveData(compound);
}

// ===========================================================================
// PiglinBrute
// ===========================================================================

PiglinBrute::PiglinBrute(std::string_view typeId) : AbstractPiglin(typeId) {
  xpReward_ = 20;
}

void PiglinBrute::registerGoals() {
  navigation().setCanOpenDoors(true);
  PiglinBruteAi::initBrain(*this, brain_);
}

PiglinArmPose PiglinBrute::getArmPose() const {
  return (isAggressive() && isHoldingMeleeWeapon())
             ? PiglinArmPose::AttackingWithMeleeWeapon
             : PiglinArmPose::Default;
}

bool PiglinBrute::wantsToPickUp(World &world, const ItemStack &stack) const {
  return world.rules.mobGriefing && canPickUpLoot() && !stack.empty() &&
         stack.is(Items::GOLDEN_AXE) &&
         getItemBySlot(EquipmentSlot::MainHand).empty();
}

void PiglinBrute::aiStep(World &world) {
  AbstractPiglin::aiStep(world);
  if (!isAlive() || isNoAi() || !world.rules.mobGriefing || !canPickUpLoot())
    return;
  if (!getItemBySlot(EquipmentSlot::MainHand).empty())
    return;
  const Aabb searchBox = boundingBox().inflate(1.0, 0.0, 1.0);
  for (Entity *e : world.entitiesIn(searchBox)) {
    if (!e || e->isRemoved() || !e->isItemEntity())
      continue;
    auto *itemEnt = static_cast<ItemEntity *>(e);
    if (itemEnt->item.empty() || itemEnt->pickupDelay != 0)
      continue;
    if (wantsToPickUp(world, itemEnt->item)) {
#ifdef TUFF_PLUGIN_LOADER
      plugin::Action pickup(world, this, TP_PICKUP);
      if (pickup) {
        pickup.pos = itemEnt->blockPosition();
        pickup.text = itemEnt->item.id();
        pickup.data = typeName();
        pickup.value = itemEnt->item.count;
        if (!pickup.allow())
          continue;
      }
#endif
      ItemStack taken = itemEnt->item;
      taken.count = 1;
      setItemSlot(EquipmentSlot::MainHand, taken);
      itemEnt->notifyPickup(world, *this);
      --itemEnt->item.count;
      if (itemEnt->item.count <= 0)
        itemEnt->discard();
      else
        itemEnt->syncDataFields();
#ifdef TUFF_PLUGIN_LOADER
      if (pickup) {
        pickup.flags = itemEnt->isRemoved() ? 0u : static_cast<uint32_t>(itemEnt->item.count);
        pickup.value -= pickup.flags;
        pickup.finish(pickup.value > 0);
      }
#endif
      break;
    }
  }
}

void PiglinBrute::customServerAiStep(World &world) {
  brain_.tick(world, *this);
  PiglinBruteAi::updateActivity(*this);
  AbstractPiglin::customServerAiStep(world);
}

bool PiglinBrute::interact(World &world, ServerPlayer &player) {
  (void)world;
  (void)player;
  return false;
}

bool PiglinBrute::hurtServer(World &world, const DamageSource &source,
                             float damage) {
  ensureAiInitialized();
  const bool wasHurt = AbstractPiglin::hurtServer(world, source, damage);
  if (wasHurt && source.causingEntity) {
    if (auto attacker = resolveLivingAttacker(world, source.causingEntity)) {
      PiglinBruteAi::wasHurtBy(world, *this, *attacker);
    }
  }
  return wasHurt;
}

SpawnGroupData PiglinBrute::finalizeSpawn(Random &random,
                                          float specialMultiplier,
                                          SpawnGroupData groupData,
                                          EntitySpawnReason reason) {
  PiglinBruteAi::initMemories(*this);
  setItemSlot(EquipmentSlot::MainHand, itemStack("minecraft:golden_axe", 1));
  return AbstractPiglin::finalizeSpawn(random, specialMultiplier, groupData,
                                       reason);
}

} // namespace tuff
