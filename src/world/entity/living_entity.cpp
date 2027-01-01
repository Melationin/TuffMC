#ifdef TUFF_PLUGIN_LOADER
#include "mods/plugin_loader/bridge/action.hpp"
#include "mods/plugin_loader/bridge/combat.hpp"
#endif
#ifdef TUFF_CARPET
#include "mods/carpet/player_rules.hpp"
#include <iostream>
#endif
#include "tuff/world/entity/mob/monster.hpp"
#include "tuff/simulation/living_motion.hpp"
#include "tuff/world/levelgen/value_providers.hpp"
#include "tuff/world/entity/projectile/projectile.hpp"
#include "tuff/world/entity/item/experience_orb.hpp"
#include "tuff/world/entity/item/item_entity.hpp"
#include "tuff/world/entity/entity_base.hpp"
#include "tuff/world/entity/mob/slime.hpp"
#include "tuff/world/entity/mob/tamable_and_pets.hpp"
#include "tuff/world/entity/entity_section_manager.hpp"
#include "tuff/world/level/level_effects.hpp"
#include "world/entity/entity_nbt_helpers.hpp"
#include "tuff/world/level/world_observers.hpp"

#include "tuff/core/shapes.hpp"
#include "tuff/world/item/enchantment.hpp"
#include "tuff/world/item/item_use.hpp"
#include "tuff/world/level/gameevent/game_event.hpp"
#include "tuff/world/level/raid.hpp"
#include "tuff/world/level/spawning/spawn_placement.hpp"
#include "tuff/world/level/world_border.hpp"
#include "tuff/world/loot/loot_table.hpp"
#include "tuff/world/loot/loot_table_registry.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <numbers>

namespace tuff {

LivingEntity::~LivingEntity() = default;
namespace detail {
const nbt::Tag &itemPrototypeData();
}

namespace {

constexpr double kDrowningDamageIntervalStop = -20.0;
constexpr double kClimbingMaxHoriz = 0.15;
constexpr double kClimbingMinVert = -0.15;
constexpr double kPi = std::numbers::pi;

bool trapdoorUsableAsLadder(World &world, Pos pos, const BlockState &state) {
  if (!state.block().isTrapdoor() || state.getView("open") != "true")
    return false;
  const BlockState below = world.getBlock(pos.relative(Direction::Down));
  return below.is(Blocks::LADDER) &&
         below.getView("facing") == state.getView("facing");
}

std::string_view armorSlotModifierId(EquipmentSlot slot) noexcept {
  switch (slot) {
  case EquipmentSlot::Feet:
    return "minecraft:armor.feet";
  case EquipmentSlot::Legs:
    return "minecraft:armor.legs";
  case EquipmentSlot::Chest:
    return "minecraft:armor.chest";
  case EquipmentSlot::Head:
    return "minecraft:armor.head";
  case EquipmentSlot::Body:
    return "minecraft:armor.body";
  default:
    return {};
  }
}

float blockJumpFactor(const BlockState &state) noexcept {
  // Matches Blocks.java: only HoneyBlock sets jumpFactor(0.5F) in Vanilla 26.1.
  return state.is(Blocks::HONEY_BLOCK) ? 0.5f : 1.0f;
}

bool shouldApplyPeriodicEffect(MobEffectId id, int duration, int amplifier) {
  int baseInterval = 0;
  switch (id) {
  case MobEffectId::Regeneration:
    baseInterval = 50;
    break;
  case MobEffectId::Poison:
    baseInterval = 25;
    break;
  case MobEffectId::Wither:
    baseInterval = 40;
    break;
  case MobEffectId::Hunger:
  case MobEffectId::Saturation:
  case MobEffectId::Absorption:
  case MobEffectId::InstantHealth:
  case MobEffectId::InstantDamage:
  case MobEffectId::BadOmen:
    return true;
  case MobEffectId::RaidOmen:
    return duration == 1;
  default:
    return false;
  }
  const int interval =
      baseInterval >> (static_cast<std::uint32_t>(std::max(0, amplifier)) & 31u);
  return interval <= 0 || (duration % interval) == 0;
}

bool checkTotemDeathProtection(LivingEntity &self, World &world,
                               const DamageSource &source) {
  if (source.bypassesInvulnerability)
    return false;
  for (EquipmentSlot slot : {EquipmentSlot::MainHand, EquipmentSlot::OffHand}) {
    const ItemStack &held = self.getItemBySlot(slot);
    if (!held.empty() && held.is(Items::TOTEM_OF_UNDYING)) {
#ifdef TUFF_PLUGIN_LOADER
      plugin::Action resurrect(world, &self, TP_RESURRECT);
      if (resurrect) {
        resurrect.text = source.typePath();
        resurrect.data = self.typeName();
        resurrect.flags = slot == EquipmentSlot::OffHand ? 1u : 0u;
        // Veto the protection itself, not just this hand or the lethal damage.
        if (!resurrect.allow())
          return false;
      }
#endif
      ItemStack updated = held;
      --updated.count;
      self.setItemSlot(slot,
                       updated.count > 0 ? std::move(updated) : ItemStack{});
      self.setHealth(1.0f);
      self.removeAllEffects();
      self.addEffect(MobEffectInstance{MobEffectId::Regeneration, 900, 1},
                     &self);
      self.addEffect(MobEffectInstance{MobEffectId::Absorption, 100, 1},
                     &self);
      self.addEffect(MobEffectInstance{MobEffectId::FireResistance, 800, 0},
                     &self);
      world.broadcastEntityEvent(self, EntityEvent::ProtectedFromDeath);
#ifdef TUFF_PLUGIN_LOADER
      resurrect.finish(true);
#endif
      return true;
    }
  }
  return false;
}

bool damageBypassesShield(const DamageSource &source) {
  if (source.bypassesArmor || source.bypassesInvulnerability || source.isFire ||
      source.isFall || source.isFreezing || source.isLightning) {
    return true;
  }
  switch (source.kind) {
  case DamageKind::Fire:
  case DamageKind::OnFire:
  case DamageKind::Lava:
  case DamageKind::HotFloor:
  case DamageKind::Anvil:
  case DamageKind::FallingStalactite:
  case DamageKind::Magic:
  case DamageKind::IndirectMagic:
  case DamageKind::Fall:
  case DamageKind::FlyIntoWall:
  case DamageKind::Cramming:
  case DamageKind::Drown:
  case DamageKind::DryOut:
  case DamageKind::SonicBoom:
  case DamageKind::Freeze:
  case DamageKind::Starve:
  case DamageKind::Cactus:
  case DamageKind::SweetBerryBush:
  case DamageKind::EnderPearl:
  case DamageKind::InWall:
  case DamageKind::OutOfBorder:
  case DamageKind::FellOutOfWorld:
  case DamageKind::Wither:
  case DamageKind::GenericKill:
  case DamageKind::LightningBolt:
    return true;
  default:
    return false;
  }
}

const nbt::Tag *findBlocksAttacksTag(const ItemStack &stack) noexcept {
  if (stack.empty() || !stack.components ||
      itemIsComponentRemoved(stack, "minecraft:blocks_attacks")) {
    return nullptr;
  }
  if (const nbt::Tag *ba = stack.components->getExtra(ComponentId::BlocksAttacks);
      ba && ba->isCompound()) {
    return ba;
  }
  return nullptr;
}

std::optional<float> readTagFloat(const nbt::Tag &compound,
                                  std::string_view key) noexcept {
  const nbt::Tag *f = compound.get(key);
  if (!f || !f->isNumeric())
    return std::nullopt;
  return f->isInteger() ? static_cast<float>(f->asNumber())
                        : static_cast<float>(f->asReal());
}

float weaponDisableBlockingSeconds(const ItemStack &stack) {
  constexpr std::string_view component = "minecraft:weapon";
  constexpr std::string_view field = "disable_blocking_for_seconds";
  if (stack.empty() || itemIsComponentRemoved(stack, component))
    return 0.0f;
  if (stack.components) {
    if (const nbt::Tag *tag = stack.components->getExtra(component))
      return readTagFloat(*tag, field).value_or(0.0f);
  }
  const auto &prototypes = detail::itemPrototypeData();
  const auto *itemPatch = prototypes.get("items")->get(stack.id());
  const auto *weapon = itemPatch ? itemPatch->get(component) : nullptr;
  if (!weapon)
    weapon = prototypes.get("common")->get(component);
  return weapon ? readTagFloat(*weapon, field).value_or(0.0f) : 0.0f;
}

int javaRoundToInt(float value) noexcept {
  if (std::isnan(value))
    return 0;
  constexpr auto min = std::numeric_limits<std::int32_t>::min();
  constexpr auto max = std::numeric_limits<std::int32_t>::max();
  const double rounded = std::floor(static_cast<double>(value) + 0.5);
  return static_cast<int>(std::clamp(rounded, static_cast<double>(min),
                                    static_cast<double>(max)));
}

std::optional<int> blocksAttacksDelayTicks(const ItemStack &stack) noexcept {
  if (stack.empty() || itemIsComponentRemoved(stack, "minecraft:blocks_attacks"))
    return std::nullopt;
  if (const nbt::Tag *ba = findBlocksAttacksTag(stack)) {
    const float delaySeconds =
        std::max(0.0f, readTagFloat(*ba, "block_delay_seconds").value_or(0.0f));
    return javaRoundToInt(delaySeconds * 20.0f);
  }
  if (stack.item() && stack.item()->blocksAttacks()) {
    // Vanilla Items.SHIELD default: block_delay_seconds = 0.25f -> 5 ticks.
    return 5;
  }
  return std::nullopt;
}

std::string normalizeNamespacedId(std::string_view raw) {
  if (raw.empty())
    return {};
  if (raw.find(':') != std::string_view::npos)
    return std::string(raw);
  std::string out;
  out.reserve(10 + raw.size());
  out.append("minecraft:");
  out.append(raw);
  return out;
}

void parseDamageTypeHolderSet(const nbt::Tag &tag,
                              std::vector<std::string> &out) {
  auto pushOne = [&](std::string_view sv) {
    if (sv.empty())
      return;
    if (sv.front() == '#') {
      out.push_back("#" + normalizeNamespacedId(sv.substr(1)));
    } else {
      out.push_back(normalizeNamespacedId(sv));
    }
  };
  if (tag.isString()) {
    pushOne(tag.asStringView());
  } else if (tag.isList()) {
    for (const nbt::Tag &elem : tag.asList()) {
      if (elem.isString())
        pushOne(elem.asStringView());
    }
  }
}

std::string readOptionalSoundField(const nbt::Tag &compound,
                                   std::string_view key) {
  const nbt::Tag *f = compound.get(key);
  if (!f)
    return {};
  if (f->isString())
    return normalizeNamespacedId(f->asStringView());
  if (f->isCompound()) {
    if (const nbt::Tag *sid = f->get("sound_id"); sid && sid->isString())
      return normalizeNamespacedId(sid->asStringView());
  }
  return {};
}

bool damageSourceMatchesEntry(const DamageSource &source,
                              std::string_view entry) {
  if (entry.empty())
    return false;
  if (entry.front() == '#') {
    const std::string_view tag = entry.substr(1);
    if (tag == "minecraft:bypasses_shield")
      return damageBypassesShield(source);
    if (tag == "minecraft:bypasses_armor")
      return source.bypassesArmor;
    if (tag == "minecraft:bypasses_invulnerability")
      return source.bypassesInvulnerability;
    if (tag == "minecraft:bypasses_effects")
      return source.bypassesEffects;
    if (tag == "minecraft:bypasses_resistance")
      return source.bypassesResistance;
    if (tag == "minecraft:bypasses_enchantments")
      return source.bypassesEnchantments;
    if (tag == "minecraft:is_fire")
      return source.isFire;
    if (tag == "minecraft:is_projectile")
      return source.isProjectile;
    if (tag == "minecraft:is_explosion")
      return source.isExplosion;
    if (tag == "minecraft:is_fall")
      return source.isFall;
    if (tag == "minecraft:is_freezing")
      return source.isFreezing;
    if (tag == "minecraft:is_lightning")
      return source.isLightning;
    if (tag == "minecraft:is_drowning")
      return source.kind == DamageKind::Drown;
    if (tag == "minecraft:is_player_attack") {
      return source.kind == DamageKind::PlayerAttack ||
             source.kind == DamageKind::MaceSmash ||
             (source.kind == DamageKind::Attack && source.causingEntity &&
              source.causingEntity->isPlayer());
    }
    if (tag == "minecraft:no_knockback")
      return source.noKnockback;
    if (tag == "minecraft:no_impact")
      return source.noImpact;
    if (tag == "minecraft:damages_helmet")
      return source.damagesHelmet;
    return false;
  }

  switch (source.kind) {
  case DamageKind::Fire:
    return entry == "minecraft:in_fire" || entry == "minecraft:campfire";
  case DamageKind::OnFire:
    return entry == "minecraft:on_fire";
  case DamageKind::Lava:
    return entry == "minecraft:lava";
  case DamageKind::HotFloor:
    return entry == "minecraft:hot_floor";
  case DamageKind::Explosion:
    return entry == "minecraft:explosion" ||
           entry == "minecraft:player_explosion" ||
           entry == "minecraft:bad_respawn_point" ||
           entry == "minecraft:fireworks";
  case DamageKind::FallingBlock:
    return entry == "minecraft:falling_block";
  case DamageKind::Anvil:
    return entry == "minecraft:falling_anvil";
  case DamageKind::FallingStalactite:
    return entry == "minecraft:falling_stalactite";
  case DamageKind::Projectile:
    if (source.directEntity) {
      const std::string_view tid = source.directEntity->typeName();
      if (tid == "minecraft:arrow" || tid == "minecraft:spectral_arrow")
        return entry == "minecraft:arrow";
      if (tid == "minecraft:trident")
        return entry == "minecraft:trident";
      if (tid == "minecraft:wind_charge" || tid == "minecraft:breeze_wind_charge")
        return entry == "minecraft:wind_charge";
      if (tid == "minecraft:fireball" || tid == "minecraft:small_fireball")
        return entry == "minecraft:fireball" ||
               entry == "minecraft:unattributed_fireball";
      if (tid == "minecraft:wither_skull")
        return entry == "minecraft:wither_skull";
      if (tid == "minecraft:firework_rocket")
        return entry == "minecraft:fireworks";
    }
    return entry == "minecraft:thrown" || entry == "minecraft:mob_projectile" ||
           entry == "minecraft:arrow" || entry == "minecraft:trident";
  case DamageKind::Magic:
    return entry == "minecraft:magic";
  case DamageKind::IndirectMagic:
    return entry == "minecraft:indirect_magic";
  case DamageKind::Fall:
    return entry == "minecraft:fall" || entry == "minecraft:stalagmite";
  case DamageKind::FlyIntoWall:
    return entry == "minecraft:fly_into_wall";
  case DamageKind::EnderPearl:
    return entry == "minecraft:ender_pearl";
  case DamageKind::Attack:
    return entry == "minecraft:mob_attack" || entry == "minecraft:player_attack";
  case DamageKind::PlayerAttack:
    return entry == "minecraft:player_attack";
  case DamageKind::MobAttack:
    return entry == "minecraft:mob_attack" ||
           entry == "minecraft:mob_attack_no_aggro";
  case DamageKind::MaceSmash:
    return entry == "minecraft:mace_smash";
  case DamageKind::Sting:
    return entry == "minecraft:sting";
  case DamageKind::DryOut:
    return entry == "minecraft:dry_out";
  case DamageKind::SonicBoom:
    return entry == "minecraft:sonic_boom";
  case DamageKind::Thorns:
    return entry == "minecraft:thorns";
  case DamageKind::Cramming:
    return entry == "minecraft:cramming";
  case DamageKind::Drown:
    return entry == "minecraft:drown";
  case DamageKind::InWall:
    return entry == "minecraft:in_wall";
  case DamageKind::Freeze:
    return entry == "minecraft:freeze";
  case DamageKind::Starve:
    return entry == "minecraft:starve";
  case DamageKind::Wither:
    return entry == "minecraft:wither";
  case DamageKind::FellOutOfWorld:
    return entry == "minecraft:out_of_world";
  case DamageKind::OutOfBorder:
    return entry == "minecraft:outside_border";
  case DamageKind::GenericKill:
    return entry == "minecraft:generic_kill";
  case DamageKind::Cactus:
    return entry == "minecraft:cactus";
  case DamageKind::SweetBerryBush:
    return entry == "minecraft:sweet_berry_bush";
  case DamageKind::LightningBolt:
    return entry == "minecraft:lightning_bolt";
  case DamageKind::Generic:
    return entry == "minecraft:generic";
  }
  return false;
}

bool damageSourceMatchesSet(const DamageSource &source,
                            const std::vector<std::string> &entries) {
  for (const std::string &e : entries) {
    if (damageSourceMatchesEntry(source, e))
      return true;
  }
  return false;
}

struct ResolvedBlocksAttacks {
  struct DamageReduction {
    float horizontalBlockingAngle = 90.0f;
    bool hasTypeFilter = false;
    std::vector<std::string> typeFilter;
    float base = 0.0f;
    float factor = 1.0f;
  };

  int blockDelayTicks = 5;
  float disableCooldownScale = 1.0f;
  std::vector<DamageReduction> damageReductions;
  float itemDamageThreshold = 3.0f;
  float itemDamageBase = 1.0f;
  float itemDamageFactor = 1.0f;
  bool hasBypassedBy = false;
  std::vector<std::string> bypassedBy;
  std::string blockSound;
  std::string disableSound;

  bool isBypassed(const DamageSource &source) const {
    return hasBypassedBy && damageSourceMatchesSet(source, bypassedBy);
  }

  float resolveBlockedDamage(const DamageSource &source, float dealtDamage,
                             double angle) const {
    float blocked = 0.0f;
    for (const DamageReduction &red : damageReductions) {
      // Matches BlocksAttacks.DamageReduction.resolve (BlocksAttacks.java:147-153).
      const double maxAngle = static_cast<double>(
          static_cast<float>(kPi / 180.0) * red.horizontalBlockingAngle);
      if (angle > maxAngle)
        continue;
      if (red.hasTypeFilter && !damageSourceMatchesSet(source, red.typeFilter))
        continue;
      const float part =
          std::clamp(red.base + red.factor * dealtDamage, 0.0f, dealtDamage);
      blocked += part;
    }
    return std::clamp(blocked, 0.0f, dealtDamage);
  }

