#include "tuff/world/entity/entity.hpp"
#include "world/entity/entity_nbt_helpers.hpp"

#include <cmath>

namespace tuff {
namespace {

nbt::Tag encodeRotations(const Rotations3f &r) {
  return entity_nbt::makeFloatList({r.x, r.y, r.z});
}

bool decodeRotations(const nbt::Tag *tag, Rotations3f &out) {
  if (!tag)
    return true;
  if (!tag->isList() || tag->asList().size() != 3)
    return false;
  const auto &list = tag->asList();
  for (const nbt::Tag &e : list) {
    if ((!e.isFloat() && !e.isDouble()) || !std::isfinite(e.asReal()))
      return false;
  }
  out = {static_cast<float>(list[0].asReal()),
         static_cast<float>(list[1].asReal()),
         static_cast<float>(list[2].asReal())};
  return true;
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

void ArmorStand::causeDamage(World &world, const DamageSource &, float dmg) {
  const float next = health() - dmg;
  if (next <= 0.5f) {
    brokenByAnything(world);
    kill(world);
  } else {
    setHealth(next);
  }
}

void ArmorStand::brokenByPlayer(World &world) {
  ItemStack drop = itemStack("minecraft:armor_stand", 1);
  spawnAtLocation(world, drop);
  brokenByAnything(world);
}

void ArmorStand::brokenByAnything(World &world) {
  for (EquipmentSlot slot :
       {EquipmentSlot::MainHand, EquipmentSlot::OffHand, EquipmentSlot::Feet,
        EquipmentSlot::Legs, EquipmentSlot::Chest, EquipmentSlot::Head,
        EquipmentSlot::Body, EquipmentSlot::Saddle}) {
    const auto &stack = getItemBySlot(slot);
    if (!stack.empty()) {
      auto item = std::make_shared<ItemEntity>(
          world, position + Vec3{0.0, 1.0, 0.0}, stack);
      item->pickupDelay = 10;
      world.addEntity(item);
      setItemSlot(slot, {});
    }
  }
}

bool ArmorStand::hurtServer(World &world, const DamageSource &source,
                            float amount) {
  (void)amount;
  if (isRemoved())
    return false;
  if (source.bypassesInvulnerability) {
    kill(world);
    return false;
  }
  if (standInvisible || isMarker())
    return false;
  if (source.isExplosion) {
    brokenByAnything(world);
    kill(world);
    return false;
  }
  if (source.kind == DamageKind::InWall)
    return false;
  if (source.isFire) {
    if (source.kind == DamageKind::Lava) {
      if (health() > 0.5f)
        causeDamage(world, source, 4.0f);
    } else if (isOnFire()) {
      causeDamage(world, source, 0.15f);
    } else {
      igniteForSeconds(5.0f);
    }
    return false;
  }
  const bool allowBreak = source.canBreakArmorStand;
  const bool alwaysKills = source.alwaysKillsArmorStands;
  if (!allowBreak && !alwaysKills)
    return false;
  if (source.isCreativePlayer) {
    kill(world);
    return true;
  }
  const std::int64_t time = world.gameTime();
  if (time - lastHit > 5 && !alwaysKills) {
    world.broadcastEntityEvent(*this, EntityEvent::ArmorstandWobble);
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
  if (const nbt::Tag *poseTag = field(compound, "Pose")) {
    Rotations3f r;
    if (decodeRotations(field(*poseTag, "Head"), r))
      setHeadPose(r);
    if (decodeRotations(field(*poseTag, "Body"), r))
      setBodyPose(r);
    if (decodeRotations(field(*poseTag, "LeftArm"), r))
      setLeftArmPose(r);
    if (decodeRotations(field(*poseTag, "RightArm"), r))
      setRightArmPose(r);
    if (decodeRotations(field(*poseTag, "LeftLeg"), r))
      setLeftLegPose(r);
    if (decodeRotations(field(*poseTag, "RightLeg"), r))
      setRightLegPose(r);
  }
}

} // namespace tuff
