#include "tuff/world/entity/decoration/hanging.hpp"
#include "tuff/world/entity/decoration/armor_stand.hpp"
#include "tuff/world/entity/entity_base.hpp"
#include "tuff/world/entity/entity_section_manager.hpp"
#include "tuff/world/entity/player.hpp"
#include "tuff/world/item/enchantment.hpp"
#include "tuff/world/item/item.hpp"
#include "tuff/world/level/gameevent/game_event.hpp"
#include "world/entity/entity_nbt_helpers.hpp"

#include <cmath>
#include <limits>

namespace tuff {
namespace {

nbt::Tag encodeRotations(const Rotations3f &r) {
  return entity_nbt::makeFloatList({r.x, r.y, r.z});
}

Rotations3f decodeRotations(const nbt::Tag *tag, Rotations3f fallback) {
  if (!tag || !tag->isList() || tag->asList().size() != 3)
    return fallback;
  const auto &list = tag->asList();
  for (const nbt::Tag &e : list) {
    if (!e.isFloat() && !e.isDouble() && !e.isInteger())
      return fallback;
  }
  const auto normalize = [](const nbt::Tag &angle) {
    const double value = angle.isInteger()
                             ? static_cast<double>(angle.asNumber())
                             : angle.asReal();
    if (!(std::abs(value) <= std::numeric_limits<float>::max()))
      return 0.0f;
    return std::fmod(static_cast<float>(value), 360.0f);
  };
  return {normalize(list[0]), normalize(list[1]), normalize(list[2])};
}

} // namespace

ArmorStand::ArmorStand(World &world, Vec3 pos)
    : LivingEntity("minecraft:armor_stand") {
  (void)world;
  entityData_.define(kDataClientFlagsId, EntityDataSerializer::Byte,
                     std::int8_t{0});
  entityData_.define(kDataHeadPoseId, EntityDataSerializer::Rotations,
                     headPose_);
  entityData_.define(kDataBodyPoseId, EntityDataSerializer::Rotations,
                     bodyPose_);
  entityData_.define(kDataLeftArmPoseId, EntityDataSerializer::Rotations,
                     leftArmPose_);
  entityData_.define(kDataRightArmPoseId, EntityDataSerializer::Rotations,
                     rightArmPose_);
  entityData_.define(kDataLeftLegPoseId, EntityDataSerializer::Rotations,
                     leftLegPose_);
  entityData_.define(kDataRightLegPoseId, EntityDataSerializer::Rotations,
                     rightLegPose_);
  attributes_.ensure(AttributeId::StepHeight).setBaseValue(0.0);
  refreshDimensions();
  setPos(pos);
}

void ArmorStand::setClientFlagBit(std::int8_t bit, bool value) {
  const std::int8_t cur = entityData_.get<std::int8_t>(kDataClientFlagsId);
  const std::int8_t next =
      value ? static_cast<std::int8_t>(cur | bit)
            : static_cast<std::int8_t>(cur & ~bit);
  entityData_.set(kDataClientFlagsId, next);
}

void ArmorStand::setSmall(bool value) {
  setClientFlagBit(kClientFlagSmall, value);
  refreshDimensions();
}

void ArmorStand::setShowArms(bool value) {
  setClientFlagBit(kClientFlagShowArms, value);
}

void ArmorStand::setNoBasePlate(bool value) {
  setClientFlagBit(kClientFlagNoBasePlate, value);
}

void ArmorStand::setMarker(bool value) {
  setClientFlagBit(kClientFlagMarker, value);
  blocksBuilding = !value;
  noPhysics = !hasPhysics();
  syncSectionPushState();
  refreshDimensions();
}

EntityDimensions ArmorStand::getDimensions(Pose) const {
  if (isMarker())
    return {0.0f, 0.0f, 0.0f, true};
  const EntityDimensions base = type_->dimensions();
  if (isSmall())
    return {base.width * 0.5f, base.height * 0.5f, 0.9875f, base.fixed};
  return base;
}

bool ArmorStand::isHandSlot(EquipmentSlot slot) noexcept {
  return slot == EquipmentSlot::MainHand || slot == EquipmentSlot::OffHand;
}

int ArmorStand::filterBitId(EquipmentSlot slot) noexcept {
  switch (slot) {
  case EquipmentSlot::MainHand:
    return 0;
  case EquipmentSlot::Feet:
    return 1;
  case EquipmentSlot::Legs:
    return 2;
  case EquipmentSlot::Chest:
    return 3;
  case EquipmentSlot::Head:
    return 4;
  case EquipmentSlot::OffHand:
    return 5;
  case EquipmentSlot::Body:
    return 6;
  case EquipmentSlot::Saddle:
    return 7;
  default:
    return 0;
  }
}

bool ArmorStand::isDisabled(EquipmentSlot slot) const noexcept {
  const int bit = filterBitId(slot);
  return (disabledSlots & (1 << bit)) != 0 ||
         (isHandSlot(slot) && !showArms());
}

EquipmentSlot
ArmorStand::getEquipmentSlotForItem(const ItemStack &stack) const {
  if (stack.empty() || !stack.item())
    return EquipmentSlot::MainHand;
  if (stack.components) {
    constexpr std::string_view component = "minecraft:equippable";
    if (stack.components->isComponentRemoved(component))
      return EquipmentSlot::MainHand;
    if (const nbt::Tag *eq = stack.components->getExtra(ComponentId::Equippable)) {
      const auto *slotTag = entity_nbt::field(*eq, "slot");
      if (slotTag && slotTag->isString()) {
        for (const auto &[slot, name] : entity_nbt::kEquipmentSlotNames) {
          if (slotTag->asStringView() == name && slot != EquipmentSlot::Body &&
              slot != EquipmentSlot::Saddle && !isDisabled(slot)) {
            return slot;
          }
        }
      }
      return EquipmentSlot::MainHand;
    }
  }
  EquipmentSlot candidate = EquipmentSlot::MainHand;
  switch (stack.item()->metadata().equipSlot) {
  case EquipSlotKind::Head:
    candidate = EquipmentSlot::Head;
    break;
  case EquipSlotKind::Chest:
    candidate = EquipmentSlot::Chest;
    break;
  case EquipSlotKind::Legs:
    candidate = EquipmentSlot::Legs;
    break;
  case EquipSlotKind::Feet:
    candidate = EquipmentSlot::Feet;
    break;
  case EquipSlotKind::OffHand:
    candidate = EquipmentSlot::OffHand;
    break;
  default:
    return EquipmentSlot::MainHand;
  }
  return !isDisabled(candidate) ? candidate : EquipmentSlot::MainHand;
}

EquipmentSlot ArmorStand::getClickedSlot(Vec3 localHitPos) const {
  EquipmentSlot slotClicked = EquipmentSlot::MainHand;
  const bool small = isSmall();
  const double scale =
      attributeValue(AttributeId::Scale) * (small ? 0.5 : 1.0);
  const double clickY = scale > 0.0 ? localHitPos.y / scale : localHitPos.y;
  if (clickY >= 0.1 && clickY < 0.1 + (small ? 0.8 : 0.45) &&
      !getItemBySlot(EquipmentSlot::Feet).empty()) {
    slotClicked = EquipmentSlot::Feet;
  } else if (clickY >= 0.9 + (small ? 0.3 : 0.0) &&
             clickY < 0.9 + (small ? 1.0 : 0.7) &&
             !getItemBySlot(EquipmentSlot::Chest).empty()) {
    slotClicked = EquipmentSlot::Chest;
  } else if (clickY >= 0.4 && clickY < 0.4 + (small ? 1.0 : 0.8) &&
             !getItemBySlot(EquipmentSlot::Legs).empty()) {
    slotClicked = EquipmentSlot::Legs;
  } else if (clickY >= 1.6 &&
             !getItemBySlot(EquipmentSlot::Head).empty()) {
    slotClicked = EquipmentSlot::Head;
  } else if (getItemBySlot(EquipmentSlot::MainHand).empty() &&
             !getItemBySlot(EquipmentSlot::OffHand).empty()) {
    slotClicked = EquipmentSlot::OffHand;
  }
  return slotClicked;
}

bool ArmorStand::swapItem(World &world, ServerPlayer &player,
                          EquipmentSlot slot, const ItemStack &playerItemStack,
                          EquipmentSlot handSlot) {
  (void)world;
  const ItemStack standStack = getItemBySlot(slot);
  const int bit = filterBitId(slot);
  if (!standStack.empty() && (disabledSlots & (1 << (bit + 8))) != 0)
    return false;
  if (standStack.empty() && (disabledSlots & (1 << (bit + 16))) != 0)
    return false;
  if (player.creative && standStack.empty() && !playerItemStack.empty()) {
    ItemStack copy = playerItemStack;
    copy.count = 1;
    setItemSlot(slot, std::move(copy));
    return true;
  }
  if (playerItemStack.empty() || playerItemStack.count <= 1) {
    setItemSlot(slot, playerItemStack);
    player.setItemSlot(handSlot, standStack);
    return true;
  }
  if (!standStack.empty())
    return false;
  ItemStack one = playerItemStack;
  one.count = 1;
  setItemSlot(slot, std::move(one));
  ItemStack remainder = playerItemStack;
  --remainder.count;
  player.setItemSlot(handSlot, std::move(remainder));
  return true;
}

bool ArmorStand::interact(World &world, ServerPlayer &player) {
  return interactAt(
      world, player,
      Vec3{0.0, static_cast<double>(dimensions().height) * 0.5, 0.0}, false);
}

bool ArmorStand::interactAt(World &world, ServerPlayer &player,
                            Vec3 localHitPos, bool offhand) {
  const EquipmentSlot handSlot =
      offhand ? EquipmentSlot::OffHand : EquipmentSlot::MainHand;
  const ItemStack itemStack = player.getItemBySlot(handSlot);
  if (isMarker() || itemStack.is(Items::NAME_TAG))
    return false;
  if (player.isSpectator())
    return true;
  const EquipmentSlot itemInHandSlot = getEquipmentSlotForItem(itemStack);
  if (itemStack.empty()) {
    const EquipmentSlot clickedSlot = getClickedSlot(localHitPos);
    const EquipmentSlot targetSlot =
        isDisabled(clickedSlot) ? itemInHandSlot : clickedSlot;
    if (!getItemBySlot(targetSlot).empty() &&
        swapItem(world, player, targetSlot, itemStack, handSlot)) {
      return true;
    }
  } else {
    if (isDisabled(itemInHandSlot))
      return false;
    if (isHandSlot(itemInHandSlot) && !showArms())
      return false;
    if (swapItem(world, player, itemInHandSlot, itemStack, handSlot))
      return true;
  }
  return false;
}

void ArmorStand::travel(World &world, Vec3 input) {
  if (!hasPhysics())
    return;
  LivingEntity::travel(world, input);
}

void ArmorStand::pushEntities(World &world) {
  world.forEachEntityInFlags(
      boundingBox(), static_cast<std::uint8_t>(EntitySectionFlag::Minecart),
      [&](Entity &entity) {
        if (&entity == this || entity.isRemoved())
          return;
        if (entity.isMinecart() && distanceToSqr(entity.position) <= 0.2)
          entity.push(*this);
      });
}

void ArmorStand::causeDamage(World &world, const DamageSource &source,
                             float dmg) {
  const float next = health() - dmg;
  if (next <= 0.5f) {
    brokenByAnything(world);
    kill(world);
  } else {
    setHealth(next);
    world.gameEvent(GameEventId::EntityDamage, position,
                    GameEventContext::of(source.causingEntity));
  }
}

void ArmorStand::brokenByPlayer(World &world) {
  if (world.rules.blockDrops) {
    ItemStack drop = itemStack("minecraft:armor_stand", 1);
    if (customName()) {
      auto components = std::make_shared<ItemComponentData>();
      components->setCustomName(*customName());
      drop.components = std::move(components);
    }
    world.spawnItem(blockPosition(), drop);
  }
  brokenByAnything(world);
}

void ArmorStand::brokenByAnything(World &world) {
  for (EquipmentSlot slot :
       {EquipmentSlot::MainHand, EquipmentSlot::OffHand, EquipmentSlot::Feet,
        EquipmentSlot::Legs, EquipmentSlot::Chest, EquipmentSlot::Head,
        EquipmentSlot::Body, EquipmentSlot::Saddle}) {
    const ItemStack stack = getItemBySlot(slot);
    if (!stack.empty()) {
      setItemSlot(slot, {});
      if (world.rules.blockDrops &&
          !EnchantmentHelper::shouldVanishOnDeath(stack))
        world.spawnItem(blockPosition().relative(Direction::Up), stack);
    }
  }
}

void ArmorStand::kill(World &world) {
  // ArmorStand.kill removes immediately, including when called by hurtServer.
  triggerOnDeathMobEffects(world);
  discard();
  world.gameEvent(GameEventId::EntityDie, position, GameEventContext::of(this));
}

bool ArmorStand::hurtServer(World &world, const DamageSource &source,
                            float amount) {
  (void)amount;
  if (isRemoved())
    return false;
  if (!world.rules.mobGriefing &&
      dynamic_cast<const Mob *>(source.causingEntity))
    return false;
  if (source.bypassesInvulnerability) {
    kill(world);
    return false;
  }
  if (decoration::isInvulnerableToBase(*this, source) || standInvisible ||
      isInvisible() || isMarker())
    return false;
  if (source.isExplosion) {
    brokenByAnything(world);
    kill(world);
    return false;
  }
  if (source.kind == DamageKind::Fire) {
    if (isOnFire()) {
      causeDamage(world, source, 0.15f);
    } else {
      igniteForSeconds(5.0f);
    }
    return false;
  }
  if (source.kind == DamageKind::OnFire && health() > 0.5f) {
    causeDamage(world, source, 4.0f);
    return false;
  }
  const bool allowBreak = source.canBreakArmorStand;
  const bool alwaysKills = source.alwaysKillsArmorStands;
  if (!allowBreak && !alwaysKills)
    return false;
  if (const auto *player =
          dynamic_cast<const ServerPlayer *>(source.causingEntity);
      player && !player->mayBuild)
    return false;
  if (source.isCreativePlayer) {
    kill(world);
    return true;
  }
  const std::int64_t time = world.gameTime();
  if (time - lastHit > 5 && !alwaysKills) {
    world.broadcastEntityEvent(*this, EntityEvent::ArmorstandWobble);
    world.gameEvent(GameEventId::EntityDamage, position,
                    GameEventContext::of(source.causingEntity));
    lastHit = time;
  } else {
    brokenByPlayer(world);
    kill(world);
  }
  return true;
}

void ArmorStand::syncDataFields() {
  LivingEntity::syncDataFields();
  setInvisible(standInvisible);
}

void ArmorStand::addAdditionalSaveData(nbt::Tag &compound) const {
  using namespace entity_nbt;
  LivingEntity::addAdditionalSaveData(compound);
  addTag(compound, "Small", intTag(1, isSmall() ? 1 : 0));
  addTag(compound, "ShowArms", intTag(1, showArms() ? 1 : 0));
  addTag(compound, "NoBasePlate", intTag(1, !showBasePlate() ? 1 : 0));
  addTag(compound, "Marker", intTag(1, isMarker() ? 1 : 0));
  addTag(compound, "DisabledSlots", intTag(3, disabledSlots));

  nbt::Tag pose = nbt::Tag::makeCompound();
  addTag(pose, "Head", encodeRotations(headPose_));
  addTag(pose, "Body", encodeRotations(bodyPose_));
  addTag(pose, "LeftArm", encodeRotations(leftArmPose_));
  addTag(pose, "RightArm", encodeRotations(rightArmPose_));
  addTag(pose, "LeftLeg", encodeRotations(leftLegPose_));
  addTag(pose, "RightLeg", encodeRotations(rightLegPose_));
  addTag(compound, "Pose", std::move(pose));
}

void ArmorStand::readAdditionalSaveData(const nbt::Tag &compound) {
  using namespace entity_nbt;
  LivingEntity::readAdditionalSaveData(compound);
  if (auto sm = integerField(compound, "Small"))
    setSmall(*sm != 0);
  if (auto sa = integerField(compound, "ShowArms"))
    setShowArms(*sa != 0);
  if (auto nbp = integerField(compound, "NoBasePlate"))
    setNoBasePlate(*nbp != 0);
  if (auto mk = integerField(compound, "Marker"))
    setMarker(*mk != 0);
  if (auto ds = integerField(compound, "DisabledSlots"))
    disabledSlots = static_cast<int>(*ds);
  if (auto inv = integerField(compound, "Invisible"))
    standInvisible = *inv != 0;
  if (const nbt::Tag *poseTag = field(compound, "Pose");
      poseTag && poseTag->isCompound()) {
    setHeadPose(decodeRotations(field(*poseTag, "Head"), kDefaultHeadPose));
    setBodyPose(decodeRotations(field(*poseTag, "Body"), kDefaultBodyPose));
    setLeftArmPose(decodeRotations(field(*poseTag, "LeftArm"), kDefaultLeftArmPose));
    setRightArmPose(decodeRotations(field(*poseTag, "RightArm"), kDefaultRightArmPose));
    setLeftLegPose(decodeRotations(field(*poseTag, "LeftLeg"), kDefaultLeftLegPose));
    setRightLegPose(decodeRotations(field(*poseTag, "RightLeg"), kDefaultRightLegPose));
  }
}

} // namespace tuff