  int computeItemDamage(float blockedDamage) const noexcept {
    // Matches BlocksAttacks.ItemDamageFunction.apply (BlocksAttacks.java:177-179)
    // and Java Mth.floor (Mth.java:61-63) with saturation to [0, INT32_MAX]
    // before narrowing to int so saturated damage (e.g. 2^31f) cannot cause UB.
    if (!(blockedDamage >= itemDamageThreshold))
      return 0;
    const double raw = std::floor(static_cast<double>(itemDamageBase) +
                                  static_cast<double>(itemDamageFactor) *
                                      static_cast<double>(blockedDamage));
    if (std::isnan(raw) || raw <= 0.0)
      return 0;
    constexpr double kMaxInt =
        static_cast<double>(std::numeric_limits<int>::max());
    if (raw >= kMaxInt)
      return std::numeric_limits<int>::max();
    return static_cast<int>(raw);
  }
};

std::optional<ResolvedBlocksAttacks>
resolveBlocksAttacks(const ItemStack &stack) {
  if (stack.empty() || itemIsComponentRemoved(stack, "minecraft:blocks_attacks"))
    return std::nullopt;
  if (const nbt::Tag *baTag = findBlocksAttacksTag(stack)) {
    ResolvedBlocksAttacks out;
    const float delaySeconds =
        std::max(0.0f, readTagFloat(*baTag, "block_delay_seconds").value_or(0.0f));
    out.blockDelayTicks = javaRoundToInt(delaySeconds * 20.0f);
    out.disableCooldownScale = std::max(
        0.0f, readTagFloat(*baTag, "disable_cooldown_scale").value_or(1.0f));

    if (const nbt::Tag *reds = baTag->get("damage_reductions");
        reds && reds->isList()) {
      for (const nbt::Tag &elem : reds->asList()) {
        if (!elem.isCompound())
          continue;
        ResolvedBlocksAttacks::DamageReduction red;
        red.horizontalBlockingAngle =
            readTagFloat(elem, "horizontal_blocking_angle").value_or(90.0f);
        red.base = readTagFloat(elem, "base").value_or(0.0f);
        red.factor = readTagFloat(elem, "factor").value_or(0.0f);
        if (const nbt::Tag *typeTag = elem.get("type")) {
          red.hasTypeFilter = true;
          parseDamageTypeHolderSet(*typeTag, red.typeFilter);
        }
        out.damageReductions.push_back(std::move(red));
      }
    } else {
      // BlocksAttacks.CODEC default: single 90-degree full-damage reduction.
      out.damageReductions.push_back(
          ResolvedBlocksAttacks::DamageReduction{90.0f, false, {}, 0.0f, 1.0f});
    }

    if (const nbt::Tag *idTag = baTag->get("item_damage");
        idTag && idTag->isCompound()) {
      out.itemDamageThreshold =
          std::max(0.0f, readTagFloat(*idTag, "threshold").value_or(1.0f));
      out.itemDamageBase = readTagFloat(*idTag, "base").value_or(0.0f);
      out.itemDamageFactor = readTagFloat(*idTag, "factor").value_or(1.0f);
    } else {
      // BlocksAttacks.ItemDamageFunction.DEFAULT (BlocksAttacks.java:175).
      out.itemDamageThreshold = 1.0f;
      out.itemDamageBase = 0.0f;
      out.itemDamageFactor = 1.0f;
    }

    if (const nbt::Tag *bypTag = baTag->get("bypassed_by")) {
      out.hasBypassedBy = true;
      parseDamageTypeHolderSet(*bypTag, out.bypassedBy);
    }
    out.blockSound = readOptionalSoundField(*baTag, "block_sound");
    out.disableSound = readOptionalSoundField(*baTag, "disabled_sound");
    return out;
  }

  if (stack.item() && stack.item()->blocksAttacks()) {
    // Matches vanilla Items.SHIELD (Items.java:1906-1917).
    ResolvedBlocksAttacks out;
    out.blockDelayTicks = 5;
    out.disableCooldownScale = 1.0f;
    out.damageReductions.push_back(
        ResolvedBlocksAttacks::DamageReduction{90.0f, false, {}, 0.0f, 1.0f});
    out.itemDamageThreshold = 3.0f;
    out.itemDamageBase = 1.0f;
    out.itemDamageFactor = 1.0f;
    out.hasBypassedBy = true;
    out.bypassedBy.push_back("#minecraft:bypasses_shield");
    out.blockSound = "minecraft:item.shield.block";
    out.disableSound = "minecraft:item.shield.break";
    return out;
  }
  return std::nullopt;
}

} // namespace

bool DamageSource::scalesWithDifficulty() const noexcept {
  switch (scaling) {
  case DamageScaling::Never:
    return false;
  case DamageScaling::WhenCausedByLivingNonPlayer:
    return causingEntity != nullptr && causingEntity->isLiving() &&
           !causingEntity->isPlayer();
  case DamageScaling::Always:
    return true;
  }
  return false;
}

std::string_view DamageSource::typePath() const noexcept {
  if (!explicitType.empty()) {
    std::string_view name = explicitType;
    if (name.starts_with("minecraft:"))
      name.remove_prefix(10);
    return name;
  }
  const auto &source = *this;
  switch (source.kind) {
  case DamageKind::Projectile: {
    const std::string_view direct = source.directEntity
                                        ? source.directEntity->typeName()
                                        : std::string_view{};
    if (direct == "minecraft:arrow" || direct == "minecraft:spectral_arrow")
      return "arrow";
    if (direct == "minecraft:llama_spit")
      return "spit";
    if (direct == "minecraft:trident")
      return "trident";
    if (direct == "minecraft:fireball" || direct == "minecraft:small_fireball")
      return source.causingEntity ? "fireball" : "unattributed_fireball";
    if (direct == "minecraft:wither_skull")
      return "wither_skull";
    if (direct == "minecraft:wind_charge" || direct == "minecraft:breeze_wind_charge")
      return "wind_charge";
    if (direct == "minecraft:snowball" || direct == "minecraft:egg" ||
        direct == "minecraft:ender_pearl")
      return "thrown";
    return "mob_projectile";
  }
  case DamageKind::Explosion:
    if (source.directEntity && source.directEntity->typeName() == "minecraft:firework_rocket")
      return "fireworks";
    return source.causingEntity && source.directEntity ? "player_explosion"
                                                       : "explosion";
  case DamageKind::Generic: return "generic";
  case DamageKind::Fire: return "in_fire";
  case DamageKind::OnFire: return "on_fire";
  case DamageKind::Lava: return "lava";
  case DamageKind::HotFloor: return "hot_floor";
  case DamageKind::FallingBlock: return "falling_block";
  case DamageKind::Anvil: return "falling_anvil";
  case DamageKind::FallingStalactite: return "falling_stalactite";
  case DamageKind::Magic: return "magic";
  case DamageKind::IndirectMagic: return "indirect_magic";
  case DamageKind::Fall: return "fall";
  case DamageKind::FlyIntoWall: return "fly_into_wall";
  case DamageKind::Attack:
    return causingEntity && causingEntity->isPlayer() ? "player_attack" : "mob_attack";
  case DamageKind::PlayerAttack: return "player_attack";
  case DamageKind::MobAttack: return "mob_attack";
  case DamageKind::Cramming: return "cramming";
  case DamageKind::Drown: return "drown";
  case DamageKind::Freeze: return "freeze";
  case DamageKind::Starve: return "starve";
  case DamageKind::Cactus: return "cactus";
  case DamageKind::SweetBerryBush: return "sweet_berry_bush";
  case DamageKind::EnderPearl: return "ender_pearl";
  case DamageKind::InWall: return "in_wall";
  case DamageKind::OutOfBorder: return "outside_border";
  case DamageKind::FellOutOfWorld: return "out_of_world";
  case DamageKind::Wither: return "wither";
  case DamageKind::GenericKill: return "generic_kill";
  case DamageKind::LightningBolt: return "lightning_bolt";
  case DamageKind::Thorns: return "thorns";
  case DamageKind::MaceSmash: return "mace_smash";
  case DamageKind::DryOut: return "dry_out";
  case DamageKind::Sting: return "sting";
  case DamageKind::SonicBoom: return "sonic_boom";
  }
  return {};
}

DamageSource DamageSource::fromKind(DamageKind kind, Entity *causing,
                                    Entity *direct, std::optional<Vec3> pos,
                                    std::string type) {
  DamageSource src;
  src.explicitType = std::move(type);
  src.kind = kind;
  src.causingEntity = causing;
  src.directEntity = direct ? direct : causing;
  src.sourcePosition = pos;
  if (causing != nullptr && causing->isPlayer() &&
      static_cast<const ServerPlayer *>(causing)->creative) {
    src.isCreativePlayer = true;
  }
  switch (kind) {
  case DamageKind::Fire:
    src.isFire = true;
    src.bypassesArmor = true;
    src.foodExhaustion = 0.1f;
    break;
  case DamageKind::OnFire:
    // Matches DamageTypes.java:63 + DamageTypeTagsProvider.java:21,63,102.
    src.isFire = true;
    src.bypassesArmor = true;
    src.noKnockback = true;
    src.foodExhaustion = 0.0f;
    break;
  case DamageKind::Lava:
  case DamageKind::HotFloor:
    src.isFire = true;
    src.foodExhaustion = 0.1f;
    break;
  case DamageKind::Explosion:
    src.scaling = DamageScaling::Always;
    src.isExplosion = true;
    src.noKnockback = true;
    src.alwaysKillsArmorStands = true;
    src.alwaysHurtsEnderDragons = true;
    src.foodExhaustion = 0.1f;
    break;
  case DamageKind::FallingBlock:
  case DamageKind::Anvil:
  case DamageKind::FallingStalactite:
    src.damagesHelmet = true;
    src.foodExhaustion = 0.1f;
    break;
  case DamageKind::Projectile:
    src.isProjectile = true;
    src.canBreakArmorStand = true;
    src.foodExhaustion = 0.1f;
    break;
  case DamageKind::LightningBolt:
    src.isLightning = true;
    src.isFire = true;
    src.foodExhaustion = 0.1f;
    break;
  case DamageKind::Magic:
    // Matches DamageTypeTagsProvider.java:34,55-58,95-116: magic bypasses armor
    // and deals no knockback, but is still mitigated by Resistance.
    src.bypassesArmor = true;
    src.noKnockback = true;
    break;
  case DamageKind::IndirectMagic:
    src.bypassesArmor = true;
    break;
  case DamageKind::DryOut:
    // Drying out bypasses shields but not armor.
    src.noKnockback = true;
    src.foodExhaustion = 0.1f;
    break;
  case DamageKind::Sting:
    src.foodExhaustion = 0.1f;
    break;
  case DamageKind::SonicBoom:
    // Matches DamageTypeTagsProvider.java:34-58, DamageTypes.java:103-107.
    src.bypassesArmor = true;
    src.bypassesEnchantments = true;
    src.scaling = DamageScaling::Always;
    break;
  case DamageKind::Fall:
  case DamageKind::EnderPearl:
    src.isFall = true;
    src.bypassesArmor = true;
    src.noKnockback = true;
    break;
  case DamageKind::FlyIntoWall:
    // Matches DamageTypes.java:76-79 + DamageTypeTagsProvider.java:25,112.
    src.bypassesArmor = true;
    src.noKnockback = true;
    src.foodExhaustion = 0.0f;
    break;
  case DamageKind::Attack:
  case DamageKind::PlayerAttack:
  case DamageKind::MobAttack:
  case DamageKind::MaceSmash:
    src.canBreakArmorStand = true;
    src.foodExhaustion = 0.1f;
    break;
  case DamageKind::Thorns:
    src.foodExhaustion = 0.1f;
    break;
  case DamageKind::Cramming:
  case DamageKind::Drown:
  case DamageKind::InWall:
    src.bypassesArmor = true;
    src.noKnockback = true;
    break;
  case DamageKind::Freeze:
    src.isFreezing = true;
    src.bypassesArmor = true;
    src.noKnockback = true;
    break;
  case DamageKind::Starve:
    // Matches DamageTypeTagsProvider.java:29,56,108: starve bypasses armor and
    // effects (Resistance/Protection), has no knockback, and 0.0 exhaustion.
    src.bypassesArmor = true;
    src.bypassesEffects = true;
    src.noKnockback = true;
    src.foodExhaustion = 0.0f;
    break;
  case DamageKind::Wither:
    src.bypassesArmor = true;
    src.noKnockback = true;
    break;
  case DamageKind::FellOutOfWorld:
    // Matches DamageTypeTagsProvider.java:36,55,57,113 + LivingEntity.java:2142-2145.
    src.bypassesArmor = true;
    src.bypassesInvulnerability = true;
    src.bypassesEffects = true;
    src.bypassesResistance = true;
    src.noKnockback = true;
    src.alwaysKillsArmorStands = true;
    break;
  case DamageKind::OutOfBorder:
    // Matches DamageTypeTagsProvider.java:39,55-57,122 + DamageTypes.java:111:
    // outside_border bypasses armor and has no knockback, but does NOT bypass
    // invulnerability (creative/spectator players take no border damage).
    src.bypassesArmor = true;
    src.noKnockback = true;
    break;
  case DamageKind::GenericKill:
    src.bypassesArmor = true;
    src.bypassesInvulnerability = true;
    src.bypassesEffects = true;
    src.bypassesResistance = true;
    src.noKnockback = true;
    src.alwaysKillsArmorStands = true;
    break;
  case DamageKind::Cactus:
  case DamageKind::SweetBerryBush:
    src.foodExhaustion = 0.1f;
    break;
  case DamageKind::Generic:
    // Unmapped damage holders also use Generic. Only the vanilla holder
    // belongs to BYPASSES_ARMOR and NO_KNOCKBACK (26.1 DamageTypeTagsProvider).
    if (src.typePath() == "generic") {
      src.bypassesArmor = true;
      src.noKnockback = true;
    }
    break;
  }
  return src;
}

bool DamageSource::isPanicEnvironmentalCause() const noexcept {
  switch (kind) {
  case DamageKind::Cactus:
  case DamageKind::Freeze:
  case DamageKind::HotFloor:
  case DamageKind::Fire:
  case DamageKind::Lava:
  case DamageKind::LightningBolt:
  case DamageKind::OnFire:
    return true;
  default:
    return false;
  }
}

bool DamageSource::isPanicCause() const noexcept {
  if (isPanicEnvironmentalCause() || isExplosion || isProjectile || isLightning)
    return true;
  switch (kind) {
  case DamageKind::Attack:
  case DamageKind::PlayerAttack:
  case DamageKind::MobAttack:
  case DamageKind::MaceSmash:
  case DamageKind::Magic:
  case DamageKind::IndirectMagic:
  case DamageKind::SonicBoom:
  case DamageKind::Sting:
  case DamageKind::Wither:
    return true;
  default:
    return false;
  }
}

float CombatRules::getDamageAfterAbsorb(float damage, float totalArmor,
                                        float armorToughness) {
  const float toughnessTerm = 2.0f + armorToughness / 4.0f;
  const float effectiveArmor =
      std::clamp(totalArmor - damage / toughnessTerm, totalArmor * 0.2f, 20.0f);
  return damage * (1.0f - effectiveArmor / 25.0f);
}

float CombatRules::getDamageAfterMagicAbsorb(float damage,
                                             float enchantPoints) {
  const float clamped = std::clamp(enchantPoints, 0.0f, 20.0f);
  return damage * (1.0f - clamped / 25.0f);
}

LivingEntity::LivingEntity(std::string_view typeId) : Entity(std::string(typeId)) {
  blocksBuilding = true;
  attributes_.registerLivingDefaults();
  entityData_.define(kDataLivingFlagsId, EntityDataSerializer::Byte,
                     std::int8_t{0});
  entityData_.define(kDataHealthId, EntityDataSerializer::Float, 1.0f);
  entityData_.define(kDataEffectParticlesId, EntityDataSerializer::Particles,
                     std::vector<ParticleOptionValue>{});
  entityData_.define(kDataEffectAmbienceId, EntityDataSerializer::Boolean,
                     false);
  entityData_.define(kDataArrowCountId, EntityDataSerializer::Int, 0);
  entityData_.define(kDataStingerCountId, EntityDataSerializer::Int, 0);
  entityData_.define(kDataSleepingPosId, EntityDataSerializer::OptionalBlockPos,
                     std::optional<Pos>{});
  setHealth(maxHealth());
  // 26.1 `LivingEntity` 构造器把 `yHeadRot` 初始化为 `getYRot()`；本实现的
  // `Entity` 构造时 `yaw` 固定为 0（原版在此处还会随机一次 yaw，属于客户端表现），
  // 因此这里等价地把头部朝向对齐到当前 `yaw`。
  yHeadRot = yaw;
  yBodyRot = yaw;
  yBodyRotO = yaw;
}

void LivingEntity::onSyncedDataUpdated(std::uint8_t id) {
  Entity::onSyncedDataUpdated(id);
  if (id == kDataHealthId) {
    cachedHealth_ = entityData_.get<float>(kDataHealthId);
    syncSectionPushable();
  } else if (id == kDataLivingFlagsId) {
    cachedLivingFlags_ = entityData_.get<std::int8_t>(kDataLivingFlagsId);
  }
}

void LivingEntity::setLivingFlag(std::int8_t flag, bool value) {
  std::int8_t next = cachedLivingFlags_;
  if (value)
    next = static_cast<std::int8_t>(next | flag);
  else
    next = static_cast<std::int8_t>(next & ~flag);
  cachedLivingFlags_ = next;
  entityData_.set(kDataLivingFlagsId, next);
}

void LivingEntity::startUsingItem(EquipmentSlot hand, ItemStack stack,
                                  int durationTicks) {
  if (stack.empty() || isUsingItem())
    return;
  usedItemHand_ =
      (hand == EquipmentSlot::OffHand) ? EquipmentSlot::OffHand : EquipmentSlot::MainHand;
  useItem_ = std::move(stack);
  useItemDuration_ = std::max(0, durationTicks);
  useItemRemainingTicks_ = useItemDuration_;
  hadItemInHandAtStart_ = !getItemBySlot(usedItemHand_).empty();
  setLivingFlag(kLivingFlagIsUsing, true);
  setLivingFlag(kLivingFlagOffHand, usedItemHand_ == EquipmentSlot::OffHand);
}

void LivingEntity::stopUsingItem() {
  setLivingFlag(kLivingFlagIsUsing, false);
  useItem_ = {};
  useItemDuration_ = 0;
  useItemRemainingTicks_ = 0;
  hadItemInHandAtStart_ = false;
}

bool LivingEntity::isBlocking() const noexcept {
  if (!isUsingItem())
    return false;
  const std::optional<int> delayTicks = blocksAttacksDelayTicks(useItem_);
  return delayTicks.has_value() && ticksUsingItem() >= *delayTicks;
}

void LivingEntity::startAutoSpinAttack(int ticks, float dmg, ItemStack weapon) {
  autoSpinAttackTicks_ = std::max(0, ticks);
  autoSpinAttackDmg_ = dmg;
  autoSpinAttackItemStack_ = std::move(weapon);
  setLivingFlag(kLivingFlagAutoSpinAttack, autoSpinAttackTicks_ > 0);
}

void LivingEntity::updatingUsingItem(World &world) {
  if (!isUsingItem())
    return;
  if (hadItemInHandAtStart_) {
    const ItemStack &inHand = getItemBySlot(usedItemHand_);
    if (!inHand.isSameItem(useItem_)) {
      stopUsingItem();
      return;
    }
    useItem_ = inHand;
  }

  ItemUseParams params;
  params.eyePos = eyePosition();
  params.yaw = yaw;
  params.pitch = pitch;
  params.sneaking = isShiftKeyDown();
  if (auto *sp = dynamic_cast<ServerPlayer *>(this)) {
    params.player = sp;
    params.creative = sp->creative;
  }
  if (useItem_.item() && useItem_.item()->behaviours().onUseTick) {
    useItem_.item()->onUseTick(world, useItem_, params, useItemRemainingTicks_);
  }

  if (--useItemRemainingTicks_ <= 0) {
    const bool useOnRelease =
        useItem_.item() &&
        useItem_.item()->behavior() == ItemBehaviorKind::Crossbow;
    if (!useOnRelease) {
      completeUsingItem(world);
    }
  }
}

void LivingEntity::doAutoAttackOnTouch(World &world, LivingEntity &target) {
  if (autoSpinAttackDmg_ > 0.0f) {
    target.hurtServer(
        world,
        DamageSource::fromKind(isPlayer() ? DamageKind::PlayerAttack
                                          : DamageKind::MobAttack,
                               this, this),
        autoSpinAttackDmg_);
  }
}

void LivingEntity::checkAutoSpinAttack(World &world, const Aabb &oldBox,
                                       const Aabb &currentBox) {
  const Aabb minmax{
      std::min(oldBox.minX, currentBox.minX),
      std::min(oldBox.minY, currentBox.minY),
      std::min(oldBox.minZ, currentBox.minZ),
      std::max(oldBox.maxX, currentBox.maxX),
      std::max(oldBox.maxY, currentBox.maxY),
      std::max(oldBox.maxZ, currentBox.maxZ),
  };
  bool hitLiving = false;
  for (Entity *ent : world.entitiesIn(minmax)) {
    if (!ent || ent == this || ent->isRemoved() || !ent->isLiving())
      continue;
    auto *target = static_cast<LivingEntity *>(ent);
    if (!target->isAlive())
      continue;
    doAutoAttackOnTouch(world, *target);
    autoSpinAttackTicks_ = 0;
    deltaMovement = deltaMovement * -0.2;
    hitLiving = true;
    break;
  }
  if (!hitLiving && horizontalCollision)
    autoSpinAttackTicks_ = 0;

  if (autoSpinAttackTicks_ <= 0) {
    setLivingFlag(kLivingFlagAutoSpinAttack, false);
    autoSpinAttackDmg_ = 0.0f;
    autoSpinAttackItemStack_ = {};
  }
}

void LivingEntity::setHealth(float value) {
  const float clamped = std::clamp(value, 0.0f, maxHealth());
  if (clamped == cachedHealth_)
    return;
  cachedHealth_ = clamped;
  entityData_.set(kDataHealthId, clamped);
  syncSectionPushable();
}

void LivingEntity::heal(float amount) {
  const float current = health();
  if (!(current > 0.0f && amount > 0.0f))
    return;
#ifdef TUFF_PLUGIN_LOADER
  if (lastWorld_) {
    plugin::Action healAction(*lastWorld_, this, TP_HEAL);
    if (healAction) {
      healAction.data = typeName();
      healAction.mutableFields = TP_EDIT_VALUE;
      healAction.value = amount;
      healAction.minValue = 0;
      healAction.maxValue = 1000000;
      if (!healAction.allow())
        return;
      if (healAction.value != amount) {
        if (!(healAction.value >= 0 && healAction.value <= healAction.maxValue)) {
          healAction.finish(false);
          return;
        }
        amount = static_cast<float>(healAction.value);
      }
      setHealth(current + amount);
      healAction.finish(health() > current);
      return;
    }
  }
#endif
  setHealth(current + amount);
}

void LivingEntity::setAbsorptionAmount(float amount) {
  absorptionAmount_ = std::clamp(amount, 0.0f, maxAbsorption());
}

bool LivingEntity::addEffect(MobEffectInstance instance, Entity *source) {
  (void)source;
  if (!canBeAffected(instance.effect))
    return false;
  // Matches LivingEntity.addEffect (LivingEntity.java:1003-1022): InstantHealth
  // and InstantDamage are stored in activeEffects_ so they merge via update()
  // and execute on the next tickEffects(world) pass.
  // TODO: Saturation still applies immediately when duration <= 1 because
  // tests/potion_tests.cpp:137-139 asserts immediate feeding without ticking.
  if (instance.effect == MobEffectId::Saturation &&
      !instance.isInfiniteDuration() && instance.duration <= 1) {
    if (auto *sp = dynamic_cast<ServerPlayer *>(this)) {
      sp->foodData.add(instance.amplifier + 1,
                       2.0f * static_cast<float>(instance.amplifier + 1));
    }
    return true;
  }
  auto it = activeEffects_.find(instance.effect);
  if (it == activeEffects_.end()) {
    const MobEffectId id = instance.effect;
    const int amp = instance.amplifier;
    auto [insertedIt, inserted] =
        activeEffects_.emplace(id, std::move(instance));
    (void)inserted;
    ++effectsModCount_;
    addMobEffectAttributeModifiers(id, attributes_, amp);
    refreshDirtyAttributes();
    if (id == MobEffectId::Absorption) {
      setAbsorptionAmount(
          std::max(absorptionAmount_, static_cast<float>(4 * (1 + amp))));
    }
    updateEffectFlags();
    if (onMobEffectAdded)
      onMobEffectAdded(insertedIt->second);
    return true;
  }
  if (it->second.update(instance)) {
    removeMobEffectAttributeModifiers(it->second.effect, attributes_);
    addMobEffectAttributeModifiers(it->second.effect, attributes_,
                                   it->second.amplifier);
    refreshDirtyAttributes();
    if (it->second.effect == MobEffectId::Absorption) {
      setAbsorptionAmount(std::max(
          absorptionAmount_,
          static_cast<float>(4 * (1 + it->second.amplifier))));
    }
    updateEffectFlags();
    if (onMobEffectAdded)
      onMobEffectAdded(it->second);
    return true;
  }
  return false;
}

bool LivingEntity::removeEffect(MobEffectId id) {
  auto it = activeEffects_.find(id);
  if (it == activeEffects_.end())
    return false;
  activeEffects_.erase(it);
  ++effectsModCount_;
  removeMobEffectAttributeModifiers(id, attributes_);
  refreshDirtyAttributes();
  updateEffectFlags();
  if (onMobEffectRemoved)
    onMobEffectRemoved(id);
  return true;
}

bool LivingEntity::removeAllEffects() {
  if (activeEffects_.empty())
    return false;
  std::vector<MobEffectId> removed;
  removed.reserve(activeEffects_.size());
  for (const auto &[id, _] : activeEffects_) {
    removed.push_back(id);
    removeMobEffectAttributeModifiers(id, attributes_);
  }
  activeEffects_.clear();
  ++effectsModCount_;
  refreshDirtyAttributes();
  updateEffectFlags();
  if (onMobEffectRemoved) {
    for (MobEffectId id : removed)
      onMobEffectRemoved(id);
  }
  return true;
}

const MobEffectInstance *LivingEntity::getEffect(MobEffectId id) const {
  auto it = activeEffects_.find(id);
  return it == activeEffects_.end() ? nullptr : &it->second;
}

// 对应 `LivingEntity.getLiquidCollisionShape()`（`LivingEntity.java:2394`）：
// 默认整方块。`Strider` 覆写为更薄的立足面（`Strider.java:332`），本引擎的
// `Strider` 尚未覆写（见 docs 的 TODO）。
VoxelShape LivingEntity::getLiquidCollisionShape() const {
  return VoxelShape{ShapeBox{0.0, 0.0, 0.0, 16.0, 16.0, 16.0}};
}

const ItemStack &LivingEntity::getItemBySlot(EquipmentSlot slot) const {
  return equipment_[static_cast<std::size_t>(slot)];
}

void LivingEntity::setItemSlot(EquipmentSlot slot, ItemStack stack) {
  ItemStack &stored = equipment_[static_cast<std::size_t>(slot)];
  if (slot == EquipmentSlot::Feet &&
      stack.enchantmentLevel("minecraft:frost_walker") > 0 &&
      stack != stored) {
    // Refresh the location effect on the next tick after a boot change.
    lastPos_.reset();
  }
  stored = std::move(stack);
  if (const std::string_view modId = armorSlotModifierId(slot);
      !modId.empty()) {
    const auto updateAttr = [&](AttributeId attrId, float value) {
      auto &inst = attributes_.ensure(attrId);
      if (value != 0.0f) {
        inst.addOrUpdateTransientModifier(AttributeModifier{
            std::string(modId), static_cast<double>(value),
            AttributeOp::AddValue});
      } else {
        inst.removeModifier(modId);
      }
    };
    updateAttr(AttributeId::Armor, itemArmorValue(stored));
    updateAttr(AttributeId::ArmorToughness, itemArmorToughness(stored));
    updateAttr(AttributeId::KnockbackResistance,
               itemKnockbackResistance(stored));
  }
  EnchantmentHelper::updateEquipmentEnchantmentAttributes(*this);
}

void LivingEntity::broadcastBreakEvent(World &world, EquipmentSlot slot) {
  world.broadcastEntityEvent(*this, entityEventForEquipmentBreak(slot));
}

bool LivingEntity::randomTeleport(World &world, double xx, double yy, double zz,
                                  bool showParticles) {
  const Vec3 prev = position;
  double y = yy;
  bool ok = false;
  Pos pos{static_cast<int>(std::floor(xx)), static_cast<int>(std::floor(yy)),
          static_cast<int>(std::floor(zz))};
#ifdef TUFF_PLUGIN_LOADER
  plugin::Action teleport(world, this, TP_TELEPORT);
  if (teleport) {
    teleport.text = "random";
    teleport.pos = pos;
    teleport.destination = {xx, yy, zz};
  }
#endif
  if (world.isLoaded(pos)) {
    bool landed = false;
    while (!landed && pos.y > world.minY()) {
      const Pos below = pos.relative(Direction::Down);
      if (!world.isLoaded(below))
        break;
      if (blocksMotion(world.getBlock(below))) {
        landed = true;
      } else {
        y -= 1.0;
        pos = below;
      }
    }
    if (landed) {
#ifdef TUFF_PLUGIN_LOADER
      // Authorize the descended target before even a temporary setPos.
      if (teleport) {
        teleport.pos = pos;
        teleport.destination = {xx, y, zz};
        if (!teleport.allow())
          return false;
      }
#endif
      setPos(xx, y, zz);
      if (world.noCollision(this, boundingBox()) &&
          !world.containsAnyLiquid(boundingBox())) {
        ok = true;
      }
    }
  }
  if (!ok) {
    setPos(prev);
#ifdef TUFF_PLUGIN_LOADER
    teleport.finish(false);
#endif
    return false;
  }
  if (showParticles) {
    world.broadcastEntityEvent(*this, EntityEvent::Teleport);
  }
  world.synchronizeEntityAfterMove(*this, prev);
  if (auto *mob = dynamic_cast<Mob *>(this); mob && mob->isAiInitialized()) {
    mob->navigation().stop();
  }
#ifdef TUFF_PLUGIN_LOADER
  teleport.finish(true);
#endif
  return true;
}

void LivingEntity::completeUsingItem(World &world) {
  if (!useItem_.empty() && isUsingItem()) {
    ItemUseParams params;
    params.eyePos = eyePosition();
    params.yaw = yaw;
    params.pitch = pitch;
    params.sneaking = isShiftKeyDown();
    params.mainHand = usedItemHand_ != EquipmentSlot::OffHand;
    if (auto *sp = dynamic_cast<ServerPlayer *>(this)) {
      params.player = sp;
      params.creative = sp->creative;
    }
    if (useItem_.item() && useItem_.item()->behaviours().finishUsing) {
      (void)useItem_.item()->finishUsing(world, useItem_, params);
      if (hadItemInHandAtStart_)
        setItemSlot(usedItemHand_, useItem_);
    }
  }
  stopUsingItem();
}

void LivingEntity::igniteForTicks(int ticks) {
  const double burnScale =
      std::max(0.0, attributes_.getValue(AttributeId::BurningTime));
  const int scaled =
      static_cast<int>(std::ceil(static_cast<double>(ticks) * burnScale));
  Entity::igniteForTicks(scaled);
}

float LivingEntity::getBlockSpeedFactor(World &world) const {
  const float base = Entity::getBlockSpeedFactor(world);
  const float eff = static_cast<float>(std::clamp(
      attributes_.getValue(AttributeId::MovementEfficiency), 0.0, 1.0));
  return base + eff * (1.0f - base);
}

float LivingEntity::getBlockJumpFactor(World &world) const {
  // Matches Entity.getBlockJumpFactor (Entity.java:1035-1039).
  const float here = blockJumpFactor(world.getBlock(blockPosition()));
  const float below =
      blockJumpFactor(world.getBlock(getBlockPosBelowThatAffectsMyMovement(world)));
  return here == 1.0f ? below : here;
}

void LivingEntity::stopFallFlying(World &world) {
  (void)world;
  setSharedFlag(kFlagFallFlying, false);
}

void LivingEntity::updateLocationEnchantments(World &world) {
  const Pos cur = blockPosition();
  const bool changed = !lastPos_.has_value() || *lastPos_ != cur;
  if (changed)
    lastPos_ = cur;
  EnchantmentHelper::runLocationChangedEffects(world, *this, changed);
}

double LivingEntity::getVisibilityPercent(const Entity *lookingEntity) const {
  double visibility = 1.0;
  if (isDiscrete())
    visibility *= 0.8;
  if (isInvisible()) {
    int equippedArmor = 0;
    for (EquipmentSlot slot : {EquipmentSlot::Feet, EquipmentSlot::Legs,
                               EquipmentSlot::Chest, EquipmentSlot::Head}) {
      if (!getItemBySlot(slot).empty())
        ++equippedArmor;
    }
    float cover = static_cast<float>(equippedArmor) / 4.0f;
    if (cover < 0.1f)
      cover = 0.1f;
    visibility *= 0.7 * static_cast<double>(cover);
  }
  if (lookingEntity != nullptr) {
    const ItemStack &head = getItemBySlot(EquipmentSlot::Head);
    if (!head.empty()) {
      const std::string_view targetType = lookingEntity->typeName();
      if ((targetType == "minecraft:skeleton" &&
           head.is(Items::SKELETON_SKULL)) ||
          (targetType == "minecraft:zombie" && head.is(Items::ZOMBIE_HEAD)) ||
          ((targetType == "minecraft:piglin" ||
            targetType == "minecraft:piglin_brute") &&
           head.is(Items::PIGLIN_HEAD)) ||
          (targetType == "minecraft:creeper" && head.is(Items::CREEPER_HEAD))) {
        visibility *= 0.5;
      }
    }
  }
  return visibility;
}

const DamageSource *
LivingEntity::getLastDamageSource(const World &world) const noexcept {
  if (!lastDamageSource_.has_value())
    return nullptr;
  if (world.gameTime() - lastDamageStamp_ > 40)
    return nullptr;
  return &(*lastDamageSource_);
}

void LivingEntity::recordLastDamageSource(const World &world,
                                          const DamageSource &source) {
  lastDamageSource_ = source;
  lastDamageStamp_ = world.gameTime();
}

int LivingEntity::armorValue() const {
  return std::max(0, static_cast<int>(std::floor(
                         attributes_.getValue(AttributeId::Armor))));
}

void LivingEntity::updateEffectFlags() {
  setInvisible(hasEffect(MobEffectId::Invisibility));
  setSharedFlag(kFlagGlowing,
                hasGlowingTag_ || hasEffect(MobEffectId::Glowing));

  // 26.1 LivingEntity.updateSynchronizedMobEffectParticles & areAllEffectsAmbient
  // 按 MobEffectId 升序排序以保证 flat_hash_map 遍历不产生伪脏变更。
  std::vector<MobEffectId> sortedIds;
  sortedIds.reserve(activeEffects_.size());
  bool allAmbient = true;
  for (const auto &[id, inst] : activeEffects_) {
    if (inst.visible) {
      if (!inst.ambient)
        allAmbient = false;
      sortedIds.push_back(id);
    }
  }
  std::sort(sortedIds.begin(), sortedIds.end());

  std::vector<ParticleOptionValue> particles;
  particles.reserve(sortedIds.size());
  for (MobEffectId id : sortedIds) {
    const auto &inst = activeEffects_.at(id);
    if (id == MobEffectId::TrialOmen) {
      particles.push_back(ParticleOptionValue{114});
    } else if (id == MobEffectId::RaidOmen) {
      particles.push_back(ParticleOptionValue{113});
    } else {
      const std::int32_t alpha = inst.ambient ? 38 : 255;
      const std::int32_t rgb = mobEffectColor(id) & 0x00FFFFFF;
      particles.push_back(
          ParticleOptionValue{21, (alpha << 24) | rgb, 1.0f});
    }
  }
  entityData_.set(kDataEffectParticlesId, std::move(particles));
  entityData_.set(kDataEffectAmbienceId,
                  activeEffects_.empty() ? false : allAmbient);
}

void LivingEntity::syncDataFields() {
  updateEffectFlags();
  Entity::syncDataFields();
}

namespace {

double wrapYawDegrees(double value) noexcept {
  value = std::fmod(value, 360.0);
  if (value >= 180.0)
    value -= 360.0;
  if (value < -180.0)
    value += 360.0;
  return value;
}

int dirStepX(Direction d) noexcept {
  return d == Direction::East ? 1 : (d == Direction::West ? -1 : 0);
}

int dirStepZ(Direction d) noexcept {
  return d == Direction::South ? 1 : (d == Direction::North ? -1 : 0);
}

Direction dirClockWise(Direction d) noexcept {
  switch (d) {
  case Direction::North:
    return Direction::East;
  case Direction::East:
    return Direction::South;
  case Direction::South:
    return Direction::West;
  case Direction::West:
    return Direction::North;
  default:
    return d;
  }
}

Direction dirOpposite(Direction d) noexcept {
  switch (d) {
  case Direction::North:
    return Direction::South;
  case Direction::South:
    return Direction::North;
  case Direction::East:
    return Direction::West;
  case Direction::West:
    return Direction::East;
  case Direction::Up:
    return Direction::Down;
  case Direction::Down:
    return Direction::Up;
  }
  return Direction::North;
}

bool dirIsFacingAngle(Direction d, float yAngle) noexcept {
  const float radians = yAngle * static_cast<float>(kPi / 180.0);
  const float dx = -std::sin(radians);
  const float dz = std::cos(radians);
  return static_cast<float>(dirStepX(d)) * dx +
             static_cast<float>(dirStepZ(d)) * dz >
         0.0f;
}

// 26.1 DismountHelper.nonClimbableShape(BlockGetter, BlockPos)
VoxelShape dismountNonClimbableShape(World &world, Pos pos) {
  const BlockState state = world.getBlock(pos);
  if (world.hasBlockTag(state, "minecraft:climbable").value_or(false) ||
      (state.block().isTrapdoor() && openOf(state))) {
    return {};
  }
  return collisionShape(world, pos, state);
}

double voxelShapeMaxYBlocks(const VoxelShape &shape) noexcept {
  if (shape.empty())
    return -std::numeric_limits<double>::infinity();
  double maxY = -std::numeric_limits<double>::infinity();
  for (const ShapeBox &box : shape)
    maxY = std::max(maxY, box.y1 / 16.0);
  return maxY;
}

// 26.1 BlockGetter.getBlockFloorHeight(VoxelShape, Supplier<VoxelShape>)
double dismountBlockFloorHeight(World &world, Pos pos) {
  const VoxelShape blockShape = dismountNonClimbableShape(world, pos);
  if (!blockShape.empty())
    return voxelShapeMaxYBlocks(blockShape);
  const VoxelShape belowShape =
      dismountNonClimbableShape(world, pos.relative(Direction::Down));
  const double belowFloor = voxelShapeMaxYBlocks(belowShape);
  return belowFloor >= 1.0 ? belowFloor - 1.0
                           : -std::numeric_limits<double>::infinity();
}

bool isBlockFloorValid(double floorHeight) noexcept {
  return !std::isinf(floorHeight) && floorHeight < 1.0;
}

// 26.1 DismountHelper.findSafeDismountLocation(EntityType, CollisionGetter, BlockPos, boolean)
std::optional<Vec3> findSafeDismountLocation(const EntityType &type,
                                             World &world, Pos blockPos,
                                             bool checkDangerous) {
  if (!world.isLoaded(blockPos))
    return std::nullopt;
  if (checkDangerous &&
      entityTypeIsBlockDangerous(type, world.getBlock(blockPos))) {
    return std::nullopt;
  }
  const double floorHeight = dismountBlockFloorHeight(world, blockPos);
  if (!isBlockFloorValid(floorHeight))
    return std::nullopt;
  const Pos below = blockPos.relative(Direction::Down);
  if (checkDangerous && floorHeight <= 0.0 &&
      entityTypeIsBlockDangerous(type, world.getBlock(below))) {
    return std::nullopt;
  }
  const Vec3 pos{static_cast<double>(blockPos.x) + 0.5,
                 static_cast<double>(blockPos.y) + floorHeight,
                 static_cast<double>(blockPos.z) + 0.5};
  const Aabb aabb = type.dimensions().makeBoundingBox(pos);
  if (world.hasBlockCollision(aabb))
    return std::nullopt;
  if (type.name == "minecraft:player") {
    const BlockState atPos = world.getBlock(blockPos);
    const BlockState atAbove = world.getBlock(blockPos.relative(Direction::Up));
    if (world.hasBlockTag(atPos, "minecraft:invalid_spawn_inside")
            .value_or(false) ||
        world.hasBlockTag(atAbove, "minecraft:invalid_spawn_inside")
            .value_or(false)) {
      return std::nullopt;
    }
  }
  if (!world.worldBorder().isWithinBounds(aabb)) {
    return std::nullopt;
  }
  return pos;
}

struct StandUpOffset {
  int dx;
  int dz;
};

template <std::size_t N>
std::optional<Vec3>
findStandUpPositionAtOffsets(const EntityType &type, World &world, Pos base,
                             const std::array<StandUpOffset, N> &offsets,
                             bool checkDangerous) {
  for (const StandUpOffset &off : offsets) {
    const Pos candidate{base.x + off.dx, base.y, base.z + off.dz};
    if (auto pos =
            findSafeDismountLocation(type, world, candidate, checkDangerous)) {
      return pos;
    }
  }
  return std::nullopt;
}

} // namespace

// 26.1 BedBlock.findStandUpPosition(EntityType, CollisionGetter, BlockPos, Direction, float)
std::optional<Vec3> findBedStandUpPosition(const EntityType &type, World &world,
                                           Pos pos, Direction forward,
                                           float yaw) {
  if (forward != Direction::North && forward != Direction::South &&
      forward != Direction::East && forward != Direction::West) {
    forward = Direction::North;
  }
  const Direction right = dirClockWise(forward);
  const Direction side =
      dirIsFacingAngle(right, yaw) ? dirOpposite(right) : right;

  const int fx = dirStepX(forward);
  const int fz = dirStepZ(forward);
  const int sx = dirStepX(side);
  const int sz = dirStepZ(side);

  const std::array<StandUpOffset, 10> surroundOffsets{{
      {sx, sz},
      {sx - fx, sz - fz},
      {sx - fx * 2, sz - fz * 2},
      {-fx * 2, -fz * 2},
      {-sx - fx * 2, -sz - fz * 2},
      {-sx - fx, -sz - fz},
      {-sx, -sz},
      {-sx + fx, -sz + fz},
      {fx, fz},
      {sx + fx, sz + fz},
  }};
  const std::array<StandUpOffset, 2> aboveOffsets{{
      {0, 0},
      {-fx, -fz},
  }};

  const bool isBunkBed =
      world.getBlock(pos.relative(Direction::Down)).block().isBed();
  if (isBunkBed) {
    const Pos below = pos.relative(Direction::Down);
    if (auto p = findStandUpPositionAtOffsets(type, world, pos, surroundOffsets,
                                              true)) {
      return p;
    }
    if (auto p = findStandUpPositionAtOffsets(type, world, below,
                                              surroundOffsets, true)) {
      return p;
    }
    if (auto p =
            findStandUpPositionAtOffsets(type, world, pos, aboveOffsets, true)) {
      return p;
    }
    if (auto p = findStandUpPositionAtOffsets(type, world, pos, surroundOffsets,
                                              false)) {
      return p;
    }
    if (auto p = findStandUpPositionAtOffsets(type, world, below,
                                              surroundOffsets, false)) {
      return p;
    }
    return findStandUpPositionAtOffsets(type, world, pos, aboveOffsets, false);
  }

  const std::array<StandUpOffset, 12> allOffsets{{
      surroundOffsets[0], surroundOffsets[1], surroundOffsets[2],
      surroundOffsets[3], surroundOffsets[4], surroundOffsets[5],
      surroundOffsets[6], surroundOffsets[7], surroundOffsets[8],
      surroundOffsets[9], aboveOffsets[0],    aboveOffsets[1],
  }};
  if (auto p =
          findStandUpPositionAtOffsets(type, world, pos, allOffsets, true)) {
    return p;
  }
  return findStandUpPositionAtOffsets(type, world, pos, allOffsets, false);
}

// 26.1 RespawnAnchorBlock.findStandUpPosition(EntityType, CollisionGetter, BlockPos)
std::optional<Vec3> findRespawnAnchorStandUpPosition(const EntityType &type,
                                                     World &world, Pos pos) {
  static constexpr std::array<Pos, 25> kOffsets{{
      {0, 0, -1},  {-1, 0, 0},  {0, 0, 1},   {1, 0, 0},   {-1, 0, -1},
      {1, 0, -1},  {-1, 0, 1},  {1, 0, 1},   {0, -1, -1}, {-1, -1, 0},
      {0, -1, 1},  {1, -1, 0},  {-1, -1, -1},{1, -1, -1}, {-1, -1, 1},
      {1, -1, 1},  {0, 1, -1},  {-1, 1, 0},  {0, 1, 1},   {1, 1, 0},
      {-1, 1, -1}, {1, 1, -1},  {-1, 1, 1},  {1, 1, 1},   {0, 1, 0},
  }};
  for (bool checkDangerous : {true, false}) {
    for (const Pos &off : kOffsets) {
      const Pos candidate{pos.x + off.x, pos.y + off.y, pos.z + off.z};
      if (auto found =
              findSafeDismountLocation(type, world, candidate, checkDangerous)) {
        return found;
      }
    }
  }
  return std::nullopt;
}

void LivingEntity::setPosToBed(Pos bedPos) {
  setPos(static_cast<double>(bedPos.x) + 0.5,
         static_cast<double>(bedPos.y) + 0.6875,
         static_cast<double>(bedPos.z) + 0.5);
}

bool LivingEntity::checkBedExists(const World &world) const {
  // Matches LivingEntity.checkBedExists (LivingEntity.java:3724-3726).
  const auto bed = sleepingPos();
  return bed.has_value() && world.isLoaded(*bed) &&
         world.getBlock(*bed).block().isBed();
}

void LivingEntity::startSleeping(World &world, Pos bedPos) {
  lastWorld_ = &world;
  if (isPassenger())
    stopRiding();
  if (world.isLoaded(bedPos)) {
    const BlockState state = world.getBlock(bedPos);
    if (state.block().isBed() &&
        propertyValue(state, PropertyKind::Occupied, 0) == 0) {
      world.setBlock(bedPos, state.with(PropertyKind::Occupied, std::uint8_t{1}),
                     3);
    }
  }
  setPose(Pose::Sleeping);
  refreshDimensions();
  setPosToBed(bedPos);
  setSleepingPos(bedPos);
  deltaMovement = {};
}

void LivingEntity::stopSleeping(World &world) {
  lastWorld_ = &world;
  if (const auto bedOpt = sleepingPos()) {
    if (world.isLoaded(*bedOpt)) {
      const BlockState state = world.getBlock(*bedOpt);
      if (state.block().isBed()) {
        const Direction facing =
            directionFromString(state.getView("facing", "north"));
        if (propertyValue(state, PropertyKind::Occupied, 0) != 0) {
          world.setBlock(
              *bedOpt, state.with(PropertyKind::Occupied, std::uint8_t{0}), 3);
        }
        const Vec3 standUp =
            findBedStandUpPosition(type(), world, *bedOpt, facing, yaw)
                .value_or(Vec3{static_cast<double>(bedOpt->x) + 0.5,
                               static_cast<double>(bedOpt->y) + 1.1,
                               static_cast<double>(bedOpt->z) + 0.5});
        const Vec3 bedBottomCenter{static_cast<double>(bedOpt->x) + 0.5,
                                   static_cast<double>(bedOpt->y),
                                   static_cast<double>(bedOpt->z) + 0.5};
        const Vec3 lookDir = (bedBottomCenter - standUp).normalize();
        const float newYaw = static_cast<float>(wrapYawDegrees(
            std::atan2(lookDir.z, lookDir.x) * 180.0 / kPi - 90.0));
        setPos(standUp.x, standUp.y, standUp.z);
        yaw = newYaw;
        setYHeadRot(newYaw);
        yBodyRot = newYaw;
        pitch = 0.0f;
      }
    }
  }
  setPose(Pose::Standing);
  refreshDimensions(world);
  setSleepingPos(std::nullopt);
}

void LivingEntity::stopSleeping() {
  if (lastWorld_ != nullptr) {
    stopSleeping(*lastWorld_);
    return;
  }
  setSleepingPos(std::nullopt);
  setPose(Pose::Standing);
  refreshDimensions();
}

void LivingEntity::dismountVehicle(World &world, Entity &vehicle) {
  // Matches LivingEntity.dismountVehicle (LivingEntity.java:2302-2324).
  if (isRemoved())
    return;
  Vec3 teleportTarget = position;
  const BlockState vehicleState = world.getBlock(vehicle.blockPosition());
  const bool inPortal =
      world.hasTag(vehicleState, BlockTag::Portals) ||
      vehicleState.is(Blocks::NETHER_PORTAL) ||
      vehicleState.is(Blocks::END_PORTAL) ||
      vehicleState.is(Blocks::END_GATEWAY);
  if (!vehicle.isRemoved() && !inPortal) {
    teleportTarget = vehicle.getDismountLocationForPassenger(world, *this);
  } else {
    const double maxY = std::max(position.y, vehicle.position.y);
    teleportTarget = {position.x, maxY, position.z};
    const EntityDimensions dims = dimensions();
    const bool isSmall = dims.width <= 4.0f && dims.height <= 4.0f;
    if (isSmall) {
      const double halfHeight = static_cast<double>(dims.height) * 0.5;
      const Vec3 center = teleportTarget + Vec3{0.0, halfHeight, 0.0};
      const Aabb allowed = Aabb::ofSize(
          center, static_cast<double>(dims.width),
          static_cast<double>(dims.height), static_cast<double>(dims.width));
      if (auto free = world.findFreePosition(
              this, allowed, center, static_cast<double>(dims.width),
              static_cast<double>(dims.height),
              static_cast<double>(dims.width))) {
        teleportTarget = *free + Vec3{0.0, -halfHeight, 0.0};
      }
    }
  }
  const Vec3 prevPos = position;
  setPos(teleportTarget);
  world.synchronizeEntityAfterMove(*this, prevPos);
}

void LivingEntity::stopRiding() {
  // Matches LivingEntity.stopRiding (LivingEntity.java:3213-3219).
  std::shared_ptr<Entity> oldVehicle = getVehicle();
  Entity::stopRiding();
  if (oldVehicle && oldVehicle != getVehicle()) {
    World *world = lastWorld_ ? lastWorld_ : oldVehicle->lastWorldPtr();
    if (world != nullptr) {
      dismountVehicle(*world, *oldVehicle);
    }
  }
}

void LivingEntity::tick(World &world) {
  baseTick(world);
  updatingUsingItem(world);
  // Matches LivingEntity.tick (LivingEntity.java:2725-2727).
  if (isSleeping() && !checkBedExists(world))
    stopSleeping(world);
  if (!isRemoved())
    aiStep(world);
  if (currentImpulseContextResetGraceTime_ > 0)
    --currentImpulseContextResetGraceTime_;
  else if (onGround)
    ignoreFallDamageFromCurrentImpulse_ = false;
}

bool LivingEntity::canBeLeashed() const {
  return !isPlayer() && typeName() != "minecraft:armor_stand" &&
         typeName() != "minecraft:ender_dragon" &&
         typeName() != "minecraft:wither" &&
         typeName() != "minecraft:warden";
}

void LivingEntity::tickLeash(World &world) {
  Entity::tickLeash(world);
}

bool LivingEntity::wasRecentlyStabbed(const Entity &target, int allowedTime,
                                        std::int64_t gameTime) const {
  const auto it = recentKineticEnemies_.find(target.id);
  if (it == recentKineticEnemies_.end())
    return false;
  return (gameTime - it->second) < static_cast<std::int64_t>(allowedTime);
}

void LivingEntity::rememberStabbedEntity(const Entity &target,
                                         std::int64_t gameTime) {
  recentKineticEnemies_[target.id] = gameTime;
}

bool LivingEntity::stabAttack(World &world, EquipmentSlot weaponSlot,
                              Entity &target, float baseDamage,
                              bool dealsDamage, bool dealsKnockback,
                              bool dismounts) {
  const ItemStack &weaponItem = getItemBySlot(weaponSlot);
  DamageSource damageSource = DamageSource::fromKind(
      isPlayer() ? DamageKind::PlayerAttack : DamageKind::MobAttack, this,
      this);
  const float postEnchantmentDamage = EnchantmentHelper::modifyDamage(
      weaponItem, target, damageSource, baseDamage);
  const bool dealtDamage =
      dealsDamage && target.hurtServer(world, damageSource, postEnchantmentDamage);
  bool affected = dealsKnockback || dealtDamage;
  if (dealsKnockback) {
    const double kb =
        0.4 + static_cast<double>(
                  EnchantmentHelper::modifyKnockback(weaponItem, 0.0f));
    const double radYaw = static_cast<double>(yaw) * (kPi / 180.0);
    const double sinYaw = std::sin(radYaw);
    const double cosYaw = -std::cos(radYaw);
    if (auto *livingTarget = dynamic_cast<LivingEntity *>(&target)) {
      livingTarget->knockback(world, kb, sinYaw, cosYaw);
    } else {
      target.push(-sinYaw * kb, 0.1, -cosYaw * kb);
    }
  }
  if (dismounts && target.isPassenger()) {
    affected = true;
    target.stopRiding();
  }
  return affected;
}

void LivingEntity::postPiercingAttack(World &world, EquipmentSlot slot) {
  (void)world;
  (void)slot;
}

void LivingEntity::onBelowWorld(World &world) {
  hurtServer(world, DamageSource::fromKind(DamageKind::FellOutOfWorld), 4.0f);
}

void LivingEntity::checkFallDamage(World &world, double ya, bool onGroundNow) {
  if (!isInWater()) {
    updateFluidInteraction(world);
  }
  Entity::checkFallDamage(world, ya, onGroundNow);
  if (onGroundNow) {
    lastClimbablePos_.reset();
  }
}

void LivingEntity::removeFrost() {
  if (auto *speed = attributes_.getInstance(AttributeId::MovementSpeed)) {
    speed->removeModifier("minecraft:powder_snow");
  }
}

void LivingEntity::tryAddFrost(World &world) {
  if (!world.getBlock(getOnPosLegacy(world)).isAir()) {
    if (ticksFrozen() > 0) {
      if (auto *speed = attributes_.getInstance(AttributeId::MovementSpeed)) {
        const float slowAmount = -0.05f * getPercentFrozen();
        speed->addOrUpdateTransientModifier(AttributeModifier{
            "minecraft:powder_snow", static_cast<double>(slowAmount),
            AttributeOp::AddValue, false});
      }
    }
  }
}

void LivingEntity::rideTick(World &world) {
  Entity::rideTick(world);
  resetFallDistance();
}

int LivingEntity::increaseAirSupply(int current) const {
  return std::min(current + 4, maxAirSupply());
}

void LivingEntity::setLastHurtMob(Entity &target) {
  lastHurtMob_ = std::dynamic_pointer_cast<LivingEntity>(target.weak_from_this().lock());
  lastHurtMobTimestamp_ = tickCount;
}

void LivingEntity::baseTick(World &world) {
  lastWorld_ = &world;
  if (firstTick_) {
    if (const auto bedOpt = sleepingPos())
      setPosToBed(*bedOpt);
  }
  Entity::baseTick(world);
  updateLocationEnchantments(world);

  if (isAlive()) {
    if (isInWall(world)) {
      hurtServer(world, DamageSource::fromKind(DamageKind::InWall), 1.0f);
    } else if (isPlayer() &&
               !world.worldBorder().isWithinBounds(boundingBox())) {
      // Matches LivingEntity.baseTick (LivingEntity.java:426-434).
      const WorldBorder &border = world.worldBorder();
      const double dist =
          border.getDistanceToBorder(position) + border.safeZone();
      if (dist < 0.0) {
        const double damagePerBlock = border.damagePerBlock();
        if (damagePerBlock > 0.0) {
          const float dmg = static_cast<float>(
              std::max(1, static_cast<int>(std::floor(-dist * damagePerBlock))));
          hurtServer(world, DamageSource::fromKind(DamageKind::OutOfBorder),
                     dmg);
        }
      }
    }

    const Vec3 eye = eyePosition();
    const Pos eyeBlock{static_cast<int>(std::floor(eye.x)),
                       static_cast<int>(std::floor(eye.y)),
                       static_cast<int>(std::floor(eye.z))};
    const bool inBubbleColumn =
        world.getBlock(eyeBlock).is(Blocks::BUBBLE_COLUMN);
    if (isEyeInWater() && !inBubbleColumn) {
      const bool playerInvulnerable =
          isPlayer() &&
          (static_cast<const ServerPlayer *>(this)->creative ||
           static_cast<const ServerPlayer *>(this)->spectator);
      const bool hasWaterBreathing =
          hasEffect(MobEffectId::WaterBreathing) ||
          hasEffect(MobEffectId::ConduitPower) ||
          hasEffect(MobEffectId::BreathOfTheNautilus);
      const bool canDrown =
          !canBreatheUnderwater() && !hasWaterBreathing && !playerInvulnerable;
      if (canDrown) {
        const double oxygenBonus = attributes_.getValue(AttributeId::OxygenBonus);
        int supply = airSupply();
        if (oxygenBonus <= 0.0 ||
            world.random.nextDouble() < 1.0 / (oxygenBonus + 1.0)) {
          --supply;
        }
        setAirSupply(supply);
        if (supply <= kDrowningDamageIntervalStop) {
          setAirSupply(0);
          world.broadcastEntityEvent(*this, EntityEvent::DrownParticles);
          hurtServer(world, DamageSource::fromKind(DamageKind::Drown), 2.0f);
        }
      } else if (airSupply() < maxAirSupply() &&
                 (!hasEffect(MobEffectId::BreathOfTheNautilus) ||
                  hasEffect(MobEffectId::WaterBreathing) ||
                  hasEffect(MobEffectId::ConduitPower))) {
        // Matches LivingEntity.java:447-449 + MobEffectUtil.java:47-49.
        setAirSupply(increaseAirSupply(airSupply()));
      }
      // Matches LivingEntity.java:451-453.
      if (isPassenger()) {
        if (auto vehicle = getVehicle();
            vehicle && vehicle->dismountsUnderwater()) {
          stopRiding();
        }
      }
    } else if (airSupply() < maxAirSupply()) {
      setAirSupply(increaseAirSupply(airSupply()));
    }
  }

  if (hurtTime > 0)
    --hurtTime;
  if (invulnerableTime > 0 && !isPlayer())
    --invulnerableTime;
  if (isDeadOrDying())
    tickDeath(world);
  if (lastHurtByPlayerMemoryTime_ > 0) {
    --lastHurtByPlayerMemoryTime_;
  } else if (lastHurtByPlayerUuid_) {
    // LivingEntity.baseTick clears the reference one tick after reaching zero.
    lastHurtByPlayerUuid_.reset();
    lastHurtByPlayer_.reset();
  }
  if (auto target = lastHurtMob(); target && !target->isAlive())
    lastHurtMob_.reset();
  if (auto hurtByMob = lastHurtByMob()) {
    const bool wrongWorld =
        (hurtByMob->lastWorldPtr() != nullptr &&
         hurtByMob->lastWorldPtr() != &world) ||
        (hurtByMob->lastWorldPtr() == nullptr && hurtByMob->id > 0 &&
         !world.hasEntityUuid(hurtByMob->uuid));
    if (!hurtByMob->isAlive() || wrongWorld ||
        tickCount - lastHurtByMobTimestamp_ > 100) {
      lastHurtByMob_.reset();
    }
  }

  tickEffects(world);
  // 源码对照 `LivingEntity.tick`：`this.yHeadRotO = this.yHeadRot` 在每刻末尾推进，
  // 供 `getYHeadRot(partialTick)` 插值；服务端清除/同步只需要当前值。
  yHeadRotO = yHeadRot;
  yBodyRotO = yBodyRot;
}

std::shared_ptr<Entity> LivingEntity::lastHurtByPlayer() const {
  if (!lastHurtByPlayerUuid_)
    return {};
  if (auto cached = lastHurtByPlayer_.lock();
      cached && !cached->isRemoved() && cached->uuid == *lastHurtByPlayerUuid_)
    return cached;

  // EntityReference.getPlayer resolves by UUID in any dimension, including
  // after a save/load or a player reconnect with a new runtime entity ID.
  auto *world = lastWorldPtr();
  if (!world || !isRegisteredInWorld())
    return {};
  auto player = world->entitySectionManager().findByUuid(*lastHurtByPlayerUuid_);
  if (!player && world->observers().findEntityInOtherDimensions)
    player = world->observers().findEntityInOtherDimensions(*lastHurtByPlayerUuid_);
  if (!player || !player->isPlayer() || player->isRemoved())
    return {};
  lastHurtByPlayer_ = player;
  return player;
}

void LivingEntity::triggerOnDeathMobEffects(World &world) {
  if (deathEffectsTriggered_)
    return;
  deathEffectsTriggered_ = true;
  // 26.1 LivingEntity.remove(KILLED) dispatches the effects still active
  // at removal, at the final location. Ordinary despawn never enters here.
  if (hasEffect(MobEffectId::Oozing)) {
    const int maxCramming = world.rules.maxEntityCramming;
    int toSpawn = 2;
    if (maxCramming >= 1) {
      int nearbySlimes = 0;
      for (const Entity *other : world.entitiesIn(boundingBox().inflate(2.0))) {
        if (other && other != this && other->typeName() == "minecraft:slime") {
          ++nearbySlimes;
          if (nearbySlimes >= maxCramming)
            break;
        }
      }
      toSpawn = std::clamp(maxCramming - nearbySlimes, 0, 2);
    }
    for (int i = 0; i < toSpawn; ++i) {
      auto spawned = createEntityById(
          world, "minecraft:slime",
          {position.x, position.y + 0.5, position.z}, false);
      if (auto *slime = dynamic_cast<Slime *>(spawned.get())) {
        slime->setSize(2, true);
        slime->yaw = world.random.nextFloat() * 360.0f;
        slime->pitch = 0.0f;
        slime->setYHeadRot(slime->yaw);
        slime->setOldPosAndRot();
#ifdef TUFF_PLUGIN_LOADER
        plugin::spawnFresh(world, spawned, "oozing");
#else
        world.addEntity(std::move(spawned));
#endif
      }
    }
  }
  if (hasEffect(MobEffectId::Weaving) &&
      (isPlayer() || world.rules.mobGriefing)) {
    const int cobwebCount = 2 + getRandom().nextInt(2);
    const Pos origin = blockPosition();
    std::vector<Pos> placed;
    placed.reserve(cobwebCount);
    for (int attempt = 0; attempt < 15 && static_cast<int>(placed.size()) < cobwebCount; ++attempt) {
      const Pos candidate{
          origin.x + getRandom().nextInt(3) - 1,
          origin.y + getRandom().nextInt(3) - 1,
          origin.z + getRandom().nextInt(3) - 1,
      };
      if (std::find(placed.begin(), placed.end(), candidate) != placed.end())
        continue;
      const BlockState state = world.getBlock(candidate);
      if (!state.isAir() && !state.block().metadata().replaceable)
        continue;
      const Pos below = candidate.relative(Direction::Down);
      if (!faceSturdy(world, below, world.getBlock(below), Direction::Up))
        continue;
      placed.push_back(candidate);
    }
    for (const Pos &p : placed) {
      world.setBlock(p, Blocks::COBWEB.defaultState(), 3);
      world.levelEvent(LevelEvents::ANIMATION_SPAWN_COBWEB, p, 0);
    }
  }
  if (hasEffect(MobEffectId::WindCharged)) {
    const float gustStrength = 3.0f + getRandom().nextFloat() * 2.0f;
    world.explodeTriggerBlock(
        this, {position.x, position.y + dimensions().height * 0.5, position.z},
        gustStrength);
  }
  removeAllEffects();
}

void LivingEntity::tickDeath(World &world) {
  if (++deathTime >= 20 && !isRemoved())
    finishDeath(world);
}

void LivingEntity::finishDeath(World &world) {
  world.broadcastEntityEvent(*this, EntityEvent::Poof);
  triggerOnDeathMobEffects(world);
  discard();
}

bool LivingEntity::shouldDropLoot(const World &world) const {
  return !isBaby() && world.rules.mobDrops;
}

std::string LivingEntity::getLootTableId() const {
  // Matches Java 26.1 Mob.readAdditionalSaveData + Mob.getLootTable
  // (Mob.java:412,424-426), ResourceKey.codec (ResourceKey.java:17-19),
  // LootTable.KEY_CODEC (LootTable.java:35), and Identifier.tryParse
  // (Identifier.java:78-100,222-268): validate DeathLootTable as a resource
  // location; invalid syntax falls back to the mob's default loot table, while
  // empty string ("") or "minecraft:empty" remains an explicit empty override.
  if (extraNbt && extraNbt->isCompound()) {
    if (const nbt::Tag *custom = extraNbt->get("DeathLootTable");
        custom && custom->isString()) {
      const std::string_view raw = custom->asStringView();
      auto isValidNamespaceChar = [](char c) noexcept {
        return c == '_' || c == '-' || (c >= 'a' && c <= 'z') ||
               (c >= '0' && c <= '9') || c == '.';
      };
      auto isValidPathChar = [](char c) noexcept {
        return c == '_' || c == '-' || (c >= 'a' && c <= 'z') ||
               (c >= '0' && c <= '9') || c == '/' || c == '.';
      };
      auto isValidNamespace = [&](std::string_view ns) noexcept {
        if (ns == "..")
          return false;
        for (char c : ns)
          if (!isValidNamespaceChar(c))
            return false;
        return true;
      };
      auto isValidPath = [&](std::string_view path) noexcept {
        for (char c : path)
          if (!isValidPathChar(c))
            return false;
        return true;
      };
      const std::size_t sep = raw.find(':');
      if (sep != std::string_view::npos) {
        const std::string_view path = raw.substr(sep + 1);
        if (isValidPath(path)) {
          if (sep == 0)
            return "minecraft:" + std::string(path);
          const std::string_view ns = raw.substr(0, sep);
          if (isValidNamespace(ns))
            return std::string(ns) + ":" + std::string(path);
        }
      } else if (isValidPath(raw)) {
        if (raw.empty())
          return {};
        return "minecraft:" + std::string(raw);
      }
    }
  }
  std::string_view typeId = typeName();
  if (typeId.starts_with("minecraft:"))
    typeId.remove_prefix(10);
  if (typeId.empty())
    return {};
  return "minecraft:entities/" + std::string(typeId);
}

int LivingEntity::getExperienceReward(World &world, Entity *killer) const {
  return EnchantmentHelper::processMobExperience(
      world, killer, *this, getBaseExperienceReward(world));
}

void LivingEntity::dropExperience(World &world, Entity *killer) {
  if (!wasExperienceConsumed() &&
      (isAlwaysExperienceDropper() ||
       (lastHurtByPlayerMemoryTime_ > 0 && shouldDropExperience() &&
        world.rules.mobDrops))) {
    ExperienceOrb::award(world, position, getExperienceReward(world, killer));
  }
}

ItemEntity *LivingEntity::drop(World &world, const ItemStack &stack,
                               bool randomly, bool thrownFromHand) {
  if (stack.empty())
    return nullptr;
  const double yHandPos = eyePosition().y - static_cast<double>(0.3f);
  using worldgen::worldgen_math::minecraftCos;
  using worldgen::worldgen_math::minecraftSin;
  auto &random = getRandom();
  constexpr float fullTurn = static_cast<float>(2.0 * std::numbers::pi);
  Vec3 motion{};
  if (randomly) {
    const float pow = random.nextFloat() * 0.5f;
    const float dir = random.nextFloat() * fullTurn;
    motion = {-minecraftSin(dir) * pow, 0.2f, minecraftCos(dir) * pow};
  } else {
    constexpr float degToRad = static_cast<float>(std::numbers::pi / 180.0);
    const float sinX = minecraftSin(pitch * degToRad);
    const float cosX = minecraftCos(pitch * degToRad);
    const float sinY = minecraftSin(yaw * degToRad);
    const float cosY = minecraftCos(yaw * degToRad);
    // Only the perturbation uses Math.sin/cos (double). Draw in Java order.
    const double dir = random.nextFloat() * fullTurn;
    const float pow2 = 0.02f * random.nextFloat();
    const float first = random.nextFloat();
    const float second = random.nextFloat();
    motion = {-sinY * cosX * 0.3f + std::cos(dir) * pow2,
              -sinX * 0.3f + 0.1f + (first - second) * 0.1f,
              cosY * cosX * 0.3f + std::sin(dir) * pow2};
  }
  auto entity = std::make_shared<ItemEntity>(
      world, Vec3{position.x, yHandPos, position.z}, stack, motion);
  entity->pickupDelay = 40;
  if (thrownFromHand)
    entity->setThrower(this);
  ItemEntity *raw = entity.get();
  if (!world.addEntity(std::move(entity)))
    return nullptr;
#ifdef TUFF_PLUGIN_LOADER
  // Session and menu callers can already have debited the source stack.
  plugin::Action dropped(world, this, TP_DROP);
  if (dropped) {
    dropped.pos = raw->blockPosition();
    dropped.text = raw->item.id();
    dropped.data = typeName();
    dropped.value = raw->item.count;
    dropped.flags = (thrownFromHand ? 1u : 0u) | (randomly ? 2u : 0u);
    dropped.finish(true);
  }
#endif
  if (thrownFromHand) {
    if (auto *player = dynamic_cast<ServerPlayer *>(this);
        player && player->onHandDrop)
      player->onHandDrop(raw->item);
  }
  return raw;
}

void LivingEntity::dropAllDeathLoot(World &world, const DamageSource &source) {
  const bool playerKilled = lastHurtByPlayerMemoryTime_ > 0;
  if (shouldDropLoot(world)) {
#ifdef TUFF_PLUGIN_LOADER
    plugin::DeathLoot loot{world, *this};
    plugin::DeathLoot::Scope lootScope(&loot);
#endif
    dropFromLootTable(world, source, playerKilled);
    dropCustomDeathLoot(world, source, playerKilled);
  }
  // Only Player.dropEquipment destroys cursed items. Mob.dropCustomDeathLoot
  // skips their drops but leaves the items equipped through the death animation.
  if (isPlayer() && !world.rules.keepInventory) {
    for (auto &piece : equipment_) {
      if (EnchantmentHelper::shouldVanishOnDeath(piece))
        piece = {};
    }
  }
  dropEquipment(world);
  dropExperience(world, source.causingEntity);
}

void LivingEntity::dropFromLootTable(World &world, const DamageSource &source,
                                     bool playerKilled) {
  const std::string lootTableId = getLootTableId();
  if (!lootTableId.empty())
    dropFromLootTable(world, source, playerKilled, lootTableId);
  // Matches Java 26.1 Mob.dropFromLootTable (Mob.java:418-421): clear one-shot
  // DeathLootTable override after evaluation.
  if (extraNbt && extraNbt->isCompound())
    extraNbt->erase("DeathLootTable");
}

void LivingEntity::dropFromLootTable(
    World &world, const DamageSource &source, bool playerKilled,
    std::string_view lootTableId,
    const std::function<void(ItemStack)> &dropConsumer) {
  // Matches Java 26.1 LivingEntity.dropFromLootTable (LivingEntity.java:1541-1554):
  // resolve from the world's active loot table registry (honoring datapack
  // overrides) and forward optional DeathLootTableSeed to getRandomItems.
  const LootTable *table = world.lootTables().find(lootTableId);
  if (!table)
    return;

  LootParams params;
  params.world = &world;
  params.origin = position;
  params.thisEntity = this;
  params.damageSource = &source;
  params.attackingEntity = source.causingEntity;
  params.directAttackingEntity = source.directEntity;
  if (playerKilled) {
    auto killer = lastHurtByPlayer();
    if (killer) {
      params.lastDamagePlayer = killer.get();
    } else if (source.causingEntity && source.causingEntity->isPlayer()) {
      params.lastDamagePlayer = source.causingEntity;
    }
    if (auto *killerLiving =
            dynamic_cast<LivingEntity *>(params.lastDamagePlayer)) {
      params.luck = static_cast<float>(
          killerLiving->attributes().getValue(AttributeId::Luck));
    }
  }

  std::int64_t lootTableSeed = 0;
  if (extraNbt && extraNbt->isCompound()) {
    if (const nbt::Tag *seedTag = extraNbt->get("DeathLootTableSeed");
        seedTag && seedTag->isInteger()) {
      lootTableSeed = seedTag->asNumber();
    }
  }

  for (auto &stack : table->getRandomItems(params, lootTableSeed)) {
    if (stack.empty())
      continue;
    if (dropConsumer)
      dropConsumer(std::move(stack));
    else
      spawnAtLocation(world, stack);
  }
}

void LivingEntity::dropFromShearingLootTable(
    World &world, std::string_view lootTableId, const ItemStack &tool,
    const std::function<void(ItemStack)> &dropConsumer) {
  const LootTable *table = world.lootTables().find(lootTableId);
  if (!table)
    return;

  LootParams params;
  params.world = &world;
  params.origin = position;
  params.thisEntity = this;
  params.tool = &tool;

  for (auto &stack : table->getRandomItems(params)) {
    if (stack.empty())
      continue;
    if (dropConsumer)
      dropConsumer(std::move(stack));
    else
      spawnAtLocation(world, stack);
  }
}

void LivingEntity::kill(World &world) {
  // LivingEntity.kill (26.1) uses the normal damage and death pipeline.
  hurtServer(world, DamageSource::fromKind(DamageKind::GenericKill),
             std::numeric_limits<float>::max());
}

void LivingEntity::die(World &world, const DamageSource &source) {
  if (isRemoved() || dead_)
    return;
  if (isSleeping())
    stopSleeping(world);
  stopUsingItem();
  dead_ = true;
#ifdef TUFF_PLUGIN_LOADER
  plugin::Action death(world, this, TP_DEATH);
  if (death) {
    death.text = source.typePath();
    death.data = typeName();
    death.finish(true);
  }
#endif
#ifdef TUFF_CARPET
  // LivingEntity_cleanLogsMixin gates the named mob log on the positive flag.
  if (carpet::cleanLogs && world.rules.showDeathMessages && customName()) {
    std::string name = *customName();
    for (char &c : name)
      if (static_cast<unsigned char>(c) < 32) c = ' ';
    std::clog << "Named entity " << typeName() << " [" << id << "] " << name
              << " died at " << position.x << ' ' << position.y << ' ' << position.z << '\n';
  }
#endif
  if (!isRemoved()) {
    if (auto *creeper = dynamic_cast<Creeper *>(source.causingEntity))
      creeper->onKilledEntity(world, *this, source);
    world.gameEvent(GameEventId::EntityDie, position,
                    GameEventContext::of(this));
    dropAllDeathLoot(world, source);
    world.broadcastEntityEvent(*this, EntityEvent::Death);
  }
  setPose(Pose::Dying);
  // Keep the player respawn path and mobs with custom death sequences intact.
  if (world.immediateMobRemoval && !isRemoved() && dynamic_cast<Mob *>(this) &&
      typeName() != "minecraft:ender_dragon" && typeName() != "minecraft:creaking") {
    finishDeath(world);
  }
}

void LivingEntity::tickEffects(World &world) {
  // Matches LivingEntity.tickEffects (LivingEntity.java:839-856):
  // callbacks such as Wither -> Totem of Undying -> removeAllEffects() can
  // structurally mutate activeEffects_ mid-tick. Track structural mutations via
  // effectsModCount_ and stop the pass cleanly (equivalent to Java catching
  // ConcurrentModificationException) so neither dangling references nor
  // freshly added effects are touched on the same tick.
  std::vector<MobEffectId> keys;
  keys.reserve(activeEffects_.size());
  for (const auto &[id, _] : activeEffects_)
    keys.push_back(id);

  std::vector<MobEffectInstance> pendingAddEffects;
  std::uint64_t expectedMod = effectsModCount_;

  for (MobEffectId id : keys) {
    if (effectsModCount_ != expectedMod)
      break;
    auto it = activeEffects_.find(id);
    if (it == activeEffects_.end())
      continue;

    // Matches MobEffectInstance.tickServer (MobEffectInstance.java:224-226):
    // finite instances with duration <= 0 expire immediately without executing
    // periodic effects.
    if (!it->second.hasRemainingDuration()) {
      activeEffects_.erase(it);
      ++effectsModCount_;
      expectedMod = effectsModCount_;
      removeMobEffectAttributeModifiers(id, attributes_);
      refreshDirtyAttributes();
      updateEffectFlags();
      if (onMobEffectRemoved)
        onMobEffectRemoved(id);
      continue;
    }

    const int duration = it->second.duration;
    const int amplifier = it->second.amplifier;
    // Matches MobEffectInstance.java:228: infinite effects use target.tickCount.
    const int tickDuration =
        it->second.isInfiniteDuration() ? tickCount : duration;
    bool keepEffect = true;

    if (shouldApplyPeriodicEffect(id, tickDuration, amplifier)) {
      if (id == MobEffectId::Regeneration) {
        if (health() < maxHealth())
          heal(1.0f);
      } else if (id == MobEffectId::Poison) {
        if (health() > 1.0f)
          hurtServer(world, DamageSource::fromKind(DamageKind::Magic), 1.0f);
      } else if (id == MobEffectId::Wither) {
        hurtServer(world, DamageSource::fromKind(DamageKind::Wither), 1.0f);
      } else if (id == MobEffectId::Hunger) {
        if (auto *sp = dynamic_cast<ServerPlayer *>(this)) {
          sp->foodData.addExhaustion(0.005f *
                                     static_cast<float>(amplifier + 1));
        }
      } else if (id == MobEffectId::Saturation) {
        if (auto *sp = dynamic_cast<ServerPlayer *>(this)) {
          sp->foodData.add(amplifier + 1,
                           2.0f * static_cast<float>(amplifier + 1));
        }
      } else if (id == MobEffectId::Absorption) {
        if (absorptionAmount_ <= 0.0f)
          keepEffect = false;
      } else if (id == MobEffectId::InstantHealth ||
                 id == MobEffectId::InstantDamage) {
        // Matches HealOrHarmMobEffect.java:17-24.
        const bool isHarm = (id == MobEffectId::InstantDamage);
        const std::uint32_t shift = static_cast<std::uint32_t>(amplifier) & 31u;
        if (isHarm == isInvertedHealAndHarm()) {
          const std::int32_t amount =
              static_cast<std::int32_t>(std::uint32_t{4} << shift);
          heal(static_cast<float>(std::max(amount, 0)));
        } else {
          const std::int32_t amount =
              static_cast<std::int32_t>(std::uint32_t{6} << shift);
          // Matches HealOrHarmMobEffect.java:21 + Player.java:690-704 +
          // LivingEntity.java:1174-1184: pass signed wrapped int32 amount
          // without pre-clamping to 0 so ServerPlayer's `amount == 0.0f` gate
          // does not reject wrapped negative values before LivingEntity clamps.
          hurtServer(world, DamageSource::fromKind(DamageKind::Magic),
                     static_cast<float>(amount));
        }
      } else if (id == MobEffectId::BadOmen) {
        if (auto *sp = dynamic_cast<ServerPlayer *>(this)) {
          if (!sp->isSpectator() && world.difficulty != Difficulty::Peaceful &&
              world.isVillage(sp->blockPosition())) {
            Raid *raid = world.getRaidAt(sp->blockPosition());
            if (!raid || raid->raidOmenLevel() < raid->getMaxRaidOmenLevel()) {
              pendingAddEffects.push_back(MobEffectInstance{
                  MobEffectId::RaidOmen, 600, amplifier});
              sp->setRaidOmenPosition(sp->blockPosition());
              keepEffect = false;
            }
          }
        }
      } else if (id == MobEffectId::RaidOmen) {
        // RaidOmenMobEffect.shouldApplyEffectTickThisTick gates this branch on tickDuration == 1.
        if (tickDuration == 1) {
          if (auto *sp = dynamic_cast<ServerPlayer *>(this)) {
            if (!sp->isSpectator()) {
              if (const auto pos = sp->raidOmenPosition(); pos.has_value()) {
                world.raids().createOrExtendRaid(world, *sp, *pos);
                sp->clearRaidOmenPosition();
                keepEffect = false;
              }
            }
          }
        }
      } else if (id == MobEffectId::TrialOmen) {
        // TODO: TrialOmen trial spawner trigger not modeled.
      }
    }

    if (effectsModCount_ != expectedMod)
      break;

    it = activeEffects_.find(id);
    if (it == activeEffects_.end())
      continue;

    const bool forceErase = !keepEffect;
    bool expiredNow = false;
    if (keepEffect) {
      const int remaining = it->second.tickDownDuration();
      if (!it->second.isInfiniteDuration() && remaining <= 0)
        expiredNow = true;
    }

    if (forceErase || expiredNow) {
      if (!forceErase && it->second.hiddenEffect &&
          it->second.hiddenEffect->hasRemainingDuration()) {
        auto next = std::move(*it->second.hiddenEffect);
        it->second = std::move(next);
        removeMobEffectAttributeModifiers(id, attributes_);
        addMobEffectAttributeModifiers(id, attributes_, it->second.amplifier);
        refreshDirtyAttributes();
        updateEffectFlags();
        if (onMobEffectAdded) {
          if (const MobEffectInstance *cur = getEffect(id))
            onMobEffectAdded(*cur);
        }
      } else {
        activeEffects_.erase(it);
        ++effectsModCount_;
        expectedMod = effectsModCount_;
        removeMobEffectAttributeModifiers(id, attributes_);
        refreshDirtyAttributes();
        updateEffectFlags();
        if (onMobEffectRemoved)
          onMobEffectRemoved(id);
      }
    }
  }

  for (MobEffectInstance &next : pendingAddEffects) {
    addEffect(std::move(next), this);
  }
}

void LivingEntity::refreshDirtyAttributes() {
  for (AttributeId id : attributes_.takeUpdateDirtyIds())
    onAttributeUpdated(id);
}

void LivingEntity::onAttributeUpdated(AttributeId id) {
  if (id == AttributeId::MaxHealth && health() > maxHealth())
    setHealth(maxHealth());
  else if (id == AttributeId::MaxAbsorption &&
           absorptionAmount() > maxAbsorption())
    setAbsorptionAmount(maxAbsorption());
  else if (id == AttributeId::Scale)
    refreshDimensions();
  else if (id == AttributeId::FollowRange || id == AttributeId::TemptRange) {
    if (auto *mob = dynamic_cast<Mob *>(this); mob && mob->isAiInitialized())
      mob->navigation().updatePathfinderMaxVisitedNodes();
  }
}

void LivingEntity::aiStep(World &world) {
  lastWorld_ = &world;
  if (noJumpDelay > 0)
    --noJumpDelay;

  sim::living::trimMotion(deltaMovement, isPlayer());

  // LivingEntity.aiStep applies friction to the previous inputs. MoveControl
  // then supplies this tick's undamped navigation input during serverAiStep.
  xxa *= 0.98f;
  zza *= 0.98f;
  if (!isAlive()) {
    jumping = false;
    xxa = 0.0f;
    zza = 0.0f;
  } else if (isEffectiveAi()) {
    // TODO(S-5): Stage E-5 Mob::serverAiStep (GoalSelector / Brain / PathNavigation)。
    // 26.1 `LivingEntity.aiStep` 只在 `isEffectiveAi()` 为真时推进服务端 AI；
    // `Mob` 在 `NoAI` 时覆盖该判定为假，因此这里必须保留门控。
    serverAiStep(world);
  }

  if (jumping && isAffectedByFluids()) {
    const double fluidH = isInLava() ? fluidHeight(true) : fluidHeight(false);
    const bool inWaterWithH = isInWater() && fluidH > 0.0;
    const double threshold = getFluidJumpThreshold();
    if (inWaterWithH && (!onGround || fluidH > threshold)) {
      jumpInLiquid(true);
    } else if (isInLava() && (!onGround || fluidH > threshold)) {
      jumpInLiquid(false);
    } else if ((onGround || (inWaterWithH && fluidH <= threshold)) &&
               noJumpDelay == 0) {
      jumpFromGround(world);
      noJumpDelay = 10;
    }
  } else {
    noJumpDelay = 0;
  }

  const Vec3 travelInput{static_cast<double>(xxa), static_cast<double>(yya),
                         static_cast<double>(zza)};
  if (hasEffect(MobEffectId::SlowFalling) ||
      hasEffect(MobEffectId::Levitation)) {
    resetFallDistance();
  }
  const Aabb beforeTravelBox = boundingBox();
  if (isPassenger()) {
    // Wait for vehicle positioning in World::tick.
  } else if (isEffectiveAi()) {
    // Matches LivingEntity.java:3057-3061: NoAI mobs skip travel().
    travel(world, travelInput);
  }

  applyEffectsFromBlocks(world);
  if (!isInPowderSnow || !canFreeze())
    setTicksFrozen(std::max(0, ticksFrozen() - 2));
  removeFrost();
  tryAddFrost(world);
  if (tickCount % 40 == 0 && isFullyFrozen() && canFreeze())
    hurtServer(world, DamageSource::fromKind(DamageKind::Freeze), 1.0f);
  if (autoSpinAttackTicks_ > 0) {
    --autoSpinAttackTicks_;
    checkAutoSpinAttack(world, beforeTravelBox, boundingBox());
  }
  pushEntities(world);
  if (isSensitiveToWater()) {
    const Pos feet = blockPosition();
    const Pos top{static_cast<int>(std::floor(position.x)),
                  static_cast<int>(std::floor(boundingBox().maxY)),
                  static_cast<int>(std::floor(position.z))};
    if (isInWater() || world.isRainingAt(feet) || world.isRainingAt(top)) {
      hurtServer(world, DamageSource::fromKind(DamageKind::Drown), 1.0f);
    }
  }
}

bool LivingEntity::onClimbable(World &world) {
  if (isSpectator())
    return false;
  const Pos blockPos{static_cast<int>(std::floor(position.x)),
                     static_cast<int>(std::floor(position.y)),
                     static_cast<int>(std::floor(position.z))};
  const BlockState state = world.getBlock(blockPos);
  if (world.hasTag(state, BlockTag::Climbable) ||
      trapdoorUsableAsLadder(world, blockPos, state)) {
    lastClimbablePos_ = blockPos;
    return true;
  }
  return false;
}

bool LivingEntity::onClimbableCached(World &world) {
  if (canClimbWithoutClimbableBlocks())
    return onClimbable(world);
  if (!world.anyClimbableBlockPossible() || isSpectator())
    return false;
  const Pos blockPos{static_cast<int>(std::floor(position.x)),
                     static_cast<int>(std::floor(position.y)),
                     static_cast<int>(std::floor(position.z))};
  const std::uint64_t rev = world.climbableBlockRevision();
  if (cachedClimbableRev_ == rev && cachedClimbablePos_ == blockPos) {
    if (!cachedOnClimbable_)
      return false;
    lastClimbablePos_ = blockPos;
    return true;
  }
  const bool result = onClimbable(world);
  cachedClimbableRev_ = rev;
  cachedClimbablePos_ = blockPos;
  cachedOnClimbable_ = result;
  return result;
}

bool LivingEntity::hasLineOfSight(World &world, const Entity &target) const {
  // 源码对照 `LivingEntity.hasLineOfSight`（LivingEntity.java:3257-3274）：
  // 跨维度或已移除目标无视线；距离 > 128 格直接返回 false；否则执行 COLLIDER / Fluid.NONE 射线裁剪。
  if (target.isRemoved())
    return false;
  if (lastWorld_ != nullptr && lastWorld_ != &world)
    return false;
  if (const World *targetWorld = target.lastWorldPtr();
      targetWorld != nullptr && targetWorld != &world) {
    return false;
  }
  if (target.lastWorldPtr() == nullptr && target.id > 0 &&
      !world.hasEntityUuid(target.uuid)) {
    return false;
  }
  const Vec3 from = eyePosition();
  const Vec3 to = target.eyePosition();
  const double rawX = to.x - from.x;
  const double rawY = to.y - from.y;
  const double rawZ = to.z - from.z;
  if (rawX * rawX + rawY * rawY + rawZ * rawZ > 128.0 * 128.0) {
    return false;
  }

  // Same-block empty-collision fast path matching World::clipBlock's +/-1e-7
  // endpoint nudge and DDA cell-boundary semantics.
  const double fromX = from.x - rawX * 1.0e-7;
  const double fromY = from.y - rawY * 1.0e-7;
  const double fromZ = from.z - rawZ * 1.0e-7;
  const double toX = to.x + rawX * 1.0e-7;
  const double toY = to.y + rawY * 1.0e-7;
  const double toZ = to.z + rawZ * 1.0e-7;
  const int fx = static_cast<int>(std::floor(fromX));
  const int fy = static_cast<int>(std::floor(fromY));
  const int fz = static_cast<int>(std::floor(fromZ));
  if (fx == static_cast<int>(std::floor(toX)) &&
      fy == static_cast<int>(std::floor(toY)) &&
      fz == static_cast<int>(std::floor(toZ))) {
    const auto staysInCell = [](double f, double t) noexcept {
      const double d = t - f;
      if (d == 0.0)
        return true;
      const double frac = f - std::floor(f);
      const int step = d > 0.0 ? 1 : -1;
      const double delta = step / d;
      const double next = delta * (step > 0 ? 1.0 - frac : frac);
      return next > 1.0;
    };
    if (staysInCell(fromX, toX) && staysInCell(fromY, toY) &&
        staysInCell(fromZ, toZ)) {
      const BlockState state = world.getBlock(Pos{fx, fy, fz});
      if (state.isAir() ||
          (!state.is(Blocks::MOVING_PISTON) && collisionShape(state).empty())) {
        return true;
      }
    }
  }

  return !world.clip(from, to);
}

bool LivingEntity::canAttack(World &world, const LivingEntity &target) const {
  if (target.isRemoved())
    return false;
  if (const World *targetWorld = target.lastWorldPtr();
      targetWorld != nullptr && targetWorld != &world) {
    return false;
  }
  if (target.lastWorldPtr() == nullptr && target.id > 0 &&
      !world.hasEntityUuid(target.uuid)) {
    return false;
  }
  if (target.isPlayer() && world.difficulty == Difficulty::Peaceful)
    return false;
  return target.canBeSeenAsEnemy();
}

double LivingEntity::getEffectiveGravity() const {
  if (isNoGravity())
    return 0.0;
  return sim::living::gravity(
      attributes_.getValue(AttributeId::Gravity), false,
      deltaMovement.y <= 0.0 && hasEffect(MobEffectId::SlowFalling));
}

void LivingEntity::moveRelative(float amount, Vec3 input) {
  const double lenSqr = input.lengthSqr();
  if (lenSqr < 1.0e-7)
    return;
  const Vec3 normalized =
      lenSqr > 1.0 ? input * (1.0 / std::sqrt(lenSqr)) : input;
  const Vec3 scaled = normalized * static_cast<double>(amount);
  const float rad = yaw * static_cast<float>(kPi / 180.0);
  const double sinYaw = worldgen::worldgen_math::minecraftSin(rad);
  const double cosYaw = worldgen::worldgen_math::minecraftCos(rad);
  deltaMovement.x += scaled.x * cosYaw - scaled.z * sinYaw;
  deltaMovement.y += scaled.y;
  deltaMovement.z += scaled.z * cosYaw + scaled.x * sinYaw;
}

Vec3 LivingEntity::handleOnClimbable(World &world, Vec3 delta) {
  if (!onClimbable(world))
    return delta;
  resetFallDistance();
  const double x = std::clamp(delta.x, -kClimbingMaxHoriz, kClimbingMaxHoriz);
  const double z = std::clamp(delta.z, -kClimbingMaxHoriz, kClimbingMaxHoriz);
  double y = std::max(delta.y, kClimbingMinVert);
  const Pos blockPos{static_cast<int>(std::floor(position.x)),
                     static_cast<int>(std::floor(position.y)),
                     static_cast<int>(std::floor(position.z))};
  if (y < 0.0 && !world.getBlock(blockPos).is(Blocks::SCAFFOLDING) &&
      isShiftKeyDown() && isPlayer()) {
    y = 0.0;
  }
  return {x, y, z};
}

Vec3 LivingEntity::getFluidFallingAdjustedMovement(double baseGravity,
                                                   bool isFalling,
                                                   Vec3 movement) const {
  return sim::living::sink(movement, baseGravity, isFalling, isSprinting());
}

float LivingEntity::getJumpPower(World &world, float multiplier) const {
  // Matches LivingEntity.getJumpPower (LivingEntity.java:2335-2341):
  // block jump factor scales base JumpStrength BEFORE adding Jump Boost.
  const float strength =
      static_cast<float>(attributes_.getValue(AttributeId::JumpStrength));
  const float factor = getBlockJumpFactor(world);
  const auto *boost = getEffect(MobEffectId::JumpBoost);
  return sim::living::jumpPower(
      strength, multiplier, factor, boost ? 0.1f * (boost->amplifier + 1) : 0.0f);
}

void LivingEntity::jumpFromGround(World &world) {
  const float jumpPower = getJumpPower(world, 1.0f);
  if (jumpPower <= 1.0e-5f)
    return;
  deltaMovement = {deltaMovement.x,
                   std::max(static_cast<double>(jumpPower), deltaMovement.y),
                   deltaMovement.z};
  if (isSprinting()) {
    const float rad = yaw * static_cast<float>(kPi / 180.0);
    deltaMovement.x += -worldgen::worldgen_math::minecraftSin(rad) * 0.2;
    deltaMovement.z += worldgen::worldgen_math::minecraftCos(rad) * 0.2;
  }
}

void LivingEntity::jumpInLiquid(bool isWater) {
  (void)isWater;
  deltaMovement.y += 0.03999999910593033;
}

void LivingEntity::jumpOutOfFluid(World &world, double oldY) {
  // Matches LivingEntity.jumpOutOfFluid (LivingEntity.java:2506-2511).
  sim::living::jumpOutOfFluid(
      deltaMovement, horizontalCollision, position.y, oldY,
      [&](double x, double y, double z) { return isFree(world, x, y, z); });
}

void LivingEntity::travel(World &world, Vec3 input) {
  if (isAffectedByFluids() && (isInWater() || isInLava()))
    travelInFluid(world, input);
  else if (isFallFlying())
    travelFallFlying(world, input);
  else
    travelInAir(world, input);
}

void LivingEntity::travelFallFlying(World &world, Vec3 input) {
  // Matches LivingEntity.travelFallFlying (LivingEntity.java:2520-2534).
  if (onClimbable(world)) {
    travelInAir(world, input);
    stopFallFlying(world);
    return;
  }
  const Vec3 lastMovement = deltaMovement;
  const double lastSpeed = lastMovement.horizontalDistance();
  deltaMovement = updateFallFlyingMovement(lastMovement);
  move(world, MoverType::Self, deltaMovement);
  const double newSpeed = deltaMovement.horizontalDistance();
  handleFallFlyingCollisions(world, lastSpeed, newSpeed);
}

Vec3 LivingEntity::updateFallFlyingMovement(Vec3 movement) const {
  // Matches LivingEntity.updateFallFlyingMovement (LivingEntity.java:2541-2566).
  const Vec3 lookAngle = getLookAngle();
  const float leanAngle = pitch * static_cast<float>(kPi / 180.0);
  const double lookHorLength =
      std::sqrt(lookAngle.x * lookAngle.x + lookAngle.z * lookAngle.z);
  const double moveHorLength = movement.horizontalDistance();
  const double gravity = getEffectiveGravity();
  const double cosLean = std::cos(static_cast<double>(leanAngle));
  const double liftForce = cosLean * cosLean;
  movement = movement + Vec3{0.0, gravity * (-1.0 + liftForce * 0.75), 0.0};
  if (movement.y < 0.0 && lookHorLength > 0.0) {
    const double convert = movement.y * -0.1 * liftForce;
    movement = movement + Vec3{lookAngle.x * convert / lookHorLength, convert,
                               lookAngle.z * convert / lookHorLength};
  }
  if (leanAngle < 0.0f && lookHorLength > 0.0) {
    const double convert =
        moveHorLength * static_cast<double>(-std::sin(leanAngle)) * 0.04;
    movement = movement + Vec3{-lookAngle.x * convert / lookHorLength,
                               convert * 3.2,
                               -lookAngle.z * convert / lookHorLength};
  }
  if (lookHorLength > 0.0) {
    movement =
        movement +
        Vec3{(lookAngle.x / lookHorLength * moveHorLength - movement.x) * 0.1,
             0.0,
             (lookAngle.z / lookHorLength * moveHorLength - movement.z) * 0.1};
  }
  return movement.multiply(static_cast<double>(0.99f),
                           static_cast<double>(0.98f),
                           static_cast<double>(0.99f));
}

void LivingEntity::handleFallFlyingCollisions(World &world,
                                              double moveHorLength,
                                              double newMoveHorLength) {
  // Matches LivingEntity.handleFallFlyingCollisions (LivingEntity.java:2568-2577).
  if (horizontalCollision) {
    const double diff = moveHorLength - newMoveHorLength;
    const float dmg = static_cast<float>(diff * 10.0 - 3.0);
    if (dmg > 0.0f) {
      hurtServer(world, DamageSource::fromKind(DamageKind::FlyIntoWall), dmg);
    }
  }
}

void LivingEntity::travelInAir(World &world, Vec3 input) {
  const Pos posBelow = getBlockPosBelowThatAffectsMyMovement(world);
  const float blockFriction =
      onGround ? world.getBlock(posBelow).block().metadata().friction : 1.0f;
  const auto travel = sim::living::air(onGround, blockFriction, speed_);
  moveRelative(travel.acceleration, input);
  deltaMovement = handleOnClimbable(world, deltaMovement);
  move(world, MoverType::Self, deltaMovement);

  Vec3 moved = deltaMovement;
  if ((horizontalCollision || jumping) &&
      (onClimbable(world) || isInPowderSnow || wasInPowderSnow)) {
    moved = {moved.x, 0.2, moved.z};
  }

  const auto *levitation = getEffect(MobEffectId::Levitation);
  deltaMovement = travel.finish(moved, levitation ? 0.0 : getEffectiveGravity(),
                                levitation ? levitation->amplifier + 1 : 0);
}

void LivingEntity::travelInFluid(World &world, Vec3 input) {
  const bool isFalling = deltaMovement.y <= 0.0;
  const double oldY = position.y;
  const double baseGravity = getEffectiveGravity();
  if (isInWater())
    travelInWater(world, input, baseGravity, isFalling, oldY);
  else
    travelInLava(world, input, baseGravity, isFalling, oldY);
}

void LivingEntity::travelInWater(World &world, Vec3 input, double baseGravity,
                                 bool isFalling, double oldY) {
  const auto travel = sim::living::water(
      onGround, speed_,
      static_cast<float>(attributes_.getValue(AttributeId::WaterMovementEfficiency)),
      isSprinting(), getWaterSlowDown(), hasEffect(MobEffectId::DolphinsGrace));
  moveRelative(travel.acceleration, input);
  move(world, MoverType::Self, deltaMovement);
  Vec3 moved = deltaMovement;
  if (horizontalCollision && onClimbable(world))
    moved = {moved.x, 0.2, moved.z};
  deltaMovement = travel.finish(moved, baseGravity, isFalling, isSprinting());
  jumpOutOfFluid(world, oldY);
}

void LivingEntity::travelInLava(World &world, Vec3 input, double baseGravity,
                                bool isFalling, double oldY) {
  moveRelative(0.02f, input);
  move(world, MoverType::Self, deltaMovement);
  deltaMovement = sim::living::finishLava(
      deltaMovement, baseGravity, isFalling, isSprinting(),
      fluidHeight(true) <= getFluidJumpThreshold());
  jumpOutOfFluid(world, oldY);
}

void LivingEntity::pushEntities(World &world) {
  if (!isPushable())
    return;
  const bool applyPush = !noPhysics;
  const bool selfCanReceivePush = applyPush && !isVehicle();
  const bool selfPassenger = applyPush && isPassenger();
  const Entity *const selfRoot = selfPassenger ? &getRootVehicle() : this;
  double selfAccX = 0.0;
  double selfAccZ = 0.0;
  bool anySelfPush = false;
  world.pushLivingEntities(
      *this, boundingBox(), applyPush, selfCanReceivePush, selfPassenger,
      selfRoot, position.x, position.z, selfAccX, selfAccZ, anySelfPush);
  if (anySelfPush && !isVehicle() && isPushable())
    push(selfAccX, 0.0, selfAccZ);
}

void LivingEntity::doPush(Entity &other) {
  if (isPassengerOfSameVehicle(other) || noPhysics || other.noPhysics)
    return;
  double dx = other.position.x - position.x;
  double dz = other.position.z - position.z;
  double distMax = std::max(std::abs(dx), std::abs(dz));
  if (distMax < 0.01)
    return;
  distMax = std::sqrt(distMax);
  dx /= distMax;
  dz /= distMax;
  double inv = 1.0 / distMax;
  if (inv > 1.0)
    inv = 1.0;
  dx *= inv * 0.05;
  dz *= inv * 0.05;
  if (!isVehicle() && isPushable())
    push(-dx, 0.0, -dz);
  if (!other.isVehicle() && other.isPushable())
    other.push(dx, 0.0, dz);
}

void LivingEntity::blockedByItem(World &world, LivingEntity &defender) {
  // Matches LivingEntity.java:1364-1366: knockback applies to defender.
  defender.knockback(world, 0.5, defender.position.x - position.x,
                     defender.position.z - position.z);
}

bool LivingEntity::hurt(World &world, DamageKind kind, float amount) {
  return hurtServer(world, DamageSource::fromKind(kind), amount);
}

bool LivingEntity::hurtServer(World &world, const DamageSource &source,
                              float damage) {
  if (lastWorld_ != nullptr && lastWorld_ != &world)
    return false;
  if (lastWorld_ == nullptr && id > 0 && !world.hasEntityUuid(uuid))
    return false;
  if (lastWorld_ == nullptr)
    lastWorld_ = &world;
  // Matches Entity.isInvulnerableToBase (Entity.java:2951-2956) and
  // LivingEntity.hurtServer (LivingEntity.java:1166-1172).
  const bool creativeAttacker =
      source.isCreativePlayer ||
      (source.causingEntity != nullptr && source.causingEntity->isPlayer() &&
       static_cast<const ServerPlayer *>(source.causingEntity)->creative);
  if (isRemoved() ||
      (isInvulnerable() && !source.bypassesInvulnerability &&
       !creativeAttacker) ||
      (source.isFire && fireImmune()) ||
      (source.isFall &&
       tagBundle().hasTag(typeName(), EntityTypeTag::FallDamageImmune))) {
    return false;
  }
  if (isDeadOrDying())
    return false;
  if (source.isFire && hasEffect(MobEffectId::FireResistance))
    return false;
#ifdef TUFF_PLUGIN_LOADER
  plugin::Action hit(world, this, TP_DAMAGE);
  if (hit) {
    hit.text = source.typePath();
    hit.data = typeName();
    if (!plugin::allowDamage(hit, damage))
      return false;
  }
  const auto healthBefore = health();
#endif

  if (isSleeping())
    stopSleeping(world);

  // LivingEntity.hurtServer resets this before shield and cooldown checks.
  noActionTime = 0;
  if (damage < 0.0f)
    damage = 0.0f;
  if ((source.isFreezing || source.kind == DamageKind::Freeze) &&
      isFreezeHurtsExtraType()) {
    damage *= 5.0f;
  }

  float blocked = applyItemBlocking(world, source, damage);
  if (blocked <= 0.0f && isBlocking() && damage > 0.0f) {
    const std::optional<ResolvedBlocksAttacks> ba =
        resolveBlocksAttacks(useItem_);
    if (ba.has_value() && !ba->isBypassed(source)) {
      bool pierced = false;
      if (source.isProjectile && source.directEntity) {
        if (const auto *arrow =
                dynamic_cast<const AbstractArrow *>(source.directEntity);
            arrow && arrow->pierceLevel() > 0) {
          pierced = true;
        }
      }
      if (!pierced) {
        std::optional<Vec3> srcPos = source.sourcePosition;
        if (!srcPos && source.directEntity)
          srcPos = source.directEntity->position;
        else if (!srcPos && source.causingEntity)
          srcPos = source.causingEntity->position;

        // Matches LivingEntity.applyItemBlocking (LivingEntity.java:1302-1311):
        // horizontal offset of zero length normalizes to (0, 0) -> dot = 0 ->
        // angle = PI / 2 (90 deg), which is <= default 90 deg blocking angle.
        double angle = static_cast<double>(static_cast<float>(kPi));
        if (srcPos.has_value()) {
          const double dx = srcPos->x - position.x;
          const double dz = srcPos->z - position.z;
          const double horizLen = std::hypot(dx, dz);
          double vx = 0.0;
          double vz = 0.0;
          if (horizLen >= 1.0e-5) {
            vx = dx / horizLen;
            vz = dz / horizLen;
          }
          const double rad = static_cast<double>(getYHeadRot()) * (kPi / 180.0);
          const double lookX = -std::sin(rad);
          const double lookZ = std::cos(rad);
          const double dot = std::clamp(vx * lookX + vz * lookZ, -1.0, 1.0);
          angle = std::acos(dot);
        }

        blocked = ba->resolveBlockedDamage(source, damage, angle);
        if (blocked > 0.0f) {
          auto *sp = dynamic_cast<ServerPlayer *>(this);
          const bool creative = sp ? sp->creative : false;
          bool broken = false;
          ItemStack shield = getItemBySlot(usedItemHand_);
          const int itemDmg = isPlayer() ? ba->computeItemDamage(blocked) : 0;
          if (itemDmg > 0 && !shield.empty()) {
            const int safeItemDmg =
                shield.isDamageableItem()
                    ? std::min(itemDmg,
                               std::numeric_limits<int>::max() -
                                   std::max(0, shield.damageValue()))
                    : itemDmg;
            broken = shield.hurtAndBreak(safeItemDmg, creative, &world.random);
            setItemSlot(usedItemHand_, shield);
            if (broken) {
              broadcastBreakEvent(world, usedItemHand_);
              stopUsingItem();
            } else if (isUsingItem()) {
              useItem_ = shield;
            }
          }
          const std::string &soundId =
              broken ? (!ba->disableSound.empty() ? ba->disableSound
                                                  : ba->blockSound)
                     : ba->blockSound;
          if (!soundId.empty()) {
            world.playSound(soundId, SoundSource::Players, position,
                            broken ? 0.8f : 1.0f,
                            0.8f + world.random.nextFloat() * 0.4f);
          }

          if (!source.isProjectile && source.directEntity &&
              source.directEntity->isLiving()) {
            auto *attacker = static_cast<LivingEntity *>(source.directEntity);
            attacker->blockedByItem(world, *this);
            const ItemStack &weapon =
                attacker->getItemBySlot(EquipmentSlot::MainHand);
            float disableSeconds = attacker->getSecondsToDisableBlocking();
            // The use stack is stored by value. Check its hand and contents
            // to mirror Java's active-item identity check.
            if (disableSeconds <= 0.0f && !attacker->isSpectator() &&
                !(attacker->isPlayer() && attacker->isAutoSpinAttack() &&
                  !attacker->autoSpinAttackItemStack_.empty()) &&
                (!attacker->isUsingItem() ||
                 (attacker->usedItemHand_ == EquipmentSlot::MainHand &&
                  attacker->useItem_.isSameItemSameComponents(weapon)))) {
              disableSeconds = weaponDisableBlockingSeconds(weapon);
            }
            const float scaledDisableSeconds =
                disableSeconds * ba->disableCooldownScale;
            const int cooldownTicks =
                scaledDisableSeconds > 0.0f
                    ? javaRoundToInt(scaledDisableSeconds * 20.0f)
                    : 0;
            if (cooldownTicks > 0) {
              if (sp) {
                if (!shield.empty())
                  sp->cooldowns.addCooldown(shield, cooldownTicks);
                else
                  sp->cooldowns.addCooldown("minecraft:shield", cooldownTicks);
              }
              stopUsingItem();
              if (!broken && !ba->disableSound.empty()) {
                world.playSound(ba->disableSound, SoundSource::Players, position,
                                0.8f, 0.8f + world.random.nextFloat() * 0.4f);
              }
            }
          }
        }
      }
    }
  }
  damage -= blocked;
  const bool wasBlocked = blocked > 0.0f;

  if (source.damagesHelmet && !getItemBySlot(EquipmentSlot::Head).empty()) {
    hurtHelmet(source, damage);
    damage *= 0.75f;
  }

  bool tookFullDamage = true;
  if (static_cast<float>(invulnerableTime) > 10.0f && !source.bypassesCooldown) {
    if (damage <= lastHurt) {
#ifdef TUFF_PLUGIN_LOADER
      hit.value = 0;
      hit.finish(false);
#endif
      return false;
    }
    actuallyHurt(world, source, damage - lastHurt);
    lastHurt = damage;
    tookFullDamage = false;
  } else {
    lastHurt = damage;
    invulnerableTime = kInvulnerableDuration;
    actuallyHurt(world, source, damage);
    hurtDuration = 10;
    hurtTime = hurtDuration;
  }

#ifdef TUFF_PLUGIN_LOADER
  // Snapshot health loss before post-attack effects, totem and death.
  if (hit) {
    hit.value = healthBefore - health();
    hit.finish(!wasBlocked || damage > 0.0f);
  }
#endif
  if (source.causingEntity) {
    // LivingEntity.resolvePlayerResponsibleForDamage. A tamed wolf gives
    // its owner kill credit even if that player cannot currently be resolved.
    if (source.causingEntity->isPlayer()) {
      lastHurtByPlayerUuid_ = source.causingEntity->uuid;
      lastHurtByPlayer_ = source.causingEntity->weak_from_this();
      lastHurtByPlayerMemoryTime_ = 100;
    } else if (const auto *wolf = dynamic_cast<const Wolf *>(source.causingEntity);
               wolf && wolf->isTame()) {
      lastHurtByPlayerUuid_ = wolf->ownerUuid();
      lastHurtByPlayer_.reset();
      lastHurtByPlayerMemoryTime_ = lastHurtByPlayerUuid_ ? 100 : 0;
    }
    // NO_ANGER and NO_ANGER_FROM_WIND_CHARGE affect retaliation only.
    const auto type = source.typePath();
    if (source.causingEntity->isLiving() && type != "mob_attack_no_aggro" &&
        !(type == "wind_charge" && tagBundle().hasTag(
            typeName(), EntityTypeTag::NoAngerFromWindCharge))) {
      if (auto attacker = std::dynamic_pointer_cast<LivingEntity>(
              source.causingEntity->weak_from_this().lock())) {
        setLastHurtByMob(attacker);
      }
    }
  }

  if (tookFullDamage) {
    // LivingEntity.hurtServer: independent of knockback, before death or
    // teleport. Blocked hits use the blocking item's feedback instead.
    if (!wasBlocked && world.observers().damageEventObserver)
      world.observers().damageEventObserver(id, source);
    if (!source.noImpact && (!wasBlocked || damage > 0.0f))
      hurtMarked = true;

    if (!source.noKnockback) {
      double xd = 0.0;
      double zd = 0.0;
      // Matches LivingEntity.java:1234-1241 + Projectile.java:380-384 +
      // FireworkRocketEntity.java:318-322: honor virtual knockback direction
      // directly even when (0, 0) so purely vertical projectiles fall into
      // LivingEntity::knockback's random-direction branch instead of impact
      // position offset.
      if (const auto kbDir =
              source.directEntity
                  ? source.directEntity
                        ->calculateHorizontalHurtKnockbackDirection(*this,
                                                                    source)
                  : std::nullopt;
          kbDir.has_value()) {
        xd = -kbDir->first;
        zd = -kbDir->second;
      } else if (const auto *projectile =
                     dynamic_cast<const Projectile *>(source.directEntity)) {
        xd = -projectile->deltaMovement.x;
        zd = -projectile->deltaMovement.z;
      } else if (source.sourcePosition.has_value()) {
        xd = source.sourcePosition->x - position.x;
        zd = source.sourcePosition->z - position.z;
      } else if (source.directEntity) {
        xd = source.directEntity->position.x - position.x;
        zd = source.directEntity->position.z - position.z;
      } else if (source.causingEntity) {
        xd = source.causingEntity->position.x - position.x;
        zd = source.causingEntity->position.z - position.z;
      }
      knockback(world, 0.4, xd, zd);
      if (!wasBlocked)
        indicateDamage(world, xd, zd);
    }
  }

  if (!wasBlocked) {
    if (!source.handlesPostAttackEffects)
      EnchantmentHelper::doPostAttackEffects(world, *this, source);
    if (hasEffect(MobEffectId::Infested) && world.random.nextFloat() <= 0.1f) {
      const int spawnCount = 1 + world.random.nextInt(2);
      const double rad = kPi / 180.0;
      const double rx = static_cast<double>(pitch) * rad;
      const double ry = -static_cast<double>(yaw) * rad;
      const double cosPitch = std::cos(rx);
      const Vec3 look{std::sin(ry) * cosPitch, -std::sin(rx),
                      std::cos(ry) * cosPitch};
      const double bx = look.x * 0.3;
      const double by = look.y * 0.45;
      const double bz = look.z * 0.3;
      const double halfPi = kPi * 0.5;
      for (int i = 0; i < spawnCount; ++i) {
        const double angle =
            -halfPi + static_cast<double>(world.random.nextFloat()) * kPi;
        const double ca = std::cos(angle);
        const double sa = std::sin(angle);
        auto sf = createEntityById(
            world, "minecraft:silverfish",
            {position.x, position.y + dimensions().height * 0.5, position.z},
            false);
        if (!sf) {
          auto m = std::make_shared<Monster>("minecraft:silverfish");
          m->setPos({position.x, position.y + dimensions().height * 0.5,
                     position.z});
          m->oldPosition = m->position;
          m->ensureAiInitialized();
          sf = std::move(m);
        }
        if (sf) {
          sf->yaw = world.random.nextFloat() * 360.0f;
          sf->pitch = 0.0f;
          sf->setYHeadRot(sf->yaw);
          sf->setOldPosAndRot();
          sf->setDeltaMovement({bx * ca + bz * sa, by, -bx * sa + bz * ca});
#ifdef TUFF_PLUGIN_LOADER
          plugin::spawnFresh(world, sf, "infested");
#else
          world.addEntity(std::move(sf));
#endif
        }
      }
    }
  }

  const bool damaged = !wasBlocked || damage > 0.0f;
  if (damaged)
    recordLastDamageSource(world, source);

  if (isDeadOrDying()) {
    if (!checkTotemDeathProtection(*this, world, source))
      die(world, source);
  }

  return damaged;
}

void LivingEntity::doHurtEquipment(const DamageSource &source, float damage,
                                   std::span<const EquipmentSlot> slots) {
  if (damage <= 0.0f)
    return;
  const int durabilityDmg =
      static_cast<int>(std::max(1.0f, damage / 4.0f));
  bool instabuild = false;
  if (const auto *sp = dynamic_cast<const ServerPlayer *>(this))
    instabuild = sp->creative || sp->spectator;
  Random *rng = lastWorld_ ? &lastWorld_->random : nullptr;
  for (EquipmentSlot slot : slots) {
    ItemStack piece = getItemBySlot(slot);
    if (piece.empty() || !piece.isDamageableItem())
      continue;
    const Item *def = piece.item();
    if (!def || !def->metadata().equipDamageOnHurt)
      continue;
    if (source.isFire && def->fireResistant())
      continue;
    if (piece.hurtAndBreak(durabilityDmg, instabuild, rng) && lastWorld_) {
      broadcastBreakEvent(*lastWorld_, slot);
    }
    setItemSlot(slot, std::move(piece));
  }
}

float LivingEntity::getDamageAfterArmorAbsorb(const DamageSource &source,
                                              float damage) {
  if (!source.bypassesArmor) {
    hurtArmor(source, damage);
    const float totalArmor = static_cast<float>(armorValue());
    const float armorToughness =
        static_cast<float>(attributes_.getValue(AttributeId::ArmorToughness));
    const float toughnessTerm = 2.0f + armorToughness / 4.0f;
    const float realArmor = std::clamp(totalArmor - damage / toughnessTerm,
                                       totalArmor * 0.2f, 20.0f);
    float armorFraction = realArmor / 25.0f;
    if (const ItemStack *weapon = EnchantmentHelper::damageSourceWeapon(source)) {
      armorFraction = EnchantmentHelper::modifyArmorEffectiveness(
          *weapon, armorFraction);
    }
    damage *= (1.0f - armorFraction);
  }
  return damage;
}

float LivingEntity::getDamageAfterMagicAbsorb(const DamageSource &source,
                                              float damage) {
  if (source.bypassesEffects)
    return damage;
  if (const auto *resistance = getEffect(MobEffectId::Resistance)) {
    if (!source.bypassesResistance) {
      const int absorb = std::max(0, 25 - (resistance->amplifier + 1) * 5);
      damage = std::max(damage * static_cast<float>(absorb) / 25.0f, 0.0f);
    }
  }
  if (damage <= 0.0f || source.bypassesEnchantments)
    return std::max(damage, 0.0f);
  const float epf = EnchantmentHelper::getDamageProtection(*this, source);
  if (epf > 0.0f)
    damage = CombatRules::getDamageAfterMagicAbsorb(damage, epf);
  return damage;
}

void LivingEntity::actuallyHurt(World &world, const DamageSource &source,
                                float damage) {
  damage = getDamageAfterArmorAbsorb(source, damage);
  damage = getDamageAfterMagicAbsorb(source, damage);
  const float beforeAbsorb = damage;
  damage = std::max(damage - absorptionAmount_, 0.0f);
  setAbsorptionAmount(absorptionAmount_ - (beforeAbsorb - damage));
  if (damage > 0.0f) {
    setHealth(health() - damage);
    world.gameEvent(GameEventId::EntityDamage, position,
                    GameEventContext::of(this));
  }
}

void LivingEntity::knockback(World &world, double power, double xd, double zd) {
  power *= 1.0 - attributes_.getValue(AttributeId::KnockbackResistance);
  if (power <= 0.0)
    return;
  hurtMarked = true;
  ++motionRevision;
  while (xd * xd + zd * zd < 1.0e-5) {
    xd = (world.random.nextDouble() - world.random.nextDouble()) * 0.01;
    zd = (world.random.nextDouble() - world.random.nextDouble()) * 0.01;
  }
  const double len = std::sqrt(xd * xd + zd * zd);
  const double nx = (xd / len) * power;
  const double nz = (zd / len) * power;
  deltaMovement = {
      deltaMovement.x / 2.0 - nx,
      onGround ? std::min(0.4, deltaMovement.y / 2.0 + power) : deltaMovement.y,
      deltaMovement.z / 2.0 - nz};
}

void LivingEntity::indicateDamage(World &world, double xd, double zd) {
  // Vanilla LivingEntity is a no-op; only ServerPlayer sends camera tilt.
  if (!isPlayer())
    return;
  hurtDir_ = static_cast<float>(std::atan2(zd, xd) * 180.0 / kPi - yaw);
  if (world.observers().hurtAnimationObserver)
    world.observers().hurtAnimationObserver(id, hurtDir_);
}

int LivingEntity::calculateFallDamage(double distance,
                                      float damageMultiplier) const {
  const double safeFall = attributes_.getValue(AttributeId::SafeFallDistance);
  const double fallPower = distance + 1.0e-6 - safeFall;
  const double mult = attributes_.getValue(AttributeId::FallDamageMultiplier);
  return static_cast<int>(std::floor(
      fallPower * static_cast<double>(damageMultiplier) * mult));
}

bool LivingEntity::causeFallDamage(World &world, double distance,
                                   float damageMultiplier, DamageKind kind) {
  if (ignoreFallDamageFromCurrentImpulse_) {
    distance = std::min(distance, currentImpulseImpactPos_.y - position.y);
    if (distance <= 0.0 || currentImpulseContextResetGraceTime_ <= 0)
      resetCurrentImpulseContext();
  }
  const bool damaged =
      Entity::causeFallDamage(world, distance, damageMultiplier, kind);
  const int dmg = calculateFallDamage(distance, damageMultiplier);
  if (dmg > 0) {
    resetCurrentImpulseContext();
    hurtServer(world, DamageSource::fromKind(kind), static_cast<float>(dmg));
    return true;
  }
  return damaged;
}

void LivingEntity::addAdditionalSaveData(nbt::Tag &compound) const {
  using namespace entity_nbt;
  addTag(compound, "Health", realTag(5, health()));
  addTag(compound, "HurtTime", intTag(2, static_cast<std::int16_t>(hurtTime)));
  addTag(compound, "HurtByTimestamp", intTag(3, lastHurtByMobTimestamp_));
  if (lastHurtByPlayerUuid_) {
    const auto &u = *lastHurtByPlayerUuid_;
    addTag(compound, "last_hurt_by_player", makeIntArray({u[0], u[1], u[2], u[3]}));
    addTag(compound, "last_hurt_by_player_memory_time",
           intTag(3, lastHurtByPlayerMemoryTime_));
  }
  addTag(compound, "DeathTime",
         intTag(2, static_cast<std::int16_t>(deathTime)));
  addTag(compound, "AbsorptionAmount", realTag(5, absorptionAmount_));

  nbt::Tag attrList = nbt::Tag::makeList(10);
  auto &attrEntries = attrList.asList();
  for (std::size_t i = 0; i < static_cast<std::size_t>(AttributeId::Count);
       ++i) {
    const auto id = static_cast<AttributeId>(i);
    const AttributeInstance *inst = attributes_.getInstance(id);
    if (!inst)
      continue;
    nbt::Tag entry = nbt::Tag::makeCompound();
    addTag(entry, "id", strTag(attributeDef(id).name));
    addTag(entry, "base", realTag(6, inst->baseValue()));
    nbt::Tag modList = nbt::Tag::makeList(10);
    auto &modEntries = modList.asList();
    for (const AttributeModifier &mod : inst->getModifiers()) {
      if (!mod.persistent)
        continue;
      nbt::Tag mTag = nbt::Tag::makeCompound();
      addTag(mTag, "id", strTag(mod.id));
      addTag(mTag, "amount", realTag(6, mod.amount));
      const char *opName = "add_value";
      if (mod.operation == AttributeOp::AddMultipliedBase)
        opName = "add_multiplied_base";
      else if (mod.operation == AttributeOp::AddMultipliedTotal)
        opName = "add_multiplied_total";
      addTag(mTag, "operation", strTag(opName));
      modEntries.push_back(std::move(mTag));
    }
    if (!modEntries.empty())
      addTag(entry, "modifiers", std::move(modList));
    attrEntries.push_back(std::move(entry));
  }
  if (!attrEntries.empty())
    addTag(compound, "attributes", std::move(attrList));

  if (!activeEffects_.empty()) {
    nbt::Tag effList = nbt::Tag::makeList(10);
    auto &effEntries = effList.asList();
    effEntries.reserve(activeEffects_.size());
    for (const auto &[_, eff] : activeEffects_)
      effEntries.push_back(codec::NbtCodec<MobEffectInstance>::encode(eff));
    addTag(compound, "active_effects", std::move(effList));
  }

  addTag(compound, "FallFlying", intTag(1, isFallFlying() ? 1 : 0));
  if (const auto bed = sleepingPos()) {
    addTag(compound, "sleeping_pos",
           makeIntArray({bed->x, bed->y, bed->z}));
  }
  nbt::Tag eq = nbt::Tag::makeCompound();
  bool hasAnyEq = false;
  for (const auto &[slot, key] : kEquipmentSlotNames) {
    const ItemStack &s = getItemBySlot(slot);
    if (!s.empty()) {
      addTag(eq, key, encodeItemStackTag(s));
      hasAnyEq = true;
    }
  }
  if (hasAnyEq)
    addTag(compound, "equipment", std::move(eq));
  writeLeashData(compound);
}

void LivingEntity::readAdditionalSaveData(const nbt::Tag &compound) {
  using namespace entity_nbt;
  const nbt::Tag *attrs = field(compound, "attributes");
  const bool hasSavedAttributes = attrs != nullptr && attrs->isList();
  if (hasSavedAttributes) {
    for (const nbt::Tag &entry : attrs->asList()) {
      if (!entry.isCompound())
        continue;
      const nbt::Tag *idTag = field(entry, "id");
      if (!idTag || !idTag->isString())
        continue;
      const auto attrId = attributeIdFromName(idTag->asStringView());
      if (!attrId)
        continue;
      AttributeInstance &inst = attributes_.ensure(*attrId);
      if (auto base = realField(entry, "base"))
        inst.setBaseValue(*base);
      if (const nbt::Tag *mods = field(entry, "modifiers");
          mods && mods->isList()) {
        for (const nbt::Tag &m : mods->asList()) {
          if (!m.isCompound())
            continue;
          const nbt::Tag *mId = field(m, "id");
          const auto amt = realField(m, "amount");
          if (!mId || !mId->isString() || !amt)
            continue;
          AttributeOp op = AttributeOp::AddValue;
          if (const nbt::Tag *opTag = field(m, "operation")) {
            if (opTag->isString()) {
              const std::string_view opStr = opTag->asStringView();
              if (opStr == "add_multiplied_base")
                op = AttributeOp::AddMultipliedBase;
              else if (opStr == "add_multiplied_total")
                op = AttributeOp::AddMultipliedTotal;
            } else if (opTag->isInteger()) {
              const auto opInt = opTag->asNumber();
              if (opInt == 1)
                op = AttributeOp::AddMultipliedBase;
              else if (opInt == 2)
                op = AttributeOp::AddMultipliedTotal;
            }
          }
          inst.addOrReplacePermanentModifier(
              AttributeModifier{mId->asString(), *amt, op, true});
        }
      }
    }
    refreshDirtyAttributes();
  }

  if (auto abs = realField(compound, "AbsorptionAmount"))
    absorptionAmount_ = static_cast<float>(*abs);

  if (const nbt::Tag *effs = field(compound, "active_effects");
      effs && effs->isList()) {
    for (const auto &[id, _] : activeEffects_)
      removeMobEffectAttributeModifiers(id, attributes_);
    activeEffects_.clear();
    ++effectsModCount_;
    for (const nbt::Tag &entry : effs->asList()) {
      if (auto decoded = codec::NbtCodec<MobEffectInstance>::decode(entry)) {
        const MobEffectId eid = decoded.value().effect;
        const int amp = decoded.value().amplifier;
        activeEffects_.insert_or_assign(eid, std::move(decoded.value()));
        ++effectsModCount_;
        if (!hasSavedAttributes)
          addMobEffectAttributeModifiers(eid, attributes_, amp);
      }
    }
    if (!hasSavedAttributes)
      refreshDirtyAttributes();
    updateEffectFlags();
  }

  if (auto h = realField(compound, "Health"))
    setHealth(static_cast<float>(*h));
  else
    setHealth(maxHealth());
  if (auto ht = integerField(compound, "HurtTime"))
    hurtTime = static_cast<int>(*ht);
  lastHurtByPlayer_.reset();
  lastHurtByPlayerUuid_.reset();
  if (const auto *tag = field(compound, "last_hurt_by_player");
      tag && tag->isIntArray() && tag->asInts().size() == 4) {
    const auto &u = tag->asInts();
    lastHurtByPlayerUuid_ = EntityUuid{u[0], u[1], u[2], u[3]};
  }
  lastHurtByPlayerMemoryTime_ = static_cast<int>(
      integerField(compound, "last_hurt_by_player_memory_time").value_or(0));
  if (auto hbt = integerField(compound, "HurtByTimestamp"))
    lastHurtByMobTimestamp_ = static_cast<int>(*hbt);
  if (auto dt = integerField(compound, "DeathTime"))
    deathTime = static_cast<int>(*dt);
  if (auto ff = integerField(compound, "FallFlying"))
    setSharedFlag(kFlagFallFlying, *ff != 0);

  if (const nbt::Tag *sp = field(compound, "sleeping_pos");
      sp && sp->isIntArray() && sp->asInts().size() == 3) {
    const auto &ints = sp->asInts();
    const Pos bedPos{ints[0], ints[1], ints[2]};
    setSleepingPos(bedPos);
    setPose(Pose::Sleeping);
    refreshDimensions();
    if (!firstTick_)
      setPosToBed(bedPos);
  } else if (const auto sx = integerField(compound, "SleepingX"),
             sy = integerField(compound, "SleepingY"),
             sz = integerField(compound, "SleepingZ");
             sx && sy && sz) {
    const Pos bedPos{static_cast<int>(*sx), static_cast<int>(*sy),
                     static_cast<int>(*sz)};
    setSleepingPos(bedPos);
    setPose(Pose::Sleeping);
    refreshDimensions();
    if (!firstTick_)
      setPosToBed(bedPos);
  } else {
    setSleepingPos(std::nullopt);
  }

  if (const nbt::Tag *eq = field(compound, "equipment")) {
    if (eq->isCompound()) {
      for (const auto &[slot, key] : kEquipmentSlotNames) {
        if (const nbt::Tag *st = field(*eq, key)) {
          ItemStack stack;
          if (decodeItemStackTag(*st, stack))
            setItemSlot(slot, std::move(stack));
        }
      }
    }
  } else {
    if (const nbt::Tag *hands = field(compound, "HandItems");
        hands && hands->isList()) {
      static constexpr std::array<EquipmentSlot, 2> kHandSlots{
          EquipmentSlot::MainHand, EquipmentSlot::OffHand};
      const auto &items = hands->asList();
      for (std::size_t i = 0; i < std::min(items.size(), kHandSlots.size());
           ++i) {
        if (auto decoded = decodeItemStackNbt(items[i]))
          setItemSlot(kHandSlots[i], std::move(*decoded));
      }
    }
    if (const nbt::Tag *armor = field(compound, "ArmorItems");
        armor && armor->isList()) {
      static constexpr std::array<EquipmentSlot, 4> kArmorSlots{
          EquipmentSlot::Feet, EquipmentSlot::Legs, EquipmentSlot::Chest,
          EquipmentSlot::Head};
      const auto &items = armor->asList();
      for (std::size_t i = 0; i < std::min(items.size(), kArmorSlots.size());
           ++i) {
        if (auto decoded = decodeItemStackNbt(items[i]))
          setItemSlot(kArmorSlots[i], std::move(*decoded));
      }
    }
  }

  readLeashData(compound);
}

} // namespace tuff
