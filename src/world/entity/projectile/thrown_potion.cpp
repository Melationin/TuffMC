#include "redstone/world/entity/projectile/thrown_potion.hpp"
#include "redstone/world/block/block.hpp"
#include "redstone/world/entity/entity.hpp"
#include "redstone/world/item/item.hpp"
#include "redstone/world/item/potion.hpp"

#include <algorithm>
#include <cmath>
#include <string_view>

namespace redstone {
namespace {

constexpr double kPotionGravity = 0.05;
constexpr double kSplashRangeSq = 16.0;

bool isAffectedByPotionEntity(const LivingEntity &living) noexcept {
  return living.typeName() != "minecraft:armor_stand";
}

bool isCandleBlock(const BlockState &state) noexcept {
  return state.is(Blocks::CANDLE) || state.is(Blocks::WHITE_CANDLE) ||
         state.is(Blocks::ORANGE_CANDLE) || state.is(Blocks::MAGENTA_CANDLE) ||
         state.is(Blocks::LIGHT_BLUE_CANDLE) ||
         state.is(Blocks::YELLOW_CANDLE) || state.is(Blocks::LIME_CANDLE) ||
         state.is(Blocks::PINK_CANDLE) || state.is(Blocks::GRAY_CANDLE) ||
         state.is(Blocks::LIGHT_GRAY_CANDLE) || state.is(Blocks::CYAN_CANDLE) ||
         state.is(Blocks::PURPLE_CANDLE) || state.is(Blocks::BLUE_CANDLE) ||
         state.is(Blocks::BROWN_CANDLE) || state.is(Blocks::GREEN_CANDLE) ||
         state.is(Blocks::RED_CANDLE) || state.is(Blocks::BLACK_CANDLE) ||
         state.is(Blocks::CANDLE_CAKE) ||
         state.is(Blocks::WHITE_CANDLE_CAKE) ||
         state.is(Blocks::ORANGE_CANDLE_CAKE) ||
         state.is(Blocks::MAGENTA_CANDLE_CAKE) ||
         state.is(Blocks::LIGHT_BLUE_CANDLE_CAKE) ||
         state.is(Blocks::YELLOW_CANDLE_CAKE) ||
         state.is(Blocks::LIME_CANDLE_CAKE) ||
         state.is(Blocks::PINK_CANDLE_CAKE) ||
         state.is(Blocks::GRAY_CANDLE_CAKE) ||
         state.is(Blocks::LIGHT_GRAY_CANDLE_CAKE) ||
         state.is(Blocks::CYAN_CANDLE_CAKE) ||
         state.is(Blocks::PURPLE_CANDLE_CAKE) ||
         state.is(Blocks::BLUE_CANDLE_CAKE) ||
         state.is(Blocks::BROWN_CANDLE_CAKE) ||
         state.is(Blocks::GREEN_CANDLE_CAKE) ||
         state.is(Blocks::RED_CANDLE_CAKE) ||
         state.is(Blocks::BLACK_CANDLE_CAKE);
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
  Projectile::tick(world);
  const Vec3 currentPos = position;
  Vec3 nextPos = currentPos + deltaMovement;
  const BlockHitResult blockHit = world.clipBlock(currentPos, nextPos, false);
  if (blockHit.hit) {
    nextPos = blockHit.location;
  }
  const Aabb searchBox =
      boundingBox().expandTowards(nextPos - currentPos).inflate(1.0);
  const auto entityHit =
      world.clipEntity(this, currentPos, nextPos, searchBox,
                       [&](const Entity &e) { return canHitEntity(e); });
  if (entityHit.has_value()) {
    setPos(entityHit->location);
    onHitEntity(world, *entityHit);
  } else if (blockHit.hit) {
    setPos(blockHit.location);
    onHitBlock(world, blockHit);
    discard();
  }
  if (isRemoved()) {
    return;
  }
  setPos(nextPos);
  updateRotation();
  applyEffectsFromBlocks(world, currentPos, position);
  const float drag = isInWater(world) ? 0.8f : 0.99f;
  deltaMovement = deltaMovement * static_cast<double>(drag);
  if (!isNoGravity()) {
    deltaMovement.y -= kPotionGravity;
  }
}

void ThrownPotion::dowseFire(World &world, Pos pos) {
  const BlockState state = world.getBlock(pos);
  if (state.is(Blocks::FIRE) || state.is(Blocks::SOUL_FIRE)) {
    world.removeBlock(pos, false);
  } else if (isCandleBlock(state) && state.getView("lit") == "true") {
    world.setBlock(pos, state.with(PropertyKind::Lit, std::uint8_t{0}), 3);
  } else if ((state.is(Blocks::CAMPFIRE) || state.is(Blocks::SOUL_CAMPFIRE)) &&
             state.getView("lit") == "true") {
    world.setBlock(pos, state.with(PropertyKind::Lit, std::uint8_t{0}), 3);
  }
}

void ThrownPotion::applySplash(World &world, Entity *directHit, bool applyWater,
                               bool applyEffects) {
  const Aabb effectBox = boundingBox().inflate(4.0, 2.0, 4.0);
  const std::vector<Entity *> candidates = world.entitiesIn(effectBox);
  Entity *owner = getOwner(world);

  for (Entity *candidate : candidates) {
    if (!candidate || candidate->isRemoved()) {
      continue;
    }
    auto *living = dynamic_cast<LivingEntity *>(candidate);
    if (!living || !living->isAlive()) {
      continue;
    }
    const double distSqr = distanceToSqr(*living);
    if (distSqr >= kSplashRangeSq) {
      continue;
    }

    if (applyWater && isWater_) {
      if (living->isSensitiveToWater()) {
        living->hurtServer(
            world, DamageSource::fromKind(DamageKind::Drown, owner, this),
            1.0f);
      }
      if (living->isOnFire() && living->isAlive()) {
        living->clearFire();
      }
    }

    if (applyEffects && !effects_.empty() && isAffectedByPotionEntity(*living)) {
      const double scale = (candidate == directHit)
                               ? 1.0
                               : (1.0 - std::sqrt(distSqr) / 4.0);
      if (scale <= 0.0) {
        continue;
      }
      // Deduplicate exact (effect, duration, amplifier) entries in case both
      // item components and manual addEffect() populated the same effect.
      std::vector<MobEffectInstance> uniqueEffects;
      uniqueEffects.reserve(effects_.size());
      for (const MobEffectInstance &eff : effects_) {
        const bool dup = std::any_of(
            uniqueEffects.begin(), uniqueEffects.end(),
            [&](const MobEffectInstance &prev) {
              return prev.effect == eff.effect &&
                     prev.duration == eff.duration &&
                     prev.amplifier == eff.amplifier;
            });
        if (!dup) {
          uniqueEffects.push_back(eff);
        }
      }
      applyPotionEffects(world, *living, uniqueEffects, this, owner, scale);
    }
  }
}

void ThrownPotion::onHitPotion(World &world, Entity *directHit) {
  applySplash(world, directHit, false, true);
}

void ThrownLingeringPotion::onHitPotion(World &world, Entity *) {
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
  cloud->setPotionDurationScale(0.25f);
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
    applySplash(world, nullptr, true, false);
  }
  if (!effects_.empty()) {
    onHitPotion(world, nullptr);
  }
  discard();
}

void ThrownPotion::onHitEntity(World &world, const EntityHitResult &hit) {
  ThrowableItemProjectile::onHitEntity(world, hit);
  if (isWater_) {
    applySplash(world, hit.entity, true, false);
  }
  if (!effects_.empty()) {
    onHitPotion(world, hit.entity);
  }
  discard();
}

} // namespace redstone
