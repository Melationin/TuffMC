#include "redstone/world/entity/projectile/thrown_potion.hpp"
#include "redstone/world/block/block.hpp"
#include "redstone/world/entity/entity.hpp"
#include "redstone/world/item/item.hpp"

#include <algorithm>
#include <cmath>
#include <string_view>

namespace redstone {
namespace {

constexpr double kPotionGravity = 0.05;
constexpr double kSplashRangeSq = 16.0;

bool isUndeadForPotion(std::string_view typeName) noexcept {
  if (typeName.rfind("minecraft:", 0) == 0) {
    typeName.remove_prefix(10);
  }
  return typeName == "skeleton" || typeName == "stray" ||
         typeName == "wither_skeleton" || typeName == "skeleton_horse" ||
         typeName == "bogged" || typeName == "parched" ||
         typeName == "zombie" || typeName == "drowned" ||
         typeName == "husk" || typeName == "zombie_villager" ||
         typeName == "zombified_piglin" || typeName == "zoglin" ||
         typeName == "zombie_horse" || typeName == "zombie_nautilus" ||
         typeName == "wither" || typeName == "phantom";
}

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

ThrownPotion::ThrownPotion()
    : ThrowableItemProjectile("minecraft:splash_potion",
                              itemStack("minecraft:splash_potion", 1)) {}

ThrownPotion::ThrownPotion(ItemStack stack)
    : ThrowableItemProjectile(
          "minecraft:splash_potion",
          stack.empty() ? itemStack("minecraft:splash_potion", 1)
                        : std::move(stack)) {
  applyFromItemComponents();
}

void ThrownPotion::setItem(ItemStack stack) {
  item = stack.empty() ? itemStack("minecraft:splash_potion", 1)
                       : std::move(stack);
  syncDataFields();
  applyFromItemComponents();
}

void ThrownPotion::applyFromItemComponents() {
  if (!item.components) {
    return;
  }
  const std::string &pid = item.components->potionId;
  if (pid.empty()) {
    return;
  }
  if (pid == "minecraft:water" || pid == "water") {
    isWater_ = true;
    effects_.clear();
  }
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

void ThrownPotion::applySplash(World &world, Entity *directHit) {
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

    if (isWater_) {
      if (living->isSensitiveToWater()) {
        living->hurtServer(
            world, DamageSource::fromKind(DamageKind::Drown, owner, this),
            1.0f);
      }
      if (living->isOnFire() && living->isAlive()) {
        living->clearFire();
      }
    }

    if (!effects_.empty() && isAffectedByPotionEntity(*living)) {
      const double scale = (candidate == directHit)
                               ? 1.0
                               : (1.0 - std::sqrt(distSqr) / 4.0);
      if (scale <= 0.0) {
        continue;
      }
      const bool inverted = living->isInvertedHealAndHarm() ||
                            isUndeadForPotion(living->typeName());
      for (const MobEffectInstance &effect : effects_) {
        if (effect.effect == MobEffectId::InstantHealth ||
            effect.effect == MobEffectId::InstantDamage) {
          const bool isHarm = (effect.effect == MobEffectId::InstantDamage);
          if (isHarm == inverted) {
            const int amount = static_cast<int>(
                scale * static_cast<double>(4 << effect.amplifier) + 0.5);
            living->heal(static_cast<float>(std::max(amount, 0)));
          } else {
            const int amount = static_cast<int>(
                scale * static_cast<double>(6 << effect.amplifier) + 0.5);
            if (amount > 0) {
              living->hurtServer(
                  world,
                  DamageSource::fromKind(DamageKind::Magic, owner, this),
                  static_cast<float>(amount));
            }
          }
        } else if (mobEffectDef(effect.effect).instantaneous) {
          living->addEffect(effect, owner);
        } else {
          const int scaledDuration =
              effect.isInfiniteDuration()
                  ? MobEffectInstance::kInfiniteDuration
                  : static_cast<int>(
                        scale * static_cast<double>(effect.duration) + 0.5);
          if (effect.isInfiniteDuration() || scaledDuration > 20) {
            MobEffectInstance scaled(effect.effect, scaledDuration,
                                     effect.amplifier, effect.ambient,
                                     effect.visible, effect.showIcon);
            living->addEffect(std::move(scaled), owner);
          }
        }
      }
    }
  }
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
  applySplash(world, nullptr);
  discard();
}

void ThrownPotion::onHitEntity(World &world, const EntityHitResult &hit) {
  ThrowableItemProjectile::onHitEntity(world, hit);
  applySplash(world, hit.entity);
  discard();
}

} // namespace redstone
