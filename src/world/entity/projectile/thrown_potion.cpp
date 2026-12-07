#include "tuff/world/entity/projectile/thrown_potion.hpp"
#include "tuff/world/block/block.hpp"
#include "tuff/world/entity/entity.hpp"
#include "tuff/world/item/item.hpp"
#include "tuff/world/item/potion.hpp"
#include "tuff/world/level/gameevent/game_event.hpp"
#include "tuff/world/level/world.hpp"

#include <algorithm>
#include <cmath>
#include <limits>
#include <span>
#include <string_view>

namespace tuff {
namespace {

constexpr double kSplashRangeSq = 16.0;

bool isAffectedByPotionEntity(const LivingEntity &living) noexcept {
  return living.typeName() != "minecraft:armor_stand";
}

// Matches AABB.distanceToSqr(AABB) (AABB.java:425-430).
double aabbDistanceToSqr(const Aabb &a, const Aabb &b) noexcept {
  const double dx =
      std::max(std::max(a.minX - b.maxX, b.minX - a.maxX), 0.0);
  const double dy =
      std::max(std::max(a.minY - b.maxY, b.minY - a.maxY), 0.0);
  const double dz =
      std::max(std::max(a.minZ - b.maxZ, b.minZ - a.maxZ), 0.0);
  return dx * dx + dy * dy + dz * dz;
}

int saturatePositiveInt(double value) noexcept {
  if (std::isnan(value) || value <= 0.0)
    return 0;
  constexpr double kMaxInt =
      static_cast<double>(std::numeric_limits<int>::max());
  if (value >= kMaxInt)
    return std::numeric_limits<int>::max();
  return static_cast<int>(value);
}

float readPotionDurationScale(const ItemStack &stack, float fallback,
                              float removedFallback) noexcept {
  if (itemIsComponentRemoved(stack, "minecraft:potion_duration_scale"))
    return removedFallback;
  if (!stack.components)
    return fallback;
  const auto it =
      stack.components->extraComponents.find("minecraft:potion_duration_scale");
  if (it == stack.components->extraComponents.end() || !it->second.isNumeric())
    return fallback;
  const double v = it->second.isInteger()
                       ? static_cast<double>(it->second.asNumber())
                       : it->second.asReal();
  if (!std::isfinite(v) || v < 0.0)
    return fallback;
  return static_cast<float>(v);
}

} // namespace

ThrownPotion::ThrownPotion(std::string_view typeId, ItemStack stack)
    : ThrowableItemProjectile(std::string(typeId), std::move(stack)) {
  applyFromItemComponents();
}

ThrownPotion::ThrownPotion()
    : ThrowableItemProjectile("minecraft:splash_potion",
                              itemStack("minecraft:splash_potion", 1)) {}

ThrownPotion::ThrownPotion(ItemStack stack)
    : ThrownPotion("minecraft:splash_potion",
                   stack.empty() ? itemStack("minecraft:splash_potion", 1)
                                 : std::move(stack)) {}

ThrownLingeringPotion::ThrownLingeringPotion()
    : ThrownPotion("minecraft:lingering_potion",
                   itemStack("minecraft:lingering_potion", 1)) {}

ThrownLingeringPotion::ThrownLingeringPotion(ItemStack stack)
    : ThrownPotion("minecraft:lingering_potion",
                   stack.empty() ? itemStack("minecraft:lingering_potion", 1)
                                 : std::move(stack)) {}

void ThrownPotion::setItem(ItemStack stack) {
  const std::string_view fallback =
      typeName() == "minecraft:lingering_potion" ? "minecraft:lingering_potion"
                                                 : "minecraft:splash_potion";
  item = stack.empty() ? itemStack(std::string(fallback), 1) : std::move(stack);
  syncDataFields();
  applyFromItemComponents();
}

void ThrownPotion::applyFromItemComponents() {
  isWater_ = potionIsWaterOnly(item);
  effects_ = collectPotionEffects(item);
}

void ThrownPotion::syncDataFields() {
  ThrowableItemProjectile::syncDataFields();
}

void ThrownPotion::addAdditionalSaveData(nbt::Tag &compound) const {
  ThrowableItemProjectile::addAdditionalSaveData(compound);
}

void ThrownPotion::readAdditionalSaveData(const nbt::Tag &compound) {
  ThrowableItemProjectile::readAdditionalSaveData(compound);
  syncDataFields();
  applyFromItemComponents();
}

void ThrownPotion::tick(World &world) {
  ThrowableItemProjectile::tick(world);
}

std::optional<std::pair<double, double>>
ThrownPotion::calculateHorizontalHurtKnockbackDirection(
    const LivingEntity &victim, const DamageSource &) const {
  // Matches AbstractThrownPotion.java:126-131: radial knockback away from impact.
  return std::pair<double, double>{victim.position.x - position.x,
                                   victim.position.z - position.z};
}

void ThrownPotion::dowseFire(World &world, Pos pos) {
  const BlockState state = world.getBlock(pos);
  if (world.hasTag(state, BlockTag::Fire)) {
    world.removeBlock(pos, false);
  } else if ((world.hasTag(state, BlockTag::Candles) ||
              world.hasTag(state, BlockTag::CandleCakes)) &&
             state.getView("lit") == "true") {
    world.setBlock(pos, state.with(PropertyKind::Lit, std::uint8_t{0}), 3);
    world.gameEvent(GameEventId::BlockChange, pos,
                    GameEventContext::of(nullptr, state));
  } else if (world.hasTag(state, BlockTag::Campfires) &&
             state.getView("lit") == "true") {
    // Matches AbstractThrownPotion.java:119-123 & CampfireBlock.java:192-200.
    world.levelEvent(1009, pos, 0);
    world.gameEvent(GameEventId::BlockChange, pos,
                    GameEventContext::of(getOwner(world), state));
    world.setBlock(pos, state.with(PropertyKind::Lit, std::uint8_t{0}), 3);
  }
}

void ThrownPotion::onHitAsWater(World &world) {
  // Matches AbstractThrownPotion.onHitAsWater (AbstractThrownPotion.java:90-109).
  const Aabb box = boundingBox().inflate(4.0, 2.0, 4.0);
  const std::vector<Entity *> candidates = world.entitiesIn(box);
  Entity *owner = getOwner(world);

  for (Entity *candidate : candidates) {
    if (!candidate || candidate->isRemoved())
      continue;
    auto *living = dynamic_cast<LivingEntity *>(candidate);
    if (!living || !living->isAlive())
      continue;
    if (living->isSensitiveToWater() || living->isOnFire()) {
      const double distSqr = distanceToSqr(*living);
      if (distSqr < kSplashRangeSq) {
        if (living->isSensitiveToWater()) {
          living->hurtServer(
              world,
              DamageSource::fromKind(DamageKind::IndirectMagic, owner, this),
              1.0f);
        }
        if (living->isOnFire() && living->isAlive()) {
          living->clearFire();
        }
      }
    }
  }

  // Rehydrate all axolotls within the inflated splash box (Axolotl.rehydrate:
  // +1800 air supply clamped to maxAirSupply(), Axolotl.java:267-270).
  for (Entity *candidate : candidates) {
    if (!candidate || candidate->isRemoved())
      continue;
    if (candidate->typeName() == "minecraft:axolotl") {
      candidate->setAirSupply(
          std::min(candidate->airSupply() + 1800, candidate->maxAirSupply()));
    }
  }
}

void ThrownPotion::applySplash(World &world, Vec3 hitLocation) {
  // Matches ThrownSplashPotion.onHitAsPotion (ThrownSplashPotion.java:40-75):
  // compute AABB-to-AABB squared distance between impact box and padded target
  // box, apply stack potion_duration_scale and 20-tick cutoff to timed effects.
  if (effects_.empty())
    return;

  const float durationScale = readPotionDurationScale(item, 1.0f, 1.0f);
  const Aabb potionAabb = boundingBox().move(hitLocation - position);
  const Aabb effectAabb = potionAabb.inflate(4.0, 2.0, 4.0);
  const std::vector<Entity *> candidates = world.entitiesIn(effectAabb);
  if (candidates.empty())
    return;

  const float margin =
      std::clamp(static_cast<float>(tickCount - 2) / 20.0f, 0.0f, 0.3f);
  Entity *owner = getOwner(world);
  Entity *effectSource = getEffectSource(world);

  // Deduplicate exact (effect, duration, amplifier) entries in case both
  // item components and manual addEffect() populated the same effect.
  std::vector<MobEffectInstance> uniqueEffects;
  uniqueEffects.reserve(effects_.size());
  for (const MobEffectInstance &eff : effects_) {
    const bool dup = std::any_of(
        uniqueEffects.begin(), uniqueEffects.end(),
        [&](const MobEffectInstance &prev) {
          return prev.effect == eff.effect && prev.duration == eff.duration &&
                 prev.amplifier == eff.amplifier;
        });
    if (!dup) {
      uniqueEffects.push_back(eff);
    }
  }

  for (Entity *candidate : candidates) {
    if (!candidate || candidate->isRemoved())
      continue;
    auto *living = dynamic_cast<LivingEntity *>(candidate);
    if (!living || !living->isAlive() || !isAffectedByPotionEntity(*living))
      continue;

    const double distSqr =
        aabbDistanceToSqr(potionAabb, living->boundingBox().inflate(margin));
    if (distSqr >= kSplashRangeSq)
      continue;

    const double scale = 1.0 - std::sqrt(distSqr) / 4.0;
    if (scale <= 0.0)
      continue;

    for (const MobEffectInstance &eff : uniqueEffects) {
      if (eff.effect == MobEffectId::InstantHealth ||
          eff.effect == MobEffectId::InstantDamage ||
          mobEffectDef(eff.effect).instantaneous) {
        applyPotionEffects(world, *living,
                           std::span<const MobEffectInstance>(&eff, 1), this,
                           owner, scale);
      } else {
        const int duration =
            (eff.isInfiniteDuration() || eff.duration == 0)
                ? eff.duration
                : saturatePositiveInt(scale * static_cast<double>(eff.duration) *
                                          static_cast<double>(durationScale) +
                                      0.5);
        // ThrownSplashPotion.java:66: !newEffect.endsWithin(20)
        if (eff.isInfiniteDuration() || duration > 20) {
          MobEffectInstance scaled(eff.effect, duration, eff.amplifier,
                                   eff.ambient, eff.visible, eff.showIcon);
          living->addEffect(std::move(scaled), effectSource);
        }
      }
    }
  }
}

void ThrownPotion::onHitPotion(World &world, Entity *directHit,
                               Vec3 hitLocation) {
  (void)directHit;
  applySplash(world, hitLocation);
}

void ThrownLingeringPotion::onHitPotion(World &world, Entity *, Vec3) {
  if (effects_.empty())
    return;
  auto cloud = std::make_shared<AreaEffectCloud>(position);
  if (Entity *owner = getOwner(world))
    cloud->setOwner(owner);
  cloud->setRadius(3.0f);
  cloud->setRadiusOnUse(-0.5f);
  cloud->setDuration(AreaEffectCloud::kDefaultLingeringDuration);
  cloud->setWaitTime(10);
  cloud->setRadiusPerTick(-cloud->radius() /
                          static_cast<float>(cloud->duration()));
  cloud->setPotionDurationScale(readPotionDurationScale(item, 0.25f, 1.0f));
  if (!collectPotionEffects(item).empty()) {
    cloud->setPotionContents(item);
  } else {
    ItemComponentData data;
    if (item.components) {
      data.potionId = item.components->potionId;
      data.potionCustomColor = item.components->potionCustomColor;
      data.potionCustomName = item.components->potionCustomName;
    }
    data.potionCustomEffects = effects_;
    cloud->setPotionContentsData(std::move(data));
  }
  cloud->syncDataFields();
  world.addEntity(std::move(cloud));
}

void ThrownPotion::finishPotionImpact(World &world, Entity *directHit,
                                      Vec3 hitLocation) {
  if (isWater_) {
    onHitAsWater(world);
  } else if (!effects_.empty()) {
    onHitPotion(world, directHit, hitLocation);
  }
  // Matches AbstractThrownPotion.java:84-85: 2007 vs 2002 is selected solely
  // from the registered base potion's instant-effect flag, not custom effects.
  bool hasInstant = false;
  if (item.components && !item.components->potionId.empty()) {
    if (const PotionDef *basePotion = potionByName(item.components->potionId)) {
      for (const MobEffectInstance &eff : basePotion->effects) {
        if (mobEffectDef(eff.effect).instantaneous) {
          hasInstant = true;
          break;
        }
      }
    }
  }
  world.levelEvent(hasInstant ? 2007 : 2002, blockPosition(),
                   potionContentsColor(item));
  discard();
}

void ThrownPotion::onHitBlock(World &world, const BlockHitResult &hit) {
  ThrowableItemProjectile::onHitBlock(world, hit);
  if (isWater_) {
    const Pos effectPos = hit.pos.relative(hit.direction);
    dowseFire(world, effectPos);
    dowseFire(world, effectPos.relative(opposite(hit.direction)));
    for (Direction dir :
         {Direction::North, Direction::South, Direction::West,
          Direction::East}) {
      dowseFire(world, effectPos.relative(dir));
    }
  }
  finishPotionImpact(world, nullptr, hit.location);
}

void ThrownPotion::onHitEntity(World &world, const EntityHitResult &hit) {
  ThrowableItemProjectile::onHitEntity(world, hit);
  finishPotionImpact(world, hit.entity, hit.location);
}

} // namespace tuff
