#include "tuff/world/item/potion.hpp"
#include "tuff/world/item/potion_brewing.hpp"
#include "tuff/world/entity/entity_base.hpp"
#include "tuff/world/item/item.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <string>
#include <vector>

namespace tuff {
namespace {

int saturateDoubleToInt(double value) noexcept {
  if (std::isnan(value))
    return 0;
  constexpr double kMinInt =
      static_cast<double>(std::numeric_limits<int>::min());
  constexpr double kMaxInt =
      static_cast<double>(std::numeric_limits<int>::max());
  if (value <= kMinInt)
    return std::numeric_limits<int>::min();
  if (value >= kMaxInt)
    return std::numeric_limits<int>::max();
  return static_cast<int>(value);
}

} // namespace

bool PotionBrewing::isBrewingFuel(const ItemStack &stack) {
  if (stack.empty())
    return false;
  const Item *it = stack.item();
  return it && it->hasTag("minecraft:brewing_fuel");
}

std::vector<MobEffectInstance> collectPotionEffects(const ItemStack &stack) {
  std::vector<MobEffectInstance> out;
  const auto *pc = stack.components
                       ? stack.components->get<ComponentId::PotionContents>()
                       : nullptr;
  if (!pc || itemIsComponentRemoved(stack, "minecraft:potion_contents"))
    return out;
  if (!pc->potionId.empty()) {
    if (const PotionDef *def = potionByName(pc->potionId)) {
      out.insert(out.end(), def->effects.begin(), def->effects.end());
    }
  }
  if (!pc->customEffects.empty()) {
    out.insert(out.end(), pc->customEffects.begin(), pc->customEffects.end());
  }
  return out;
}

std::optional<std::int32_t>
potionContentsColorOptional(std::span<const MobEffectInstance> effects) {
  std::int64_t red = 0;
  std::int64_t green = 0;
  std::int64_t blue = 0;
  std::int64_t totalWeight = 0;
  for (const MobEffectInstance &eff : effects) {
    if (!eff.visible)
      continue;
    const std::int32_t rgb = mobEffectColor(eff.effect);
    const std::int64_t weight =
        static_cast<std::int64_t>(std::max(0, eff.amplifier)) + 1;
    red += weight * ((rgb >> 16) & 0xFF);
    green += weight * ((rgb >> 8) & 0xFF);
    blue += weight * (rgb & 0xFF);
    totalWeight += weight;
  }
  if (totalWeight <= 0)
    return std::nullopt;
  const std::uint32_t r = static_cast<std::uint32_t>(red / totalWeight) & 0xFFu;
  const std::uint32_t g =
      static_cast<std::uint32_t>(green / totalWeight) & 0xFFu;
  const std::uint32_t b =
      static_cast<std::uint32_t>(blue / totalWeight) & 0xFFu;
  return static_cast<std::int32_t>(0xFF000000u | (r << 16) | (g << 8) | b);
}

std::int32_t potionContentsColor(const ItemStack &stack) {
  constexpr std::int32_t kDefaultPotionColor = -13083194; // 0xFF385DC6
  const auto *pc = stack.components
                       ? stack.components->get<ComponentId::PotionContents>()
                       : nullptr;
  if (!pc || itemIsComponentRemoved(stack, "minecraft:potion_contents"))
    return kDefaultPotionColor;
  if (pc->customColor)
    return *pc->customColor;
  const auto effects = collectPotionEffects(stack);
  return potionContentsColorOptional(effects).value_or(kDefaultPotionColor);
}

bool potionIsWaterOnly(const ItemStack &stack) {
  const auto *pc = stack.components
                       ? stack.components->get<ComponentId::PotionContents>()
                       : nullptr;
  if (!pc || itemIsComponentRemoved(stack, "minecraft:potion_contents"))
    return false;
  if (!pc->customEffects.empty())
    return false;
  return pc->potionId == "minecraft:water" || pc->potionId == "water";
}

float potionDurationScale(const ItemStack &stack, float defaultScale) {
  if (itemIsComponentRemoved(stack, "minecraft:potion_duration_scale"))
    return 1.0f;
  if (stack.components) {
    if (const nbt::Tag *scaleTag =
            stack.components->getExtra(ComponentId::PotionDurationScale);
        scaleTag && scaleTag->isNumeric()) {
      const float value = static_cast<float>(
          scaleTag->isInteger() ? scaleTag->asNumber() : scaleTag->asReal());
      if (std::isfinite(value) && value >= 0.0f)
        return value;
    }
  }
  return defaultScale;
}

void applyDrinkingPotionEffects(World &world, LivingEntity &drinker,
                               const ItemStack &stack) {
  const float scale = potionDurationScale(stack);
  for (MobEffectInstance effect : collectPotionEffects(stack)) {
    if (mobEffectDef(effect.effect).instantaneous) {
      applyPotionEffects(world, drinker, std::span{&effect, 1}, &drinker,
                         &drinker, 1.0);
    } else {
      if (!effect.isInfiniteDuration() && effect.duration != 0) {
        effect.duration = std::max(
            1, saturateDoubleToInt(static_cast<float>(effect.duration) * scale));
      }
      drinker.addEffect(std::move(effect));
    }
  }
}

void applyPotionEffects(World &world, LivingEntity &target,
                        std::span<const MobEffectInstance> effects,
                        Entity *source, Entity *indirectSource,
                        double durationScale) {
  if (durationScale <= 0.0)
    return;
  Entity *causing = indirectSource ? indirectSource : source;
  const bool inverted =
      target.isInvertedHealAndHarm() ||
      world.hasTag(target.typeName(), EntityTypeTag::InvertedHealingAndHarm);
  for (const MobEffectInstance &effect : effects) {
    if (effect.effect == MobEffectId::InstantHealth ||
        effect.effect == MobEffectId::InstantDamage) {
      const bool isHarm = (effect.effect == MobEffectId::InstantDamage);
      // Matches Java int shift semantics (5-bit masked distance) without C++ UB
      // for custom potion amplifiers up to 255.
      const std::uint32_t shift =
          static_cast<std::uint32_t>(effect.amplifier) & 31u;
      if (isHarm == inverted) {
        const std::int32_t base =
            static_cast<std::int32_t>(std::uint32_t{4} << shift);
        const int amount = saturateDoubleToInt(
            durationScale * static_cast<double>(base) + 0.5);
        target.heal(static_cast<float>(std::max(amount, 0)));
      } else {
        const std::int32_t base =
            static_cast<std::int32_t>(std::uint32_t{6} << shift);
        const int amount = saturateDoubleToInt(
            durationScale * static_cast<double>(base) + 0.5);
        // Matches HealOrHarmMobEffect.java:40-45 & LivingEntity.java:1166-1185:
        // always invoke hurtServer even when amount == 0 (e.g. amplifier 31) so
        // sleeping targets still wake up.
        target.hurtServer(
            world,
            source ? DamageSource::fromKind(DamageKind::IndirectMagic,
                                            indirectSource, source)
                   : DamageSource::fromKind(DamageKind::Magic),
            static_cast<float>(amount));
      }
    } else if (mobEffectDef(effect.effect).instantaneous) {
      target.addEffect(effect, causing);
    } else {
      const int scaledDuration =
          (effect.isInfiniteDuration() || effect.duration == 0)
              ? effect.duration
              : std::max(0, saturateDoubleToInt(
                                durationScale *
                                    static_cast<double>(effect.duration) +
                                0.5));
      const int minDuration = (durationScale < 1.0) ? 20 : 0;
      if (effect.isInfiniteDuration() || scaledDuration > minDuration) {
        MobEffectInstance scaled(effect.effect, scaledDuration,
                                 effect.amplifier, effect.ambient,
                                 effect.visible, effect.showIcon);
        target.addEffect(std::move(scaled), causing);
      }
    }
  }
}

} // namespace tuff
