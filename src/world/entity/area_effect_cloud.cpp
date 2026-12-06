#include "tuff/world/entity/area_effect_cloud.hpp"
#include "tuff/world/item/potion.hpp"
#include "world/entity/entity_nbt_helpers.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>

namespace tuff {
namespace {

constexpr int kApplicationInterval = 5;
constexpr float kMinRadius = 0.5f;
constexpr float kMaxRadius = 32.0f;

} // namespace

AreaEffectCloud::AreaEffectCloud() : Entity("minecraft:area_effect_cloud") {
  noPhysics = true;
  entityData_.define(kDataRadiusId, EntityDataSerializer::Float, 3.0f);
  entityData_.define(kDataWaitingId, EntityDataSerializer::Boolean, false);
  entityData_.define(kDataParticleId, EntityDataSerializer::Particle,
                     ParticleOptionValue{21, -1});
  dimensions_ = EntityDimensions::scalable(radius_ * 2.0f, 0.5f);
}

AreaEffectCloud::AreaEffectCloud(Vec3 pos) : AreaEffectCloud() {
  setPos(pos);
  setOldPosAndRot();
}

EntityDimensions AreaEffectCloud::getDimensions(Pose) const {
  return EntityDimensions::scalable(radius_ * 2.0f, 0.5f);
}

void AreaEffectCloud::onSyncedDataUpdated(std::uint8_t id) {
  if (id == kDataRadiusId)
    refreshDimensions();
  Entity::onSyncedDataUpdated(id);
}

void AreaEffectCloud::syncDataFields() {
  Entity::syncDataFields();
  entityData_.set(kDataRadiusId, radius_);
  entityData_.set(kDataWaitingId, waiting_);
  entityData_.set(kDataParticleId, particle_);
}

void AreaEffectCloud::setRadius(float radius) {
  radius_ = std::clamp(radius, 0.0f, kMaxRadius);
  entityData_.set(kDataRadiusId, radius_);
  refreshDimensions();
}

void AreaEffectCloud::setWaiting(bool waiting) {
  waiting_ = waiting;
  entityData_.set(kDataWaitingId, waiting_);
}

void AreaEffectCloud::setPotionContents(const ItemStack &stack) {
  if (!stack.components) {
    potionContents_ = ItemComponentData{};
  } else {
    potionContents_.potionId = stack.components->potionId;
    potionContents_.potionCustomColor = stack.components->potionCustomColor;
    potionContents_.potionCustomEffects = stack.components->potionCustomEffects;
    potionContents_.potionCustomName = stack.components->potionCustomName;
  }
  updateParticle();
}

void AreaEffectCloud::setPotionContentsData(ItemComponentData data) {
  potionContents_.potionId = std::move(data.potionId);
  potionContents_.potionCustomColor = data.potionCustomColor;
  potionContents_.potionCustomEffects = std::move(data.potionCustomEffects);
  potionContents_.potionCustomName = std::move(data.potionCustomName);
  updateParticle();
}

void AreaEffectCloud::addEffect(MobEffectInstance effect) {
  potionContents_.potionCustomEffects.push_back(std::move(effect));
  updateParticle();
}

void AreaEffectCloud::setCustomParticle(
    std::optional<ParticleOptionValue> particle) {
  customParticle_ = particle;
  updateParticle();
}

void AreaEffectCloud::updateParticle() {
  if (customParticle_) {
    particle_ = *customParticle_;
  } else {
    ItemStack tmp = itemStack("minecraft:potion", 1);
    tmp = withItemComponents(std::move(tmp), potionContents_);
    const std::int32_t rgb = potionContentsColor(tmp);
    const std::int32_t argb =
        static_cast<std::int32_t>(0xFF000000u | static_cast<std::uint32_t>(rgb));
    particle_ = ParticleOptionValue{21, argb};
  }
  entityData_.set(kDataParticleId, particle_);
}

void AreaEffectCloud::setOwner(const Entity *owner) {
  if (owner)
    ownerUuid_ = owner->uuid;
  else
    ownerUuid_.reset();
}

Entity *AreaEffectCloud::owner(World &world) const {
  if (!ownerUuid_)
    return nullptr;
  for (const auto &ent : world.entities) {
    if (ent && !ent->isRemoved() && ent->uuid == *ownerUuid_)
      return ent.get();
  }
  return nullptr;
}

std::vector<MobEffectInstance> AreaEffectCloud::collectScaledEffects() const {
  ItemStack tmp = itemStack("minecraft:potion", 1);
  tmp = withItemComponents(std::move(tmp), potionContents_);
  std::vector<MobEffectInstance> raw = collectPotionEffects(tmp);
  std::vector<MobEffectInstance> scaled;
  scaled.reserve(raw.size());
  constexpr double kMaxInt =
      static_cast<double>(std::numeric_limits<int>::max());
  for (const MobEffectInstance &eff : raw) {
    if (mobEffectDef(eff.effect).instantaneous || eff.isInfiniteDuration() ||
        eff.duration == 0) {
      scaled.push_back(eff);
    } else {
      // Matches MobEffectInstance.withScaledDuration (MobEffectInstance.java:190-198)
      // with Java-compatible saturating int conversion (no float-to-int UB).
      const double v = std::floor(static_cast<double>(eff.duration) *
                                  static_cast<double>(potionDurationScale_));
      int dur = 1;
      if (std::isnan(v) || v <= 1.0)
        dur = 1;
      else if (v >= kMaxInt)
        dur = std::numeric_limits<int>::max();
      else
        dur = static_cast<int>(v);
      scaled.emplace_back(eff.effect, dur, eff.amplifier, eff.ambient,
                          eff.visible, eff.showIcon);
    }
  }
  return scaled;
}

void AreaEffectCloud::tick(World &world) {
  if (duration_ != -1 && tickCount - waitTime_ >= duration_) {
    discard();
    return;
  }
  const bool shouldWait = tickCount < waitTime_;
  if (waiting_ != shouldWait)
    setWaiting(shouldWait);

  if (shouldWait)
    return;

  float curRadius = radius_;
  if (radiusPerTick_ != 0.0f) {
    curRadius += radiusPerTick_;
    if (curRadius < kMinRadius) {
      discard();
      return;
    }
    setRadius(curRadius);
  }

  if (tickCount % kApplicationInterval != 0)
    return;

  for (auto it = victims_.begin(); it != victims_.end();) {
    if (tickCount >= it->second)
      it = victims_.erase(it);
    else
      ++it;
  }

  const std::vector<MobEffectInstance> allEffects = collectScaledEffects();
  if (allEffects.empty()) {
    victims_.clear();
    return;
  }

  Entity *ownerEntity = owner(world);
  const std::vector<Entity *> candidates = world.entitiesIn(boundingBox());
  for (Entity *candidate : candidates) {
    if (!candidate || candidate->isRemoved())
      continue;
    auto *living = dynamic_cast<LivingEntity *>(candidate);
    if (!living || !living->isAlive() ||
        living->typeName() == "minecraft:armor_stand") {
      continue;
    }
    if (victims_.contains(living->id))
      continue;
    const bool anyApplicable = std::any_of(
        allEffects.begin(), allEffects.end(),
        [&](const MobEffectInstance &eff) {
          return living->canBeAffected(eff.effect);
        });
    if (!anyApplicable)
      continue;
    const double xd = living->position.x - position.x;
    const double zd = living->position.z - position.z;
    if (xd * xd + zd * zd >
        static_cast<double>(curRadius) * static_cast<double>(curRadius)) {
      continue;
    }
    victims_[living->id] = tickCount + reapplicationDelay_;
    for (const MobEffectInstance &eff : allEffects) {
      if (mobEffectDef(eff.effect).instantaneous) {
        std::array<MobEffectInstance, 1> single{eff};
        applyPotionEffects(world, *living, single, this, ownerEntity, 0.5);
      } else {
        living->addEffect(eff, ownerEntity);
      }
    }
    if (radiusOnUse_ != 0.0f) {
      curRadius += radiusOnUse_;
      if (curRadius < kMinRadius) {
        discard();
        return;
      }
      setRadius(curRadius);
    }
    if (durationOnUse_ != 0 && duration_ != -1) {
      duration_ += durationOnUse_;
      if (duration_ <= 0) {
        discard();
        return;
      }
    }
  }
}

void AreaEffectCloud::addAdditionalSaveData(nbt::Tag &compound) const {
  entity_nbt::addTag(compound, "Age", entity_nbt::intTag(3, tickCount));
  entity_nbt::addTag(compound, "Duration", entity_nbt::intTag(3, duration_));
  entity_nbt::addTag(compound, "WaitTime", entity_nbt::intTag(3, waitTime_));
  entity_nbt::addTag(compound, "ReapplicationDelay",
                     entity_nbt::intTag(3, reapplicationDelay_));
  entity_nbt::addTag(compound, "DurationOnUse",
                     entity_nbt::intTag(3, durationOnUse_));
  entity_nbt::addTag(compound, "RadiusOnUse",
                     entity_nbt::realTag(5, radiusOnUse_));
  entity_nbt::addTag(compound, "RadiusPerTick",
                     entity_nbt::realTag(5, radiusPerTick_));
  entity_nbt::addTag(compound, "Radius", entity_nbt::realTag(5, radius_));
  if (ownerUuid_) {
    entity_nbt::addTag(compound, "Owner",
                       entity_nbt::makeIntArray({(*ownerUuid_)[0],
                                                 (*ownerUuid_)[1],
                                                 (*ownerUuid_)[2],
                                                 (*ownerUuid_)[3]}));
  }
  ItemStack tmp = itemStack("minecraft:potion", 1);
  tmp = withItemComponents(std::move(tmp), potionContents_);
  if (tmp.components && !tmp.components->empty()) {
    const nbt::Tag stackNbt = encodeItemStackNbt(tmp);
    if (const nbt::Tag *comps = entity_nbt::field(stackNbt, "components")) {
      if (const nbt::Tag *pc =
              entity_nbt::field(*comps, "minecraft:potion_contents")) {
        entity_nbt::addTag(compound, "potion_contents", *pc);
      }
    }
  }
  if (potionDurationScale_ != 1.0f) {
    entity_nbt::addTag(compound, "potion_duration_scale",
                       entity_nbt::realTag(5, potionDurationScale_));
  }
}

void AreaEffectCloud::readAdditionalSaveData(const nbt::Tag &compound) {
  tickCount =
      static_cast<int>(entity_nbt::integerField(compound, "Age").value_or(0));
  duration_ = static_cast<int>(
      entity_nbt::integerField(compound, "Duration").value_or(-1));
  waitTime_ = static_cast<int>(
      entity_nbt::integerField(compound, "WaitTime").value_or(kDefaultWaitTime));
  reapplicationDelay_ = static_cast<int>(
      entity_nbt::integerField(compound, "ReapplicationDelay")
          .value_or(kDefaultReapplicationDelay));
  durationOnUse_ = static_cast<int>(
      entity_nbt::integerField(compound, "DurationOnUse").value_or(0));
  radiusOnUse_ = static_cast<float>(
      entity_nbt::realField(compound, "RadiusOnUse").value_or(0.0));
  radiusPerTick_ = static_cast<float>(
      entity_nbt::realField(compound, "RadiusPerTick").value_or(0.0));
  radius_ = std::clamp(
      static_cast<float>(
          entity_nbt::realField(compound, "Radius").value_or(3.0)),
      0.0f, kMaxRadius);
  ownerUuid_.reset();
  if (const nbt::Tag *ownerTag = entity_nbt::field(compound, "Owner")) {
    if (ownerTag->isIntArray() && ownerTag->asInts().size() == 4) {
      const auto &ints = ownerTag->asInts();
      ownerUuid_ = EntityUuid{ints[0], ints[1], ints[2], ints[3]};
    }
  }
  potionContents_ = ItemComponentData{};
  if (const nbt::Tag *pc = entity_nbt::field(compound, "potion_contents")) {
    if (pc->isCompound()) {
      nbt::Tag dummyStack = nbt::Tag::makeCompound();
      entity_nbt::addTag(dummyStack, "id",
                         entity_nbt::strTag("minecraft:potion"));
      entity_nbt::addTag(dummyStack, "count", entity_nbt::intTag(3, 1));
      nbt::Tag comps = nbt::Tag::makeCompound();
      entity_nbt::addTag(comps, "minecraft:potion_contents", *pc);
      entity_nbt::addTag(dummyStack, "components", std::move(comps));
      if (const auto decoded = decodeItemStackNbt(dummyStack))
        setPotionContents(*decoded);
    }
  }
  potionDurationScale_ = static_cast<float>(
      entity_nbt::realField(compound, "potion_duration_scale").value_or(1.0));
  updateParticle();
  syncDataFields();
  refreshDimensions();
}

} // namespace tuff
