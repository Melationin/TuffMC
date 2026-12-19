#include "tuff/world/item/enchantment.hpp"
#include "tuff/world/loot/loot_context.hpp"

#include "tuff/world/block/block.hpp"
#include "tuff/world/entity/entity_base.hpp"
#include "tuff/world/entity/living_entity.hpp"
#include "tuff/world/entity/player.hpp"
#include "tuff/world/entity/projectile/projectile.hpp"
#include "tuff/world/fluid/fluid.hpp"
#include "tuff/world/item/item.hpp"
#include "tuff/world/item/item_tags.hpp"
#include "tuff/world/level/gameevent/game_event.hpp"
#include "tuff/world/level/world.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <limits>
#include <numbers>
#include <utility>

namespace tuff {
namespace {

using EG = EnchantmentExclGroup;
using SM = EnchantmentSlotMask;

constexpr std::uint8_t maskOf(EG g) noexcept {
  return static_cast<std::uint8_t>(g);
}
constexpr std::uint8_t slotMaskOf(SM m) noexcept {
  return static_cast<std::uint8_t>(m);
}

// Keep exact ordering from 26.1 Enchantments.java while carrying canonical 0..42 protocol registryId.
constexpr std::array<EnchantmentSpec, 43> kVanillaEnchantments{{
    {"minecraft:protection", 28, 10, 4, 1, 11, 12, 11, 1, "minecraft:enchantable/armor", "", maskOf(EG::Armor), maskOf(EG::Armor), slotMaskOf(SM::Armor), false, false, true},
    {"minecraft:fire_protection", 11, 5, 4, 10, 8, 18, 8, 2, "minecraft:enchantable/armor", "", maskOf(EG::Armor), maskOf(EG::Armor), slotMaskOf(SM::Armor), false, false, true},
    {"minecraft:feather_falling", 9, 5, 4, 5, 6, 11, 6, 2, "minecraft:enchantable/foot_armor", "", maskOf(EG::None), maskOf(EG::None), slotMaskOf(SM::Armor), false, false, true},
    {"minecraft:blast_protection", 3, 2, 4, 5, 8, 13, 8, 4, "minecraft:enchantable/armor", "", maskOf(EG::Armor), maskOf(EG::Armor), slotMaskOf(SM::Armor), false, false, true},
    {"minecraft:projectile_protection", 27, 5, 4, 3, 6, 9, 6, 2, "minecraft:enchantable/armor", "", maskOf(EG::Armor), maskOf(EG::Armor), slotMaskOf(SM::Armor), false, false, true},
    {"minecraft:respiration", 31, 2, 3, 10, 10, 40, 10, 4, "minecraft:enchantable/head_armor", "", maskOf(EG::None), maskOf(EG::None), slotMaskOf(SM::Head), false, false, true},
    {"minecraft:aqua_affinity", 0, 2, 1, 1, 0, 41, 0, 4, "minecraft:enchantable/head_armor", "", maskOf(EG::None), maskOf(EG::None), slotMaskOf(SM::Head), false, false, true},
    {"minecraft:thorns", 39, 1, 3, 10, 20, 60, 20, 8, "minecraft:enchantable/armor", "minecraft:enchantable/chest_armor", maskOf(EG::None), maskOf(EG::None), slotMaskOf(SM::Any), false, false, true},
    {"minecraft:depth_strider", 7, 2, 3, 10, 10, 25, 10, 4, "minecraft:enchantable/foot_armor", "", maskOf(EG::Boots), maskOf(EG::Boots), slotMaskOf(SM::Feet), false, false, true},
    {"minecraft:frost_walker", 14, 2, 2, 10, 10, 25, 10, 4, "minecraft:enchantable/foot_armor", "", maskOf(EG::Boots), maskOf(EG::Boots), slotMaskOf(SM::Feet), true, false, true},
    {"minecraft:binding_curse", 2, 1, 1, 25, 0, 50, 0, 8, "minecraft:enchantable/equippable", "", maskOf(EG::None), maskOf(EG::None), slotMaskOf(SM::Armor), true, true, true},
    {"minecraft:soul_speed", 36, 1, 3, 10, 10, 25, 10, 8, "minecraft:enchantable/foot_armor", "", maskOf(EG::None), maskOf(EG::None), slotMaskOf(SM::Feet), true, false, false},
    {"minecraft:swift_sneak", 38, 1, 3, 25, 25, 75, 25, 8, "minecraft:enchantable/leg_armor", "", maskOf(EG::None), maskOf(EG::None), slotMaskOf(SM::Legs), true, false, false},
    {"minecraft:sharpness", 33, 10, 5, 1, 11, 21, 11, 1, "minecraft:enchantable/sharp_weapon", "minecraft:enchantable/melee_weapon", maskOf(EG::Damage), maskOf(EG::Damage), slotMaskOf(SM::MainHand), false, false, true},
    {"minecraft:smite", 35, 5, 5, 5, 8, 25, 8, 2, "minecraft:enchantable/weapon", "minecraft:enchantable/melee_weapon", maskOf(EG::Damage), maskOf(EG::Damage), slotMaskOf(SM::MainHand), false, false, true},
    {"minecraft:bane_of_arthropods", 1, 5, 5, 5, 8, 25, 8, 2, "minecraft:enchantable/weapon", "minecraft:enchantable/melee_weapon", maskOf(EG::Damage), maskOf(EG::Damage), slotMaskOf(SM::MainHand), false, false, true},
    {"minecraft:knockback", 17, 5, 2, 5, 20, 55, 20, 2, "minecraft:enchantable/melee_weapon", "", maskOf(EG::None), maskOf(EG::None), slotMaskOf(SM::MainHand), false, false, true},
    {"minecraft:fire_aspect", 10, 2, 2, 10, 20, 60, 20, 4, "minecraft:enchantable/fire_aspect", "minecraft:enchantable/melee_weapon", maskOf(EG::None), maskOf(EG::None), slotMaskOf(SM::MainHand), false, false, true},
    {"minecraft:looting", 18, 2, 3, 15, 9, 65, 9, 4, "minecraft:enchantable/melee_weapon", "", maskOf(EG::None), maskOf(EG::None), slotMaskOf(SM::MainHand), false, false, true},
    {"minecraft:sweeping_edge", 37, 2, 3, 5, 9, 20, 9, 4, "minecraft:enchantable/sweeping", "", maskOf(EG::None), maskOf(EG::None), slotMaskOf(SM::MainHand), false, false, true},
    {"minecraft:efficiency", 8, 10, 5, 1, 10, 51, 10, 1, "minecraft:enchantable/mining", "", maskOf(EG::None), maskOf(EG::None), slotMaskOf(SM::MainHand), false, false, true},
    {"minecraft:silk_touch", 34, 1, 1, 15, 0, 65, 0, 8, "minecraft:enchantable/mining_loot", "", maskOf(EG::Mining), maskOf(EG::Mining), slotMaskOf(SM::MainHand), false, false, true},
    {"minecraft:unbreaking", 40, 5, 3, 5, 8, 55, 8, 2, "minecraft:enchantable/durability", "", maskOf(EG::None), maskOf(EG::None), slotMaskOf(SM::Any), false, false, true},
    {"minecraft:fortune", 13, 2, 3, 15, 9, 65, 9, 4, "minecraft:enchantable/mining_loot", "", maskOf(EG::Mining), maskOf(EG::Mining), slotMaskOf(SM::MainHand), false, false, true},
    {"minecraft:power", 26, 10, 5, 1, 10, 16, 10, 1, "minecraft:enchantable/bow", "", maskOf(EG::None), maskOf(EG::None), slotMaskOf(SM::MainHand), false, false, true},
    {"minecraft:punch", 29, 2, 2, 12, 20, 37, 20, 4, "minecraft:enchantable/bow", "", maskOf(EG::None), maskOf(EG::None), slotMaskOf(SM::MainHand), false, false, true},
    {"minecraft:flame", 12, 2, 1, 20, 0, 50, 0, 4, "minecraft:enchantable/bow", "", maskOf(EG::None), maskOf(EG::None), slotMaskOf(SM::MainHand), false, false, true},
    {"minecraft:infinity", 16, 1, 1, 20, 0, 50, 0, 8, "minecraft:enchantable/bow", "", maskOf(EG::Bow), maskOf(EG::Bow), slotMaskOf(SM::MainHand), false, false, true},
    {"minecraft:luck_of_the_sea", 20, 2, 3, 15, 9, 65, 9, 4, "minecraft:enchantable/fishing", "", maskOf(EG::None), maskOf(EG::None), slotMaskOf(SM::MainHand), false, false, true},
    {"minecraft:lure", 22, 2, 3, 15, 9, 65, 9, 4, "minecraft:enchantable/fishing", "", maskOf(EG::None), maskOf(EG::None), slotMaskOf(SM::MainHand), false, false, true},
    {"minecraft:loyalty", 19, 5, 3, 12, 7, 50, 0, 2, "minecraft:enchantable/trident", "", maskOf(EG::Riptide), maskOf(EG::None), slotMaskOf(SM::MainHand), false, false, true},
    {"minecraft:impaling", 15, 2, 5, 1, 8, 21, 8, 4, "minecraft:enchantable/trident", "", maskOf(EG::Damage), maskOf(EG::Damage), slotMaskOf(SM::MainHand), false, false, true},
    {"minecraft:riptide", 32, 2, 3, 17, 7, 50, 0, 4, "minecraft:enchantable/trident", "", maskOf(EG::Riptide), maskOf(EG::Riptide), slotMaskOf(SM::Hand), false, false, true},
    {"minecraft:lunge", 21, 5, 3, 5, 8, 25, 8, 2, "minecraft:enchantable/lunge", "", maskOf(EG::None), maskOf(EG::None), slotMaskOf(SM::Hand), false, false, true},
    {"minecraft:channeling", 5, 1, 1, 25, 0, 50, 0, 8, "minecraft:enchantable/trident", "", maskOf(EG::Riptide), maskOf(EG::None), slotMaskOf(SM::MainHand), false, false, true},
    {"minecraft:multishot", 24, 2, 1, 20, 0, 50, 0, 4, "minecraft:enchantable/crossbow", "", maskOf(EG::Crossbow), maskOf(EG::Crossbow), slotMaskOf(SM::MainHand), false, false, true},
    {"minecraft:quick_charge", 30, 5, 3, 12, 20, 50, 0, 2, "minecraft:enchantable/crossbow", "", maskOf(EG::None), maskOf(EG::None), slotMaskOf(SM::Hand), false, false, true},
    {"minecraft:piercing", 25, 10, 4, 1, 10, 50, 0, 1, "minecraft:enchantable/crossbow", "", maskOf(EG::Crossbow), maskOf(EG::Crossbow), slotMaskOf(SM::MainHand), false, false, true},
    {"minecraft:density", 6, 5, 5, 5, 8, 25, 8, 2, "minecraft:enchantable/mace", "", maskOf(EG::Damage), maskOf(EG::Damage), slotMaskOf(SM::MainHand), false, false, true},
    {"minecraft:breach", 4, 2, 4, 15, 9, 65, 9, 4, "minecraft:enchantable/mace", "", maskOf(EG::Damage), maskOf(EG::Damage), slotMaskOf(SM::MainHand), false, false, true},
    {"minecraft:wind_burst", 42, 2, 3, 15, 9, 65, 9, 4, "minecraft:enchantable/mace", "", maskOf(EG::None), maskOf(EG::None), slotMaskOf(SM::MainHand), true, false, false},
    {"minecraft:mending", 23, 2, 1, 25, 25, 75, 25, 4, "minecraft:enchantable/durability", "", maskOf(EG::Bow), maskOf(EG::None), slotMaskOf(SM::Any), true, false, true},
    {"minecraft:vanishing_curse", 41, 1, 1, 25, 0, 50, 0, 8, "minecraft:enchantable/vanishing", "", maskOf(EG::None), maskOf(EG::None), slotMaskOf(SM::Any), true, true, true},
}};

constexpr std::array<EquipmentSlot, 8> kAllEquipmentSlots{
    EquipmentSlot::MainHand, EquipmentSlot::OffHand, EquipmentSlot::Feet,
    EquipmentSlot::Legs,     EquipmentSlot::Chest,   EquipmentSlot::Head,
    EquipmentSlot::Body,     EquipmentSlot::Saddle};

constexpr std::array<EquipmentSlot, 5> kArmorSlots{
    EquipmentSlot::Feet,  EquipmentSlot::Legs, EquipmentSlot::Chest,
    EquipmentSlot::Head,  EquipmentSlot::Body};

constexpr auto kVanillaCandidates = [] {
  std::array<const EnchantmentSpec *, kVanillaEnchantments.size()> candidates{};
  for (std::size_t i = 0; i < candidates.size(); ++i)
    candidates[i] = &kVanillaEnchantments[i];
  return candidates;
}();

// NON_TREASURE follows bootstrap order with Lunge after Breach.
constexpr auto kEnchantingTableCandidates = [] {
  auto candidates = kVanillaCandidates;
  const auto lunge = std::find_if(candidates.begin(), candidates.end(),
      [](const EnchantmentSpec *spec) { return spec->id == "minecraft:lunge"; });
  const auto breach = std::find_if(lunge, candidates.end(),
      [](const EnchantmentSpec *spec) { return spec->id == "minecraft:breach"; });
  std::rotate(lunge, lunge + 1, breach + 1);
  return candidates;
}();

constexpr std::string_view kEnchantments = "minecraft:enchantments";
constexpr std::string_view kStoredEnchantments = "minecraft:stored_enchantments";

std::string_view enchantmentComponentFor(const ItemStack &stack) {
  return stack.is(Items::ENCHANTED_BOOK) ? kStoredEnchantments : kEnchantments;
}

int enchantableValue(const ItemStack &stack) {
  if (stack.empty() || itemIsComponentRemoved(stack, "minecraft:enchantable"))
    return 0;
  if (stack.components) {
    if (const nbt::Tag *enchTag = stack.components->getExtra(ComponentId::Enchantable)) {
      const auto value = nbt_util::getInt(*enchTag, "value").value_or(0);
      return value > 0 && value <= std::numeric_limits<int>::max()
                 ? static_cast<int>(value)
                 : 0;
    }
  }
  return stack.item()->enchantableValue();
}

int javaMathRound(float value) noexcept {
  if (std::isnan(value))
    return 0;
  const double floored = std::floor(static_cast<double>(value) + 0.5);
  if (floored >= static_cast<double>(std::numeric_limits<int>::max()))
    return std::numeric_limits<int>::max();
  if (floored <= static_cast<double>(std::numeric_limits<int>::min()))
    return std::numeric_limits<int>::min();
  return static_cast<int>(floored);
}

bool isSensitiveToSmite(const Entity &victim) {
  return victim.tagBundle().hasTag(victim.typeName(),
                                   EntityTypeTag::SensitiveToSmite);
}

bool isSensitiveToBaneOfArthropods(const Entity &victim) {
  return victim.tagBundle().hasTag(
      victim.typeName(), EntityTypeTag::SensitiveToBaneOfArthropods);
}

bool isSensitiveToImpaling(const Entity &victim) {
  return victim.tagBundle().hasTag(victim.typeName(),
                                   EntityTypeTag::SensitiveToImpaling);
}

bool isFlying(const LivingEntity &entity) {
  const auto *player = dynamic_cast<const ServerPlayer *>(&entity);
  return entity.isFallFlying() || (player && player->flying);
}

bool isTransmitterBlock(const World &world, const BlockState &state) {
  return state.isAir() ||
         world.hasBlockTag(state, "minecraft:enchantment_power_transmitter")
             .value_or(false);
}

void setOrEraseAttrModifier(AttributeMap &attrs, AttributeId attrId,
                            std::string_view modId, double amount,
                            AttributeOp op) {
  if (auto *inst = attrs.getInstance(attrId))
    inst->removeModifier(modId);
  if (amount != 0.0) {
    attrs.ensure(attrId).addTransientModifier(
        AttributeModifier{std::string(modId), amount, op});
  }
}

} // namespace

std::span<const EnchantmentSpec> allEnchantments() noexcept {
  return kVanillaEnchantments;
}

const EnchantmentSpec *findEnchantmentSpec(std::string_view rawId) noexcept {
  const std::string canonical = canonicalName(std::string(rawId));
  for (const auto &spec : kVanillaEnchantments) {
    if (spec.id == canonical)
      return &spec;
  }
  return nullptr;
}

int enchantmentRegistryId(std::string_view rawId) noexcept {
  const EnchantmentSpec *spec = findEnchantmentSpec(rawId);
  return spec ? spec->registryId : -1;
}

bool enchantmentInTag(const EnchantmentSpec &spec,
                      std::string_view tag) noexcept {
  std::string_view clean = tag;
  if (!clean.empty() && clean.front() == '#')
    clean.remove_prefix(1);
  if (clean == "minecraft:on_random_loot" || clean == "on_random_loot" ||
      clean == "minecraft:tradeable" || clean == "tradeable")
    return spec.onRandomLoot;
  if (clean == "minecraft:treasure" || clean == "treasure" ||
      clean == "minecraft:double_trade_price" || clean == "double_trade_price")
    return spec.treasure;
  if (clean == "minecraft:non_treasure" || clean == "non_treasure" ||
      clean == "minecraft:in_enchanting_table" ||
      clean == "in_enchanting_table" ||
      clean == "minecraft:on_mob_spawn_equipment" ||
      clean == "on_mob_spawn_equipment" ||
      clean == "minecraft:on_traded_equipment" ||
      clean == "on_traded_equipment")
    return !spec.treasure;
  if (clean == "minecraft:curse" || clean == "curse")
    return spec.curse;
  if (clean == "minecraft:smelts_loot" || clean == "smelts_loot")
    return spec.id == "minecraft:fire_aspect";
  if (clean == "minecraft:prevents_bee_spawns_when_mining" ||
      clean == "prevents_bee_spawns_when_mining" ||
      clean == "minecraft:prevents_decorated_pot_shattering" ||
      clean == "prevents_decorated_pot_shattering" ||
      clean == "minecraft:prevents_ice_melting" ||
      clean == "prevents_ice_melting" ||
      clean == "minecraft:prevents_infested_spawns" ||
      clean == "prevents_infested_spawns")
    return spec.id == "minecraft:silk_touch";
  if (clean == "minecraft:armor_exclusive" || clean == "armor_exclusive")
    return (spec.exclSelfMask & maskOf(EG::Armor)) != 0;
  if (clean == "minecraft:boots_exclusive" || clean == "boots_exclusive")
    return (spec.exclSelfMask & maskOf(EG::Boots)) != 0;
  if (clean == "minecraft:bow_exclusive" || clean == "bow_exclusive")
    return (spec.exclSelfMask & maskOf(EG::Bow)) != 0;
  if (clean == "minecraft:crossbow_exclusive" || clean == "crossbow_exclusive")
    return (spec.exclSelfMask & maskOf(EG::Crossbow)) != 0;
  if (clean == "minecraft:damage_exclusive" || clean == "damage_exclusive")
    return (spec.exclSelfMask & maskOf(EG::Damage)) != 0;
  if (clean == "minecraft:mining_exclusive" || clean == "mining_exclusive")
    return (spec.exclSelfMask & maskOf(EG::Mining)) != 0;
  if (clean == "minecraft:riptide_exclusive" || clean == "riptide_exclusive")
    return (spec.exclSelfMask & maskOf(EG::Riptide)) != 0;
  return false;
}

bool enchantmentCanApplyToItem(const EnchantmentSpec &spec,
                               const ItemStack &stack, bool primaryOnly) {
  if (stack.empty())
    return false;
  if (!itemHasTag(stack.id(), spec.supportedItemsTag).value_or(false))
    return false;
  if (!primaryOnly || spec.primaryItemsTag.empty())
    return true;
  return itemHasTag(stack.id(), spec.primaryItemsTag).value_or(false);
}

bool enchantmentsAreCompatible(const EnchantmentSpec &a,
                               const EnchantmentSpec &b) noexcept {
  return &a != &b && (a.exclAgainstMask & b.exclSelfMask) == 0 &&
         (b.exclAgainstMask & a.exclSelfMask) == 0;
}

bool enchantmentCompatibleWithExisting(const ItemStack &stack,
                                       std::string_view enchId) {
  const EnchantmentSpec *target = findEnchantmentSpec(enchId);
  if (!target)
    return false;
  if (!stack.components)
    return true;
  const auto *map = stack.is(Items::ENCHANTED_BOOK)
                        ? stack.components->get<ComponentId::StoredEnchantments>()
                        : stack.components->get<ComponentId::Enchantments>();
  if (!map)
    return true;
  for (const auto &[existingId, lvl] : *map) {
    if (lvl <= 0)
      continue;
    const EnchantmentSpec *existing = findEnchantmentSpec(existingId);
    if (!existing || !enchantmentsAreCompatible(*existing, *target))
      return false;
  }
  return true;
}

namespace EnchantmentHelper {

int getEnchantmentLevel(const LivingEntity &entity, std::string_view enchId) {
  const std::string canonical = canonicalName(std::string(enchId));
  const EnchantmentSpec *spec = findEnchantmentSpec(canonical);
  const std::uint8_t mask =
      spec ? spec->slotMask : slotMaskOf(SM::MainHand);
  int best = 0;
  for (std::size_t i = 0; i < kAllEquipmentSlots.size(); ++i) {
    if ((mask & (1u << i)) == 0)
      continue;
    const ItemStack &piece = entity.getItemBySlot(kAllEquipmentSlots[i]);
    if (!piece.empty())
      best = std::max(best, piece.enchantmentLevel(canonical));
  }
  return best;
}

float getDamageProtection(const LivingEntity &victim,
                          const DamageSource &source) {
  if (source.bypassesInvulnerability)
    return 0.0f;
  float total = 0.0f;
  for (EquipmentSlot slot : kArmorSlots) {
    const ItemStack &piece = victim.getItemBySlot(slot);
    if (!itemHasComponent(piece, kEnchantments) || !piece.components)
      continue;
    const auto *ench = piece.components->get<ComponentId::Enchantments>();
    if (!ench)
      continue;
    for (const auto &[id, lvl] : *ench) {
      if (lvl <= 0)
        continue;
      if (id == "minecraft:protection") {
        total += static_cast<float>(lvl);
      } else if (id == "minecraft:fire_protection" && source.isFire) {
        total += 2.0f * static_cast<float>(lvl);
      } else if (id == "minecraft:blast_protection" && source.isExplosion) {
        total += 2.0f * static_cast<float>(lvl);
      } else if (id == "minecraft:projectile_protection" &&
                 source.isProjectile) {
        total += 2.0f * static_cast<float>(lvl);
      } else if (id == "minecraft:feather_falling" && source.isFall) {
        total += 3.0f * static_cast<float>(lvl);
      }
    }
  }
  return total;
}

float modifyDamage(const ItemStack &weapon, const Entity &victim,
                   const DamageSource &source, float baseDamage) {
  if (weapon.empty() || !weapon.components)
    return baseDamage;
  float total = baseDamage;
  const int sharp = weapon.enchantmentLevel("minecraft:sharpness");
  if (sharp > 0)
    total += 0.5f * static_cast<float>(sharp) + 0.5f;
  const int smite = weapon.enchantmentLevel("minecraft:smite");
  if (smite > 0 && isSensitiveToSmite(victim))
    total += 2.5f * static_cast<float>(smite);
  const int bane = weapon.enchantmentLevel("minecraft:bane_of_arthropods");
  if (bane > 0 && isSensitiveToBaneOfArthropods(victim))
    total += 2.5f * static_cast<float>(bane);
  const int impaling = weapon.enchantmentLevel("minecraft:impaling");
  if (impaling > 0 && isSensitiveToImpaling(victim))
    total += 2.5f * static_cast<float>(impaling);
  if (source.kind == DamageKind::Projectile) {
    const int power = weapon.enchantmentLevel("minecraft:power");
    if (power > 0)
      total += 0.5f * static_cast<float>(power) + 0.5f;
  }
  return total;
}

float modifyFallBasedDamage(const ItemStack &weapon, const Entity &,
                            const DamageSource &, double fallDistance,
                            float baseDamage) {
  if (weapon.empty() || fallDistance <= 0.0)
    return baseDamage;
  const int density = weapon.enchantmentLevel("minecraft:density");
  if (density > 0)
    return baseDamage +
           0.5f * static_cast<float>(density) *
               static_cast<float>(fallDistance);
  return baseDamage;
}

float modifyArmorEffectiveness(const ItemStack &weapon, float armorFraction) {
  if (weapon.empty())
    return armorFraction;
  const int breach = weapon.enchantmentLevel("minecraft:breach");
  if (breach > 0) {
    return std::clamp(armorFraction - 0.15f * static_cast<float>(breach), 0.0f,
                      1.0f);
  }
  return armorFraction;
}

float modifyKnockback(const ItemStack &weapon, float baseKnockback) {
  if (weapon.empty())
    return baseKnockback;
  const int kb = weapon.enchantmentLevel("minecraft:knockback");
  return baseKnockback + static_cast<float>(kb);
}

float modifyKnockback(const ItemStack &weapon, float baseKnockback,
                      const DamageSource &source) {
  float result = modifyKnockback(weapon, baseKnockback);
  if (const auto *direct = source.directEntity;
      direct && direct->tagBundle().hasTag(direct->typeName(),
                                          EntityTypeTag::Arrows)) {
    result += static_cast<float>(weapon.enchantmentLevel("minecraft:punch"));
  }
  return result;
}

const ItemStack *damageSourceWeapon(const DamageSource &source) {
  if (const auto *projectile =
          dynamic_cast<const AbstractArrow *>(source.directEntity))
    return projectile->weaponItem();
  if (const auto *attacker =
          dynamic_cast<const LivingEntity *>(source.directEntity))
    return &attacker->getItemBySlot(EquipmentSlot::MainHand);
  return nullptr;
}

float getFireAspectSeconds(const ItemStack &weapon) {
  if (weapon.empty())
    return 0.0f;
  const int fa = weapon.enchantmentLevel("minecraft:fire_aspect");
  return fa > 0 ? 4.0f * static_cast<float>(fa) : 0.0f;
}

float getSweepingDamageRatio(const ItemStack &weapon) {
  if (weapon.empty())
    return 0.0f;
  const int lvl = weapon.enchantmentLevel("minecraft:sweeping_edge");
  if (lvl <= 0)
    return 0.0f;
  return static_cast<float>(lvl) / static_cast<float>(lvl + 1);
}

void applyWindBurst(World &world, LivingEntity &attacker, const ItemStack &weapon) {
  const int level = weapon.enchantmentLevel("minecraft:wind_burst");
  if (level <= 0 || isFlying(attacker) || attacker.fallDistance < 1.5)
    return;
  constexpr std::array multipliers{1.2f, 1.75f, 2.2f};
  const float multiplier = level <= static_cast<int>(multipliers.size())
      ? multipliers[static_cast<std::size_t>(level - 1)]
      : 1.5f + 0.35f * static_cast<float>(level - 1);
  world.explodeTriggerBlock(nullptr, attacker.position, 3.5f, multiplier);
  world.playSound("minecraft:entity.wind_charge.wind_burst",
                  SoundSource::Players, attacker.position, 1.0f, 1.0f);
}

void doPostAttackEffects(World &world, LivingEntity &victim,
                         const DamageSource &source) {
  // Thorns uses ANY, including both hands and the saddle slot.
  if (source.causingEntity && source.kind != DamageKind::Thorns) {
    for (EquipmentSlot slot : kAllEquipmentSlots) {
      ItemStack piece = victim.getItemBySlot(slot);
      const int thornsLvl = piece.enchantmentLevel("minecraft:thorns");
      if (thornsLvl <= 0)
        continue;
      if (world.random.nextFloat() < 0.15f * static_cast<float>(thornsLvl)) {
        const float thornsDmg = 1.0f + world.random.nextFloat() * 4.0f;
        const DamageSource thornsSrc =
            DamageSource::fromKind(DamageKind::Thorns, &victim, &victim);
        source.causingEntity->hurtServer(world, thornsSrc, thornsDmg);
        const bool creativeOwner = [&]() {
          if (const auto *sp = dynamic_cast<const ServerPlayer *>(&victim))
            return sp->creative;
          return false;
        }();
        if (piece.hurtAndBreak(2, creativeOwner, &world.random)) {
          victim.broadcastBreakEvent(world, slot);
        }
        victim.setItemSlot(slot, std::move(piece));
      }
    }
  }

  // Attacker direct melee post-attack effects: Fire Aspect & Bane of Arthropods.
  if (auto *attacker = dynamic_cast<LivingEntity *>(source.causingEntity);
      attacker && source.directEntity == source.causingEntity) {
    const ItemStack &weapon = attacker->getItemBySlot(EquipmentSlot::MainHand);
    const float fireSecs = getFireAspectSeconds(weapon);
    if (fireSecs > 0.0f)
      victim.igniteForSeconds(fireSecs);

    const int baneLvl = weapon.enchantmentLevel("minecraft:bane_of_arthropods");
    if (baneLvl > 0 && isSensitiveToBaneOfArthropods(victim)) {
      const float seconds =
          1.5f + world.random.nextFloat() * 0.5f *
                     static_cast<float>(std::max(0, baneLvl - 1));
      const int ticks = std::max(1, javaMathRound(seconds * 20.0f));
      victim.addEffect(
          MobEffectInstance{MobEffectId::Slowness, ticks, 3}, attacker);
    }

    // Player mace hits run Wind Burst after the weapon's hurtEnemy hook.
    if (!dynamic_cast<const ServerPlayer *>(attacker) || !weapon.item() ||
        weapon.item()->behavior() != ItemBehaviorKind::Mace)
      applyWindBurst(world, *attacker, weapon);
  }
}

int processDurabilityChange(const ItemStack &stack, int amount,
                            Random *random) {
  if (amount <= 0 || stack.empty())
    return 0;
  const int unbreaking = stack.enchantmentLevel("minecraft:unbreaking");
  if (unbreaking <= 0 || !random)
    return amount;
  const bool isArmor =
      itemHasTag(stack.id(), "minecraft:enchantable/armor").value_or(false);
  const float priorLevels = static_cast<float>(unbreaking - 1);
  const float p = isArmor ? (2.0f + priorLevels * 2.0f) /
                               (10.0f + priorLevels * 5.0f)
                          : (1.0f + priorLevels) / (2.0f + priorLevels);
  const float n = static_cast<float>(amount);
  const float mean = n * p;
  const float keptProbability = 1.0f - p;
  int drop = 0;
  if (n > 128.0f && mean >= 20.0f && n * keptProbability >= 20.0f) {
    // Marsaglia polar sampling, as in Java's RandomSource.
    // TODO: Random needs per-instance Gaussian caching for consecutive draws.
    double x, y, radiusSquared;
    do {
      x = 2.0 * random->nextDouble() - 1.0;
      y = 2.0 * random->nextDouble() - 1.0;
      radiusSquared = x * x + y * y;
    } while (radiusSquared >= 1.0 || radiusSquared == 0.0);
    const double gaussian = x * std::sqrt(-2.0 * std::log(radiusSquared) / radiusSquared);
    const double sigma = std::sqrt(static_cast<double>(mean * keptProbability));
    const double rounded = std::floor(std::floor(mean) + gaussian * sigma + 0.5);
    drop = static_cast<int>(std::clamp(rounded, 0.0, static_cast<double>(amount)));
  } else {
    for (int i = 0; i < amount; ++i) {
      if (random->nextFloat() < p)
        ++drop;
    }
  }
  const float remaining = n - static_cast<float>(drop);
  if (static_cast<double>(remaining) >= std::numeric_limits<int>::max())
    return std::numeric_limits<int>::max();
  return static_cast<int>(remaining);
}

bool isEnchantable(const ItemStack &stack) {
  const auto *ench = stack.components
                         ? stack.components->get<ComponentId::Enchantments>()
                         : nullptr;
  return enchantableValue(stack) > 0 && itemHasComponent(stack, kEnchantments) &&
         (!ench || ench->empty());
}

bool canStoreEnchantments(const ItemStack &stack) {
  return itemHasComponent(stack, enchantmentComponentFor(stack));
}

int getEnchantmentCost(Random &random, int slot, int bookcases,
                       const ItemStack &stack) {
  if (enchantableValue(stack) <= 0)
    return 0;
  if (bookcases > 15)
    bookcases = 15;
  const int j = random.nextInt(8) + 1;
  const int k = random.nextInt(bookcases + 1);
  const int selected = j + (bookcases >> 1) + k;
  if (slot == 0)
    return std::max(selected / 3, 1);
  if (slot == 1)
    return selected * 2 / 3 + 1;
  return std::max(selected, bookcases * 2);
}

static std::vector<EnchantmentInstance> availableEnchantmentResults(
    int enchantmentValue, const ItemStack &stack,
    std::span<const EnchantmentSpec *const> orderedCandidates,
    const std::function<bool(const EnchantmentSpec &)> &filter) {
  std::vector<EnchantmentInstance> results;
  if (stack.empty())
    return results;
  const bool isBook = stack.is(Items::BOOK);
  for (const auto *spec : orderedCandidates) {
    if (!spec || (filter && !filter(*spec)))
      continue;
    if (!isBook && !enchantmentCanApplyToItem(*spec, stack, true))
      continue;
    for (int lvl = spec->maxLevel; lvl >= 1; --lvl) {
      if (enchantmentValue >= spec->minCost(lvl) &&
          enchantmentValue <= spec->maxCost(lvl)) {
        results.push_back(EnchantmentInstance{spec, lvl});
        break;
      }
    }
  }
  return results;
}

std::vector<EnchantmentInstance> getAvailableEnchantmentResults(
    int enchantmentValue, const ItemStack &stack,
    const std::function<bool(const EnchantmentSpec &)> &filter) {
  return availableEnchantmentResults(enchantmentValue, stack,
                                     kVanillaCandidates, filter);
}

template <class Rng>
std::vector<EnchantmentInstance> selectEnchantmentImpl(
    Rng &random, const ItemStack &stack, int enchantmentCost,
    std::span<const EnchantmentSpec *const> orderedCandidates,
    const std::function<bool(const EnchantmentSpec &)> &filter = {}) {
  std::vector<EnchantmentInstance> results;
  const int value = enchantableValue(stack);
  if (value <= 0)
    return results;

  const int bonusBound = value / 4 + 1;
  const auto firstBonus = random.nextInt(bonusBound);
  const auto secondBonus = random.nextInt(bonusBound);
  enchantmentCost = static_cast<std::int32_t>(
      static_cast<std::uint32_t>(enchantmentCost) + std::uint32_t{1} +
      static_cast<std::uint32_t>(firstBonus) +
      static_cast<std::uint32_t>(secondBonus));
  const float firstFloat = random.nextFloat();
  const float randomSpan = (firstFloat + random.nextFloat() - 1.0f) * 0.15f;
  enchantmentCost = std::max(
      1, javaMathRound(static_cast<float>(enchantmentCost) +
                       static_cast<float>(enchantmentCost) * randomSpan));

  std::vector<EnchantmentInstance> available =
      availableEnchantmentResults(enchantmentCost, stack, orderedCandidates,
                                  filter);
  auto pickWeighted = [&]() -> std::optional<EnchantmentInstance> {
    int totalWeight = 0;
    for (const auto &inst : available)
      totalWeight += inst.spec->weight;
    if (totalWeight <= 0)
      return std::nullopt;
    int ticket = random.nextInt(totalWeight);
    for (const auto &inst : available) {
      ticket -= inst.spec->weight;
      if (ticket < 0)
        return inst;
    }
    return std::nullopt;
  };

  if (!available.empty()) {
    if (auto first = pickWeighted())
      results.push_back(*first);
    while (random.nextInt(50) <= enchantmentCost) {
      if (!results.empty()) {
        const EnchantmentSpec *lastSpec = results.back().spec;
        available.erase(
            std::remove_if(available.begin(), available.end(),
                           [&](const EnchantmentInstance &inst) {
                             return !enchantmentsAreCompatible(*lastSpec,
                                                               *inst.spec);
                           }),
            available.end());
      }
      if (available.empty())
        break;
      if (auto next = pickWeighted())
        results.push_back(*next);
      enchantmentCost /= 2;
    }
  }
  return results;
}

template <class Rng>
ItemStack enchantItemImpl(
    Rng &random, ItemStack stack, int enchantmentCost,
    std::span<const EnchantmentSpec *const> orderedCandidates,
    const std::function<bool(const EnchantmentSpec &)> &filter = {}) {
  if (stack.empty())
    return stack;
  const std::vector<EnchantmentInstance> enchants =
      selectEnchantmentImpl(random, stack, enchantmentCost, orderedCandidates,
                            filter);
  if (stack.is(Items::BOOK))
    stack = itemStack(Items::ENCHANTED_BOOK);
  if (enchants.empty() || !canStoreEnchantments(stack))
    return stack;
  ItemComponentData data =
      stack.components ? *stack.components : ItemComponentData{};
  auto &targetMap = stack.is(Items::ENCHANTED_BOOK)
                        ? data.getOrEmplace<ComponentId::StoredEnchantments>()
                        : data.getOrEmplace<ComponentId::Enchantments>();
  for (const auto &inst : enchants) {
    auto &level = targetMap[std::string(inst.spec->id)];
    level = std::max(level, inst.level);
  }
  return withItemComponents(std::move(stack), std::move(data));
}

std::vector<EnchantmentInstance> selectEnchantment(
    Random &random, const ItemStack &stack, int enchantmentCost,
    const std::function<bool(const EnchantmentSpec &)> &filter) {
  return selectEnchantmentImpl(random, stack, enchantmentCost,
                               kEnchantingTableCandidates, filter);
}

std::vector<EnchantmentInstance> selectEnchantment(
    LootRng &random, const ItemStack &stack, int enchantmentCost,
    const std::function<bool(const EnchantmentSpec &)> &filter) {
  return selectEnchantmentImpl(random, stack, enchantmentCost,
                               kVanillaCandidates, filter);
}

std::vector<EnchantmentInstance> selectEnchantment(
    LootRng &random, const ItemStack &stack, int enchantmentCost,
    std::span<const EnchantmentSpec *const> orderedCandidates) {
  return selectEnchantmentImpl(random, stack, enchantmentCost, orderedCandidates);
}

std::vector<EnchantmentInstance> selectEnchantment(
    LootRng &random, const ItemStack &stack, int enchantmentCost,
    std::initializer_list<const EnchantmentSpec *> candidates) {
  if (candidates.size() == 0)
    return selectEnchantment(random, stack, enchantmentCost);
  return selectEnchantment(random, stack, enchantmentCost,
                           std::span{candidates.begin(), candidates.size()});
}

ItemStack enchantItem(
    Random &random, ItemStack stack, int enchantmentCost,
    const std::function<bool(const EnchantmentSpec &)> &filter) {
  return enchantItemImpl(random, std::move(stack), enchantmentCost,
                          kVanillaCandidates, filter);
}

ItemStack enchantItem(
    LootRng &random, ItemStack stack, int enchantmentCost,
    const std::function<bool(const EnchantmentSpec &)> &filter) {
  return enchantItemImpl(random, std::move(stack), enchantmentCost,
                          kVanillaCandidates, filter);
}

ItemStack enchantItem(
    LootRng &random, ItemStack stack, int enchantmentCost,
    std::span<const EnchantmentSpec *const> orderedCandidates) {
  return enchantItemImpl(random, std::move(stack), enchantmentCost,
                          orderedCandidates);
}

ItemStack enchantItem(
    LootRng &random, ItemStack stack, int enchantmentCost,
    std::initializer_list<const EnchantmentSpec *> candidates) {
  if (candidates.size() == 0)
    return enchantItem(random, std::move(stack), enchantmentCost);
  return enchantItem(random, std::move(stack), enchantmentCost,
                     std::span{candidates.begin(), candidates.size()});
}

int countEnchantingTableBookshelves(const World &world, Pos tablePos) {
  int bookcases = 0;
  for (int dy = 0; dy <= 1; ++dy) {
    for (int dx = -2; dx <= 2; ++dx) {
      for (int dz = -2; dz <= 2; ++dz) {
        if (std::abs(dx) != 2 && std::abs(dz) != 2)
          continue;
        const Pos shelfPos{tablePos.x + dx, tablePos.y + dy, tablePos.z + dz};
        const Pos midPos{tablePos.x + dx / 2, tablePos.y + dy,
                         tablePos.z + dz / 2};
        const bool isProvider =
            world.hasBlockTag(world.getBlock(shelfPos),
                              "minecraft:enchantment_power_provider")
                .value_or(false);
        if (isProvider &&
            isTransmitterBlock(world, world.getBlock(midPos))) {
          ++bookcases;
        }
      }
    }
  }
  return std::min(bookcases, 15);
}

bool hasBindingCurse(const ItemStack &stack) {
  return !stack.empty() &&
         stack.enchantmentLevel("minecraft:binding_curse") > 0;
}

bool shouldVanishOnDeath(const ItemStack &stack) {
  return !stack.empty() &&
         stack.enchantmentLevel("minecraft:vanishing_curse") > 0;
}

bool hasAnyEnchantments(const ItemStack &stack) {
  if (stack.empty() || !stack.components)
    return false;
  const auto hasLevel = [](const auto &entry) { return entry.second > 0; };
  const auto *ench = stack.components->get<ComponentId::Enchantments>();
  const auto *stored = stack.components->get<ComponentId::StoredEnchantments>();
  return (itemHasComponent(stack, kEnchantments) && ench &&
          std::ranges::any_of(*ench, hasLevel)) ||
         (itemHasComponent(stack, kStoredEnchantments) && stored &&
          std::ranges::any_of(*stored, hasLevel));
}

void updateEquipmentEnchantmentAttributes(LivingEntity &entity) {
  const int respirationLvl =
      getEnchantmentLevel(entity, "minecraft:respiration");
  const int aquaAffinityLvl =
      getEnchantmentLevel(entity, "minecraft:aqua_affinity");
  const int depthStriderLvl =
      getEnchantmentLevel(entity, "minecraft:depth_strider");
  const int swiftSneakLvl =
      getEnchantmentLevel(entity, "minecraft:swift_sneak");
  const ItemStack &mainHand = entity.getItemBySlot(EquipmentSlot::MainHand);
  const int efficiencyLvl = mainHand.enchantmentLevel("minecraft:efficiency");
  const int sweepingEdgeLvl =
      mainHand.enchantmentLevel("minecraft:sweeping_edge");

  // Highest armor piece levels for Fire Protection burn-time & Blast Protection knockback resistance.
  int maxFireProt = 0;
  int maxBlastProt = 0;
  for (EquipmentSlot slot : kArmorSlots) {
    const ItemStack &piece = entity.getItemBySlot(slot);
    if (piece.empty())
      continue;
    maxFireProt =
        std::max(maxFireProt, piece.enchantmentLevel("minecraft:fire_protection"));
    maxBlastProt = std::max(
        maxBlastProt, piece.enchantmentLevel("minecraft:blast_protection"));
  }

  auto &attrs = entity.attributes();
  setOrEraseAttrModifier(
      attrs, AttributeId::OxygenBonus, "minecraft:enchantment.respiration",
      static_cast<double>(respirationLvl), AttributeOp::AddValue);
  setOrEraseAttrModifier(
      attrs, AttributeId::WaterMovementEfficiency,
      "minecraft:enchantment.depth_strider",
      static_cast<double>(depthStriderLvl) / 3.0, AttributeOp::AddValue);
  setOrEraseAttrModifier(
      attrs, AttributeId::SneakingSpeed, "minecraft:enchantment.swift_sneak",
      static_cast<double>(swiftSneakLvl) * 0.15, AttributeOp::AddValue);
  setOrEraseAttrModifier(
      attrs, AttributeId::BurningTime, "minecraft:enchantment.fire_protection",
      -0.15 * static_cast<double>(maxFireProt), AttributeOp::AddMultipliedBase);
  setOrEraseAttrModifier(
      attrs, AttributeId::ExplosionKnockbackResistance,
      "minecraft:enchantment.blast_protection",
      0.15 * static_cast<double>(maxBlastProt), AttributeOp::AddValue);
  setOrEraseAttrModifier(
      attrs, AttributeId::SubmergedMiningSpeed,
      "minecraft:enchantment.aqua_affinity",
      4.0 * static_cast<double>(aquaAffinityLvl),
      AttributeOp::AddMultipliedTotal);
  setOrEraseAttrModifier(
      attrs, AttributeId::MiningEfficiency, "minecraft:enchantment.efficiency",
      efficiencyLvl > 0
          ? static_cast<double>(efficiencyLvl * efficiencyLvl + 1)
          : 0.0,
      AttributeOp::AddValue);
  setOrEraseAttrModifier(
      attrs, AttributeId::SweepingDamageRatio,
      "minecraft:enchantment.sweeping_edge",
      sweepingEdgeLvl > 0
          ? static_cast<double>(sweepingEdgeLvl) /
                static_cast<double>(sweepingEdgeLvl + 1)
          : 0.0,
      AttributeOp::AddValue);
}

void runLocationChangedEffects(World &world, LivingEntity &entity,
                               bool blockPosChanged) {
  auto &attrs = entity.attributes();
  ItemStack boots = entity.getItemBySlot(EquipmentSlot::Feet);
  const int soulSpeedLvl = boots.enchantmentLevel("minecraft:soul_speed");
  const Pos belowPos = entity.getBlockPosBelowThatAffectsMyMovement(world);
  const BlockState belowState = world.getBlock(belowPos);
  const bool onSoulBlock =
      world.hasBlockTag(belowState, "minecraft:soul_speed_blocks").value_or(false);
  constexpr std::string_view soulSpeedModifier = "minecraft:enchantment.soul_speed";
  const auto *speed = attrs.getInstance(AttributeId::MovementSpeed);
  const bool active = speed && speed->hasModifier(soulSpeedModifier);
  const bool eligible = soulSpeedLvl > 0 && !entity.isPassenger() &&
                        !isFlying(entity) &&
                        (onSoulBlock || (active && !entity.onGround));
  if (eligible) {
    // 26.1 Enchantments.java:435: perLevel(0.0405F, 0.0105F) = 0.03 + 0.0105 * lvl
    const double speedBonus = 0.03 + 0.0105 * static_cast<double>(soulSpeedLvl);
    setOrEraseAttrModifier(attrs, AttributeId::MovementSpeed,
                           "minecraft:enchantment.soul_speed", speedBonus,
                           AttributeOp::AddValue);
    setOrEraseAttrModifier(attrs, AttributeId::MovementEfficiency,
                           "minecraft:enchantment.soul_speed", 1.0,
                           AttributeOp::AddValue);
  } else if (active) {
    setOrEraseAttrModifier(attrs, AttributeId::MovementSpeed,
                           "minecraft:enchantment.soul_speed", 0.0,
                           AttributeOp::AddValue);
    setOrEraseAttrModifier(attrs, AttributeId::MovementEfficiency,
                           "minecraft:enchantment.soul_speed", 0.0,
                           AttributeOp::AddValue);
  }

  if (soulSpeedLvl > 0 && blockPosChanged && world.random.nextFloat() < 0.04f &&
      entity.onGround && onSoulBlock) {
    const auto *player = dynamic_cast<const ServerPlayer *>(&entity);
    if (boots.hurtAndBreak(1, player && player->creative, &world.random))
      entity.broadcastBreakEvent(world, EquipmentSlot::Feet);
    entity.setItemSlot(EquipmentSlot::Feet, std::move(boots));
  }

  // Frost Walker (Enchantments.java:343-365 + ReplaceDisk.java:41-54).
  const int frostWalkerLvl =
      entity.getItemBySlot(EquipmentSlot::Feet)
          .enchantmentLevel("minecraft:frost_walker");
  if (blockPosChanged && frostWalkerLvl > 0 && entity.onGround &&
      !entity.isPassenger()) {
    const int radius = std::min(16, 2 + frostWalkerLvl);
    const Pos center{static_cast<int>(std::floor(entity.position.x)),
                     static_cast<int>(std::floor(entity.position.y)),
                     static_cast<int>(std::floor(entity.position.z))};
    const int y = center.y - 1;
    const double radiusSq = static_cast<double>(radius * radius);
    for (int dz = -radius; dz <= radius; ++dz) {
      for (int dx = -radius; dx <= radius; ++dx) {
        const Pos p{center.x + dx, y, center.z + dz};
        const double distSq =
            (p.x + 0.5 - entity.position.x) * (p.x + 0.5 - entity.position.x) +
            (p.z + 0.5 - entity.position.z) * (p.z + 0.5 - entity.position.z);
        if (distSq >= radiusSq)
          continue;
        if (!world.isLoaded(p))
          continue;
        const BlockState s = world.getBlock(p);
        const FluidState fs = fluidStateOf(s);
        if (!s.is(Blocks::WATER) || fs.isEmpty() ||
            !Fluids::water().isSame(fs.getType()) || !fs.isSource()) {
          continue;
        }
        const BlockState above = world.getBlock(p.relative(Direction::Up));
        if (!world.hasBlockTag(above, "minecraft:air").value_or(false))
          continue;
        const Aabb blockBox{static_cast<double>(p.x), static_cast<double>(p.y),
                            static_cast<double>(p.z), static_cast<double>(p.x + 1),
                            static_cast<double>(p.y + 1), static_cast<double>(p.z + 1)};
        if (!world.noCollision(blockBox))
          continue;
        if (world.setBlock(p, Blocks::FROSTED_ICE.defaultState(), 3))
          world.gameEvent(GameEventId::BlockPlace, p,
                          GameEventContext::of(&entity));
      }
    }
  }
}

float processEquipmentDropChance(World &world, const LivingEntity &victim,
                                 const DamageSource &killingBlow, float chance) {
  (void)world;
  (void)victim;
  float modified = chance;
  if (killingBlow.causingEntity && killingBlow.causingEntity->isPlayer()) {
    const auto *attacker =
        static_cast<const LivingEntity *>(killingBlow.causingEntity);
    const int looting = getEnchantmentLevel(*attacker, "minecraft:looting");
    if (looting > 0)
      modified += 0.01f * static_cast<float>(looting);
  }
  return modified;
}

int processMobExperience(World &world, const Entity *killer,
                         const Entity &killed, int amount) {
  (void)world;
  (void)killer;
  (void)killed;
  return amount;
}

} // namespace EnchantmentHelper
} // namespace tuff
