#include "tuff/world/entity/projectile/projectile.hpp"
#include "tuff/world/loot/loot_table.hpp"

#include "tuff/commands/command.hpp"
#include "tuff/commands/command_arguments.hpp"
#include "tuff/commands/string_reader.hpp"
#include "tuff/world/block/block.hpp"
#include "tuff/world/block/block_tags.hpp"
#include "tuff/world/block/entity/block_entity.hpp"
#include "tuff/world/block/entity/containers.hpp"
#include "tuff/world/block/entity/storage_entities.hpp"
#include "tuff/world/chunk/data_fixer.hpp"
#include "tuff/world/entity/decoration/hanging.hpp"
#include "tuff/world/entity/entity_base.hpp"
#include "tuff/world/entity/living_entity.hpp"
#include "tuff/world/entity/mob_base.hpp"
#include "tuff/world/entity/mob/aquatic_mobs.hpp"
#include "tuff/world/entity/mob/end_mobs.hpp"
#include "tuff/world/entity/mob/equine.hpp"
#include "tuff/world/entity/mob/illagers.hpp"
#include "tuff/world/entity/mob/livestock.hpp"
#include "tuff/world/entity/mob/slime.hpp"
#include "tuff/world/entity/mob/tadpole_and_nautilus.hpp"
#include "tuff/world/entity/mob/tamable_and_pets.hpp"
#include "tuff/world/entity/mob/villager.hpp"
#include "tuff/world/entity/mob/wave2_animals.hpp"
#include "tuff/world/entity/player.hpp"
#include "tuff/world/fluid/fluid.hpp"
#include "tuff/world/item/bundle.hpp"
#include "tuff/world/item/enchantment.hpp"
#include "tuff/world/item/item.hpp"
#include "tuff/world/item/item_nbt_codec.hpp"
#include "tuff/world/item/item_tags.hpp"
#include "tuff/world/item/potion.hpp"
#include "tuff/world/item/recipe.hpp"
#include "tuff/world/level/chunk_map.hpp"
#include "tuff/world/level/map_data.hpp"
#include "tuff/world/level/world.hpp"
#include "tuff/world/level/world_observers.hpp"
#include "tuff/world/levelgen/noise_chunk_generator.hpp"
#include "tuff/world/levelgen/random_source.hpp"
#include "tuff/world/levelgen/structure.hpp"
#include "tuff/world/loot/loot_table_registry.hpp"
#include "tuff/world/scores/scoreboard.hpp"

#include <algorithm>
#include <array>
#include <charconv>
#include <initializer_list>
#include <cmath>
#include <limits>
#include <set>
#include <span>
#include <stdexcept>
#include <string_view>

namespace tuff {

namespace detail {
const nbt::Tag &itemPrototypeData();
} // namespace detail

void loadLootStructureChunk(World &world, ChunkTicketPos position,
                            bool allowGenerate);

namespace {

using loot_detail::containingBlockPos;
using loot_detail::javaFloorInt;
using loot_detail::javaMathRound;
using loot_detail::wrapAdd32;
using loot_detail::wrapMul32;

ItemStack applyEnchantmentToStack(ItemStack stack, std::string_view enchId,
                                  int level) {
  if (stack.empty())
    return stack;
  ItemComponentData data =
      stack.components ? *stack.components : ItemComponentData{};
  const std::string canonical = canonicalName(std::string(enchId));
  auto &targetMap = stack.is(Items::ENCHANTED_BOOK)
                        ? data.getOrEmplace<ComponentId::StoredEnchantments>()
                        : data.getOrEmplace<ComponentId::Enchantments>();
  if (level <= 0)
    targetMap.erase(canonical);
  else
    targetMap[canonical] = level;
  return withItemComponents(std::move(stack), std::move(data));
}

// DamageKind groups several vanilla holders. Recover the type where the
// direct entity distinguishes them. TODO: retain the exact damage-type holder
// for sources that the core currently collapses into the same kind.
std::string_view lootDamageType(const DamageSource &source) {
  switch (source.kind) {
  case DamageKind::Projectile: {
    const std::string_view direct = source.directEntity
                                        ? source.directEntity->typeName()
                                        : std::string_view{};
    if (direct == "minecraft:arrow" || direct == "minecraft:spectral_arrow")
      return "arrow";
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
  case DamageKind::Attack: return "mob_attack";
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
  case DamageKind::FellOutOfWorld: return "fell_out_of_world";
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

bool damageSourceHasTag(const DamageSource &source, std::string_view tag) {
  if (tag.starts_with('#'))
    tag.remove_prefix(1);
  if (tag.starts_with("minecraft:"))
    tag.remove_prefix(10);

  // DamageTypeTagsProvider.java, with nested tags expanded.
  struct DamageTag {
    std::string_view id;
    std::initializer_list<std::string_view> members;
  };
  static const DamageTag tags[] = {
      {"damages_helmet", {"falling_anvil", "falling_block", "falling_stalactite"}},
      {"bypasses_armor", {
       "on_fire", "in_wall", "cramming", "drown", "fly_into_wall", "generic",
       "wither", "dragon_breath", "starve", "fall", "ender_pearl", "freeze",
       "stalagmite", "magic", "indirect_magic", "fell_out_of_world",
       "generic_kill", "sonic_boom", "outside_border"}},
      {"bypasses_shield", {
       "on_fire", "in_wall", "cramming", "drown", "fly_into_wall", "generic",
       "wither", "dragon_breath", "starve", "fall", "ender_pearl", "freeze",
       "stalagmite", "magic", "indirect_magic", "fell_out_of_world",
       "generic_kill", "sonic_boom", "outside_border", "cactus", "campfire",
       "dry_out", "falling_anvil", "falling_stalactite", "hot_floor",
       "in_fire", "lava", "lightning_bolt", "sweet_berry_bush"}},
      {"bypasses_invulnerability", {"fell_out_of_world", "generic_kill"}},
      {"bypasses_effects", {"starve"}},
      {"bypasses_resistance", {"fell_out_of_world", "generic_kill"}},
      {"bypasses_enchantments", {"sonic_boom"}},
      {"is_fire", {
       "in_fire", "campfire", "on_fire", "lava", "hot_floor",
       "unattributed_fireball", "fireball"}},
      {"is_projectile", {
       "arrow", "trident", "mob_projectile", "unattributed_fireball",
       "fireball", "wither_skull", "thrown", "wind_charge"}},
      {"witch_resistant_to", {"magic", "indirect_magic", "sonic_boom", "thorns"}},
      {"is_explosion", {
       "fireworks", "explosion", "player_explosion", "bad_respawn_point"}},
      {"is_fall", {"fall", "ender_pearl", "stalagmite"}},
      {"is_drowning", {"drown"}},
      {"is_freezing", {"freeze"}},
      {"is_lightning", {"lightning_bolt"}},
      {"no_anger", {"mob_attack_no_aggro"}},
      {"no_impact", {"drown"}},
      {"always_most_significant_fall", {"fell_out_of_world"}},
      {"wither_immune_to", {"drown"}},
      {"ignites_armor_stands", {"in_fire", "campfire"}},
      {"burns_armor_stands", {"on_fire"}},
      {"avoids_guardian_thorns", {
       "magic", "thorns", "fireworks", "explosion", "player_explosion",
       "bad_respawn_point"}},
      {"always_triggers_silverfish", {"magic"}},
      {"always_hurts_ender_dragons", {
       "fireworks", "explosion", "player_explosion", "bad_respawn_point"}},
      {"no_knockback", {
       "explosion", "player_explosion", "bad_respawn_point", "in_fire",
       "lightning_bolt", "on_fire", "lava", "hot_floor", "in_wall",
       "cramming", "drown", "starve", "cactus", "fall", "ender_pearl",
       "fly_into_wall", "fell_out_of_world", "generic", "magic", "wither",
       "dragon_breath", "dry_out", "sweet_berry_bush", "freeze",
       "stalagmite", "outside_border", "generic_kill", "campfire", "spear"}},
      {"always_kills_armor_stands", {
       "arrow", "trident", "fireball", "wither_skull", "wind_charge"}},
      {"can_break_armor_stand", {
       "player_explosion", "player_attack", "spear", "mace_smash"}},
      {"bypasses_wolf_armor", {
       "fell_out_of_world", "generic_kill", "cramming", "drown", "dry_out",
       "freeze", "in_wall", "indirect_magic", "magic", "outside_border",
       "starve", "thorns", "wither"}},
      {"is_player_attack", {"player_attack", "spear", "mace_smash"}},
      {"burn_from_stepping", {"campfire", "hot_floor"}},
      {"panic_environmental_causes", {
       "cactus", "freeze", "hot_floor", "in_fire", "lava", "lightning_bolt",
       "on_fire"}},
      {"panic_causes", {
       "cactus", "freeze", "hot_floor", "in_fire", "lava", "lightning_bolt",
       "on_fire", "arrow", "dragon_breath", "explosion", "fireball",
       "fireworks", "indirect_magic", "magic", "mob_attack",
       "mob_projectile", "player_explosion", "sonic_boom", "sting", "thrown",
       "trident", "unattributed_fireball", "wind_charge", "wither",
       "wither_skull", "player_attack", "spear", "mace_smash"}},
      {"is_mace_smash", {"mace_smash"}},
  };
  const std::string_view type = lootDamageType(source);
  for (const auto &[id, members] : tags) {
    if (tag == id)
      return std::find(members.begin(), members.end(), type) != members.end();
  }
  return false;
}

// ---------------------------------------------------------------------------
// Condition Predicate Evaluators
// ---------------------------------------------------------------------------
bool parseIntStrict(std::string_view sv, int &out) noexcept {
  if (sv.empty())
    return false;
  const char *begin = sv.data();
  const char *end = begin + sv.size();
  auto [ptr, ec] = std::from_chars(begin, end, out);
  return ec == std::errc() && ptr == end;
}

bool matchSingleStateProperty(const BlockState &state,
                              const StatePropertyMatcher &m) {
  const Property *prop = state.block().stateDefinition().find(m.name);
  if (!prop) {
    if (!state.hasProperty(m.name))
      return false;
    const std::string_view actual = state.getView(m.name);
    if (m.exact.has_value())
      return actual == *m.exact;
    int aInt = 0, minInt = 0, maxInt = 0;
    if (m.minValue.has_value()) {
      if (!parseIntStrict(actual, aInt) || !parseIntStrict(*m.minValue, minInt) ||
          aInt < minInt) {
        return false;
      }
    }
    if (m.maxValue.has_value()) {
      if (!parseIntStrict(actual, aInt) || !parseIntStrict(*m.maxValue, maxInt) ||
          aInt > maxInt) {
        return false;
      }
    }
    return true;
  }

  const std::string_view actual = state.getView(m.name);
  if (m.exact.has_value()) {
    std::uint32_t expectedIdx = 0;
    return prop->indexOf(*m.exact, expectedIdx) && actual == *m.exact;
  }

  std::uint32_t actualIdx = 0;
  if (!prop->indexOf(actual, actualIdx))
    return false;

  if (m.minValue.has_value()) {
    std::uint32_t minIdx = 0;
    if (!prop->indexOf(*m.minValue, minIdx))
      return false;
    int aInt = 0, minInt = 0;
    if (parseIntStrict(actual, aInt) && parseIntStrict(*m.minValue, minInt)) {
      if (aInt < minInt)
        return false;
    } else if (actualIdx < minIdx) {
      return false;
    }
  }
  if (m.maxValue.has_value()) {
    std::uint32_t maxIdx = 0;
    if (!prop->indexOf(*m.maxValue, maxIdx))
      return false;
    int aInt = 0, maxInt = 0;
    if (parseIntStrict(actual, aInt) && parseIntStrict(*m.maxValue, maxInt)) {
      if (aInt > maxInt)
        return false;
    } else if (actualIdx > maxIdx) {
      return false;
    }
  }
  return true;
}

bool matchStateProperties(const BlockState &state,
                          const std::vector<StatePropertyMatcher> &matchers) {
  for (const auto &m : matchers) {
    if (!matchSingleStateProperty(state, m))
      return false;
  }
  return true;
}

bool matchEnchantmentList(const std::map<std::string, int> &enchMap,
                          const EnchantmentPredicateIR &ep) {
  for (const auto &[enchId, lvl] : enchMap) {
    if (!ep.levels.matches(lvl))
      continue;
    if (ep.enchantmentTag.has_value()) {
      const EnchantmentSpec *spec = findEnchantmentSpec(enchId);
      if (spec && enchantmentInTag(*spec, *ep.enchantmentTag))
        return true;
    } else if (!ep.enchantmentIds.empty()) {
      if (std::find(ep.enchantmentIds.begin(), ep.enchantmentIds.end(),
                    enchId) != ep.enchantmentIds.end()) {
        return true;
      }
    } else {
      return true;
    }
  }
  return false;
}

bool matchItemPredicate(const ItemStack &stack, const ItemPredicateIR &pred,
                        const World *world) {
  if (pred.hasUnsupportedMatcher)
    return false;

  if (pred.itemTag.has_value()) {
    if (stack.empty() ||
        !(world ? world->hasItemTag(stack.id(), *pred.itemTag)
                : itemHasTag(stack.id(), *pred.itemTag)).value_or(false)) {
      return false;
    }
  } else if (!pred.itemIds.empty()) {
    if (stack.empty() ||
        std::find(pred.itemIds.begin(), pred.itemIds.end(), stack.id()) ==
            pred.itemIds.end()) {
      return false;
    }
  }

  if (!pred.count.isAny() && !pred.count.matches(stack.count))
    return false;

  if (!pred.enchantments.empty()) {
    const auto *ench = stack.components
                           ? stack.components->get<ComponentId::Enchantments>()
                           : nullptr;
    if (!ench)
      return false;
    for (const auto &ep : pred.enchantments) {
      if (!matchEnchantmentList(*ench, ep))
        return false;
    }
  }
  if (!pred.storedEnchantments.empty()) {
    const auto *stored = stack.components
                             ? stack.components->get<ComponentId::StoredEnchantments>()
                             : nullptr;
    if (!stored)
      return false;
    for (const auto &ep : pred.storedEnchantments) {
      if (!matchEnchantmentList(*stored, ep))
        return false;
    }
  }
  if (pred.damage.has_value() && !pred.damage->matches(stack.damageValue()))
    return false;
  if (pred.durability.has_value()) {
    if (!stack.isDamageableItem())
      return false;
    const int remaining = stack.maxDamage() - stack.damageValue();
    if (!pred.durability->matches(remaining))
      return false;
  }
  if (pred.exactCustomName.has_value()) {
    const auto cn = stack.components ? stack.components->customNamePlain()
                                     : std::optional<std::string>{};
    if (!cn.has_value() || *cn != *pred.exactCustomName) {
      return false;
    }
  }
  if (pred.exactPotionId.has_value()) {
    const auto *pc = stack.components
                         ? stack.components->get<ComponentId::PotionContents>()
                         : nullptr;
    if (!pc || pc->potionId != *pred.exactPotionId) {
      return false;
    }
  }
  return true;
}

bool matchLocationPredicate(World *world, double x, double y, double z,
                            const LocationPredicateIR &pred) {
  if (pred.hasUnsupported)
    return false;
  if (pred.posX.has_value() && !pred.posX->matches(x))
    return false;
  if (pred.posY.has_value() && !pred.posY->matches(y))
    return false;
  if (pred.posZ.has_value() && !pred.posZ->matches(z))
    return false;
  if (pred.dimension.has_value()) {
    if (!world || world->dimensionId() != *pred.dimension)
      return false;
  }

  const bool needsWorld = pred.biomeTag.has_value() || !pred.biomes.empty() ||
                          pred.smokey.has_value() || pred.light.has_value() ||
                          pred.hasBlock || pred.hasFluid ||
                          pred.canSeeSky.has_value();
  if (!needsWorld)
    return true;
  if (!world)
    return false;
  const Pos pos = containingBlockPos({x, y, z});
  const bool loaded = world->isLoaded(pos);

  if (pred.biomeTag.has_value() || !pred.biomes.empty()) {
    if (!loaded)
      return false;
    const std::string_view biome = world->getBiome(pos);
    if (pred.biomeTag.has_value()) {
      if (!world->hasBiomeTag(biome, *pred.biomeTag).value_or(false))
        return false;
    }
    if (!pred.biomes.empty() &&
        std::find(pred.biomes.begin(), pred.biomes.end(), biome) ==
            pred.biomes.end()) {
      return false;
    }
  }

  if (pred.smokey.has_value()) {
    if (BeehiveBlockEntity::isSedated(*world, pos) != *pred.smokey)
      return false;
  }

  if (pred.light.has_value()) {
    if (!loaded)
      return false;
    if (!pred.light->matches(world->getBrightness(pos, 0)))
      return false;
  }

  if (pred.hasBlock) {
    if (!loaded)
      return false;
    const BlockState state = world->getBlock(pos);
    if (pred.blockTag.has_value()) {
      if (!world->hasBlockTag(state, *pred.blockTag).value_or(false))
        return false;
    } else if (!pred.blockIds.empty()) {
      if (std::find(pred.blockIds.begin(), pred.blockIds.end(), state.name()) ==
          pred.blockIds.end()) {
        return false;
      }
    }
    if (!matchStateProperties(state, pred.blockState))
      return false;
  }

  if (pred.hasFluid) {
    if (!loaded)
      return false;
    const BlockState state = world->getBlock(pos);
    const FluidState fluid = fluidStateOf(state);
    if (pred.fluidTag.has_value()) {
      if (*pred.fluidTag == "minecraft:water") {
        if (!fluidHasTag(fluid.getType(), FluidTag::Water))
          return false;
      } else if (*pred.fluidTag == "minecraft:lava") {
        if (!fluidHasTag(fluid.getType(), FluidTag::Lava))
          return false;
      } else {
        return false;
      }
    } else if (!pred.fluidIds.empty()) {
      if (std::find(pred.fluidIds.begin(), pred.fluidIds.end(),
                    fluid.getType().name()) == pred.fluidIds.end()) {
        return false;
      }
    }
    if (!pred.fluidState.empty() && !matchStateProperties(state, pred.fluidState))
      return false;
  }

  if (pred.canSeeSky.has_value()) {
    if (world->canSeeSky(pos) != *pred.canSeeSky)
      return false;
  }
  return true;
}

EquipmentSlot toEquipmentSlot(LootEquipSlot s) noexcept {
  switch (s) {
  case LootEquipSlot::MainHand:
    return EquipmentSlot::MainHand;
  case LootEquipSlot::OffHand:
    return EquipmentSlot::OffHand;
  case LootEquipSlot::Feet:
    return EquipmentSlot::Feet;
  case LootEquipSlot::Legs:
    return EquipmentSlot::Legs;
  case LootEquipSlot::Chest:
    return EquipmentSlot::Chest;
  case LootEquipSlot::Head:
    return EquipmentSlot::Head;
  case LootEquipSlot::Body:
    return EquipmentSlot::Body;
  case LootEquipSlot::Saddle:
    return EquipmentSlot::Saddle;
  }
  return EquipmentSlot::MainHand;
}

std::string_view dyeColorName(std::uint8_t colorId) noexcept {
  static constexpr std::array<std::string_view, 16> kDyeColors{
      "white", "orange", "magenta", "light_blue", "yellow", "lime",
      "pink",  "gray",   "light_gray", "cyan",   "purple", "blue",
      "brown", "green",  "red",     "black"};
  return kDyeColors[colorId & 0x0Fu];
}

bool matchEntityPredicate(World *world, const std::optional<Vec3> &origin,
                          const Entity *entity,
                          const EntityPredicateIR &pred) {
  if (!entity || pred.hasUnsupported)
    return false;

  if (pred.entityTypeTag.has_value()) {
    const WorldTagBundle &tags =
        world ? world->tagBundle() : *vanillaTagBundle();
    if (!tags.entityTypes
             .containsByName(*pred.entityTypeTag, entity->typeName())
             .value_or(false)) {
      return false;
    }
  } else if (!pred.entityTypes.empty()) {
    if (std::find(pred.entityTypes.begin(), pred.entityTypes.end(),
                  entity->typeName()) == pred.entityTypes.end()) {
      return false;
    }
  }

  if (pred.isOnFire.has_value() && entity->isOnFire() != *pred.isOnFire)
    return false;
  if (pred.isSneaking.has_value() &&
      entity->isCrouching() != *pred.isSneaking)
    return false;
  if (pred.isSprinting.has_value() &&
      entity->isSprinting() != *pred.isSprinting)
    return false;
  if (pred.isSwimming.has_value() && entity->isSwimming() != *pred.isSwimming)
    return false;
  if (pred.isOnGround.has_value() && entity->onGround != *pred.isOnGround)
    return false;
  if (pred.isFlying.has_value() && entity->isFallFlying() != *pred.isFlying)
    return false;
  if (pred.isInWater.has_value() && entity->isInWater() != *pred.isInWater)
    return false;

  if (pred.isBaby.has_value()) {
    const auto *mob = dynamic_cast<const Mob *>(entity);
    const bool baby = mob ? mob->isBaby() : false;
    if (baby != *pred.isBaby)
      return false;
  }

  if (!pred.equipment.empty()) {
    if (!entity->isLiving())
      return false;
    const auto *living = static_cast<const LivingEntity *>(entity);
    for (const auto &[slot, itemPred] : pred.equipment) {
      if (!matchItemPredicate(living->getItemBySlot(toEquipmentSlot(slot)),
                              itemPred, world)) {
        return false;
      }
    }
  }

  if (pred.location.has_value()) {
    if (!matchLocationPredicate(world, entity->position.x, entity->position.y,
                                entity->position.z, *pred.location)) {
      return false;
    }
  }
  if (pred.steppingOn.has_value()) {
    if (!entity->onGround || !world)
      return false;
    const Pos onPos = entity->getOnPos(*world);
    if (!matchLocationPredicate(world, onPos.x + 0.5, onPos.y + 0.5,
                                onPos.z + 0.5, *pred.steppingOn)) {
      return false;
    }
  }
  if (pred.movementAffectedBy.has_value()) {
    if (!world)
      return false;
    const Pos onPos = entity->getBlockPosBelowThatAffectsMyMovement(*world);
    if (!matchLocationPredicate(world, onPos.x + 0.5, onPos.y + 0.5,
                                onPos.z + 0.5, *pred.movementAffectedBy)) {
      return false;
    }
  }

  if (pred.periodicTick.has_value()) {
    if (*pred.periodicTick <= 0 ||
        (entity->tickCount % *pred.periodicTick) != 0) {
      return false;
    }
  }

  if (pred.vehicle) {
    const auto v = entity->getVehicle();
    if (!matchEntityPredicate(world, origin, v.get(), *pred.vehicle))
      return false;
  }
  if (pred.passenger) {
    bool anyMatch = false;
    for (const auto &p : entity->getPassengers()) {
      if (matchEntityPredicate(world, origin, p.get(), *pred.passenger)) {
        anyMatch = true;
        break;
      }
    }
    if (!anyMatch)
      return false;
  }
  if (pred.targetedEntity) {
    const auto *mob = dynamic_cast<const Mob *>(entity);
    const auto target = mob ? mob->getTarget() : nullptr;
    if (!matchEntityPredicate(world, origin, target.get(),
                              *pred.targetedEntity)) {
      return false;
    }
  }

  if (!pred.typeSpecificType.empty()) {
    if (pred.typeSpecificType == "minecraft:slime") {
      const auto *slime = dynamic_cast<const Slime *>(entity);
      if (!slime || !pred.slimeSize.matches(slime->getSize()))
        return false;
    } else if (pred.typeSpecificType == "minecraft:sheep") {
      const auto *sheep = dynamic_cast<const Sheep *>(entity);
      if (!sheep)
        return false;
      if (pred.sheepSheared.has_value() &&
          sheep->isSheared() != *pred.sheepSheared) {
        return false;
      }
    } else if (pred.typeSpecificType == "minecraft:raider") {
      const auto *raider = dynamic_cast<const Raider *>(entity);
      if (!raider)
        return false;
      const bool expectedHasRaid = pred.raiderHasRaid.value_or(false);
      const bool expectedIsCaptain = pred.raiderIsCaptain.value_or(false);
      if (raider->hasRaid() != expectedHasRaid ||
          raider->isCaptain() != expectedIsCaptain) {
        return false;
      }
    } else if (pred.typeSpecificType == "minecraft:fishing_hook") {
      const auto *hook = dynamic_cast<const FishingHook *>(entity);
      if (!hook)
        return false;
      if (pred.fishingInOpenWater.has_value() &&
          hook->isOpenWaterFishing() != *pred.fishingInOpenWater) {
        return false;
      }
    } else {
      return false;
    }
  }

  auto stripMinecraftNs = [](std::string_view s) noexcept -> std::string_view {
    if (s.starts_with("minecraft:"))
      s.remove_prefix(10);
    return s;
  };
  auto matchesComponentString = [&](std::string_view actual,
                                    const EntityComponentValueIR &expected) noexcept -> bool {
    if (expected.kind != EntityComponentValueIR::Kind::String)
      return false;
    return actual == expected.stringValue ||
           stripMinecraftNs(actual) == stripMinecraftNs(expected.stringValue);
  };
  auto rabbitVariantName = [](int id) noexcept -> std::string_view {
    switch (id) {
    case Rabbit::kVariantBrown:
      return "brown";
    case Rabbit::kVariantWhite:
      return "white";
    case Rabbit::kVariantBlack:
      return "black";
    case Rabbit::kVariantWhiteSplotched:
      return "white_splotched";
    case Rabbit::kVariantGold:
      return "gold";
    case Rabbit::kVariantSalt:
      return "salt";
    case Rabbit::kVariantEvil:
      return "evil";
    default:
      return "brown";
    }
  };
  auto foxVariantName = [](int id) noexcept -> std::string_view {
    return id == 1 ? "snow" : "red";
  };
  auto parrotVariantName = [](int id) noexcept -> std::string_view {
    switch (std::clamp(id, 0, 4)) {
    case 0:
      return "red_blue";
    case 1:
      return "blue";
    case 2:
      return "green";
    case 3:
      return "yellow_blue";
    case 4:
      return "gray";
    default:
      return "red_blue";
    }
  };
  auto salmonSizeName = [](int id) noexcept -> std::string_view {
    switch (std::clamp(id, 0, 2)) {
    case 0:
      return "small";
    case 1:
      return "medium";
    case 2:
      return "large";
    default:
      return "medium";
    }
  };
  auto axolotlVariantName = [](Axolotl::Variant v) noexcept -> std::string_view {
    switch (v) {
    case Axolotl::Variant::Lucy:
      return "lucy";
    case Axolotl::Variant::Wild:
      return "wild";
    case Axolotl::Variant::Gold:
      return "gold";
    case Axolotl::Variant::Cyan:
      return "cyan";
    case Axolotl::Variant::Blue:
      return "blue";
    }
    return "lucy";
  };
  auto horseVariantName = [](Horse::Variant v) noexcept -> std::string_view {
    switch (v) {
    case Horse::Variant::White:
      return "white";
    case Horse::Variant::Creamy:
      return "creamy";
    case Horse::Variant::Chestnut:
      return "chestnut";
    case Horse::Variant::Brown:
      return "brown";
    case Horse::Variant::Black:
      return "black";
    case Horse::Variant::Gray:
      return "gray";
    case Horse::Variant::DarkBrown:
      return "dark_brown";
    }
    return "white";
  };
  auto llamaVariantName = [](Llama::Variant v) noexcept -> std::string_view {
    switch (v) {
    case Llama::Variant::Creamy:
      return "creamy";
    case Llama::Variant::White:
      return "white";
    case Llama::Variant::Brown:
      return "brown";
    case Llama::Variant::Gray:
      return "gray";
    }
    return "creamy";
  };
  auto tropicalFishPatternName = [](int packed) noexcept -> std::string_view {
    const int base = packed & 0xFF;
    const int idx = (packed >> 8) & 0xFF;
    if (base == 0) {
      switch (idx) {
      case 0:
        return "kob";
      case 1:
        return "sunstreak";
      case 2:
        return "snooper";
      case 3:
        return "dasher";
      case 4:
        return "brinely";
      case 5:
        return "spotty";
      default:
        return "kob";
      }
    }
    switch (idx) {
    case 0:
      return "flopper";
    case 1:
      return "stripey";
    case 2:
      return "glitter";
    case 3:
      return "blockfish";
    case 4:
      return "betty";
    case 5:
      return "clayfish";
    default:
      return "kob";
    }
  };

  std::function<bool(const nbt::Tag &, const nbt::Tag &)> nbtEquals;
  nbtEquals = [&](const nbt::Tag &a, const nbt::Tag &b) -> bool {
    if (a.isString() && b.isString())
      return a.asStringView() == b.asStringView();
    if ((a.isByte() || a.isShort() || a.isInt() || a.isLong()) &&
        (b.isByte() || b.isShort() || b.isInt() || b.isLong())) {
      return a.asNumber() == b.asNumber();
    }
    if ((a.isFloat() || a.isDouble() || a.isByte() || a.isShort() || a.isInt() ||
         a.isLong()) &&
        (b.isFloat() || b.isDouble() || b.isByte() || b.isShort() || b.isInt() ||
         b.isLong())) {
      return std::abs(a.asReal() - b.asReal()) <= 1e-6;
    }
    if (a.isCompound() && b.isCompound()) {
      const auto &am = a.asCompound();
      const auto &bm = b.asCompound();
      if (am.size() != bm.size())
        return false;
      for (const auto &[k, av] : am) {
        auto it = bm.find(k);
        if (it == bm.end() || !nbtEquals(av, it->second))
          return false;
      }
      return true;
    }
    if (a.isList() && b.isList()) {
      const auto &al = a.asList();
      const auto &bl = b.asList();
      if (al.size() != bl.size())
        return false;
      for (std::size_t i = 0; i < al.size(); ++i) {
        if (!nbtEquals(al[i], bl[i]))
          return false;
      }
      return true;
    }
    return false;
  };

  auto matchesNbtComponentValue = [&](const nbt::Tag &tag,
                                      const EntityComponentValueIR &expected,
                                      bool allowDyeColor,
                                      bool allowRabbitVariant) -> bool {
    switch (expected.kind) {
    case EntityComponentValueIR::Kind::String: {
      if (tag.isString())
        return matchesComponentString(tag.asStringView(), expected);
      if (tag.isByte() || tag.isShort() || tag.isInt() || tag.isLong()) {
        const std::int64_t v = tag.asNumber();
        if (allowDyeColor && v >= 0 && v < 16 &&
            matchesComponentString(dyeColorName(static_cast<std::uint8_t>(v)),
                                   expected)) {
          return true;
        }
        if (allowRabbitVariant &&
            matchesComponentString(rabbitVariantName(static_cast<int>(v)),
                                   expected)) {
          return true;
        }
      }
      return false;
    }
    case EntityComponentValueIR::Kind::Bool: {
      if (tag.isByte())
        return (tag.asNumber() != 0) == expected.boolValue;
      return false;
    }
    case EntityComponentValueIR::Kind::Number: {
      if (tag.isByte() || tag.isShort() || tag.isInt() || tag.isLong()) {
        if (expected.isInteger)
          return tag.asNumber() == expected.integerValue;
        return std::abs(static_cast<double>(tag.asNumber()) -
                        expected.numberValue) <= 1e-6;
      }
      if (tag.isFloat() || tag.isDouble()) {
        return std::abs(tag.asReal() - expected.numberValue) <= 1e-6;
      }
      return false;
    }
    case EntityComponentValueIR::Kind::JsonObject:
    case EntityComponentValueIR::Kind::JsonArray: {
      if (tag.isString()) {
        return tag.asStringView() == expected.rawJson ||
               (!expected.textComponentPlain.empty() &&
                tag.asStringView() == expected.textComponentPlain);
      }
      if (expected.nbtValue.has_value())
        return nbtEquals(tag, *expected.nbtValue);
      return false;
    }
    case EntityComponentValueIR::Kind::Null:
      return false;
    }
    return false;
  };
  auto entityMatchesComponentPrefix = [&](std::string_view entityType,
                                          std::string_view prefix) noexcept -> bool {
    if (entityType == prefix ||
        stripMinecraftNs(entityType) == stripMinecraftNs(prefix)) {
      return true;
    }
    const std::string_view eShort = stripMinecraftNs(entityType);
    const std::string_view pShort = stripMinecraftNs(prefix);
    if (pShort == "villager" && eShort == "zombie_villager")
      return true;
    if (pShort == "llama" && eShort == "trader_llama")
      return true;
    return false;
  };

  std::optional<nbt::Tag> lazySaveData;
  auto getEntitySaveData = [&]() -> const nbt::Tag & {
    if (!lazySaveData.has_value()) {
      nbt::Tag compound = nbt::Tag::makeCompound();
      entity->addAdditionalSaveData(compound);
      lazySaveData = std::move(compound);
    }
    return *lazySaveData;
  };

  for (const auto &[compId, expected] : pred.exactComponents) {
    if (compId == "minecraft:custom_name") {
      const auto &cn = entity->customName();
      if (!cn.has_value())
        return false;
      if (expected.kind == EntityComponentValueIR::Kind::String) {
        if (*cn != expected.stringValue && *cn != expected.rawJson)
          return false;
      } else if (expected.kind == EntityComponentValueIR::Kind::JsonObject ||
                 expected.kind == EntityComponentValueIR::Kind::JsonArray) {
        if (*cn != expected.rawJson && *cn != expected.textComponentPlain)
          return false;
      } else {
        return false;
      }
      continue;
    }
    if (compId == "minecraft:sheep/color") {
      const auto *sheep = dynamic_cast<const Sheep *>(entity);
      if (!sheep ||
          !matchesComponentString(dyeColorName(sheep->color()), expected)) {
        return false;
      }
      continue;
    }
    if (compId == "minecraft:mooshroom/variant") {
      const auto *mooshroom = dynamic_cast<const Mooshroom *>(entity);
      if (!mooshroom ||
          !matchesComponentString(mooshroom->variantName(), expected)) {
        return false;
      }
      continue;
    }
    if (compId == "minecraft:frog/variant") {
      const auto *frog = dynamic_cast<const Frog *>(entity);
      if (!frog || !matchesComponentString(frog->variantName(), expected))
        return false;
      continue;
    }
    if (compId == "minecraft:zombie_nautilus/variant") {
      const auto *zn = dynamic_cast<const ZombieNautilus *>(entity);
      if (!zn || !matchesComponentString(zn->variant(), expected))
        return false;
      continue;
    }
    if (compId == "minecraft:rabbit/variant") {
      if (const auto *rabbit = dynamic_cast<const Rabbit *>(entity)) {
        if (!matchesComponentString(rabbitVariantName(rabbit->rabbitVariant()),
                                    expected)) {
          return false;
        }
        continue;
      }
    }
    if (compId == "minecraft:wolf/collar") {
      if (const auto *wolf = dynamic_cast<const Wolf *>(entity)) {
        const int c = wolf->collarColor();
        if (c < 0 || c >= 16 ||
            !matchesComponentString(dyeColorName(static_cast<std::uint8_t>(c)),
                                    expected)) {
          return false;
        }
        continue;
      }
    }
    if (compId == "minecraft:cat/collar") {
      if (const auto *cat = dynamic_cast<const Cat *>(entity)) {
        const int c = cat->collarColor();
        if (c < 0 || c >= 16 ||
            !matchesComponentString(dyeColorName(static_cast<std::uint8_t>(c)),
                                    expected)) {
          return false;
        }
        continue;
      }
    }
    if (compId == "minecraft:fox/variant") {
      if (const auto *fox = dynamic_cast<const Fox *>(entity)) {
        if (!matchesComponentString(foxVariantName(fox->variantId()), expected))
          return false;
        continue;
      }
    }
    if (compId == "minecraft:parrot/variant") {
      if (const auto *parrot = dynamic_cast<const Parrot *>(entity)) {
        if (!matchesComponentString(parrotVariantName(parrot->variantId()),
                                    expected)) {
          return false;
        }
        continue;
      }
    }
    if (compId == "minecraft:salmon/size") {
      if (const auto *salmon = dynamic_cast<const Salmon *>(entity)) {
        if (!matchesComponentString(salmonSizeName(salmon->variantId()),
                                    expected)) {
          return false;
        }
        continue;
      }
    }
    if (compId == "minecraft:axolotl/variant") {
      if (const auto *axolotl = dynamic_cast<const Axolotl *>(entity)) {
        if (!matchesComponentString(axolotlVariantName(axolotl->variant()),
                                    expected)) {
          return false;
        }
        continue;
      }
    }
    if (compId == "minecraft:horse/variant") {
      if (const auto *horse = dynamic_cast<const Horse *>(entity)) {
        if (!matchesComponentString(horseVariantName(horse->variant()),
                                    expected)) {
          return false;
        }
        continue;
      }
    }
    if (compId == "minecraft:llama/variant") {
      if (const auto *llama = dynamic_cast<const Llama *>(entity)) {
        if (!matchesComponentString(llamaVariantName(llama->variant()),
                                    expected)) {
          return false;
        }
        continue;
      }
    }
    if (compId == "minecraft:shulker/color") {
      if (const auto *shulker = dynamic_cast<const Shulker *>(entity)) {
        const std::uint8_t c = shulker->getColor();
        if (c >= 16 || !matchesComponentString(dyeColorName(c), expected))
          return false;
        continue;
      }
    }
    if (compId == "minecraft:painting/variant") {
      if (const auto *painting = dynamic_cast<const PaintingEntity *>(entity)) {
        if (!matchesComponentString(painting->variant(), expected))
          return false;
        continue;
      }
    }
    if (compId == "minecraft:villager/variant") {
      if (const auto *villager = dynamic_cast<const Villager *>(entity)) {
        if (!matchesComponentString(villagerTypeName(villager->villagerType()),
                                    expected)) {
          return false;
        }
        continue;
      }
    }
    if (compId == "minecraft:tropical_fish/pattern") {
      if (const auto *fish = dynamic_cast<const TropicalFish *>(entity)) {
        if (!matchesComponentString(
                tropicalFishPatternName(fish->getPackedVariant()), expected)) {
          return false;
        }
        continue;
      }
    }
    if (compId == "minecraft:tropical_fish/base_color") {
      if (const auto *fish = dynamic_cast<const TropicalFish *>(entity)) {
        const int c = (fish->getPackedVariant() >> 16) & 0xFF;
        if (c < 0 || c >= 16 ||
            !matchesComponentString(dyeColorName(static_cast<std::uint8_t>(c)),
                                    expected)) {
          return false;
        }
        continue;
      }
    }
    if (compId == "minecraft:tropical_fish/pattern_color") {
      if (const auto *fish = dynamic_cast<const TropicalFish *>(entity)) {
        const int c = (fish->getPackedVariant() >> 24) & 0xFF;
        if (c < 0 || c >= 16 ||
            !matchesComponentString(dyeColorName(static_cast<std::uint8_t>(c)),
                                    expected)) {
          return false;
        }
        continue;
      }
    }

    const std::string_view shortComp = stripMinecraftNs(compId);
    const std::size_t slashPos = compId.find('/');
    const bool allowDye =
        compId.ends_with("/color") || compId.ends_with("/collar") ||
        compId.ends_with("/base_color") || compId.ends_with("/pattern_color");
    const bool allowRabbitVariant = (compId == "minecraft:rabbit/variant");

    // 1. Check explicit entity extraNbt `components` map or direct component key.
    if (entity->extraNbt && entity->extraNbt->isCompound()) {
      if (const nbt::Tag *compMap = entity->extraNbt->get("components");
          compMap && compMap->isCompound()) {
        const nbt::Tag *entry = compMap->get(compId);
        if (!entry)
          entry = compMap->get(shortComp);
        if (entry) {
          if (!matchesNbtComponentValue(*entry, expected, allowDye,
                                        allowRabbitVariant)) {
            return false;
          }
          continue;
        }
      }
      if (const nbt::Tag *direct = entity->extraNbt->get(compId)) {
        if (!matchesNbtComponentValue(*direct, expected, allowDye,
                                      allowRabbitVariant)) {
          return false;
        }
        continue;
      }
    }

    // 2. Entity-scoped component `<entity>/<field>` (e.g., chicken/variant,
    //    villager/variant, wolf/collar, shulker/color, painting/variant).
    if (slashPos != std::string::npos) {
      const std::string_view prefix(compId.data(), slashPos);
      const std::string_view field(compId.data() + slashPos + 1,
                                   compId.size() - slashPos - 1);
      if (!entityMatchesComponentPrefix(entity->typeName(), prefix))
        return false;

      auto findFieldTag = [&](const nbt::Tag *root) -> const nbt::Tag * {
        if (!root || !root->isCompound())
          return nullptr;
        if (const nbt::Tag *t = root->get(field))
          return t;
        if (field == "variant") {
          for (const char *k : {"variant", "Variant", "Type", "RabbitType"}) {
            if (const nbt::Tag *t = root->get(k))
              return t;
          }
          if (const nbt::Tag *vd = root->get("VillagerData");
              vd && vd->isCompound()) {
            if (const nbt::Tag *t = vd->get("type"))
              return t;
          }
        } else if (field == "collar") {
          for (const char *k : {"CollarColor", "collar_color", "collar"}) {
            if (const nbt::Tag *t = root->get(k))
              return t;
          }
        } else if (field == "color") {
          for (const char *k : {"Color", "color"}) {
            if (const nbt::Tag *t = root->get(k))
              return t;
          }
        } else if (field == "size") {
          for (const char *k : {"type", "Size", "size"}) {
            if (const nbt::Tag *t = root->get(k))
              return t;
          }
        }
        return nullptr;
      };

      const nbt::Tag *foundTag = findFieldTag(entity->extraNbt.get());
      if (!foundTag)
        foundTag = findFieldTag(&getEntitySaveData());
      if (foundTag) {
        if (!matchesNbtComponentValue(*foundTag, expected, allowDye,
                                      allowRabbitVariant)) {
          return false;
        }
        continue;
      }

      // Vanilla 26.1 default temperate variant for farm mobs without explicit NBT.
      if (field == "variant" &&
          (stripMinecraftNs(prefix) == "chicken" ||
           stripMinecraftNs(prefix) == "cow" ||
           stripMinecraftNs(prefix) == "pig")) {
        if (!matchesComponentString("minecraft:temperate", expected))
          return false;
        continue;
      }
      return false;
    }

    // 3. Generic top-level component lookup in extraNbt (e.g. custom_data or custom keys).
    if (entity->extraNbt && entity->extraNbt->isCompound()) {
      if (const nbt::Tag *t = entity->extraNbt->get(shortComp)) {
        if (!matchesNbtComponentValue(*t, expected, allowDye,
                                      allowRabbitVariant)) {
          return false;
        }
        continue;
      }
    }
    return false;
  }
  return true;
}

// ---------------------------------------------------------------------------
// CopyComponents helpers
// ---------------------------------------------------------------------------
bool shouldCopyComponent(const LootFunctionNode &fn,
                         std::string_view compId) noexcept {
  for (const auto &ex : fn.excludeComponents) {
    if (ex == compId)
      return false;
  }
  if (fn.includeComponents.empty())
    return true;
  for (const auto &inc : fn.includeComponents) {
    if (inc == compId)
      return true;
  }
  return false;
}

const nbt::Tag *blockEntityCustomName(const nbt::Tag &saved) {
  if (const auto *name = saved.get("custom_name"))
    return name;
  if (const auto *name = saved.get("CustomName"))
    return name;
  if (const auto *components = saved.get("components"))
    return components->get("minecraft:custom_name");
  return nullptr;
}

void copyCustomName(ItemComponentData &data, const nbt::Tag &name) {
  if (DataFixer::textComponentTagToString(name)) {
    data.setCustomNameTag(name);
  }
}

ItemStack copyComponentsFromBlockEntity(const LootFunctionNode &fn,
                                        ItemStack stack,
                                        const BlockEntity &be) {
  ItemComponentData data =
      stack.components ? *stack.components : ItemComponentData{};
  const nbt::Tag nbt = saveBlockEntityWithId(be);
  const nbt::Tag *beComps = nbt.get("components");

  auto copyExtraTag = [&](std::string_view compId, const nbt::Tag *legacyTag) {
    if (!shouldCopyComponent(fn, compId))
      return;
    const nbt::Tag *src = legacyTag;
    if (!src && beComps && beComps->isCompound())
      src = beComps->get(compId);
    if (src)
      data.setExtra(compId, *src);
  };

  if (shouldCopyComponent(fn, "minecraft:custom_name")) {
    if (const auto *name = blockEntityCustomName(nbt))
      copyCustomName(data, *name);
  }

  if (shouldCopyComponent(fn, "minecraft:item_name") && beComps &&
      beComps->isCompound()) {
    if (const nbt::Tag *inComp = beComps->get("minecraft:item_name");
        inComp && inComp->isString()) {
      data.setItemName(inComp->asString());
    }
  }

  if (shouldCopyComponent(fn, "minecraft:container")) {
    if (const auto *container = blockEntityCast<ContainerBlockEntity>(&be)) {
      bool anyNonEmpty = false;
      for (const auto &s : container->items) {
        if (!s.empty()) {
          anyNonEmpty = true;
          break;
        }
      }
      if (anyNonEmpty)
        data.set<ComponentId::Container>(container->items);
    } else if (const nbt::Tag *itemsTag = nbt.get("Items");
               itemsTag && itemsTag->isList()) {
      std::vector<ItemStack> decoded;
      for (const auto &entry : itemsTag->asList()) {
        if (!entry.isCompound())
          continue;
        int slot = 0;
        if (const nbt::Tag *sl = entry.get("Slot"); sl && sl->isInteger()) {
          slot = static_cast<int>(sl->asNumber());
        }
        if (slot < 0 || slot > 255)
          continue;
        if (auto item = decodeItemStackNbt(entry)) {
          if (static_cast<std::size_t>(slot) >= decoded.size())
            decoded.resize(static_cast<std::size_t>(slot) + 1);
          decoded[static_cast<std::size_t>(slot)] = std::move(*item);
        }
      }
      if (!decoded.empty())
        data.set<ComponentId::Container>(std::move(decoded));
    } else if (beComps && beComps->isCompound()) {
      if (const nbt::Tag *cTag = beComps->get("minecraft:container");
          cTag && cTag->isList()) {
        for (const auto &entry : cTag->asList()) {
          if (!entry.isCompound())
            continue;
          const nbt::Tag *sl = entry.get("slot");
          const nbt::Tag *it = entry.get("item");
          if (!sl || !sl->isInteger() || !it)
            continue;
          const int slot = static_cast<int>(sl->asNumber());
          if (slot < 0 || slot > 255)
            continue;
          if (auto item = decodeItemStackNbt(*it)) {
            auto &ci = data.getOrEmplace<ComponentId::Container>();
            if (static_cast<std::size_t>(slot) >= ci.size())
              ci.resize(static_cast<std::size_t>(slot) + 1);
            ci[static_cast<std::size_t>(slot)] = std::move(*item);
          }
        }
      }
    }
  }

  copyExtraTag("minecraft:lock",
               nbt.get("Lock") ? nbt.get("Lock") : nbt.get("lock"));
  copyExtraTag("minecraft:bees",
               nbt.get("bees") ? nbt.get("bees") : nbt.get("Bees"));
  copyExtraTag("minecraft:banner_patterns", nbt.get("patterns"));
  copyExtraTag("minecraft:pot_decorations", nbt.get("sherds"));
  copyExtraTag("minecraft:profile", nbt.get("profile"));
  copyExtraTag("minecraft:note_block_sound", nbt.get("note_block_sound"));

  if (shouldCopyComponent(fn, "minecraft:container_loot")) {
    if (const nbt::Tag *lt = nbt.get("LootTable"); lt && lt->isString()) {
      nbt::Tag lootComp = nbt::Tag::makeCompound();
      lootComp.put("loot_table", *lt);
      if (const nbt::Tag *seedTag = nbt.get("LootTableSeed");
          seedTag && seedTag->isInteger()) {
        lootComp.put("seed", *seedTag);
      }
      data.setExtra(ComponentId::ContainerLoot, std::move(lootComp));
    } else if (beComps && beComps->isCompound()) {
      if (const nbt::Tag *cl = beComps->get("minecraft:container_loot"))
        data.setExtra(ComponentId::ContainerLoot, *cl);
    }
  }

  if (beComps && beComps->isCompound()) {
    for (const auto &[rawKey, val] : beComps->asCompound()) {
      const std::string key = canonicalName(rawKey);
      if (key == "minecraft:custom_name" || key == "minecraft:item_name" ||
          key == "minecraft:container" || key == "minecraft:lock" ||
          key == "minecraft:bees" || key == "minecraft:banner_patterns" ||
          key == "minecraft:pot_decorations" || key == "minecraft:profile" ||
          key == "minecraft:note_block_sound" ||
          key == "minecraft:container_loot") {
        continue;
      }
      if (shouldCopyComponent(fn, key))
        data.setExtra(key, val);
    }
  }

  return withItemComponents(std::move(stack), std::move(data));
}

ItemStack copyComponentsFromStack(const LootFunctionNode &fn, ItemStack stack,
                                  const ItemStack &source) {
  if (stack.empty() || source.empty())
    return stack;

  bool copied = false;
  nbt::Tag target = encodeItemStackNbt(stack);
  auto components = target.get("components") ? *target.get("components")
                                             : nbt::Tag::makeCompound();
  const auto copy = [&](const nbt::Tag *layer) {
    if (!layer)
      return;
    for (const auto &[id, value] : layer->asCompound()) {
      if (!id.starts_with('!') && shouldCopyComponent(fn, id) &&
          !itemIsComponentRemoved(source, id)) {
        components.erase("!" + id);
        components.put(id, value);
        copied = true;
      }
    }
  };
  const auto &prototype = detail::itemPrototypeData();
  copy(prototype.get("common"));
  copy(prototype.get("items")->get(source.id()));
  const auto patch = encodeItemStackNbt(source);
  copy(patch.get("components"));
  if (!copied)
    return stack;
  target.put("components", std::move(components));
  target.put("count", nbt::Tag::makeInt(1));
  if (const auto updated = decodeItemStackNbt(target))
    stack.components = updated->components;
  return stack;
}

ItemStack withLootName(ItemStack stack, const std::string &id, nbt::Tag name) {
  if (stack.empty())
    return stack;
  auto encoded = encodeItemStackNbt(stack);
  auto patch = encoded.get("components") ? *encoded.get("components")
                                        : nbt::Tag::makeCompound();
  patch.erase("!" + id);
  patch.put(id, std::move(name));
  encoded.put("components", std::move(patch));
  encoded.put("count", nbt::Tag::makeInt(1));
  if (const auto updated = decodeItemStackNbt(encoded))
    stack.components = updated->components;
  return stack;
}

// ---------------------------------------------------------------------------
// Pool Entry Expansion & Emission
// ---------------------------------------------------------------------------
struct ExpandedChoice {
  const LootEntry *entry = nullptr;
  const Item *tagItem = nullptr;
  int weight = 0;
};

struct DecoratedEmitState {
  const std::vector<LootFunctionNode> *functions = nullptr;
  LootContext *context = nullptr;
  const LootStackSink *downstream = nullptr;
};

void emitWithFunctions(void *ctx, ItemStack stack) {
  auto *state = static_cast<DecoratedEmitState *>(ctx);
  if (state->functions && !state->functions->empty()) {
    stack =
        applyLootFunctions(*state->functions, std::move(stack), *state->context);
  }
  (*state->downstream)(std::move(stack));
}

void emitSplitterCallback(void *ctx, ItemStack stack) {
  const auto *downstream = static_cast<const LootStackSink *>(ctx);
  LootTable::splitAndEmit(std::move(stack), *downstream);
}

void emitCollectVector(void *ctx, ItemStack stack) {
  auto *vec = static_cast<std::vector<ItemStack> *>(ctx);
  vec->push_back(std::move(stack));
}

const Entity *resolveLootTargetEntity(LootEntityTarget target,
                                     const LootContext &context) noexcept {
  return context.params().entity(static_cast<LootContextTarget>(target));
}

const Entity *resolveCopyEntity(const LootFunctionNode &fn,
                                const LootContext &context) {
  using Source = LootFunctionNode::CopySource;
  switch (fn.copySource) {
  case Source::This:
    return resolveLootTargetEntity(fn.entityTarget, context);
  case Source::AttackingEntity:
    return context.params().entity(LootContextTarget::Attacker);
  case Source::DirectAttackingEntity:
    return context.params().entity(LootContextTarget::DirectAttacker);
  case Source::LastDamagePlayer:
    return context.params().entity(LootContextTarget::AttackingPlayer);
  default:
    return nullptr;
  }
}

const nbt::Tag &unwrapTextListEntry(const nbt::Tag &entry) {
  if (entry.isCompound() && entry.asCompound().size() == 1) {
    if (const auto *wrapped = entry.get(""))
      return *wrapped;
  }
  return entry;
}

void resolveLootText(nbt::Tag &text, const Entity &entity, World *world,
                     unsigned depth = 0) {
  if (depth >= 64)
    return;
  if (text.isList()) {
    for (auto &child : text.asList())
      resolveLootText(child, entity, world, depth + 1);
    return;
  }
  if (!text.isCompound())
    return;
  for (const char *key : {"extra", "with", "separator", ""}) {
    if (auto *child = text.get(key))
      resolveLootText(*child, entity, world, depth + 1);
  }
  const auto *selector = text.get("selector");
  if (!selector || !selector->asStringView().starts_with('@'))
    return;
  std::vector<const Entity *> selected;
  if (selector->asStringView() == "@s") {
    selected.push_back(&entity);
  } else {
    if (!world)
      return;
    command::StringReader reader(selector->asStringView());
    const auto parsed = command::parseEntitySelector(reader, false, false);
    if (!parsed || reader.canRead())
      return;
    command::Context ctx;
    ctx.world = world;
    command::Source source;
    source.world = world;
    source.entity = const_cast<Entity *>(&entity);
    source.position = entity.position;
    source.permissionLevel = 2;
    const auto matches = parsed->findEntities(ctx, source);
    selected.assign(matches.begin(), matches.end());
  }
  const auto *separator = text.get("separator");
  const std::string join =
      separator ? DataFixer::textComponentTagToString(*separator).value_or(", ")
                : ", ";
  std::string names;
  for (std::size_t i = 0; i < selected.size(); ++i) {
    if (i != 0)
      names += join;
    const Entity &match = *selected[i];
    if (match.customName())
      names += *match.customName();
    else if (match.isPlayer())
      names += static_cast<const ServerPlayer &>(match).username;
    else
      names += match.typeName();
  }
  text.erase("selector");
  text.erase("separator");
  text.put("text", nbt::Tag::makeString(names));
}

template <typename T>
std::vector<T> applyListOperation(const std::vector<T> &original,
                                  const std::vector<T> &replacement,
                                  const LootFunctionNode::ListOpSpec &op,
                                  std::size_t maxSize = 256) {
  switch (op.mode) {
  case LootFunctionNode::ListOpMode::ReplaceAll:
    return replacement.size() > maxSize ? original : replacement;
  case LootFunctionNode::ListOpMode::Append: {
    if (original.size() + replacement.size() > maxSize)
      return original;
    std::vector<T> out = original;
    out.insert(out.end(), replacement.begin(), replacement.end());
    return out;
  }
  case LootFunctionNode::ListOpMode::Insert: {
    const std::size_t off = static_cast<std::size_t>(std::max(0, op.offset));
    if (off > original.size() || original.size() + replacement.size() > maxSize)
      return original;
    std::vector<T> out;
    out.reserve(original.size() + replacement.size());
    out.insert(out.end(), original.begin(), original.begin() + off);
    out.insert(out.end(), replacement.begin(), replacement.end());
    out.insert(out.end(), original.begin() + off, original.end());
    return out;
  }
  case LootFunctionNode::ListOpMode::ReplaceSection: {
    const std::size_t off = static_cast<std::size_t>(std::max(0, op.offset));
    if (off > original.size())
      return original;
    const std::size_t span =
        op.size.has_value()
            ? static_cast<std::size_t>(std::max(0, *op.size))
            : replacement.size();
    const std::size_t resume = std::min(original.size(), off + span);
    const std::size_t newSize = off + replacement.size() + (original.size() - resume);
    if (newSize > maxSize)
      return original;
    std::vector<T> out;
    out.reserve(newSize);
    out.insert(out.end(), original.begin(), original.begin() + off);
    out.insert(out.end(), replacement.begin(), replacement.end());
    out.insert(out.end(), original.begin() + resume, original.end());
    return out;
  }
  }
  return original;
}

void mergeNbtCompounds(nbt::Tag &dst, const nbt::Tag &src) {
  if (!dst.isCompound())
    dst = nbt::Tag::makeCompound();
  if (!src.isCompound())
    return;
  for (const auto &[k, v] : src.asCompound()) {
    if (v.isCompound()) {
      nbt::Tag *existing = dst.get(k);
      if (existing && existing->isCompound()) {
        mergeNbtCompounds(*existing, v);
        continue;
      }
    }
    dst.put(k, v);
  }
}

template <typename Output>
void forEachLootTagItem(const LootEntry &entry, const World *world,
                        const Output &output) {
  if (world && !entry.tagName.empty()) {
    const auto tags = world->tagBundlePtr();
    const auto &entries = tags->items.entries();
    if (const auto found = entries.find(entry.tagName); found != entries.end()) {
      for (const auto &name : found->second) {
        if (const Item *item = itemByName(name))
          output(*item);
      }
    }
  } else {
    for (const Item *item : entry.resolvedTagItems) {
      if (item)
        output(*item);
    }
  }
}

template <typename Output>
bool expandEntry(const LootEntry &entry, LootContext &context,
                 const Output &output) {
  if (!evaluateLootConditions(entry.conditions, context))
    return false;

  switch (entry.type) {
  case LootEntry::Type::Alternatives:
    for (const LootEntry &child : entry.children) {
      if (expandEntry(child, context, output))
        return true;
    }
    return false;
  case LootEntry::Type::Group:
    if (entry.children.size() == 1)
      return expandEntry(entry.children.front(), context, output);
    for (const LootEntry &child : entry.children)
      (void)expandEntry(child, context, output);
    return true;
  case LootEntry::Type::Sequence:
    for (const LootEntry &child : entry.children) {
      if (!expandEntry(child, context, output))
        return false;
    }
    return true;
  case LootEntry::Type::Tag:
    if (entry.expand) {
      forEachLootTagItem(entry, context.world(), [&](const Item &item) {
        output(ExpandedChoice{&entry, &item});
      });
      return true;
    }
    [[fallthrough]];
  case LootEntry::Type::Item:
  case LootEntry::Type::LootTable:
  case LootEntry::Type::Empty:
  case LootEntry::Type::Dynamic:
    output(ExpandedChoice{&entry});
    return true;
  }
  return false;
}

void createEntryItemStacks(const ExpandedChoice &choice, LootContext &context,
                           const LootStackSink &output) {
  const LootEntry &entry = *choice.entry;

  if (choice.tagItem != nullptr) {
    // 26.1 TagEntry.expandTag: 每个标签成员作为独立条目直接产出，不额外套用复合函数。
    output(itemStack(*choice.tagItem, 1));
    return;
  }

  DecoratedEmitState deco{&entry.functions, &context, &output};
  LootStackSink decorated{&deco, &emitWithFunctions};
  const LootStackSink &sink =
      entry.functions.empty() ? output : decorated;

  switch (entry.type) {
  case LootEntry::Type::Item: {
    if (entry.resolvedItem) {
      sink(itemStack(*entry.resolvedItem, 1));
    } else if (!entry.itemName.empty()) {
      sink(itemStack(entry.itemName, 1));
    }
    break;
  }
  case LootEntry::Type::Empty:
    break;
  case LootEntry::Type::Tag: {
    forEachLootTagItem(entry, context.world(), [&](const Item &item) {
      sink(itemStack(item, 1));
    });
    break;
  }
  case LootEntry::Type::Dynamic: {
    // 26.1 DynamicLoot: LootPoolSingletonContainer 在 createItemStack 外层套用函数。
    LootStackSink dynamicSink = sink;
    context.addDynamicDrops(entry.dynamicName, dynamicSink);
    break;
  }
  case LootEntry::Type::LootTable: {
    const LootTable *nested = entry.inlineTable.get();
    if (!nested && entry.tableId.has_value()) {
      const LootTableRegistry *reg =
          context.registry() ? context.registry() : &defaultLootTableRegistry();
      nested = reg->find(*entry.tableId);
    }
    if (nested) {
      nested->getRandomItemsRaw(context, sink);
    }
    break;
  }
  case LootEntry::Type::Alternatives:
  case LootEntry::Type::Group:
  case LootEntry::Type::Sequence:
    break;
  }
}

} // namespace

float LevelBasedValueIR::calculate(int level) const noexcept {
  switch (kind) {
  case Kind::Constant:
    return a;
  case Kind::Linear:
    return a + b * static_cast<float>(wrapAdd32(level, -1));
  case Kind::Lookup:
    if (level >= 1 && static_cast<std::size_t>(level) <= lookupValues.size())
      return lookupValues[static_cast<std::size_t>(level - 1)];
    return first ? first->calculate(level) : 0.0f;
  case Kind::Clamped: {
    const float v = first ? first->calculate(level) : 0.0f;
    return std::min(std::max(v, a), b);
  }
  case Kind::Fraction: {
    const float den = second ? second->calculate(level) : 0.0f;
    if (den == 0.0f)
      return 0.0f;
    const float num = first ? first->calculate(level) : 0.0f;
    return num / den;
  }
  case Kind::LevelsSquared:
    return static_cast<float>(wrapMul32(level, level)) + a;
  case Kind::Exponent: {
    const float base = first ? first->calculate(level) : 0.0f;
    const float powVal = second ? second->calculate(level) : 0.0f;
    return std::pow(base, powVal);
  }
  }
  return 0.0f;
}

int LootEntry::effectiveWeight(float luck) const noexcept {
  // 26.1 LootPoolSingletonContainer.EntryBase.getWeight:
  // Math.max(Mth.floor(this.weight + this.quality * luck), 0)
  const float qualityBonus = static_cast<float>(quality) * luck;
  const float raw = static_cast<float>(weight) + qualityBonus;
  return std::max(javaFloorInt(raw), 0);
}

void LootPool::addRandomItems(LootContext &context,
                              const LootStackSink &output) const {
  if (!evaluateLootConditions(conditions, context))
    return;

  DecoratedEmitState deco{&functions, &context, &output};
  LootStackSink decorated{&deco, &emitWithFunctions};
  const LootStackSink &sink = functions.empty() ? output : decorated;

  // 26.1 LootPool.java:100:
  // int count = this.rolls.getInt(context) + Mth.floor(this.bonusRolls.getFloat(context) * context.getLuck());
  const int baseRolls = rolls.getInt(context);
  const float bonus = bonusRolls.getFloat(context) * context.luck();
  const int rollCount = wrapAdd32(baseRolls, javaFloorInt(bonus));

  if (rollCount <= 0)
    return;

  std::vector<ExpandedChoice> validEntries;
  for (int i = 0; i < rollCount; ++i) {
    validEntries.clear();
    int totalWeight = 0;
    auto collect = [&](ExpandedChoice choice) {
      choice.weight = choice.entry->effectiveWeight(context.luck());
      if (choice.weight > 0) {
        totalWeight = wrapAdd32(totalWeight, choice.weight);
        validEntries.push_back(choice);
      }
    };
    for (const LootEntry &entry : entries)
      (void)expandEntry(entry, context, collect);
    if (totalWeight <= 0 || validEntries.empty())
      continue;
    if (validEntries.size() == 1) {
      createEntryItemStacks(validEntries[0], context, sink);
    } else {
      int pick = context.random().nextInt(totalWeight);
      for (const ExpandedChoice &choice : validEntries) {
        pick -= choice.weight;
        if (pick < 0) {
          createEntryItemStacks(choice, context, sink);
          break;
        }
      }
    }
  }
}

void LootTable::splitAndEmit(ItemStack stack, const LootStackSink &output) {
  if (stack.empty())
    return;
  const int maxStack = std::max(1, stack.maxStackSize());
  if (stack.count < maxStack) {
    output(std::move(stack));
    return;
  }
  int remaining = stack.count;
  while (remaining > 0) {
    ItemStack copy = stack;
    copy.count = std::min(maxStack, remaining);
    remaining -= copy.count;
    output(std::move(copy));
  }
}

void LootTable::getRandomItemsRaw(const LootParams &params,
                                  const LootStackSink &output) const {
  LootContext context =
      LootContext::Builder(params).create(
          randomSequence.has_value()
              ? std::optional<std::string_view>(*randomSequence)
              : std::nullopt);
  getRandomItemsRaw(context, output);
}

void LootTable::getRandomItemsRaw(LootContext &context,
                                  const LootStackSink &output) const {
  if (!context.pushVisitedTable(this)) {
    if (context.hasVisitedTable(this))
      context.recordCycleDetected();
    return;
  }

  struct VisitedTableGuard {
    LootContext &context;
    const LootTable *table;
    ~VisitedTableGuard() { context.popVisitedTable(table); }
  } visited{context, this};

  DecoratedEmitState deco{&functions, &context, &output};
  LootStackSink decorated{&deco, &emitWithFunctions};
  const LootStackSink &sink = functions.empty() ? output : decorated;

  for (const LootPool &pool : pools) {
    pool.addRandomItems(context, sink);
  }
}

void LootTable::getRandomItems(const LootParams &params,
                               const LootStackSink &output) const {
  LootStackSink splitter{const_cast<LootStackSink *>(&output),
                         &emitSplitterCallback};
  getRandomItemsRaw(params, splitter);
}

void LootTable::getRandomItems(const LootParams &params,
                               std::int64_t optionalSeed,
                               const LootStackSink &output) const {
  LootContext context =
      LootContext::Builder(params)
          .withOptionalRandomSeed(optionalSeed)
          .create(randomSequence.has_value()
                      ? std::optional<std::string_view>(*randomSequence)
                      : std::nullopt);
  getRandomItems(context, output);
}

void LootTable::getRandomItems(LootContext &context,
                               const LootStackSink &output) const {
  LootStackSink splitter{const_cast<LootStackSink *>(&output),
                         &emitSplitterCallback};
  getRandomItemsRaw(context, splitter);
}

std::vector<ItemStack>
LootTable::getRandomItems(const LootParams &params) const {
  std::vector<ItemStack> out;
  LootStackSink sink{&out, &emitCollectVector};
  getRandomItems(params, sink);
  return out;
}

std::vector<ItemStack>
LootTable::getRandomItems(const LootParams &params,
                          std::int64_t optionalSeed) const {
  std::vector<ItemStack> out;
  LootStackSink sink{&out, &emitCollectVector};
  getRandomItems(params, optionalSeed, sink);
  return out;
}

std::vector<ItemStack> LootTable::getRandomItems(LootContext &context) const {
  std::vector<ItemStack> out;
  LootStackSink sink{&out, &emitCollectVector};
  getRandomItems(context, sink);
  return out;
}

namespace {

template <typename T>
void javaShuffleList(std::vector<T> &list, LootRng &rng) {
  for (std::size_t i = list.size(); i > 1; --i) {
    const std::size_t swapTo =
        static_cast<std::size_t>(rng.nextInt(static_cast<std::int32_t>(i)));
    std::swap(list[i - 1], list[swapTo]);
  }
}

void shuffleAndSplitContainerItems(std::vector<ItemStack> &result,
                                   int availableSlots, LootRng &rng) {
  std::vector<ItemStack> splittable;
  std::vector<ItemStack> singletons;
  singletons.reserve(result.size());
  for (auto &stack : result) {
    if (stack.empty())
      continue;
    if (stack.count > 1)
      splittable.push_back(std::move(stack));
    else
      singletons.push_back(std::move(stack));
  }
  result = std::move(singletons);

  while (availableSlots - static_cast<int>(result.size()) -
                 static_cast<int>(splittable.size()) >
             0 &&
         !splittable.empty()) {
    const int pick = rng.nextIntBetweenInclusive(
        0, static_cast<std::int32_t>(splittable.size() - 1));
    ItemStack chosen = std::move(splittable[static_cast<std::size_t>(pick)]);
    splittable.erase(splittable.begin() + pick);

    const int maxHalf = std::max(1, chosen.count / 2);
    const int remove = rng.nextIntBetweenInclusive(1, maxHalf);
    ItemStack copy = chosen;
    copy.count = remove;
    chosen.count -= remove;

    if (chosen.count > 1 && rng.nextBoolean())
      splittable.push_back(std::move(chosen));
    else if (!chosen.empty())
      result.push_back(std::move(chosen));

    if (copy.count > 1 && rng.nextBoolean())
      splittable.push_back(std::move(copy));
    else if (!copy.empty())
      result.push_back(std::move(copy));
  }

  for (auto &rem : splittable) {
    if (!rem.empty())
      result.push_back(std::move(rem));
  }
  javaShuffleList(result, rng);
}

} // namespace

void LootTable::fill(ContainerBlockEntity &container, const LootParams &params,
                     std::int64_t optionalRandomSeed) const {
  LootContext context =
      LootContext::Builder(params)
          .withOptionalRandomSeed(optionalRandomSeed)
          .create(randomSequence.has_value()
                      ? std::optional<std::string_view>(*randomSequence)
                      : std::nullopt);
  std::vector<ItemStack> itemStacks = getRandomItems(context);
  LootRng &rng = context.random();

  std::vector<int> availableSlots;
  availableSlots.reserve(static_cast<std::size_t>(container.containerSize()));
  for (int i = 0; i < container.containerSize(); ++i) {
    if (container.getItem(i).empty())
      availableSlots.push_back(i);
  }
  javaShuffleList(availableSlots, rng);
  shuffleAndSplitContainerItems(
      itemStacks, static_cast<int>(availableSlots.size()), rng);

  for (auto &stack : itemStacks) {
    if (availableSlots.empty())
      return;
    const int slot = availableSlots.back();
    availableSlots.pop_back();
    if (stack.empty())
      container.setItem(slot, ItemStack{});
    else
      container.setItem(slot, stack);
  }
}

bool isConditionSupported(LootConditionNode::Kind kind) noexcept {
  return kind != LootConditionNode::Kind::Unknown;
}

bool isFunctionSupported(LootFunctionNode::Kind kind) noexcept {
  return kind != LootFunctionNode::Kind::Unknown;
}

bool isConditionSupportedInLt1(LootConditionNode::Kind) noexcept {
  // All 12 vanilla conditions are implemented in LT-2.
  return false;
}

bool isFunctionSupportedInLt1(LootFunctionNode::Kind kind) noexcept {
  switch (kind) {
  case LootFunctionNode::Kind::SetCount:
  case LootFunctionNode::Kind::SetPotion:
  case LootFunctionNode::Kind::EnchantRandomly:
  case LootFunctionNode::Kind::SetEnchantments:
  case LootFunctionNode::Kind::SetDamage:
    return true;
  default:
    return false;
  }
}

bool evaluateLootCondition(const LootConditionNode &cond,
                           LootContext &context) {
  switch (cond.kind) {
  case LootConditionNode::Kind::SurvivesExplosion: {
    if (context.params().explosionRadius.has_value()) {
      const float probability = 1.0f / *context.params().explosionRadius;
      return context.random().nextFloat() <= probability;
    }
    return true;
  }
  case LootConditionNode::Kind::BlockStateProperty: {
    if (!context.params().blockState.has_value())
      return false;
    const BlockState &state = *context.params().blockState;
    if (cond.resolvedBlock) {
      if (!state.is(*cond.resolvedBlock))
        return false;
    } else if (state.name() != cond.blockName) {
      return false;
    }
    return matchStateProperties(state, cond.stateProperties);
  }
  case LootConditionNode::Kind::MatchTool: {
    const ItemStack *tool = context.params().tool;
    if (!tool)
      return false;
    return !cond.itemPredicate.has_value() ||
           matchItemPredicate(*tool, *cond.itemPredicate, context.world());
  }
  case LootConditionNode::Kind::EntityProperties: {
    const Entity *target = resolveLootTargetEntity(cond.entityTarget, context);
    return !cond.entityPredicate ||
           matchEntityPredicate(context.world(), context.params().origin,
                                target, *cond.entityPredicate);
  }
  case LootConditionNode::Kind::AnyOf: {
    for (const LootConditionNode &child : cond.children) {
      if (evaluateLootCondition(child, context))
        return true;
    }
    return false;
  }
  case LootConditionNode::Kind::AllOf: {
    return evaluateLootConditions(cond.children, context);
  }
  case LootConditionNode::Kind::TableBonus: {
    if (cond.chances.empty())
      return false;
    const ItemStack *tool = context.params().tool;
    const int level = tool ? tool->enchantmentLevel(cond.enchantment) : 0;
    const std::size_t idx = static_cast<std::size_t>(
        std::clamp(level, 0, static_cast<int>(cond.chances.size()) - 1));
    return context.random().nextFloat() < cond.chances[idx];
  }
  case LootConditionNode::Kind::KilledByPlayer: {
    return context.params().lastDamagePlayer != nullptr;
  }
  case LootConditionNode::Kind::Inverted: {
    if (cond.children.empty())
      return false;
    return !evaluateLootCondition(cond.children[0], context);
  }
  case LootConditionNode::Kind::RandomChance: {
    const float probability = cond.chance.getFloat(context);
    return context.random().nextFloat() < probability;
  }
  case LootConditionNode::Kind::RandomChanceWithEnchantedBonus: {
    Entity *killer = context.params().attackingEntity;
    int level = 0;
    if (killer && killer->isLiving()) {
      level = EnchantmentHelper::getEnchantmentLevel(
          *static_cast<const LivingEntity *>(killer), cond.enchantment);
    }
    const float chance = level > 0 ? cond.enchantedChance.calculate(level)
                                   : cond.unenchantedChance;
    return context.random().nextFloat() < chance;
  }
  case LootConditionNode::Kind::DamageSourceProperties: {
    const DamageSource *dmg = context.params().damageSource;
    const auto &origin = context.params().origin;
    if (!dmg || !origin.has_value())
      return false;
    if (!cond.damageSourcePredicate.has_value())
      return true;
    const auto &dp = *cond.damageSourcePredicate;
    for (const auto &[tagId, expected] : dp.tags) {
      if (damageSourceHasTag(*dmg, tagId) != expected)
        return false;
    }
    if (dp.directEntity &&
        !matchEntityPredicate(context.world(), origin, dmg->directEntity,
                              *dp.directEntity)) {
      return false;
    }
    if (dp.sourceEntity &&
        !matchEntityPredicate(context.world(), origin, dmg->causingEntity,
                              *dp.sourceEntity)) {
      return false;
    }
    if (dp.isDirect.has_value()) {
      const bool actualIsDirect = (dmg->causingEntity == dmg->directEntity);
      if (actualIsDirect != *dp.isDirect)
        return false;
    }
    return true;
  }
  case LootConditionNode::Kind::LocationCheck: {
    const auto &origin = context.params().origin;
    if (!origin.has_value())
      return false;
    if (!cond.locationPredicate.has_value())
      return true;
    // LocationCheck offsets the continuous coordinates before block lookup.
    return matchLocationPredicate(context.world(), origin->x + cond.offsetX,
                                  origin->y + cond.offsetY,
                                  origin->z + cond.offsetZ,
                                  *cond.locationPredicate);
  }
  case LootConditionNode::Kind::EnvironmentAttributeCheck: {
    const World *w = context.world();
    if (!w)
      return false;
    std::optional<Pos> pos;
    if (context.params().origin)
      pos = containingBlockPos(*context.params().origin);
    return testEnvironmentAttributeValue(*w, pos, cond.attributeId,
                                         cond.attributeValue);
  }
  case LootConditionNode::Kind::WeatherCheck: {
    const World *w = context.world();
    if (!w)
      return false;
    if (cond.raining.has_value() && *cond.raining != w->isRaining())
      return false;
    if (cond.thundering.has_value() && *cond.thundering != w->isThundering())
      return false;
    return true;
  }
  case LootConditionNode::Kind::TimeCheck: {
    const World *w = context.world();
    if (!w)
      return false;
    const auto ticks = lootClockTicks(*w, cond.clockId);
    if (!ticks)
      return false;
    std::int64_t time = *ticks;
    if (const auto period = cond.timePeriod) {
      if (*period == 0)
        throw std::domain_error("time_check period is zero");
      // Java defines MIN_VALUE % -1 as zero.
      time = *period == -1 ? 0 : time % *period;
    }
    return cond.timeRange.test(context, static_cast<std::int32_t>(time));
  }
  case LootConditionNode::Kind::ValueCheck: {
    return cond.valueRange.test(context, cond.checkValue.getInt(context));
  }
  case LootConditionNode::Kind::EntityScores: {
    const World *w = context.world();
    const Entity *ent = resolveLootTargetEntity(cond.entityTarget, context);
    if (!w || !ent)
      return false;
    const std::string holder = entityScoreboardName(*ent);
    if (holder.empty())
      return false;
    const Scoreboard &sb = w->scoreboard();
    for (const auto &[objName, range] : cond.entityScores) {
      if (!sb.getObjective(objName))
        return false;
      const Score *info = sb.getPlayerScoreInfo(holder, objName);
      if (!info || !range.test(context, info->value))
        return false;
    }
    return true;
  }
  case LootConditionNode::Kind::EnchantmentActiveCheck: {
    return context.params().enchantmentActive == cond.enchantmentActive;
  }
  case LootConditionNode::Kind::Unknown:
    context.recordUnsupportedCondition();
    return false;
  }
  context.recordUnsupportedCondition();
  return false;
}

bool evaluateLootConditions(const std::vector<LootConditionNode> &conditions,
                            LootContext &context) {
  for (const LootConditionNode &cond : conditions) {
    if (!evaluateLootCondition(cond, context))
      return false;
  }
  return true;
}

namespace {

std::vector<const EnchantmentSpec *> lootEnchantmentOptions(
    const LootFunctionNode &fn) {
  std::vector<const EnchantmentSpec *> options;
  if (!fn.optionTag && (fn.hasEnchantOptions || !fn.optionIds.empty())) {
    for (const auto &id : fn.optionIds) {
      if (const auto *spec = findEnchantmentSpec(id))
        options.push_back(spec);
    }
    return options;
  }
  for (const auto &spec : allEnchantments()) {
    if (!fn.optionTag || enchantmentInTag(spec, *fn.optionTag))
      options.push_back(&spec);
  }
  return options;
}

bool lootEnchantmentSupports(const ItemStack &stack, std::string_view tag,
                             const World *world) {
  return (world ? world->hasItemTag(stack.id(), tag)
                : itemHasTag(stack.id(), tag)).value_or(false);
}

// EnchantmentHelper.selectEnchantment, with candidates in holder-set order.
std::vector<EnchantmentInstance> selectLootEnchantments(
    LootRng &rng, const ItemStack &stack, int cost,
    const std::vector<const EnchantmentSpec *> &options, const World *world) {
  if (itemIsComponentRemoved(stack, "minecraft:enchantable"))
    return {};
  int enchantability = stack.item()->enchantableValue();
  if (stack.components) {
    if (const nbt::Tag *enchTag = stack.components->getExtra(ComponentId::Enchantable)) {
      const nbt::Tag *value = enchTag->get("value");
      if (value && value->isInteger() && value->asNumber() > 0 &&
          value->asNumber() <= std::numeric_limits<int>::max())
        enchantability = static_cast<int>(value->asNumber());
    }
  }
  if (enchantability <= 0)
    return {};
  const int bound = enchantability / 4 + 1;
  const int firstBonus = rng.nextInt(bound);
  const int secondBonus = rng.nextInt(bound);
  cost = wrapAdd32(cost, 1 + firstBonus + secondBonus);
  const float firstFloat = rng.nextFloat();
  const float variation = (firstFloat + rng.nextFloat() - 1.0f) * 0.15f;
  const float base = static_cast<float>(cost);
  cost = std::max(1, javaMathRound(base + base * variation));

  std::vector<EnchantmentInstance> candidates;
  const bool book = stack.is(Items::BOOK);
  for (const EnchantmentSpec *spec : options) {
    const auto primaryTag = spec->primaryItemsTag.empty()
                                ? spec->supportedItemsTag : spec->primaryItemsTag;
    if (!book && !lootEnchantmentSupports(stack, primaryTag, world))
      continue;
    for (int level = spec->maxLevel; level >= 1; --level) {
      if (cost >= spec->minCost(level) && cost <= spec->maxCost(level)) {
        candidates.push_back({spec, level});
        break;
      }
    }
  }
  std::vector<EnchantmentInstance> selected;
  if (candidates.empty())
    return selected;

  auto selectOne = [&] {
    int weight = 0;
    for (const auto &candidate : candidates)
      weight += candidate.spec->weight;
    int pick = rng.nextInt(weight);
    for (const auto &candidate : candidates) {
      pick -= candidate.spec->weight;
      if (pick < 0) {
        selected.push_back(candidate);
        return;
      }
    }
  };

  selectOne();
  while (rng.nextInt(50) <= cost) {
    const auto *last = selected.back().spec;
    std::erase_if(candidates, [&](const EnchantmentInstance &candidate) {
      return !enchantmentsAreCompatible(*last, *candidate.spec);
    });
    if (candidates.empty())
      break;
    selectOne();
    cost /= 2;
  }
  return selected;
}

ItemStack addLootEnchantments(ItemStack stack,
                              std::span<const EnchantmentInstance> selected,
                              std::optional<int> additionalCost) {
  if (stack.is(Items::BOOK))
    stack = itemStack(Items::ENCHANTED_BOOK, 1);
  ItemComponentData data =
      stack.components ? *stack.components : ItemComponentData{};
  if (!selected.empty()) {
    const bool stored = stack.is(Items::ENCHANTED_BOOK);
    auto &enchantments = stored ? data.getOrEmplace<ComponentId::StoredEnchantments>()
                                : data.getOrEmplace<ComponentId::Enchantments>();
    for (const auto &chosen : selected) {
      auto &level = enchantments[std::string(chosen.spec->id)];
      level = std::max(level, chosen.level);
    }
  }
  if (additionalCost) {
    data.setExtra(ComponentId::AdditionalTradeCost,
                  nbt::Tag::makeInt(*additionalCost));
  }
  return withItemComponents(std::move(stack), std::move(data));
}

bool validLootComponentValue(std::string_view key, const nbt::Tag &value) {
  auto integerIn = [&](std::int64_t min, std::int64_t max) {
    return value.isInteger() && value.asNumber() >= min && value.asNumber() <= max;
  };
  constexpr int maxInt = std::numeric_limits<std::int32_t>::max();
  if (key == "minecraft:max_stack_size")
    return integerIn(1, 99);
  if (key == "minecraft:max_damage")
    return integerIn(1, maxInt);
  if (key == "minecraft:damage" || key == "minecraft:repair_cost")
    return integerIn(0, maxInt);
  if (key == "minecraft:enchantable") {
    const auto *enchantability = value.get("value");
    return enchantability && enchantability->isInteger() &&
           enchantability->asNumber() > 0 && enchantability->asNumber() <= maxInt;
  }
  if (key == "minecraft:custom_name" || key == "minecraft:item_name")
    return DataFixer::textComponentTagToString(value).has_value();
  if (key == "minecraft:enchantments" || key == "minecraft:stored_enchantments") {
    if (!value.isCompound())
      return false;
    return std::ranges::all_of(value.asCompound(), [](const auto &entry) {
      const auto &[id, level] = entry;
      return findEnchantmentSpec(id) && level.isInteger() &&
             level.asNumber() >= 0 && level.asNumber() <= 255;
    });
  }
  return true;
}

ItemStack applyLootComponentPatch(const LootFunctionNode &fn, ItemStack stack) {
  if (stack.empty() || (fn.componentsToSet.empty() && fn.componentsToRemove.empty()))
    return stack;

  // Decode the replacement patch as a unit, using the same typed component
  // representations as a saved stack. The original remains available for rollback.
  nbt::Tag encoded = encodeItemStackNbt(stack);
  nbt::Tag patch = encoded.get("components") ? *encoded.get("components")
                                             : nbt::Tag::makeCompound();
  std::vector<std::string> removals;
  if (stack.components) {
    stack.components->forEachRemoved([&](std::string_view name) {
      removals.emplace_back(name);
    });
  }
  for (const auto &id : fn.componentsToRemove) {
    patch.erase(id);
    removals.push_back(id);
  }
  for (const auto &[id, value] : fn.componentsToSet) {
    if (!validLootComponentValue(id, value))
      return stack;
    patch.erase("!" + id);
    std::erase(removals, id);
    patch.put(id, value);
  }
  encoded.put("components", std::move(patch));
  auto updated = decodeItemStackNbt(encoded);
  if (!updated || updated->empty())
    return stack;
  if (!removals.empty()) {
    ItemComponentData data =
        updated->components ? *updated->components : ItemComponentData{};
    for (const auto &id : removals)
      data.markComponentRemoved(id);
    updated->components = std::make_shared<ItemComponentData>(std::move(data));
  }

  if (updated->count > updated->maxStackSize() ||
      (updated->maxDamage() > 0 && updated->maxStackSize() > 1))
    return stack;
  if (updated->components) {
    const auto oversized = [](const ItemStack &item) {
      return !item.empty() && item.count > item.maxStackSize();
    };
    const auto *ci = updated->components->get<ComponentId::Container>();
    const auto *bc = updated->components->get<ComponentId::BundleContents>();
    if ((ci && std::ranges::any_of(*ci, oversized)) ||
        (bc && std::ranges::any_of(*bc, oversized)))
      return stack;
  }
  return std::move(*updated);
}

} // namespace

ItemStack applyLootFunction(const LootFunctionNode &fn, ItemStack stack,
                            LootContext &context) {
  if (!evaluateLootConditions(fn.conditions, context))
    return stack;

  switch (fn.kind) {
  case LootFunctionNode::Kind::SetCount: {
    const int base = fn.add && !stack.empty() ? stack.count : 0;
    const int newCount = wrapAdd32(base, fn.numberValue.getInt(context));
    stack.count = newCount;
    return stack;
  }
  case LootFunctionNode::Kind::SetPotion: {
    if (stack.empty())
      return stack;
    ItemComponentData data =
        stack.components ? *stack.components : ItemComponentData{};
    data.getOrEmplace<ComponentId::PotionContents>().potionId = canonicalName(fn.id);
    return withItemComponents(std::move(stack), std::move(data));
  }
  case LootFunctionNode::Kind::EnchantRandomly: {
    if (stack.empty())
      return stack;
    auto options = lootEnchantmentOptions(fn);
    if (!stack.is(Items::BOOK) && fn.onlyCompatible) {
      std::erase_if(options, [&](const EnchantmentSpec *spec) {
        return !lootEnchantmentSupports(stack, spec->supportedItemsTag, context.world());
      });
    }
    if (options.empty())
      return stack;
    auto &rng = context.random();
    const auto *spec = options[static_cast<std::size_t>(
        rng.nextInt(static_cast<int>(options.size())))];
    const int level = rng.nextIntBetweenInclusive(1, spec->maxLevel);
    std::optional<int> cost;
    if (fn.includeAdditionalCostComponent &&
        context.params().additionalCostComponentAllowed)
      cost = 2 + rng.nextInt(5 + level * 10) + 3 * level;
    const EnchantmentInstance enchantment{spec, level};
    return addLootEnchantments(std::move(stack), std::span{&enchantment, 1}, cost);
  }
  case LootFunctionNode::Kind::SetEnchantments: {
    if (stack.empty())
      return stack;
    if (stack.is(Items::BOOK)) {
      ItemComponentData preserved =
          stack.components ? *stack.components : ItemComponentData{};
      stack = withItemComponents(
          itemStack(Items::ENCHANTED_BOOK, stack.count),
          std::move(preserved));
    }
    for (const auto &[enchId, provider] : fn.enchantments) {
      const std::string canonical = canonicalName(enchId);
      int current = 0;
      if (stack.components) {
        const auto *mapPtr = stack.is(Items::ENCHANTED_BOOK)
                                 ? stack.components->get<ComponentId::StoredEnchantments>()
                                 : stack.components->get<ComponentId::Enchantments>();
        if (mapPtr) {
          if (auto it = mapPtr->find(canonical); it != mapPtr->end())
            current = it->second;
        }
      }
      int nextLevel = provider.getInt(context);
      if (fn.add)
        nextLevel = wrapAdd32(nextLevel, current);
      nextLevel = std::clamp(nextLevel, 0, 255);
      stack = applyEnchantmentToStack(std::move(stack), canonical, nextLevel);
    }
    return stack;
  }
  case LootFunctionNode::Kind::SetDamage: {
    if (stack.isDamageableItem()) {
      const int maxDmg = stack.maxDamage();
      const float base =
          fn.add ? (1.0f - static_cast<float>(stack.damageValue()) /
                               static_cast<float>(maxDmg))
                 : 0.0f;
      const float value = fn.numberValue.getFloat(context) + base;
      const float clamped = value < 0.0f ? 0.0f : (value > 1.0f ? 1.0f : value);
      const float pct = 1.0f - clamped;
      const float damage = pct * static_cast<float>(maxDmg);
      const int newDmg = javaFloorInt(damage);
      stack = withItemDamage(std::move(stack), newDmg);
    }
    return stack;
  }
  case LootFunctionNode::Kind::ExplosionDecay: {
    if (context.params().explosionRadius.has_value()) {
      const float probability = 1.0f / *context.params().explosionRadius;
      const int currentCount = stack.count;
      int resultCount = 0;
      for (int i = 0; i < currentCount; ++i) {
        if (context.random().nextFloat() <= probability)
          ++resultCount;
      }
      stack.count = resultCount;
    }
    return stack;
  }
  case LootFunctionNode::Kind::EnchantedCountIncrease: {
    Entity *killer = context.params().attackingEntity;
    if (killer && killer->isLiving()) {
      const int level = EnchantmentHelper::getEnchantmentLevel(
          *static_cast<const LivingEntity *>(killer), fn.id);
      if (level == 0)
        return stack;
      const float addition =
          static_cast<float>(level) * fn.numberValue.getFloat(context);
      int nextCount =
          wrapAdd32(stack.empty() ? 0 : stack.count, javaMathRound(addition));
      if (fn.limit > 0 && nextCount > fn.limit)
        nextCount = fn.limit;
      stack.count = nextCount;
    }
    return stack;
  }
  case LootFunctionNode::Kind::CopyComponents: {
    if (fn.copySource == LootFunctionNode::CopySource::BlockEntity) {
      if (const auto *be = context.params().blockEntity)
        return copyComponentsFromBlockEntity(fn, std::move(stack), *be);
    } else if (fn.copySource == LootFunctionNode::CopySource::Tool) {
      if (const auto *tool = context.params().tool)
        return copyComponentsFromStack(fn, std::move(stack), *tool);
    } else if (shouldCopyComponent(fn, "minecraft:custom_name")) {
      if (const auto *entity = resolveCopyEntity(fn, context);
          entity && entity->customName())
        return withItemCustomName(std::move(stack), *entity->customName());
    }
    return stack;
  }
  case LootFunctionNode::Kind::EnchantWithLevels: {
    if (stack.empty())
      return stack;
    const int levels = fn.numberValue.getInt(context);
    const auto selected = selectLootEnchantments(
        context.random(), stack, levels, lootEnchantmentOptions(fn), context.world());
    std::optional<int> cost;
    if (fn.includeAdditionalCostComponent && levels > 0 &&
        context.params().additionalCostComponentAllowed)
      cost = levels;
    return addLootEnchantments(std::move(stack), selected, cost);
  }
  case LootFunctionNode::Kind::ApplyBonus: {
    const ItemStack *tool = context.params().tool;
    if (tool) {
      const int level = tool->enchantmentLevel(fn.id);
      int newCount = stack.count;
      switch (fn.bonusFormula) {
      case LootFunctionNode::BonusFormula::OreDrops:
        if (level > 0) {
          int bonus = context.random().nextInt(wrapAdd32(level, 2)) - 1;
          if (bonus < 0)
            bonus = 0;
          newCount = wrapMul32(stack.count, bonus + 1);
        }
        break;
      case LootFunctionNode::BonusFormula::UniformBonusCount: {
        const int bound = wrapAdd32(wrapMul32(fn.bonusMultiplier, level), 1);
        newCount = wrapAdd32(stack.count, context.random().nextInt(bound));
        break;
      }
      case LootFunctionNode::BonusFormula::BinomialWithBonusCount: {
        const int rounds = wrapAdd32(level, fn.bonusExtra);
        for (int i = 0; i < rounds; ++i) {
          if (context.random().nextFloat() < fn.bonusProbability)
            newCount = wrapAdd32(newCount, 1);
        }
        break;
      }
      }
      stack.count = newCount;
    }
    return stack;
  }
  case LootFunctionNode::Kind::FurnaceSmelt: {
    if (stack.empty())
      return stack;
    const World *world = context.world();
    const LootTableRegistry *registry = world ? &world->lootTables()
                                               : context.registry();
    const CookingRecipe *recipe =
        registry ? registry->matchLootSmelting(stack, world)
                 : defaultRecipeRegistry().matchCooking(RecipeKind::Smelting, stack);
    if (!recipe || recipe->result.empty())
      return stack;
    ItemStack result = recipe->result;
    result.count = std::min(
        wrapMul32(fn.useInputCount ? stack.count : 1, result.count),
        result.maxStackSize());
    return result;
  }
  case LootFunctionNode::Kind::CopyState: {
    if (!context.params().blockState)
      return stack;
    const BlockState &state = *context.params().blockState;
    const Block *source = findBlockByName(fn.id);
    if (!source || !state.isSchemaState())
      return stack;
    ItemComponentData data =
        stack.components ? *stack.components : ItemComponentData{};
    for (const auto &name : fn.copyProperties) {
      const auto *expected = source->stateDefinition().find(name);
      const auto *actual = state.block().stateDefinition().find(name);
      if (expected && actual &&
          (expected == actual || (expected->kind() == actual->kind() &&
                                  std::ranges::is_permutation(expected->values(),
                                                              actual->values())))) {
        data.getOrEmplace<ComponentId::BlockState>()[name] = state.get(name);
      }
    }
    return withItemComponents(std::move(stack), std::move(data));
  }
  case LootFunctionNode::Kind::LimitCount: {
    const int newCount = fn.limitRange.clamp(context, stack.empty() ? 0 : stack.count);
    stack.count = newCount;
    return stack;
  }
  case LootFunctionNode::Kind::SetStewEffect: {
    if (!stack.is(Items::SUSPICIOUS_STEW) || fn.stewEffects.empty())
      return stack;
    const std::size_t idx =
        static_cast<std::size_t>(context.random().nextInt(
            static_cast<std::int32_t>(fn.stewEffects.size())));
    const auto &chosen = fn.stewEffects[idx];
    int duration = chosen.duration.getInt(context);
    const auto effect = mobEffectIdFromName(chosen.effectId);
    if (!effect || !mobEffectDef(*effect).instantaneous) {
      duration = wrapMul32(duration, 20);
    }
    ItemComponentData data =
        stack.components ? *stack.components : ItemComponentData{};
    nbt::Tag listTag = nbt::Tag::makeList(10);
    if (const nbt::Tag *existingStew =
            data.getExtra(ComponentId::SuspiciousStewEffects);
        existingStew && existingStew->isList()) {
      listTag = *existingStew;
    }
    nbt::Tag effEntry = nbt::Tag::makeCompound();
    effEntry.put("id", nbt::Tag::makeString(chosen.effectId));
    effEntry.put("duration", nbt::Tag::makeInt(duration));
    listTag.asList().push_back(std::move(effEntry));
    data.setExtra(ComponentId::SuspiciousStewEffects, std::move(listTag));
    return withItemComponents(std::move(stack), std::move(data));
  }
  case LootFunctionNode::Kind::ExplorationMap: {
    if (!stack.is(Items::MAP))
      return stack;
    if (!context.params().origin)
      return stack;
    const Pos originPos = containingBlockPos(*context.params().origin);
    if (World *world = context.world()) {
      auto found = findNearestMapStructure(
          *world, fn.mapDestination, originPos, fn.mapSearchRadius,
          fn.mapSkipExistingChunks);
      if (!found)
        return stack;
      return createExplorationMapItem(
          *world, std::move(stack), *found,
          static_cast<std::uint8_t>(std::clamp(fn.mapZoom, 0, 4)),
          fn.mapDecoration);
    }
    // Standalone loot evaluation keeps its synthetic map result for fixtures.
    ItemComponentData data;
    ItemStack result = itemStack(Items::FILLED_MAP, 1);
    data.set<ComponentId::MapId>(0);

    nbt::Tag decEntry = nbt::Tag::makeCompound();
    decEntry.put("type", nbt::Tag::makeString(fn.mapDecoration));
    decEntry.put("x", nbt::Tag::makeDouble(originPos.x));
    decEntry.put("z", nbt::Tag::makeDouble(originPos.z));
    decEntry.put("rotation", nbt::Tag::makeDouble(180.0));

    nbt::Tag decMap = nbt::Tag::makeCompound();
    decMap.put("+", std::move(decEntry));
    data.setExtra(ComponentId::MapDecorations, std::move(decMap));
    return withItemComponents(std::move(result), std::move(data));
  }
  case LootFunctionNode::Kind::SetName: {
    if (fn.componentsToSet.empty()) {
      if (!fn.setNameText)
        return stack;
      const std::string id = fn.nameTarget == LootFunctionNode::NameTarget::ItemName
                                 ? "minecraft:item_name"
                                 : "minecraft:custom_name";
      return withLootName(std::move(stack), id,
                          nbt::Tag::makeString(*fn.setNameText));
    }
    const auto &[id, value] = fn.componentsToSet.front();
    auto name = value;
    if (const auto *entity = resolveLootTargetEntity(fn.entityTarget, context))
      resolveLootText(name, *entity, context.world());
    return withLootName(std::move(stack), id, std::move(name));
  }
  case LootFunctionNode::Kind::SetOminousBottleAmplifier: {
    const int amp = std::clamp(fn.numberValue.getInt(context), 0, 4);
    ItemComponentData data =
        stack.components ? *stack.components : ItemComponentData{};
    data.setExtra(ComponentId::OminousBottleAmplifier, nbt::Tag::makeInt(amp));
    return withItemComponents(std::move(stack), std::move(data));
  }
  case LootFunctionNode::Kind::SetInstrument: {
    std::span<const std::string> options = fn.optionIds;
    if (fn.optionTag) {
      const LootTableRegistry *registry = context.registry();
      if (!registry)
        registry = context.world() ? &context.world()->lootTables()
                                   : &defaultLootTableRegistry();
      options = registry->instrumentTag(*fn.optionTag);
    }
    if (options.empty())
      return stack;
    const auto index = context.random().nextInt(
        static_cast<std::int32_t>(options.size()));
    return withItemInstrument(std::move(stack), options[index]);
  }
  case LootFunctionNode::Kind::SetComponents:
    return applyLootComponentPatch(fn, std::move(stack));
  case LootFunctionNode::Kind::SetItem: {
    if (stack.empty())
      return stack;
    const Item *target = itemByName(fn.id);
    if (!target)
      return stack;
    return ItemStack(*target, stack.count, std::move(stack.components));
  }
  case LootFunctionNode::Kind::CopyName: {
    if (stack.empty())
      return stack;
    if (fn.copySource == LootFunctionNode::CopySource::BlockEntity) {
      const auto *be = context.params().blockEntity;
      if (!be)
        return stack;
      const auto saved = saveBlockEntityWithId(*be);
      if (const auto *name = blockEntityCustomName(saved))
        return withLootName(std::move(stack), "minecraft:custom_name", *name);
      if (blockEntityCast<ContainerBlockEntity>(be) ||
          blockEntityCast<BannerBlockEntity>(be) ||
          blockEntityCast<BeaconBlockEntity>(be) ||
          blockEntityCast<EnchantingTableBlockEntity>(be))
        return withRemovedItemComponent(std::move(stack), "minecraft:custom_name");
    } else if (const auto *entity = resolveCopyEntity(fn, context)) {
      if (entity->customName())
        return withItemCustomName(std::move(stack), *entity->customName());
      return withRemovedItemComponent(std::move(stack), "minecraft:custom_name");
    }
    return stack;
  }
  case LootFunctionNode::Kind::SetLore: {
    if (stack.empty())
      return stack;
    ItemComponentData data =
        stack.components ? *stack.components : ItemComponentData{};
    std::vector<nbt::Tag> current;
    const nbt::Tag *existing = data.getExtra(ComponentId::Lore);
    if (existing) {
    } else if (!data.isComponentRemoved("minecraft:lore")) {
      const auto &prototype = detail::itemPrototypeData();
      if (const auto *item = prototype.get("items")->get(stack.id()))
        existing = item->get("minecraft:lore");
      if (!existing)
        existing = prototype.get("common")->get("minecraft:lore");
    }
    if (existing && existing->isList()) {
      for (const auto &line : existing->asList())
        current.push_back(unwrapTextListEntry(line));
    }

    std::vector<nbt::Tag> lines;
    if (!fn.componentsToSet.empty()) {
      for (const auto &line : fn.componentsToSet.front().second.asList())
        lines.push_back(unwrapTextListEntry(line));
    } else {
      for (const auto &line : fn.loreLines)
        lines.push_back(nbt::Tag::makeString(line));
    }
    if (const auto *entity = resolveLootTargetEntity(fn.entityTarget, context)) {
      for (auto &line : lines)
        resolveLootText(line, *entity, context.world());
    }
    data.setExtra(
        ComponentId::Lore,
        loot_detail::makeNbtList(applyListOperation(current, lines, fn.loreOp)));
    return withItemComponents(std::move(stack), std::move(data));
  }
  case LootFunctionNode::Kind::SetAttributes: {
    if (stack.empty())
      return stack;
    ItemComponentData data =
        stack.components ? *stack.components : ItemComponentData{};
    std::vector<nbt::Tag> entries;
    if (!fn.replaceAttributes) {
      if (const nbt::Tag *am = data.getExtra(ComponentId::AttributeModifiers);
          am && am->isList()) {
        entries = am->asList();
      }
    }
    for (const auto &mod : fn.attributeModifiers) {
      std::string chosenSlot = "any";
      if (!mod.slots.empty()) {
        const std::size_t idx =
            mod.slots.size() == 1
                ? 0
                : static_cast<std::size_t>(context.random().nextInt(
                      static_cast<std::int32_t>(mod.slots.size())));
        chosenSlot = mod.slots[idx];
      }
      nbt::Tag entry = nbt::Tag::makeCompound();
      entry.put("type", nbt::Tag::makeString(mod.attribute));
      entry.put("id", nbt::Tag::makeString(mod.id));
      entry.put("amount",
                nbt::Tag::makeDouble(static_cast<double>(
                    mod.amount.getFloat(context))));
      entry.put("operation", nbt::Tag::makeString(mod.operation));
      entry.put("slot", nbt::Tag::makeString(chosenSlot));
      entries.push_back(std::move(entry));
    }
    data.setExtra(ComponentId::AttributeModifiers,
                  nbt::Tag::makeList(10, std::move(entries)));
    return withItemComponents(std::move(stack), std::move(data));
  }
  case LootFunctionNode::Kind::SetContents: {
    if (stack.empty())
      return stack;
    std::vector<ItemStack> generated;
    if (fn.contentEntries) {
      LootStackSink collectSink{&generated, &emitCollectVector};
      LootStackSink splitSink{&collectSink, &emitSplitterCallback};
      const auto emit = [&](const ExpandedChoice &choice) {
        createEntryItemStacks(choice, context, splitSink);
      };
      for (const LootEntry &entry : *fn.contentEntries)
        (void)expandEntry(entry, context, emit);
    }
    if (fn.contentsComponent == "minecraft:bundle_contents") {
      stack = withItemBundleContents(std::move(stack), {});
      for (auto &item : generated)
        bundleTryInsert(stack, item);
      return stack;
    }
    ItemComponentData data =
        stack.components ? *stack.components : ItemComponentData{};
    if (fn.contentsComponent == "minecraft:charged_projectiles") {
      data.set<ComponentId::ChargedProjectiles>(std::move(generated));
    } else {
      data.set<ComponentId::Container>(std::move(generated));
    }
    return withItemComponents(std::move(stack), std::move(data));
  }
  case LootFunctionNode::Kind::SetLootTable: {
    if (stack.empty())
      return stack;
    ItemComponentData data =
        stack.components ? *stack.components : ItemComponentData{};
    nbt::Tag comp = nbt::Tag::makeCompound();
    comp.put("loot_table", nbt::Tag::makeString(fn.id));
    if (fn.lootTableSeed != 0)
      comp.put("seed", nbt::Tag::makeLong(fn.lootTableSeed));
    data.setExtra(ComponentId::ContainerLoot, std::move(comp));
    return withItemComponents(std::move(stack), std::move(data));
  }
  case LootFunctionNode::Kind::SetFireworks: {
    if (stack.empty())
      return stack;
    ItemComponentData data =
        stack.components ? *stack.components : ItemComponentData{};
    const auto *existingFw = data.get<ComponentId::Fireworks>();
    FireworksData fw = existingFw ? *existingFw : FireworksData{0, {}};
    if (fn.flightDuration.has_value()) {
      fw.flightDuration =
          static_cast<std::uint8_t>(std::clamp(*fn.flightDuration, 0, 255));
    }
    if (fn.hasFireworkExplosions) {
      fw.explosions = applyListOperation(
          fw.explosions, fn.fireworkExplosions, fn.fireworksOp, 256);
    }
    data.set<ComponentId::Fireworks>(std::move(fw));
    return withItemComponents(std::move(stack), std::move(data));
  }
  case LootFunctionNode::Kind::FillPlayerHead: {
    if (stack.empty() || !stack.is(Items::PLAYER_HEAD))
      return stack;
    const Entity *ent = resolveLootTargetEntity(fn.entityTarget, context);
    if (!ent || !ent->isPlayer())
      return stack;
    const auto &player = static_cast<const ServerPlayer &>(*ent);
    ItemComponentData data =
        stack.components ? *stack.components : ItemComponentData{};
    nbt::Tag profile = nbt::Tag::makeCompound();
    if (!player.username.empty())
      profile.put("name", nbt::Tag::makeString(player.username));
    profile.put("id", nbt::Tag::makeIntArray(
                          std::vector<std::int32_t>(player.uuid.begin(),
                                                    player.uuid.end())));
    if (!player.profileProperties.empty()) {
      std::vector<nbt::Tag> properties;
      properties.reserve(player.profileProperties.size());
      for (const auto &property : player.profileProperties) {
        auto entry = nbt::Tag::makeCompound();
        entry.put("name", nbt::Tag::makeString(property.name));
        entry.put("value", nbt::Tag::makeString(property.value));
        if (property.signature)
          entry.put("signature", nbt::Tag::makeString(*property.signature));
        properties.push_back(std::move(entry));
      }
      profile.put("properties", nbt::Tag::makeList(10, std::move(properties)));
    }
    data.setExtra(ComponentId::Profile, std::move(profile));
    return withItemComponents(std::move(stack), std::move(data));
  }
  case LootFunctionNode::Kind::SetCustomData: {
    if (stack.empty())
      return stack;
    ItemComponentData data =
        stack.components ? *stack.components : ItemComponentData{};
    nbt::Tag merged = data.getExtra(ComponentId::CustomData)
                          ? *data.getExtra(ComponentId::CustomData)
                          : nbt::Tag::makeCompound();
    mergeNbtCompounds(merged, fn.customDataTag);
    data.setExtra(ComponentId::CustomData, std::move(merged));
    return withItemComponents(std::move(stack), std::move(data));
  }
  case LootFunctionNode::Kind::Unknown:
    context.recordUnsupportedFunction();
    return stack;
  }
  return stack;
}

ItemStack applyLootFunctions(const std::vector<LootFunctionNode> &functions,
                             ItemStack stack, LootContext &context) {
  for (const LootFunctionNode &fn : functions) {
    stack = applyLootFunction(fn, std::move(stack), context);
  }
  return stack;
}

std::string resolveBlockLootTableId(std::string_view blockName) {
  std::string_view shortName = blockName;
  if (shortName.starts_with("minecraft:"))
    shortName.remove_prefix(10);
  if (shortName.empty())
    return {};

  if (shortName == "air" || shortName == "cave_air" ||
      shortName == "void_air" || shortName == "water" ||
      shortName == "lava" || shortName == "bubble_column" ||
      shortName == "bedrock" || shortName == "barrier" ||
      shortName == "command_block" ||
      shortName == "chain_command_block" ||
      shortName == "repeating_command_block" ||
      shortName == "end_gateway" || shortName == "end_portal" ||
      shortName == "end_portal_frame" || shortName == "jigsaw" ||
      shortName == "light" || shortName == "moving_piston" ||
      shortName == "piston_head" || shortName == "structure_block" ||
      shortName == "structure_void" || shortName == "test_block" ||
      shortName == "test_instance_block") {
    return {};
  }

  if (const Block *blk = findBlockByName(blockName)) {
    const auto &tags = *vanillaTagBundle();
    if (tags.hasTag(*blk, BlockTag::WallHangingSigns) &&
        shortName.ends_with("_wall_hanging_sign")) {
      return "minecraft:blocks/" +
             std::string(shortName.substr(0, shortName.size() - 18)) +
             "_hanging_sign";
    }
    if (tags.hasTag(*blk, BlockTag::WallSigns) &&
        shortName.ends_with("_wall_sign")) {
      return "minecraft:blocks/" +
             std::string(shortName.substr(0, shortName.size() - 10)) + "_sign";
    }
    if (tags.hasTag(*blk, BlockTag::Banners) &&
        shortName.ends_with("_wall_banner")) {
      return "minecraft:blocks/" +
             std::string(shortName.substr(0, shortName.size() - 12)) +
             "_banner";
    }
    if (tags.hasTag(*blk, BlockTag::WallCorals) &&
        shortName.ends_with("_coral_wall_fan")) {
      return "minecraft:blocks/" +
             std::string(shortName.substr(0, shortName.size() - 15)) +
             "_coral_fan";
    }
  }

  if (shortName == "wall_torch")
    return "minecraft:blocks/torch";
  if (shortName.ends_with("_wall_torch")) {
    return "minecraft:blocks/" +
           std::string(shortName.substr(0, shortName.size() - 11)) + "_torch";
  }
  if (shortName.ends_with("_coral_wall_fan")) {
    return "minecraft:blocks/" +
           std::string(shortName.substr(0, shortName.size() - 15)) +
           "_coral_fan";
  }
  if (shortName.ends_with("_wall_head")) {
    return "minecraft:blocks/" +
           std::string(shortName.substr(0, shortName.size() - 10)) + "_head";
  }
  if (shortName.ends_with("_wall_skull")) {
    return "minecraft:blocks/" +
           std::string(shortName.substr(0, shortName.size() - 11)) + "_skull";
  }

  return "minecraft:blocks/" + std::string(shortName);
}

const LootTable *findBlockLootTable(std::string_view blockName,
                                     const LootTableRegistry &registry) {
  const std::string primary = resolveBlockLootTableId(blockName);
  if (primary.empty())
    return nullptr;
  if (const LootTable *table = registry.find(primary))
    return table;
  std::string_view shortName = blockName;
  if (shortName.starts_with("minecraft:"))
    shortName.remove_prefix(10);
  const std::string direct = "minecraft:blocks/" + std::string(shortName);
  if (direct != primary)
    return registry.find(direct);
  return nullptr;
}

std::vector<ItemStack> World::evaluateBlockLoot(Pos pos, const BlockState &state,
                                               const BlockLootOptions &options) {
  const LootTable *table = findBlockLootTable(state.name(), lootTables());
  if (!table)
    return {};

  std::shared_ptr<BlockEntity> ownedBe;
  const BlockEntity *be = options.blockEntity;
  if (!be) {
    ownedBe = getBlockEntity(pos);
    be = ownedBe.get();
  }

  ItemStack emptyTool;
  LootParams params;
  params.world = this;
  params.origin = Vec3{static_cast<double>(pos.x) + 0.5,
                       static_cast<double>(pos.y) + 0.5,
                       static_cast<double>(pos.z) + 0.5};
  params.blockState = state;
  params.blockEntity = be;
  params.tool = options.tool ? options.tool : &emptyTool;
  params.thisEntity = options.breaker;
  if (options.explosionRadius.has_value())
    params.explosionRadius = options.explosionRadius;
  struct ShulkerDropContext {
    World &world;
    ShulkerBoxBlockEntity *box = nullptr;
  } shulkerDrops{*this};
  if (const auto *shulker = blockEntityCast<ShulkerBoxBlockEntity>(be);
      state.block().isShulkerBox() && shulker) {
    shulkerDrops.box = const_cast<ShulkerBoxBlockEntity *>(shulker);
    params.dynamicDropUserData = &shulkerDrops;
    params.dynamicDropCallback = [](void *data, std::string_view location,
                                    LootStackSink &sink) {
      if (location == "minecraft:contents") {
        auto &drop = *static_cast<ShulkerDropContext *>(data);
        drop.box->unpackLootTable(drop.world);
        for (const auto &item : drop.box->items)
          sink(item);
      }
    };
  } else if (const auto *pot = blockEntityCast<DecoratedPotBlockEntity>(be);
             &state.block() == &Blocks::DECORATED_POT && pot) {
    params.dynamicDropUserData = const_cast<DecoratedPotBlockEntity *>(pot);
    params.dynamicDropCallback = [](void *data, std::string_view location,
                                    LootStackSink &sink) {
      if (location == "minecraft:sherds") {
        const auto &pot = *static_cast<const DecoratedPotBlockEntity *>(data);
        for (const auto &sherd : pot.sherds) {
          sink(itemStack(pot.hasSherds && !sherd.empty()
                             ? std::string_view(sherd)
                             : "minecraft:brick"));
        }
      }
    };
  }

  return table->getRandomItems(params);
}

// 对应 `Block.getDrops(state, serverLevel, pos, blockEntity, entity, tool)`：
// 有 `GetDropsFn` 覆写时完全取代战利品表，否则回退到 `evaluateBlockLoot`。
std::vector<ItemStack> World::getBlockDrops(Pos pos, const BlockState &state,
                                          const BlockLootOptions &options) {
  BlockDropsContext ctx;
  ctx.tool = options.tool;
  ctx.breaker = options.breaker;
  ctx.blockEntity = options.blockEntity;
  ctx.explosionRadius = options.explosionRadius;
  if (auto overridden = state.block().getDrops(*this, pos, state, ctx))
    return std::move(*overridden);
  return evaluateBlockLoot(pos, state, options);
}

// 对应 `BlockBehaviour.spawnAfterBreak`；`Block.popExperience` 内部同样受
// `gameRule blockDrops` 门控，因此这里在入口处统一检查。
void World::spawnAfterBreak(Pos pos, const BlockState &state,
                            const ItemStack *tool, bool dropExperience) {
  ItemStack emptyTool;
  state.block().spawnAfterBreak(*this, pos, state,
                                tool ? *tool : emptyTool, dropExperience);
}

void popLootBlockResource(World &world, Pos pos, const ItemStack &stack,
                          bool emit) {
  if (emit) {
    world.spawnItem(pos, stack);
  } else {
    // Block.popResource samples the position before checking BLOCK_DROPS.
    for (int axis = 0; axis < 3; ++axis)
      (void)world.random.nextDouble();
  }
}

void World::dropBlockLoot(Pos pos, const BlockState &state,
                          const BlockLootOptions &options) {
  for (const auto &drop : getBlockDrops(pos, state, options)) {
    popLootBlockResource(*this, pos, drop,
                         !options.checkGameRule || rules.blockDrops);
  }
  // 对应 `Block.dropResources` 里的 `state.spawnAfterBreak(..., true)`。
  spawnAfterBreak(pos, state, options.tool, true);
}

namespace {

std::string normalizeLootResId(std::string_view id) {
  if (id.find(':') == std::string_view::npos)
    return "minecraft:" + std::string(id);
  return std::string(id);
}

std::vector<std::string> expandStructureTagOrIdLocal(const World &world,
                                                     std::string_view query) {
  if (query.empty())
    return {};
  if (query.front() != '#')
    return {normalizeLootResId(query)};
  const std::string tag = normalizeLootResId(query.substr(1));
  const auto &entries = world.tagBundle().structures.entries();
  if (const auto found = entries.find(tag); found != entries.end())
    return found->second;
  if (tag == "minecraft:village") {
    return {"minecraft:village_plains", "minecraft:village_desert",
            "minecraft:village_savanna", "minecraft:village_snowy",
            "minecraft:village_taiga"};
  }
  if (tag == "minecraft:eye_of_ender_located")
    return {"minecraft:stronghold"};
  if (tag == "minecraft:mineshaft")
    return {"minecraft:mineshaft", "minecraft:mineshaft_mesa"};
  if (tag == "minecraft:ocean_ruin")
    return {"minecraft:ocean_ruin_cold", "minecraft:ocean_ruin_warm"};
  if (tag == "minecraft:shipwreck")
    return {"minecraft:shipwreck", "minecraft:shipwreck_beached"};
  if (tag == "minecraft:ruined_portal") {
    return {"minecraft:ruined_portal",
            "minecraft:ruined_portal_desert",
            "minecraft:ruined_portal_jungle",
            "minecraft:ruined_portal_mountain",
            "minecraft:ruined_portal_nether",
            "minecraft:ruined_portal_ocean",
            "minecraft:ruined_portal_swamp"};
  }
  if (tag == "minecraft:dolphin_located") {
    return {"minecraft:ocean_ruin_cold", "minecraft:ocean_ruin_warm",
            "minecraft:shipwreck", "minecraft:shipwreck_beached"};
  }
  if (tag == "minecraft:on_ocean_explorer_maps")
    return {"minecraft:monument"};
  if (tag == "minecraft:on_woodland_explorer_maps")
    return {"minecraft:mansion"};
  if (tag == "minecraft:on_treasure_maps")
    return {"minecraft:buried_treasure"};
  if (tag == "minecraft:on_trial_chambers_maps")
    return {"minecraft:trial_chambers"};
  if (tag == "minecraft:on_plains_village_maps")
    return {"minecraft:village_plains"};
  if (tag == "minecraft:on_desert_village_maps")
    return {"minecraft:village_desert"};
  if (tag == "minecraft:on_savanna_village_maps")
    return {"minecraft:village_savanna"};
  if (tag == "minecraft:on_snowy_village_maps")
    return {"minecraft:village_snowy"};
  if (tag == "minecraft:on_taiga_village_maps")
    return {"minecraft:village_taiga"};
  if (tag == "minecraft:on_jungle_explorer_maps")
    return {"minecraft:jungle_pyramid"};
  if (tag == "minecraft:on_swamp_explorer_maps")
    return {"minecraft:swamp_hut"};
  return {};
}

bool claimMapStructure(World &world, worldgen::StructureStart &start) {
  if (!start.isValid() || start.references >= 1)
    return false;
  ++start.references;
  // Notify the chunk manager so direct-encode chunks save the changed start.
  // TODO: The patch-based terrain writer cannot persist structure mutations.
  if (world.observers().tickMutationObserver) {
    world.observers().tickMutationObserver(
        {wrapMul32(start.chunkPos.x, 16), world.minY(),
         wrapMul32(start.chunkPos.z, 16)});
  }
  return true;
}

std::optional<std::string> pickSetStructureForMap(
    World &world, const worldgen::StructureSetDefinition &set,
    const std::set<std::string, std::less<>> &wanted,
    const worldgen::NoiseBasedChunkGenerator &nbg, worldgen::RandomState &rs,
    const worldgen::ChunkGeneratorStructureState &structState,
    std::int64_t worldSeed, ChunkTicketPos chunkPos, bool skipKnownStructures) {
  auto findResident = [&]() -> WorldChunk * {
    auto *chunk = world.chunkMap().findWorldChunk(chunkPos.x, chunkPos.z);
    return chunk && chunk->loaded ? chunk : nullptr;
  };
  auto findOrClaim = [&](WorldChunk &chunk) -> std::optional<std::string> {
    if (!worldgen::findChunkStructureData(chunk))
      return std::nullopt;
    auto &starts = worldgen::chunkStructureData(chunk).starts;
    for (const auto &candidate : set.structures) {
      if (!wanted.contains(candidate.structureId))
        continue;
      const auto found = starts.find(candidate.structureId);
      if (found != starts.end() && found->second.isValid() &&
          (!skipKnownStructures || claimMapStructure(world, found->second)))
        return candidate.structureId;
    }
    return std::nullopt;
  };
  if (auto *chunk = findResident())
    return findOrClaim(*chunk);
  loadLootStructureChunk(world, chunkPos, false);
  if (auto *chunk = findResident())
    return findOrClaim(*chunk);

  auto acceptGenerated = [&](const std::string &id) -> std::optional<std::string> {
    if (!skipKnownStructures)
      return id;
    loadLootStructureChunk(world, chunkPos, true);
    if (auto *chunk = findResident())
      return findOrClaim(*chunk);
    // A detached generator cannot provide a resident start to claim.
    return std::nullopt;
  };

  const auto &regs = world.spawnRegistries ? *world.spawnRegistries
                                           : nbg.registries();
  auto tryStructure = [&](const std::string &id) -> std::optional<std::string> {
    if (!wanted.contains(id)) {
      return std::nullopt;
    }
    const auto *def = regs.findStructure(id);
    if (!def)
      return std::nullopt;
    const auto start = worldgen::generateStructureStart(
        *def, nbg, rs, structState, worldSeed, chunkPos, nbg.minY(),
        nbg.height());
    if (start && start->isValid())
      return acceptGenerated(id);
    return std::nullopt;
  };
  if (set.structures.size() == 1)
    return tryStructure(set.structures.front().structureId);
  if (set.structures.empty())
    return std::nullopt;

  std::vector<worldgen::StructureSelectionEntry> options = set.structures;
  worldgen::LegacyRandomSource rng(0);
  worldgen::worldgen_random::setLargeFeatureSeed(rng, worldSeed, chunkPos.x,
                                                 chunkPos.z);
  int totalWeight = 0;
  for (const auto &opt : options)
    totalWeight += opt.weight;
  while (!options.empty() && totalWeight > 0) {
    int roll = rng.nextInt(totalWeight);
    std::size_t idx = 0;
    for (; idx < options.size(); ++idx) {
      roll -= options[idx].weight;
      if (roll < 0)
        break;
    }
    if (idx >= options.size())
      break;
    const auto selected = options[idx];
    const auto *def = regs.findStructure(selected.structureId);
    if (def) {
      const auto start = worldgen::generateStructureStart(
          *def, nbg, rs, structState, worldSeed, chunkPos, nbg.minY(),
          nbg.height());
      if (start && start->isValid()) {
        if (wanted.contains(selected.structureId)) {
          return acceptGenerated(selected.structureId);
        }
        return std::nullopt;
      }
    }
    options.erase(options.begin() + static_cast<std::ptrdiff_t>(idx));
    totalWeight -= selected.weight;
  }
  return std::nullopt;
}

std::int8_t clampMapDecorationCoord(float deltaFromCenter) noexcept {
  if (deltaFromCenter <= -63.0f)
    return -128;
  if (deltaFromCenter >= 63.0f)
    return 127;
  return static_cast<std::int8_t>(deltaFromCenter * 2.0f + 0.5f);
}

struct MapDecSpec {
  std::string_view id;
  std::uint8_t protocolId;
  int mapColor;
};

MapDecSpec resolveMapDecorationSpec(std::string_view decorationTypeId) {
  static constexpr std::array<MapDecSpec, 35> kSpecs{{
      {"minecraft:player", 0, -1},
      {"minecraft:frame", 1, -1},
      {"minecraft:red_marker", 2, -1},
      {"minecraft:blue_marker", 3, -1},
      {"minecraft:target_x", 4, -1},
      {"minecraft:target_point", 5, -1},
      {"minecraft:player_off_map", 6, -1},
      {"minecraft:player_off_limits", 7, -1},
      {"minecraft:mansion", 8, 5393476},
      {"minecraft:monument", 9, 3830373},
      {"minecraft:banner_white", 10, -1},
      {"minecraft:banner_orange", 11, -1},
      {"minecraft:banner_magenta", 12, -1},
      {"minecraft:banner_light_blue", 13, -1},
      {"minecraft:banner_yellow", 14, -1},
      {"minecraft:banner_lime", 15, -1},
      {"minecraft:banner_pink", 16, -1},
      {"minecraft:banner_gray", 17, -1},
      {"minecraft:banner_light_gray", 18, -1},
      {"minecraft:banner_cyan", 19, -1},
      {"minecraft:banner_purple", 20, -1},
      {"minecraft:banner_blue", 21, -1},
      {"minecraft:banner_brown", 22, -1},
      {"minecraft:banner_green", 23, -1},
      {"minecraft:banner_red", 24, -1},
      {"minecraft:banner_black", 25, -1},
      {"minecraft:red_x", 26, -1},
      {"minecraft:village_desert", 27, 10066329},
      {"minecraft:village_plains", 28, 10066329},
      {"minecraft:village_savanna", 29, 10066329},
      {"minecraft:village_snowy", 30, 10066329},
      {"minecraft:village_taiga", 31, 10066329},
      {"minecraft:jungle_temple", 32, 10066329},
      {"minecraft:swamp_hut", 33, 10066329},
      {"minecraft:trial_chambers", 34, 12741452},
  }};
  const std::string norm = normalizeLootResId(decorationTypeId);
  for (const auto &spec : kSpecs) {
    if (spec.id == norm)
      return spec;
  }
  return {"minecraft:red_x", 26, -1};
}

} // namespace

std::optional<Pos> findNearestMapStructure(World &world,
                                           std::string_view structureTagOrId,
                                           Pos origin, int searchRadiusChunks,
                                           bool skipKnownStructures) {
  const std::vector<std::string> expanded =
      expandStructureTagOrIdLocal(world, structureTagOrId);
  if (expanded.empty())
    return std::nullopt;

  if (const auto *nbg = dynamic_cast<const worldgen::NoiseBasedChunkGenerator *>(
          world.chunkGenerator)) {
    if (!nbg->generateStructuresEnabled())
      return std::nullopt;
    const worldgen::WorldgenRegistries &regs =
        world.spawnRegistries ? *world.spawnRegistries : nbg->registries();
    std::set<std::string, std::less<>> wanted;
    for (const std::string &id : expanded) {
      if (regs.findStructure(id) != nullptr)
        wanted.insert(id);
    }
    if (wanted.empty())
      return std::nullopt;

    const std::int64_t worldSeed = static_cast<std::int64_t>(world.seed);
    worldgen::RandomState &rs = nbg->randomStateForSeed(worldSeed);
    worldgen::ChunkGeneratorStructureState &structState =
        nbg->structureStateForSeed(worldSeed);

    std::vector<const worldgen::StructureSetDefinition *> ringSets;
    std::vector<const worldgen::StructureSetDefinition *> spreadSets;
    for (const auto *set : structState.possibleStructureSets()) {
      bool match = false;
      for (const auto &entry : set->structures) {
        if (wanted.contains(entry.structureId)) {
          match = true;
          break;
        }
      }
      if (!match)
        continue;
      if (set->placement.kind ==
          worldgen::StructurePlacementKind::ConcentricRings) {
        ringSets.push_back(set);
      } else {
        spreadSets.push_back(set);
      }
    }

    std::optional<Pos> bestPos;
    double bestDistSqr = std::numeric_limits<double>::max();
    auto distanceSquared = [&](Pos p) {
      const double dx = static_cast<double>(p.x) - origin.x;
      const double dy = static_cast<double>(p.y) - origin.y;
      const double dz = static_cast<double>(p.z) - origin.z;
      return dx * dx + dy * dy + dz * dz;
    };
    auto recordCandidate = [&](Pos p) {
      const double d2 = distanceSquared(p);
      if (d2 < bestDistSqr) {
        bestDistSqr = d2;
        bestPos = p;
      }
    };
    auto hasStart = [&](const worldgen::StructureSetDefinition &set,
                        ChunkTicketPos chunkPos) {
      return pickSetStructureForMap(world, set, wanted, *nbg, rs, structState,
                                   worldSeed, chunkPos, skipKnownStructures)
          .has_value();
    };

    for (const auto *set : ringSets) {
      const auto *positions = structState.getRingPositionsFor(*set);
      if (!positions)
        continue;
      double bestRingDist = std::numeric_limits<double>::max();
      std::optional<Pos> bestRingPos;
      for (const ChunkTicketPos &chunkPos : *positions) {
        const Pos center{wrapAdd32(wrapMul32(chunkPos.x, 16), 8), 32,
                         wrapAdd32(wrapMul32(chunkPos.z, 16), 8)};
        const double d2 = distanceSquared(center);
        if (d2 < bestRingDist && hasStart(*set, chunkPos)) {
          bestRingDist = d2;
          bestRingPos = set->placement.getLocatePos(chunkPos);
        }
      }
      if (bestRingPos)
        recordCandidate(*bestRingPos);
    }

    auto findSpreadStart = [&](const worldgen::StructureSetDefinition &set,
                               std::int64_t radius) -> std::optional<Pos> {
      const int spacing = std::max(1, set.placement.spacing);
      for (std::int64_t x = -radius; x <= radius; ++x) {
        for (std::int64_t z = -radius; z <= radius; ++z) {
          if (std::abs(x) != radius && std::abs(z) != radius)
            continue;
          const int sectorX = wrapAdd32(
              origin.x >> 4, wrapMul32(spacing, static_cast<std::int32_t>(x)));
          const int sectorZ = wrapAdd32(
              origin.z >> 4, wrapMul32(spacing, static_cast<std::int32_t>(z)));
          const auto chunkPos =
              set.placement.getPotentialStructureChunk(worldSeed, sectorX, sectorZ);
          if (structState.isStructureChunk(set, chunkPos.x, chunkPos.z) &&
              hasStart(set, chunkPos)) {
            return set.placement.getLocatePos(chunkPos);
          }
        }
      }
      return std::nullopt;
    };
    if (!spreadSets.empty()) {
      for (std::int64_t radius = 0; radius <= searchRadiusChunks; ++radius) {
        bool foundInRadius = false;
        for (const auto *set : spreadSets) {
          if (const auto candidate = findSpreadStart(*set, radius)) {
            recordCandidate(*candidate);
            foundInRadius = true;
          }
        }
        if (foundInRadius)
          break;
      }
    }
    return bestPos;
  }

  // Fallback when no ChunkGenerator is mounted (standalone worlds/tests):
  // inspect ChunkStructureData on loaded chunks within searchRadiusChunks.
  std::set<std::string, std::less<>> wanted(expanded.begin(), expanded.end());
  const int originChunkX = origin.x >> 4;
  const int originChunkZ = origin.z >> 4;
  bool hasNearest = false;
  double bestDistSqr = std::numeric_limits<double>::max();
  Pos bestPos{};
  worldgen::StructureStart *bestStart = nullptr;
  for (const auto &[_, chunk] : world.chunkMap().worldIndex()) {
    if (!chunk || !chunk->loaded)
      continue;
    if (!worldgen::findChunkStructureData(*chunk))
      continue;
    for (auto &[structId, start] : worldgen::chunkStructureData(*chunk).starts) {
      if (!start.isValid() || !wanted.contains(structId))
        continue;
      if (skipKnownStructures && start.references >= 1)
        continue;
      if (searchRadiusChunks >= 0) {
        const auto cdx = std::abs(static_cast<std::int64_t>(start.chunkPos.x) -
                                  originChunkX);
        const auto cdz = std::abs(static_cast<std::int64_t>(start.chunkPos.z) -
                                  originChunkZ);
        if (std::max(cdx, cdz) > searchRadiusChunks)
          continue;
      }
      const Pos p{(start.chunkPos.x << 4), 64, (start.chunkPos.z << 4)};
      const double dx = static_cast<double>(p.x) - origin.x;
      const double dz = static_cast<double>(p.z) - origin.z;
      const double d2 = dx * dx + dz * dz;
      if (!hasNearest || d2 < bestDistSqr) {
        hasNearest = true;
        bestDistSqr = d2;
        bestPos = p;
        bestStart = &start;
      }
    }
  }
  if (!bestStart || (skipKnownStructures && !claimMapStructure(world, *bestStart)))
    return std::nullopt;
  return bestPos;
}

ItemStack createExplorationMapItem(World &world, ItemStack, Pos targetPos,
                                   std::uint8_t zoom,
                                   std::string_view decorationTypeId) {
  const MapDecSpec dec = resolveMapDecorationSpec(decorationTypeId);
  MapItemSavedData saved = MapItemSavedData::createFresh(
      targetPos.x, targetPos.z, zoom, true, true, world.dimensionId());
  saved.sampleWorldColors(world, targetPos, 0);

  const int scaleFactor = 1 << std::min<std::uint8_t>(saved.scale, 4);
  const float xDelta =
      static_cast<float>(targetPos.x - saved.centerX) / scaleFactor;
  const float zDelta =
      static_cast<float>(targetPos.z - saved.centerZ) / scaleFactor;
  saved.decorations.push_back(MapItemSavedData::MapDecoration{
      dec.protocolId, clampMapDecorationCoord(xDelta),
      clampMapDecorationCoord(zDelta), 8, std::nullopt});

  const int mapId = world.allocateMapId(std::move(saved));

  ItemComponentData data;
  ItemStack result = itemStack(Items::FILLED_MAP, 1);
  data.set<ComponentId::MapId>(mapId);

  nbt::Tag decEntry = nbt::Tag::makeCompound();
  decEntry.put("type", nbt::Tag::makeString(dec.id));
  decEntry.put("x", nbt::Tag::makeDouble(static_cast<double>(targetPos.x)));
  decEntry.put("z", nbt::Tag::makeDouble(static_cast<double>(targetPos.z)));
  decEntry.put("rotation", nbt::Tag::makeDouble(180.0));

  nbt::Tag decMap = nbt::Tag::makeCompound();
  decMap.put("+", std::move(decEntry));
  data.setExtra(ComponentId::MapDecorations, std::move(decMap));
  if (dec.mapColor >= 0) {
    data.setExtra(ComponentId::MapColor, nbt::Tag::makeInt(dec.mapColor));
  }
  return withItemComponents(std::move(result), std::move(data));
}

namespace {

std::string normalizeEnvAttrId(std::string_view id) {
  if (id.find(':') == std::string_view::npos)
    return "minecraft:" + std::string(id);
  return std::string(id);
}

std::string_view moonPhaseName(int phase) noexcept {
  static constexpr std::array<std::string_view, 8> kNames{
      "full_moon",     "waning_gibbous",  "third_quarter",  "waning_crescent",
      "new_moon",      "waxing_crescent", "first_quarter",  "waxing_gibbous",
  };
  return kNames[static_cast<std::size_t>(phase & 7)];
}

bool evalEnvBoolAttr(const World &world, std::optional<Pos> pos,
                     std::string_view attrId, bool &outVal) {
  const std::string_view biome =
      pos ? world.getBiome(*pos) : std::string_view{};
  const auto &dim = world.dimension();
  if (attrId == "minecraft:gameplay/can_start_raid") {
    outVal = dim.canStartRaid;
    return true;
  }
  if (attrId == "minecraft:gameplay/water_evaporates") {
    outVal = dim.waterEvaporates;
    return true;
  }
  if (attrId == "minecraft:gameplay/respawn_anchor_works") {
    outVal = dim.respawnAnchorWorks;
    return true;
  }
  if (attrId == "minecraft:gameplay/nether_portal_spawns_piglin" ||
      attrId == "minecraft:gameplay/nether_portal_spawns_piglins") {
    outVal = dim.netherPortalSpawnsPiglins;
    return true;
  }
  if (attrId == "minecraft:gameplay/fast_lava") {
    outVal = dim.fastLava;
    return true;
  }
  if (attrId == "minecraft:gameplay/increased_fire_burnout") {
    outVal = EnvironmentAttributes::increasedFireBurnout(dim, biome);
    return true;
  }
  if (attrId == "minecraft:gameplay/snow_golem_melts") {
    outVal = EnvironmentAttributes::snowGolemMelts(dim, biome);
    return true;
  }
  if (attrId == "minecraft:gameplay/piglins_zombify") {
    outVal = dim.piglinsZombify;
    return true;
  }
  if (attrId == "minecraft:gameplay/creaking_active") {
    outVal = EnvironmentAttributes::eyeblossomOpen(dim, world.dayTime())
                 .value_or(false);
    return true;
  }
  if (attrId == "minecraft:gameplay/bees_stay_in_hive") {
    const std::int64_t ticks = ((world.dayTime() % 24000) + 24000) % 24000;
    const bool isNight = !dim.hasFixedTime && ticks >= 12000 && ticks < 24000;
    outVal = world.isRaining() || isNight;
    return true;
  }
  if (attrId == "minecraft:gameplay/monsters_burn") {
    const std::int64_t ticks = ((world.dayTime() % 24000) + 24000) % 24000;
    const bool isDay = !dim.hasFixedTime &&
                       dim.defaultClock == "minecraft:overworld" &&
                       (ticks < 12542 || ticks > 23458);
    outVal = dim.hasSkyLight && !dim.hasCeiling && isDay && !world.isRaining() &&
             !world.isThundering();
    return true;
  }
  if (attrId == "minecraft:gameplay/can_pillager_patrol_spawn") {
    outVal = dim.id == "minecraft:overworld";
    return true;
  }
  if (attrId == "minecraft:audio/firefly_bush_sounds") {
    const std::int64_t ticks = ((world.dayTime() % 24000) + 24000) % 24000;
    outVal = !dim.hasFixedTime && ticks >= 12542 && ticks <= 23458;
    return true;
  }
  return false;
}

} // namespace

std::optional<float> evaluateEnvironmentAttributeFloat(
    const World &world, std::optional<Pos> pos, std::string_view attributeId) {
  const std::string attr = normalizeEnvAttrId(attributeId);
  const auto &dim = world.dimension();
  if (attr == "minecraft:gameplay/turtle_egg_hatch_chance") {
    return EnvironmentAttributes::turtleEggHatchChance(dim, world.dayTime());
  }
  if (attr == "minecraft:gameplay/sky_light_level") {
    return static_cast<float>(std::clamp(15 - world.skyDarken, 0, 15));
  }
  if (attr == "minecraft:visual/sky_light_factor") {
    return dim.skyLightFactor;
  }
  if (attr == "minecraft:gameplay/surface_slime_spawn_chance") {
    if (pos) {
      const std::string_view biome = world.getBiome(*pos);
      if (biome != "minecraft:swamp" && biome != "minecraft:mangrove_swamp")
        return 0.0f;
    }
    return world.surfaceSlimeSpawnChance;
  }
  if (attr == "minecraft:gameplay/cat_waking_up_gift_chance") {
    return dim.id == "minecraft:overworld" ? 0.7f : 0.0f;
  }
  if (attr == "minecraft:visual/moon_phase") {
    return static_cast<float>(world.moonPhase());
  }
  if (attr == "minecraft:visual/sun_angle" ||
      attr == "minecraft:visual/moon_angle" ||
      attr == "minecraft:visual/star_angle") {
    const std::int64_t ticks = ((world.dayTime() % 24000) + 24000) % 24000;
    float frac = static_cast<float>(ticks) / 24000.0f - 0.25f;
    if (frac < 0.0f)
      frac += 1.0f;
    return frac * 360.0f;
  }
  if (attr == "minecraft:visual/cloud_height") {
    return 192.33f;
  }
  if (attr == "minecraft:visual/fog_start_distance") {
    return 0.0f;
  }
  if (attr == "minecraft:visual/fog_end_distance") {
    return 1024.0f;
  }
  if (attr == "minecraft:visual/sky_fog_end_distance") {
    return 512.0f;
  }
  if (attr == "minecraft:visual/cloud_fog_end_distance") {
    return 2048.0f;
  }
  if (attr == "minecraft:visual/water_fog_start_distance") {
    return -8.0f;
  }
  if (attr == "minecraft:visual/water_fog_end_distance") {
    return 96.0f;
  }
  if (attr == "minecraft:audio/music_volume") {
    return 1.0f;
  }
  if (attr == "minecraft:visual/star_brightness") {
    const std::int64_t ticks = ((world.dayTime() % 24000) + 24000) % 24000;
    return (!dim.hasFixedTime && ticks >= 12000 && ticks < 24000) ? 0.5f : 0.0f;
  }
  return std::nullopt;
}

bool testEnvironmentAttributeValue(const World &world, std::optional<Pos> pos,
                                   std::string_view attributeId,
                                   const nbt::Tag &expected) {
  const std::string attr = normalizeEnvAttrId(attributeId);
  bool boolVal = false;
  if (evalEnvBoolAttr(world, pos, attr, boolVal)) {
    if (expected.isInteger())
      return (expected.asNumber() != 0) == boolVal;
    if (expected.isString()) {
      const std::string_view s = expected.asStringView();
      if (s == "true")
        return boolVal;
      if (s == "false")
        return !boolVal;
    }
    return false;
  }
  if (attr == "minecraft:gameplay/eyeblossom_open") {
    const std::optional<bool> state =
        EnvironmentAttributes::eyeblossomOpen(world.dimension(), world.dayTime());
    const std::string_view actual =
        !state.has_value() ? "default" : (*state ? "true" : "false");
    if (expected.isString())
      return expected.asStringView() == actual;
    if (expected.isInteger() && state.has_value())
      return (expected.asNumber() != 0) == *state;
    return false;
  }
  if (attr == "minecraft:visual/moon_phase") {
    const int phase = world.moonPhase();
    if (expected.isString())
      return expected.asStringView() == moonPhaseName(phase);
    if (expected.isInteger())
      return expected.asNumber() == phase;
    return false;
  }
  if (const auto floatVal = evaluateEnvironmentAttributeFloat(world, pos, attr)) {
    if (expected.isNumeric()) {
      const double exp = expected.isInteger()
                             ? static_cast<double>(expected.asNumber())
                             : expected.asReal();
      return std::abs(static_cast<double>(*floatVal) - exp) < 1e-4;
    }
  }
  return false;
}

} // namespace tuff
