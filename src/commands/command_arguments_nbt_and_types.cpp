#include "commands/command_arguments_internal.hpp"
#include "tuff/commands/command_arguments.hpp"
#include "tuff/commands/command.hpp"
#include "tuff/world/block/block_tags.hpp"
#include "tuff/world/block/entity/block_entity.hpp"
#include "tuff/world/entity/entity_base.hpp"
#include "tuff/world/entity/entity_codec.hpp"
#include "tuff/world/entity/player.hpp"
#include "tuff/world/item/item.hpp"
#include "tuff/world/item/item_tags.hpp"
#include "tuff/world/level/server_worlds.hpp"
#include "tuff/world/level/world.hpp"
#include "tuff/world/levelgen/value_providers.hpp"
#include "tuff/world/loot/loot_table.hpp"
#include "tuff/world/loot/loot_table_registry.hpp"
#include "tuff/world/scores/scoreboard.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <charconv>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <limits>
#include <random>
#include <set>

namespace tuff::command {
using namespace arg_detail;

// ---------------------------------------------------------------------------
// BlockStateInput & BlockPredicateInput
// ---------------------------------------------------------------------------

bool BlockStateInput::place(World &world, Pos pos, int flags) const {
  // Matches BlockInput.place (BlockInput.java:68-78):
  // when UPDATE_KNOWN_SHAPE (16) is not set, run updateFromNeighbourShapes,
  // fall back to the original state if the shape update turned it into air,
  // then re-apply any properties explicitly specified in the command input.
  BlockState placedState =
      (flags & 16) != 0 ? state : world.updateFromNeighbourShapes(pos, state);
  if (placedState.isAir())
    placedState = state;
  if (placedState != state) {
    for (const std::string &propName : specifiedProperties) {
      const Property *prop =
          placedState.block().stateDefinition().find(propName);
      if (!prop)
        continue;
      const std::string_view val = state.getView(propName);
      std::uint32_t valueIndex = 0;
      if (!val.empty() && prop->indexOf(val, valueIndex))
        placedState = placedState.with(propName, val);
    }
  }
  if (!world.setBlock(pos, placedState, flags))
    return false;
  if (nbt && placedState.block().hasBlockEntity()) {
    nbt::Tag full = nbt->isCompound() ? *nbt : nbt::Tag::makeCompound();
    full.put("x", nbt::Tag::makeInt(pos.x));
    full.put("y", nbt::Tag::makeInt(pos.y));
    full.put("z", nbt::Tag::makeInt(pos.z));
    const auto &desc =
        blockEntityTypeDesc(placedState.block().blockEntityType());
    if (!desc.id.empty() && !full.get("id"))
      full.put("id", nbt::Tag::makeString(desc.id));
    if (auto be = loadBlockEntityFromNbt(full, placedState))
      world.setBlockEntity(std::move(be));
  }
  return true;
}

std::optional<BlockStateInput>
parseBlockStateInput(StringReader &reader, bool allowNbt,
                     CommandSyntaxError *err) {
  const std::size_t start = reader.cursor();
  if (reader.canRead() && reader.peek() == '#') {
    reader.setError(err, "argument.block.tag.disallowed", {},
                    "Block tags are not allowed here");
    return std::nullopt;
  }
  auto id = reader.readIdentifier(err);
  if (!id) {
    reader.setCursor(start);
    return std::nullopt;
  }
  const Block *block = findBlockByName(*id);
  if (!block) {
    reader.setCursor(start);
    reader.setError(err, "argument.block.id.invalid", {*id},
                    "Unknown block type");
    return std::nullopt;
  }
  BlockStateInput out;
  out.state = block->defaultState();

  if (reader.canRead() && reader.peek() == '[') {
    reader.skip();
    reader.skipWhitespace();
    while (reader.canRead() && reader.peek() != ']') {
      reader.skipWhitespace();
      auto propName = reader.readString(err);
      if (!propName || propName->empty()) {
        reader.setCursor(start);
        return std::nullopt;
      }
      const Property *prop = block->stateDefinition().find(*propName);
      if (!prop) {
        reader.setCursor(start);
        reader.setError(err, "argument.block.property.unknown",
                        {*id, *propName}, "Unknown block property");
        return std::nullopt;
      }
      if (!out.specifiedProperties.insert(*propName).second) {
        reader.setCursor(start);
        reader.setError(err, "argument.block.property.duplicate",
                        {*propName, *id}, "Duplicate block property");
        return std::nullopt;
      }
      reader.skipWhitespace();
      if (!reader.expect('=', err)) {
        reader.setCursor(start);
        return std::nullopt;
      }
      reader.skipWhitespace();
      auto propVal = reader.readString(err);
      if (!propVal || propVal->empty()) {
        reader.setCursor(start);
        reader.setError(err, "argument.block.property.novalue",
                        {*propName, *id}, "Expected property value");
        return std::nullopt;
      }
      std::uint32_t idx = 0;
      if (!prop->indexOf(*propVal, idx)) {
        reader.setCursor(start);
        reader.setError(err, "argument.block.property.invalid",
                        {*id, *propVal, *propName}, "Invalid property value");
        return std::nullopt;
      }
      out.state = out.state.with(*propName, *propVal);
      reader.skipWhitespace();
      if (reader.canRead() && reader.peek() == ',') {
        reader.skip();
        reader.skipWhitespace();
        continue;
      }
      if (reader.canRead() && reader.peek() == ']')
        break;
      reader.setCursor(start);
      reader.setError(err, "argument.block.property.unclosed", {},
                      "Expected ']' after block properties");
      return std::nullopt;
    }
    if (!reader.expect(']', err)) {
      reader.setCursor(start);
      return std::nullopt;
    }
  }

  if (allowNbt && reader.canRead() && reader.peek() == '{') {
    auto nbt = parseSnbtCompound(reader, err);
    if (!nbt) {
      reader.setCursor(start);
      return std::nullopt;
    }
    out.nbt = std::move(*nbt);
  }
  return out;
}

bool BlockPredicateInput::matches(const World &world, Pos pos) const {
  if (!world.isLoaded(pos))
    return false;
  const BlockState actual = world.getBlock(pos);
  if (isTag) {
    if (!world.hasBlockTag(actual, id).value_or(false))
      return false;
    for (const auto &[k, v] : properties) {
      const Property *prop = actual.block().stateDefinition().find(k);
      if (!prop)
        return false;
      std::uint32_t idx = 0;
      if (!prop->indexOf(v, idx))
        return false;
      if (actual.getView(k) != v)
        return false;
    }
  } else {
    if (!state || !actual.is(state->block()))
      return false;
    for (const auto &[k, v] : properties) {
      if (actual.getView(k) != v)
        return false;
    }
  }
  if (!nbt)
    return true;
  const auto be = world.getBlockEntity(pos);
  if (!be)
    return false;
  const nbt::Tag actualNbt = saveBlockEntityWithId(*be);
  return compareNbt(*nbt, actualNbt, true);
}

bool BlockPredicateInput::matches(const BlockState &actual,
                                  const BlockEntity *blockEntity,
                                  const World *world) const {
  if (isTag) {
    const bool hasTag =
        world ? world->hasBlockTag(actual, id).value_or(false)
              : blockHasTag(actual, id).value_or(false);
    if (!hasTag)
      return false;
    for (const auto &[k, v] : properties) {
      const Property *prop = actual.block().stateDefinition().find(k);
      if (!prop)
        return false;
      std::uint32_t idx = 0;
      if (!prop->indexOf(v, idx))
        return false;
      if (actual.getView(k) != v)
        return false;
    }
  } else {
    if (!state || !actual.is(state->block()))
      return false;
    for (const auto &[k, v] : properties) {
      if (actual.getView(k) != v)
        return false;
    }
  }
  if (!nbt)
    return true;
  if (!blockEntity)
    return false;
  const nbt::Tag actualNbt = saveBlockEntityWithId(*blockEntity);
  return compareNbt(*nbt, actualNbt, true);
}

std::optional<BlockPredicateInput>
parseBlockPredicateInput(StringReader &reader, CommandSyntaxError *err) {
  const std::size_t start = reader.cursor();
  BlockPredicateInput out;
  if (reader.canRead() && reader.peek() == '#') {
    out.isTag = true;
    reader.skip();
    auto id = reader.readIdentifier(err);
    if (!id) {
      reader.setCursor(start);
      return std::nullopt;
    }
    static const BlockTagRegistry kBuiltinBlockTags;
    if (!kBuiltinBlockTags.entries().contains(*id)) {
      reader.setCursor(start);
      reader.setError(err, "arguments.block.tag.unknown", {*id},
                      "Unknown block tag");
      return std::nullopt;
    }
    out.id = std::move(*id);
    if (reader.canRead() && reader.peek() == '[') {
      reader.skip();
      reader.skipWhitespace();
      while (reader.canRead() && reader.peek() != ']') {
        reader.skipWhitespace();
        auto propName = reader.readString(err);
        if (!propName || propName->empty()) {
          reader.setCursor(start);
          return std::nullopt;
        }
        if (out.properties.contains(*propName)) {
          reader.setCursor(start);
          reader.setError(err, "argument.block.property.duplicate",
                          {*propName, out.id}, "Duplicate block property");
          return std::nullopt;
        }
        reader.skipWhitespace();
        if (!reader.expect('=', err)) {
          reader.setCursor(start);
          return std::nullopt;
        }
        reader.skipWhitespace();
        auto propVal = reader.readString(err);
        if (!propVal || propVal->empty()) {
          reader.setCursor(start);
          return std::nullopt;
        }
        out.properties.emplace(std::move(*propName), std::move(*propVal));
        reader.skipWhitespace();
        if (reader.canRead() && reader.peek() == ',') {
          reader.skip();
          reader.skipWhitespace();
          continue;
        }
        if (reader.canRead() && reader.peek() == ']')
          break;
        reader.setCursor(start);
        reader.setError(err, "argument.block.property.unclosed", {},
                        "Unclosed block properties");
        return std::nullopt;
      }
      if (!reader.expect(']', err)) {
        reader.setCursor(start);
        return std::nullopt;
      }
    }
    if (reader.canRead() && reader.peek() == '{') {
      auto nbt = parseSnbtCompound(reader, err);
      if (!nbt) {
        reader.setCursor(start);
        return std::nullopt;
      }
      out.nbt = std::move(*nbt);
    }
    return out;
  }

  auto stateInput = parseBlockStateInput(reader, true, err);
  if (!stateInput) {
    reader.setCursor(start);
    return std::nullopt;
  }
  out.isTag = false;
  out.id = stateInput->state.name();
  out.state = stateInput->state;
  for (const auto &k : stateInput->specifiedProperties)
    out.properties.emplace(k, stateInput->state.get(k));
  out.nbt = std::move(stateInput->nbt);
  return out;
}

// ---------------------------------------------------------------------------
// ItemInput & ItemPredicateInput
// ---------------------------------------------------------------------------

ItemStack ItemInput::createStack(int count) const {
  if (!item)
    return {};
  ItemStack s = stack;
  s.setItem(item);
  s.count = count;
  return s;
}

std::optional<ItemInput> parseItemInput(StringReader &reader,
                                        CommandSyntaxError *err) {
  const std::size_t start = reader.cursor();
  auto id = reader.readIdentifier(err);
  if (!id) {
    reader.setCursor(start);
    return std::nullopt;
  }
  const Item *item = itemByName(*id);
  if (!item) {
    reader.setCursor(start);
    reader.setError(err, "argument.item.id.invalid", {*id}, "Unknown item");
    return std::nullopt;
  }
  ItemInput out;
  out.item = item;
  out.stack = ItemStack(item, 1);

  if (reader.canRead() && reader.peek() == '[') {
    reader.skip();
    reader.skipWhitespace();
    ItemComponentData compData;
    std::set<std::string> visited;
    while (reader.canRead() && reader.peek() != ']') {
      reader.skipWhitespace();
      if (reader.canRead() && reader.peek() == '!') {
        reader.skip();
        auto cname = reader.readIdentifier(err);
        if (!cname) {
          reader.setCursor(start);
          return std::nullopt;
        }
        if (!visited.insert(*cname).second) {
          reader.setCursor(start);
          reader.setError(err, "arguments.item.component.repeated", {*cname},
                          "Repeated component");
          return std::nullopt;
        }
        out.removedComponents.insert(std::move(*cname));
        reader.skipWhitespace();
      } else {
        auto cname = reader.readIdentifier(err);
        if (!cname) {
          reader.setCursor(start);
          return std::nullopt;
        }
        if (!visited.insert(*cname).second) {
          reader.setCursor(start);
          reader.setError(err, "arguments.item.component.repeated", {*cname},
                          "Repeated component");
          return std::nullopt;
        }
        reader.skipWhitespace();
        if (!reader.expect('=', err)) {
          reader.setCursor(start);
          return std::nullopt;
        }
        reader.skipWhitespace();
        auto val = parseSnbtTag(reader, err);
        if (!val) {
          reader.setCursor(start);
          return std::nullopt;
        }
        if (*cname == "minecraft:damage" && val->isInteger()) {
          compData.set<ComponentId::Damage>(static_cast<int>(val->asNumber()));
        } else if (*cname == "minecraft:max_damage" && val->isInteger()) {
          compData.set<ComponentId::MaxDamage>(static_cast<int>(val->asNumber()));
        } else if (*cname == "minecraft:max_stack_size" && val->isInteger()) {
          compData.set<ComponentId::MaxStackSize>(static_cast<int>(val->asNumber()));
        } else if (*cname == "minecraft:repair_cost" && val->isInteger()) {
          compData.set<ComponentId::RepairCost>(static_cast<int>(val->asNumber()));
        } else if (*cname == "minecraft:unbreakable") {
          compData.setUnbreakable(true);
        } else if (*cname == "minecraft:custom_name" && val->isString()) {
          compData.setCustomName(val->asString());
        } else if (*cname == "minecraft:item_name" && val->isString()) {
          compData.setItemName(val->asString());
        } else if (*cname == "minecraft:dyed_color" && val->isInteger()) {
          compData.set<ComponentId::DyedColor>(
              static_cast<std::uint32_t>(val->asNumber()));
        } else if (*cname == "minecraft:enchantments" && val->isCompound()) {
          auto &ench = compData.getOrEmplace<ComponentId::Enchantments>();
          for (const auto &[ek, ev] : val->asCompound()) {
            if (ev.isInteger()) {
              auto norm = normalizeCommandIdentifier(ek);
              ench[norm.value_or(ek)] = static_cast<int>(ev.asNumber());
            }
          }
        } else if (*cname == "minecraft:stored_enchantments" &&
                   val->isCompound()) {
          auto &ench = compData.getOrEmplace<ComponentId::StoredEnchantments>();
          for (const auto &[ek, ev] : val->asCompound()) {
            if (ev.isInteger()) {
              auto norm = normalizeCommandIdentifier(ek);
              ench[norm.value_or(ek)] = static_cast<int>(ev.asNumber());
            }
          }
        } else if (*cname == "minecraft:block_state" && val->isCompound()) {
          auto &bs = compData.getOrEmplace<ComponentId::BlockState>();
          for (const auto &[pk, pv] : val->asCompound()) {
            if (pv.isString())
              bs[pk] = pv.asString();
          }
        } else if (*cname == "minecraft:potion_contents") {
          auto &pc = compData.getOrEmplace<ComponentId::PotionContents>();
          if (val->isString()) {
            const std::string s = val->asString();
            pc.potionId = normalizeCommandIdentifier(s).value_or(s);
          } else if (val->isCompound()) {
            if (const auto *pid = val->get("potion"); pid && pid->isString()) {
              const std::string s = pid->asString();
              pc.potionId = normalizeCommandIdentifier(s).value_or(s);
            }
            if (const auto *cc = val->get("custom_color");
                cc && cc->isInteger()) {
              pc.customColor = static_cast<std::int32_t>(cc->asNumber());
            }
          }
        } else {
          compData.setExtra(*cname, std::move(*val));
        }
        reader.skipWhitespace();
      }
      if (reader.canRead() && reader.peek() == ',') {
        reader.skip();
        reader.skipWhitespace();
        if (!reader.canRead()) {
          reader.setCursor(start);
          reader.setError(err, "arguments.item.component.expected", {},
                          "Expected component");
          return std::nullopt;
        }
        continue;
      }
      if (reader.canRead() && reader.peek() == ']')
        break;
      reader.setCursor(start);
      reader.setError(err, "arguments.item.component.expected", {},
                      "Expected ',' or ']' in item components");
      return std::nullopt;
    }
    if (!reader.expect(']', err)) {
      reader.setCursor(start);
      return std::nullopt;
    }
    if (!compData.empty())
      out.stack = withItemComponents(std::move(out.stack), std::move(compData));
  }
  return out;
}

bool ItemPredicateInput::matches(const ItemStack &stack) const {
  if (stack.empty())
    return false;
  switch (kind) {
  case Kind::Any:
    break;
  case Kind::Item:
    if (!stack.is(item))
      return false;
    break;
  case Kind::Tag:
    if (!stack.item() || !itemHasTag(*stack.item(), id).value_or(false))
      return false;
    break;
  }
  if (componentsPredicate && componentsPredicate->isCompound()) {
    const nbt::Tag encoded = encodeItemStackNbt(stack);
    const nbt::Tag *actualComps = encoded.get("components");
    if (!actualComps)
      return componentsPredicate->asCompound().empty();
    if (!compareNbt(*componentsPredicate, *actualComps, true))
      return false;
  }
  return true;
}

std::optional<ItemPredicateInput>
parseItemPredicateInput(StringReader &reader, CommandSyntaxError *err) {
  const std::size_t start = reader.cursor();
  if (!reader.canRead()) {
    reader.setError(err, "argument.item.id.invalid", {},
                    "Expected item predicate");
    return std::nullopt;
  }
  ItemPredicateInput out;
  if (reader.peek() == '*') {
    reader.skip();
    out.kind = ItemPredicateInput::Kind::Any;
    out.id = "*";
  } else if (reader.peek() == '#') {
    reader.skip();
    auto id = reader.readIdentifier(err);
    if (!id) {
      reader.setCursor(start);
      return std::nullopt;
    }
    if (itemsInTag(*id).empty()) {
      static const ItemTagRegistry kBuiltinItemTags;
      if (!kBuiltinItemTags.entries().contains(*id)) {
        reader.setCursor(start);
        reader.setError(err, "arguments.item.tag.unknown", {*id},
                        "Unknown item tag");
        return std::nullopt;
      }
    }
    out.kind = ItemPredicateInput::Kind::Tag;
    out.id = std::move(*id);
  } else {
    auto id = reader.readIdentifier(err);
    if (!id) {
      reader.setCursor(start);
      return std::nullopt;
    }
    const Item *item = itemByName(*id);
    if (!item) {
      reader.setCursor(start);
      reader.setError(err, "argument.item.id.invalid", {*id}, "Unknown item");
      return std::nullopt;
    }
    out.kind = ItemPredicateInput::Kind::Item;
    out.id = std::move(*id);
    out.item = item;
  }

  if (reader.canRead() && reader.peek() == '[') {
    reader.skip();
    reader.skipWhitespace();
    nbt::Tag compPred = nbt::Tag::makeCompound();
    while (reader.canRead() && reader.peek() != ']') {
      reader.skipWhitespace();
      auto cname = reader.readIdentifier(err);
      if (!cname) {
        reader.setCursor(start);
        return std::nullopt;
      }
      reader.skipWhitespace();
      if (reader.canRead() && (reader.peek() == '=' || reader.peek() == '~')) {
        reader.skip();
        reader.skipWhitespace();
        auto val = parseSnbtTag(reader, err);
        if (!val) {
          reader.setCursor(start);
          return std::nullopt;
        }
        compPred.put(*cname, std::move(*val));
      }
      reader.skipWhitespace();
      if (reader.canRead() && reader.peek() == ',') {
        reader.skip();
        reader.skipWhitespace();
        continue;
      }
      if (reader.canRead() && reader.peek() == ']')
        break;
      reader.setCursor(start);
      return std::nullopt;
    }
    if (!reader.expect(']', err)) {
      reader.setCursor(start);
      return std::nullopt;
    }
    if (!compPred.asCompound().empty())
      out.componentsPredicate = std::move(compPred);
  }
  return out;
}

// ---------------------------------------------------------------------------
// ParticleInput
// ---------------------------------------------------------------------------

const std::vector<std::string> &vanillaParticleNames() {
  static const std::vector<std::string> kParticles = {
      "minecraft:angry_villager", "minecraft:block", "minecraft:block_marker",
      "minecraft:bubble", "minecraft:cloud", "minecraft:copper_fire_flame",
      "minecraft:crit", "minecraft:damage_indicator", "minecraft:dragon_breath",
      "minecraft:dripping_lava", "minecraft:falling_lava",
      "minecraft:landing_lava", "minecraft:dripping_water",
      "minecraft:falling_water", "minecraft:dust",
      "minecraft:dust_color_transition", "minecraft:effect",
      "minecraft:elder_guardian", "minecraft:enchanted_hit",
      "minecraft:enchant", "minecraft:end_rod", "minecraft:entity_effect",
      "minecraft:explosion_emitter", "minecraft:explosion", "minecraft:gust",
      "minecraft:small_gust", "minecraft:gust_emitter_large",
      "minecraft:gust_emitter_small", "minecraft:sonic_boom",
      "minecraft:falling_dust", "minecraft:firework", "minecraft:fishing",
      "minecraft:flame", "minecraft:infested", "minecraft:cherry_leaves",
      "minecraft:pale_oak_leaves", "minecraft:tinted_leaves",
      "minecraft:sculk_soul", "minecraft:sculk_charge",
      "minecraft:sculk_charge_pop", "minecraft:soul_fire_flame",
      "minecraft:soul", "minecraft:flash", "minecraft:happy_villager",
      "minecraft:composter", "minecraft:heart", "minecraft:instant_effect",
      "minecraft:item", "minecraft:vibration", "minecraft:trail",
      "minecraft:pause_mob_growth", "minecraft:reset_mob_growth",
      "minecraft:item_slime", "minecraft:item_cobweb",
      "minecraft:item_snowball", "minecraft:large_smoke", "minecraft:lava",
      "minecraft:mycelium", "minecraft:note", "minecraft:poof",
      "minecraft:portal", "minecraft:rain", "minecraft:smoke",
      "minecraft:white_smoke", "minecraft:sneeze", "minecraft:spit",
      "minecraft:squid_ink", "minecraft:sweep_attack",
      "minecraft:totem_of_undying", "minecraft:underwater",
      "minecraft:splash", "minecraft:witch", "minecraft:bubble_pop",
      "minecraft:current_down", "minecraft:bubble_column_up",
      "minecraft:nautilus", "minecraft:dolphin",
      "minecraft:campfire_cosy_smoke", "minecraft:campfire_signal_smoke",
      "minecraft:dripping_honey", "minecraft:falling_honey",
      "minecraft:landing_honey", "minecraft:falling_nectar",
      "minecraft:falling_spore_blossom", "minecraft:ash",
      "minecraft:crimson_spore", "minecraft:warped_spore",
      "minecraft:spore_blossom_air", "minecraft:dripping_obsidian_tear",
      "minecraft:falling_obsidian_tear", "minecraft:landing_obsidian_tear",
      "minecraft:reverse_portal", "minecraft:white_ash",
      "minecraft:small_flame", "minecraft:snowflake",
      "minecraft:dripping_dripstone_lava", "minecraft:falling_dripstone_lava",
      "minecraft:dripping_dripstone_water", "minecraft:falling_dripstone_water",
      "minecraft:glow_squid_ink", "minecraft:glow", "minecraft:wax_on",
      "minecraft:wax_off", "minecraft:electric_spark", "minecraft:scrape",
      "minecraft:shriek", "minecraft:egg_crack", "minecraft:dust_plume",
      "minecraft:trial_spawner_detection",
      "minecraft:trial_spawner_detection_ominous",
      "minecraft:vault_connection", "minecraft:dust_pillar",
      "minecraft:ominous_spawning", "minecraft:raid_omen",
      "minecraft:trial_omen", "minecraft:block_crumble", "minecraft:firefly",
  };
  return kParticles;
}

std::optional<ParticleInput> parseParticleInput(StringReader &reader,
                                                CommandSyntaxError *err) {
  const std::size_t start = reader.cursor();
  auto id = reader.readIdentifier(err);
  if (!id) {
    reader.setCursor(start);
    return std::nullopt;
  }
  const auto &known = vanillaParticleNames();
  if (std::find(known.begin(), known.end(), *id) == known.end()) {
    reader.setCursor(start);
    reader.setError(err, "particle.notFound", {*id}, "Unknown particle");
    return std::nullopt;
  }

  nbt::Tag opts = nbt::Tag::makeCompound();
  if (reader.canRead() && reader.peek() == '{') {
    auto parsed = parseSnbtCompound(reader, err);
    if (!parsed) {
      reader.setCursor(start);
      return std::nullopt;
    }
    opts = std::move(*parsed);
  }

  ParticleInput out;
  out.particleId = *id;

  if (*id == "minecraft:block" || *id == "minecraft:block_marker" ||
      *id == "minecraft:falling_dust" || *id == "minecraft:dust_pillar" ||
      *id == "minecraft:block_crumble") {
    const nbt::Tag *bs = opts.get("block_state");
    auto state = bs ? parseBlockStateFromNbt(*bs) : std::nullopt;
    if (!state) {
      reader.setCursor(start);
      reader.setError(err, "particle.invalidOptions", {*id},
                      "Expected block_state option");
      return std::nullopt;
    }
    out.payload = BlockParticlePayload{*state};
  } else if (*id == "minecraft:item") {
    const nbt::Tag *it = opts.get("item");
    ItemStack stack;
    if (it && it->isString()) {
      auto itemId = normalizeCommandIdentifier(it->asStringView());
      if (itemId)
        stack = itemStack(*itemId, 1);
    } else if (it && it->isCompound()) {
      if (const auto decoded = decodeItemStackNbt(*it))
        stack = *decoded;
    }
    if (stack.empty()) {
      reader.setCursor(start);
      reader.setError(err, "particle.invalidOptions", {*id},
                      "Expected item option");
      return std::nullopt;
    }
    out.payload = ItemParticlePayload{std::move(stack)};
  } else if (*id == "minecraft:entity_effect" ||
             *id == "minecraft:tinted_leaves" || *id == "minecraft:flash") {
    const nbt::Tag *c = opts.get("color");
    auto argb = c ? parseArgbColorTag(*c) : std::nullopt;
    if (!argb) {
      reader.setCursor(start);
      reader.setError(err, "particle.invalidOptions", {*id},
                      "Expected color option");
      return std::nullopt;
    }
    out.payload = ColorParticlePayload{*argb};
  } else if (*id == "minecraft:dust") {
    const nbt::Tag *c = opts.get("color");
    const nbt::Tag *s = opts.get("scale");
    auto rgb = c ? parseRgbColorTag(*c) : std::nullopt;
    if (!rgb || !s) {
      reader.setCursor(start);
      reader.setError(err, "particle.invalidOptions", {*id},
                      "Expected color and scale options");
      return std::nullopt;
    }
    out.payload = DustParticlePayload{*rgb, static_cast<float>(tagAsDouble(*s, 1.0))};
  } else if (*id == "minecraft:dust_color_transition") {
    const nbt::Tag *fc = opts.get("from_color");
    const nbt::Tag *tc = opts.get("to_color");
    const nbt::Tag *s = opts.get("scale");
    auto frgb = fc ? parseRgbColorTag(*fc) : std::nullopt;
    auto trgb = tc ? parseRgbColorTag(*tc) : std::nullopt;
    if (!frgb || !trgb || !s) {
      reader.setCursor(start);
      reader.setError(err, "particle.invalidOptions", {*id},
                      "Expected from_color, to_color and scale");
      return std::nullopt;
    }
    out.payload = DustColorTransitionPayload{
        *frgb, *trgb, static_cast<float>(tagAsDouble(*s, 1.0))};
  } else if (*id == "minecraft:dragon_breath") {
    const nbt::Tag *p = opts.get("power");
    out.payload = PowerParticlePayload{
        p ? static_cast<float>(tagAsDouble(*p, 1.0)) : 1.0f};
  } else if (*id == "minecraft:effect" || *id == "minecraft:instant_effect") {
    const nbt::Tag *c = opts.get("color");
    const nbt::Tag *p = opts.get("power");
    const std::int32_t rgb =
        c ? parseRgbColorTag(*c).value_or(-1) : -1;
    const float power = p ? static_cast<float>(tagAsDouble(*p, 1.0)) : 1.0f;
    out.payload = SpellParticlePayload{rgb, power};
  } else if (*id == "minecraft:sculk_charge") {
    const nbt::Tag *r = opts.get("roll");
    if (!r) {
      reader.setCursor(start);
      reader.setError(err, "particle.invalidOptions", {*id},
                      "Expected roll option");
      return std::nullopt;
    }
    out.payload = SculkChargeParticlePayload{static_cast<float>(tagAsDouble(*r))};
  } else if (*id == "minecraft:shriek") {
    const nbt::Tag *d = opts.get("delay");
    if (!d) {
      reader.setCursor(start);
      reader.setError(err, "particle.invalidOptions", {*id},
                      "Expected delay option");
      return std::nullopt;
    }
    out.payload = ShriekParticlePayload{static_cast<std::int32_t>(d->asNumber())};
  } else if (*id == "minecraft:vibration") {
    const nbt::Tag *dest = opts.get("destination");
    const nbt::Tag *arr = opts.get("arrival_in_ticks");
    if (!dest || !dest->isCompound() || !arr) {
      reader.setCursor(start);
      reader.setError(err, "particle.invalidOptions", {*id},
                      "Expected destination and arrival_in_ticks");
      return std::nullopt;
    }
    VibrationParticlePayload vp;
    vp.isEntity = false;
    if (const nbt::Tag *posTag = dest->get("pos");
        posTag && (posTag->isIntArray() || posTag->isList())) {
      if (posTag->isIntArray() && posTag->asInts().size() == 3) {
        const auto &ints = posTag->asInts();
        vp.blockPos = {ints[0], ints[1], ints[2]};
      } else if (posTag->isList() && posTag->asList().size() == 3) {
        const auto &items = posTag->asList();
        vp.blockPos = {static_cast<int>(items[0].asNumber()),
                       static_cast<int>(items[1].asNumber()),
                       static_cast<int>(items[2].asNumber())};
      }
    }
    vp.arrivalInTicks = static_cast<std::int32_t>(arr->asNumber());
    out.payload = vp;
  } else if (*id == "minecraft:trail") {
    const nbt::Tag *target = opts.get("target");
    const nbt::Tag *color = opts.get("color");
    const nbt::Tag *dur = opts.get("duration");
    auto rgb = color ? parseRgbColorTag(*color) : std::nullopt;
    if (!target || !target->isList() || target->asList().size() != 3 || !rgb ||
        !dur) {
      reader.setCursor(start);
      reader.setError(err, "particle.invalidOptions", {*id},
                      "Expected target, color, and duration");
      return std::nullopt;
    }
    const auto &titems = target->asList();
    out.payload = TrailParticlePayload{
        Vec3{tagAsDouble(titems[0]), tagAsDouble(titems[1]),
             tagAsDouble(titems[2])},
        *rgb, static_cast<std::int32_t>(dur->asNumber())};
  } else {
    out.payload = SimpleParticlePayload{};
  }
  return out;
}

// ---------------------------------------------------------------------------
// Scalar / Enum Argument Parsers
// ---------------------------------------------------------------------------

std::optional<SwizzleMask> parseSwizzle(StringReader &reader,
                                        CommandSyntaxError *err) {
  const std::size_t start = reader.cursor();
  SwizzleMask mask;
  while (reader.canRead() && reader.peek() != ' ') {
    const char c = reader.read();
    std::uint8_t bit = 0;
    if (c == 'x')
      bit = SwizzleMask::kX;
    else if (c == 'y')
      bit = SwizzleMask::kY;
    else if (c == 'z')
      bit = SwizzleMask::kZ;
    else {
      reader.setCursor(start);
      reader.setError(err, "arguments.swizzle.invalid", {}, "Invalid swizzle");
      return std::nullopt;
    }
    if ((mask.mask & bit) != 0) {
      reader.setCursor(start);
      reader.setError(err, "arguments.swizzle.invalid", {},
                      "Duplicate axis in swizzle");
      return std::nullopt;
    }
    mask.mask |= bit;
  }
  if (mask.mask == 0) {
    reader.setCursor(start);
    reader.setError(err, "arguments.swizzle.invalid", {}, "Empty swizzle");
    return std::nullopt;
  }
  return mask;
}

std::optional<EntityAnchor> parseEntityAnchor(StringReader &reader,
                                              CommandSyntaxError *err) {
  const std::size_t start = reader.cursor();
  const std::string s = reader.readUnquotedString();
  if (s == "feet")
    return EntityAnchor::Feet;
  if (s == "eyes")
    return EntityAnchor::Eyes;
  reader.setCursor(start);
  reader.setError(err, "argument.anchor.invalid", {s}, "Invalid entity anchor");
  return std::nullopt;
}

std::optional<GameMode> parseGameMode(StringReader &reader,
                                      CommandSyntaxError *err) {
  const std::size_t start = reader.cursor();
  const std::string s = reader.readUnquotedString();
  if (s == "survival")
    return GameMode::Survival;
  if (s == "creative")
    return GameMode::Creative;
  if (s == "adventure")
    return GameMode::Adventure;
  if (s == "spectator")
    return GameMode::Spectator;
  reader.setCursor(start);
  reader.setError(err, "argument.gamemode.invalid", {s}, "Invalid gamemode");
  return std::nullopt;
}

std::optional<TemplateRotation>
parseTemplateRotation(StringReader &reader, CommandSyntaxError *err) {
  const std::size_t start = reader.cursor();
  const std::string s = reader.readUnquotedString();
  if (s == "none")
    return TemplateRotation::None;
  if (s == "clockwise_90")
    return TemplateRotation::Clockwise90;
  if (s == "180")
    return TemplateRotation::Clockwise180;
  if (s == "counterclockwise_90")
    return TemplateRotation::Counterclockwise90;
  reader.setCursor(start);
  reader.setError(err, "argument.enum.invalid", {s}, "Invalid rotation");
  return std::nullopt;
}

std::optional<TemplateMirror>
parseTemplateMirror(StringReader &reader, CommandSyntaxError *err) {
  const std::size_t start = reader.cursor();
  const std::string s = reader.readUnquotedString();
  if (s == "none")
    return TemplateMirror::None;
  if (s == "left_right")
    return TemplateMirror::LeftRight;
  if (s == "front_back")
    return TemplateMirror::FrontBack;
  reader.setCursor(start);
  reader.setError(err, "argument.enum.invalid", {s}, "Invalid mirror");
  return std::nullopt;
}

std::optional<UuidValue> parseUuid(StringReader &reader,
                                   CommandSyntaxError *err) {
  const std::size_t start = reader.cursor();
  const std::string_view rem = reader.getRemaining();
  std::size_t len = 0;
  while (len < rem.size()) {
    const char c = rem[len];
    if ((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') ||
        (c >= 'A' && c <= 'F') || c == '-') {
      ++len;
    } else {
      break;
    }
  }
  std::string canon;
  if (auto words = parseUuidString(rem.substr(0, len), canon)) {
    reader.setCursor(start + len);
    return UuidValue{*words, std::move(canon)};
  }
  reader.setCursor(start);
  reader.setError(err, "argument.uuid.invalid", {}, "Invalid UUID");
  return std::nullopt;
}

const std::vector<std::string> &vanillaColorNames() {
  static const std::vector<std::string> kColors = {
      "black",       "dark_blue",  "dark_green", "dark_aqua",
      "dark_red",    "dark_purple","gold",       "gray",
      "dark_gray",   "blue",       "green",      "aqua",
      "red",         "light_purple","yellow",    "white",
      "reset",
  };
  return kColors;
}

std::optional<std::string> parseColor(StringReader &reader,
                                      CommandSyntaxError *err) {
  const std::size_t start = reader.cursor();
  const std::string s = reader.readUnquotedString();
  const auto &colors = vanillaColorNames();
  if (std::find(colors.begin(), colors.end(), s) != colors.end())
    return s;
  reader.setCursor(start);
  reader.setError(err, "argument.color.invalid", {s}, "Unknown color");
  return std::nullopt;
}

std::optional<int> parseTimeDuration(StringReader &reader, int minTicks,
                                     CommandSyntaxError *err) {
  const std::size_t start = reader.cursor();
  auto value = reader.readFloat(err);
  if (!value)
    return std::nullopt;
  const std::string unit = reader.readUnquotedString();
  int factor = 0;
  if (unit == "d")
    factor = 24000;
  else if (unit == "s")
    factor = 20;
  else if (unit == "t" || unit.empty())
    factor = 1;
  if (factor == 0) {
    reader.setCursor(start);
    reader.setError(err, "argument.time.invalid_unit", {unit},
                    "Invalid time unit");
    return std::nullopt;
  }
  const float scaled = (*value) * static_cast<float>(factor);
  int ticks = 0;
  if (!std::isnan(scaled)) {
    const double rounded = std::floor(static_cast<double>(scaled) + 0.5);
    if (rounded <= std::numeric_limits<int>::min())
      ticks = std::numeric_limits<int>::min();
    else if (rounded >= std::numeric_limits<int>::max())
      ticks = std::numeric_limits<int>::max();
    else
      ticks = static_cast<int>(rounded);
  }
  if (ticks < minTicks) {
    reader.setCursor(start);
    reader.setError(err, "argument.time.tick_count_too_low",
                    {std::to_string(minTicks), std::to_string(ticks)},
                    "Time tick count too low");
    return std::nullopt;
  }
  return ticks;
}

namespace {

bool nbtEqualExact(const nbt::Tag &a, const nbt::Tag &b) {
  if (a.type() != b.type())
    return false;
  switch (a.type()) {
  case 0:
    return true;
  case 1:
  case 2:
  case 3:
  case 4:
    return a.asNumber() == b.asNumber();
  case 5:
  case 6:
    return a.asReal() == b.asReal();
  case 7:
    return a.asBytes() == b.asBytes();
  case 8:
    return a.asString() == b.asString();
  case 9: {
    const auto &la = a.asList();
    const auto &lb = b.asList();
    if (la.size() != lb.size())
      return false;
    for (std::size_t i = 0; i < la.size(); ++i) {
      if (!nbtEqualExact(la[i], lb[i]))
        return false;
    }
    return true;
  }
  case 10: {
    const auto &ca = a.asCompound();
    const auto &cb = b.asCompound();
    if (ca.size() != cb.size())
      return false;
    for (const auto &[k, va] : ca) {
      const nbt::Tag *vb = cb.get(k);
      if (!vb || !nbtEqualExact(va, *vb))
        return false;
    }
    return true;
  }
  case 11:
    return a.asInts() == b.asInts();
  case 12:
    return a.asLongs() == b.asLongs();
  default:
    return false;
  }
}

std::int64_t numericTagAsInt64(const nbt::Tag &tag) noexcept {
  if (tag.isInteger())
    return tag.asNumber();
  if (tag.isFloat() || tag.isDouble())
    return static_cast<std::int64_t>(tag.asReal());
  return 0;
}

bool isNbtTooDeep(const nbt::Tag &tag, int depth) noexcept {
  if (depth >= 512)
    return true;
  if (tag.isCompound()) {
    for (const auto &[_, child] : tag.asCompound()) {
      if (isNbtTooDeep(child, depth + 1))
        return true;
    }
  } else if (tag.isList()) {
    for (const nbt::Tag &elem : tag.asList()) {
      if (isNbtTooDeep(elem, depth + 1))
        return true;
    }
  }
  return false;
}

void refreshListElementType(nbt::Tag &listTag) noexcept {
  if (!listTag.isList())
    return;
  const auto &vec = listTag.asList();
  if (vec.empty()) {
    listTag.setListElementType(0);
    return;
  }
  std::uint8_t homog = vec.front().type();
  for (std::size_t i = 1; i < vec.size(); ++i) {
    if (vec[i].type() != homog) {
      homog = 0;
      break;
    }
  }
  listTag.setListElementType(homog);
}

void setListElementSafe(nbt::Tag &listTag, std::size_t idx, nbt::Tag elem) {
  auto &vec = listTag.asList();
  vec[idx] = std::move(elem);
  refreshListElementType(listTag);
}

void insertListElementsSafe(nbt::Tag &listTag, std::size_t pos,
                            const std::vector<nbt::Tag> &values) {
  auto &vec = listTag.asList();
  vec.insert(vec.begin() + static_cast<std::ptrdiff_t>(pos), values.begin(),
             values.end());
  refreshListElementType(listTag);
}

nbt::Tag makeDefaultContainerForNextSegment(const NbtPath::Segment &nextSeg,
                                          const nbt::Tag &leafProto) {
  switch (nextSeg.kind) {
  case NbtPath::Segment::Kind::AllElements:
  case NbtPath::Segment::Kind::IndexedElement:
  case NbtPath::Segment::Kind::MatchElement:
    return nbt::Tag::makeList(0, {});
  case NbtPath::Segment::Kind::MatchRootObject:
    return nextSeg.pattern;
  default:
    return leafProto.isEnd() ? nbt::Tag::makeCompound() : leafProto;
  }
}

bool isValidNbtPathUnquotedChar(char c) noexcept {
  return c != ' ' && c != '.' && c != '[' && c != ']' && c != '{' && c != '}' &&
         c != '"' && c != '\'' && c != '\\';
}

std::string quoteSnbtString(std::string_view s) {
  std::string out;
  out.reserve(s.size() + 2);
  out.push_back('"');
  for (char c : s) {
    if (c == '"' || c == '\\')
      out.push_back('\\');
    out.push_back(c);
  }
  out.push_back('"');
  return out;
}

bool isListLikeSegment(const NbtPath::Segment &seg) noexcept {
  return seg.kind == NbtPath::Segment::Kind::AllElements ||
         seg.kind == NbtPath::Segment::Kind::IndexedElement ||
         seg.kind == NbtPath::Segment::Kind::MatchElement;
}

void formatDoubleCompact(std::string &out, double v) {
  char buf[64]{};
  auto [ptr, ec] = std::to_chars(buf, buf + sizeof(buf), v);
  if (ec == std::errc()) {
    out.append(buf, ptr);
  } else {
    out += std::to_string(v);
  }
}

} // namespace

std::vector<const nbt::Tag *> NbtPath::get(const nbt::Tag &root) const {
  std::vector<const nbt::Tag *> current{&root};
  for (const Segment &seg : segments) {
    std::vector<const nbt::Tag *> next;
    for (const nbt::Tag *tag : current) {
      if (!tag)
        continue;
      switch (seg.kind) {
      case Segment::Kind::MatchRootObject:
        if (compareNbt(seg.pattern, *tag, true))
          next.push_back(tag);
        break;
      case Segment::Kind::CompoundChild:
        if (tag->isCompound()) {
          if (const nbt::Tag *child = tag->get(seg.name))
            next.push_back(child);
        }
        break;
      case Segment::Kind::MatchObject:
        if (tag->isCompound()) {
          if (const nbt::Tag *child = tag->get(seg.name);
              child && compareNbt(seg.pattern, *child, true)) {
            next.push_back(child);
          }
        }
        break;
      case Segment::Kind::AllElements:
        if (tag->isList()) {
          for (const nbt::Tag &elem : tag->asList())
            next.push_back(&elem);
        }
        break;
      case Segment::Kind::IndexedElement:
        if (tag->isList()) {
          const auto &vec = tag->asList();
          const int sz = static_cast<int>(vec.size());
          const int idx = seg.index < 0 ? sz + seg.index : seg.index;
          if (idx >= 0 && idx < sz)
            next.push_back(&vec[static_cast<std::size_t>(idx)]);
        }
        break;
      case Segment::Kind::MatchElement:
        if (tag->isList()) {
          for (const nbt::Tag &elem : tag->asList()) {
            if (compareNbt(seg.pattern, elem, true))
              next.push_back(&elem);
          }
        }
        break;
      }
    }
    current = std::move(next);
    if (current.empty())
      break;
  }
  return current;
}

std::vector<nbt::Tag> NbtPath::evaluate(const nbt::Tag &root) const {
  std::vector<nbt::Tag> current{root};
  for (const Segment &seg : segments) {
    std::vector<nbt::Tag> next;
    for (const nbt::Tag &tag : current) {
      switch (seg.kind) {
      case Segment::Kind::MatchRootObject:
        if (compareNbt(seg.pattern, tag, true))
          next.push_back(tag);
        break;
      case Segment::Kind::CompoundChild:
        if (tag.isCompound()) {
          if (const nbt::Tag *child = tag.get(seg.name))
            next.push_back(*child);
        }
        break;
      case Segment::Kind::MatchObject:
        if (tag.isCompound()) {
          if (const nbt::Tag *child = tag.get(seg.name);
              child && compareNbt(seg.pattern, *child, true)) {
            next.push_back(*child);
          }
        }
        break;
      case Segment::Kind::AllElements:
        if (tag.isList()) {
          for (const nbt::Tag &elem : tag.asList())
            next.push_back(elem);
        } else if (tag.isByteArray()) {
          for (std::int8_t v : tag.asBytes())
            next.push_back(nbt::Tag::makeByte(v));
        } else if (tag.isIntArray()) {
          for (std::int32_t v : tag.asInts())
            next.push_back(nbt::Tag::makeInt(v));
        } else if (tag.isLongArray()) {
          for (std::int64_t v : tag.asLongs())
            next.push_back(nbt::Tag::makeLong(v));
        }
        break;
      case Segment::Kind::IndexedElement:
        if (tag.isList()) {
          const auto &vec = tag.asList();
          const int sz = static_cast<int>(vec.size());
          const int idx = seg.index < 0 ? sz + seg.index : seg.index;
          if (idx >= 0 && idx < sz)
            next.push_back(vec[static_cast<std::size_t>(idx)]);
        } else if (tag.isByteArray()) {
          const auto &vec = tag.asBytes();
          const int sz = static_cast<int>(vec.size());
          const int idx = seg.index < 0 ? sz + seg.index : seg.index;
          if (idx >= 0 && idx < sz)
            next.push_back(
                nbt::Tag::makeByte(vec[static_cast<std::size_t>(idx)]));
        } else if (tag.isIntArray()) {
          const auto &vec = tag.asInts();
          const int sz = static_cast<int>(vec.size());
          const int idx = seg.index < 0 ? sz + seg.index : seg.index;
          if (idx >= 0 && idx < sz)
            next.push_back(
                nbt::Tag::makeInt(vec[static_cast<std::size_t>(idx)]));
        } else if (tag.isLongArray()) {
          const auto &vec = tag.asLongs();
          const int sz = static_cast<int>(vec.size());
          const int idx = seg.index < 0 ? sz + seg.index : seg.index;
          if (idx >= 0 && idx < sz)
            next.push_back(
                nbt::Tag::makeLong(vec[static_cast<std::size_t>(idx)]));
        }
        break;
      case Segment::Kind::MatchElement:
        if (tag.isList()) {
          for (const nbt::Tag &elem : tag.asList()) {
            if (compareNbt(seg.pattern, elem, true))
              next.push_back(elem);
          }
        }
        break;
      }
    }
    current = std::move(next);
    if (current.empty())
      break;
  }
  return current;
}

std::vector<nbt::Tag *> NbtPath::getMutable(nbt::Tag &root) const {
  std::vector<nbt::Tag *> current{&root};
  for (const Segment &seg : segments) {
    std::vector<nbt::Tag *> next;
    for (nbt::Tag *tag : current) {
      if (!tag)
        continue;
      switch (seg.kind) {
      case Segment::Kind::MatchRootObject:
        if (compareNbt(seg.pattern, *tag, true))
          next.push_back(tag);
        break;
      case Segment::Kind::CompoundChild:
        if (tag->isCompound()) {
          if (nbt::Tag *child = tag->get(seg.name))
            next.push_back(child);
        }
        break;
      case Segment::Kind::MatchObject:
        if (tag->isCompound()) {
          if (nbt::Tag *child = tag->get(seg.name);
              child && compareNbt(seg.pattern, *child, true)) {
            next.push_back(child);
          }
        }
        break;
      case Segment::Kind::AllElements:
        if (tag->isList()) {
          for (nbt::Tag &elem : tag->asList())
            next.push_back(&elem);
        }
        break;
      case Segment::Kind::IndexedElement:
        if (tag->isList()) {
          auto &vec = tag->asList();
          const int sz = static_cast<int>(vec.size());
          const int idx = seg.index < 0 ? sz + seg.index : seg.index;
          if (idx >= 0 && idx < sz)
            next.push_back(&vec[static_cast<std::size_t>(idx)]);
        }
        break;
      case Segment::Kind::MatchElement:
        if (tag->isList()) {
          for (nbt::Tag &elem : tag->asList()) {
            if (compareNbt(seg.pattern, elem, true))
              next.push_back(&elem);
          }
        }
        break;
      }
    }
    current = std::move(next);
    if (current.empty())
      break;
  }
  return current;
}

std::vector<nbt::Tag *> NbtPath::getOrCreate(nbt::Tag &root,
                                             const nbt::Tag &defaultLeaf) const {
  std::vector<nbt::Tag *> current{&root};
  for (std::size_t i = 0; i < segments.size(); ++i) {
    const Segment &seg = segments[i];
    const nbt::Tag proto =
        (i + 1 < segments.size())
            ? makeDefaultContainerForNextSegment(segments[i + 1], nbt::Tag{})
            : defaultLeaf;
    std::vector<nbt::Tag *> next;
    for (nbt::Tag *tag : current) {
      if (!tag)
        continue;
      switch (seg.kind) {
      case Segment::Kind::MatchRootObject:
        if (tag->isCompound() && compareNbt(seg.pattern, *tag, true))
          next.push_back(tag);
        break;
      case Segment::Kind::CompoundChild:
        if (tag->isCompound()) {
          nbt::Tag *child = tag->get(seg.name);
          if (!child)
            child = &tag->put(seg.name, proto);
          next.push_back(child);
        }
        break;
      case Segment::Kind::MatchObject:
        if (tag->isCompound()) {
          nbt::Tag *child = tag->get(seg.name);
          if (!child) {
            nbt::Tag created = seg.pattern;
            child = &tag->put(seg.name, std::move(created));
            next.push_back(child);
          } else if (compareNbt(seg.pattern, *child, true)) {
            next.push_back(child);
          }
        }
        break;
      case Segment::Kind::AllElements:
        if (tag->isList()) {
          auto &vec = tag->asList();
          if (vec.empty()) {
            vec.push_back(proto);
            refreshListElementType(*tag);
            next.push_back(&vec.back());
          } else {
            for (nbt::Tag &elem : vec)
              next.push_back(&elem);
          }
        }
        break;
      case Segment::Kind::IndexedElement:
        if (tag->isList()) {
          auto &vec = tag->asList();
          const int sz = static_cast<int>(vec.size());
          const int idx = seg.index < 0 ? sz + seg.index : seg.index;
          if (idx >= 0 && idx < sz)
            next.push_back(&vec[static_cast<std::size_t>(idx)]);
        }
        break;
      case Segment::Kind::MatchElement:
        if (tag->isList()) {
          auto &vec = tag->asList();
          bool anyMatched = false;
          for (nbt::Tag &elem : vec) {
            if (compareNbt(seg.pattern, elem, true)) {
              next.push_back(&elem);
              anyMatched = true;
            }
          }
          if (!anyMatched) {
            insertListElementsSafe(*tag, vec.size(), {seg.pattern});
            next.push_back(&tag->asList().back());
          }
        }
        break;
      }
    }
    current = std::move(next);
    if (current.empty())
      break;
  }
  return current;
}

int NbtPath::set(nbt::Tag &root, const nbt::Tag &value) const {
  if (segments.empty())
    return 0;
  std::vector<nbt::Tag *> parents{&root};
  for (std::size_t i = 0; i + 1 < segments.size(); ++i) {
    const Segment &seg = segments[i];
    const nbt::Tag nextProto =
        isListLikeSegment(segments[i + 1]) ? nbt::Tag::makeList(0, {})
                                           : nbt::Tag::makeCompound();
    std::vector<nbt::Tag *> next;
    for (nbt::Tag *tag : parents) {
      if (!tag)
        continue;
      switch (seg.kind) {
      case Segment::Kind::MatchRootObject:
        if (tag->isCompound() && compareNbt(seg.pattern, *tag, true))
          next.push_back(tag);
        break;
      case Segment::Kind::CompoundChild:
        if (tag->isCompound()) {
          nbt::Tag *child = tag->get(seg.name);
          if (!child)
            child = &tag->put(seg.name, nextProto);
          next.push_back(child);
        }
        break;
      case Segment::Kind::MatchObject:
        if (tag->isCompound()) {
          nbt::Tag *child = tag->get(seg.name);
          if (!child) {
            nbt::Tag created = seg.pattern;
            child = &tag->put(seg.name, std::move(created));
            next.push_back(child);
          } else if (compareNbt(seg.pattern, *child, true)) {
            next.push_back(child);
          }
        }
        break;
      case Segment::Kind::AllElements:
        if (tag->isList()) {
          auto &vec = tag->asList();
          if (vec.empty()) {
            vec.push_back(nextProto);
            refreshListElementType(*tag);
            next.push_back(&vec.back());
          } else {
            for (nbt::Tag &elem : vec)
              next.push_back(&elem);
          }
        }
        break;
      case Segment::Kind::IndexedElement:
        if (tag->isList()) {
          auto &vec = tag->asList();
          const int sz = static_cast<int>(vec.size());
          const int idx = seg.index < 0 ? sz + seg.index : seg.index;
          if (idx >= 0 && idx < sz)
            next.push_back(&vec[static_cast<std::size_t>(idx)]);
        }
        break;
      case Segment::Kind::MatchElement:
        if (tag->isList()) {
          auto &vec = tag->asList();
          bool matched = false;
          for (nbt::Tag &elem : vec) {
            if (compareNbt(seg.pattern, elem, true)) {
              next.push_back(&elem);
              matched = true;
            }
          }
          if (!matched) {
            insertListElementsSafe(*tag, vec.size(), {seg.pattern});
            next.push_back(&tag->asList().back());
          }
        }
        break;
      }
    }
    parents = std::move(next);
    if (parents.empty())
      return 0;
  }

  const Segment &last = segments.back();
  int changed = 0;
  for (nbt::Tag *parent : parents) {
    if (!parent)
      continue;
    switch (last.kind) {
    case Segment::Kind::MatchRootObject:
      // Matches Java MatchRootObjectNode.setTag (NbtPathArgument.java:520-523):
      // root-only {...} match never modifies the root compound and returns 0.
      break;
    case Segment::Kind::CompoundChild:
      if (parent->isCompound()) {
        const nbt::Tag *prev = parent->get(last.name);
        if (!prev || !nbtEqualExact(*prev, value)) {
          parent->put(last.name, value);
          ++changed;
        }
      }
      break;
    case Segment::Kind::MatchObject:
      if (parent->isCompound()) {
        const nbt::Tag *prev = parent->get(last.name);
        if (prev && compareNbt(last.pattern, *prev, true) &&
            !nbtEqualExact(*prev, value)) {
          parent->put(last.name, value);
          ++changed;
        }
      }
      break;
    case Segment::Kind::AllElements:
      // Matches Java AllElementsNode.setTag (NbtPathArgument.java:185-212):
      // empty collections receive one element (returns 1); non-empty collections
      // replace every entry when at least one differs.
      if (parent->isList()) {
        auto &vec = parent->asList();
        if (vec.empty()) {
          vec.push_back(value);
          refreshListElementType(*parent);
          ++changed;
        } else {
          int diffCount = 0;
          for (const nbt::Tag &el : vec) {
            if (!nbtEqualExact(el, value))
              ++diffCount;
          }
          if (diffCount > 0) {
            const std::size_t sz = vec.size();
            vec.clear();
            vec.assign(sz, value);
            refreshListElementType(*parent);
            changed += diffCount;
          }
        }
      } else if (parent->isByteArray() && value.isNumeric()) {
        auto &vec = parent->asBytes();
        const auto v = static_cast<std::int8_t>(numericTagAsInt64(value));
        if (vec.empty()) {
          vec.push_back(v);
          ++changed;
        } else {
          for (auto &b : vec) {
            if (b != v) {
              b = v;
              ++changed;
            }
          }
        }
      } else if (parent->isIntArray() && value.isNumeric()) {
        auto &vec = parent->asInts();
        const auto v = static_cast<std::int32_t>(numericTagAsInt64(value));
        if (vec.empty()) {
          vec.push_back(v);
          ++changed;
        } else {
          for (auto &x : vec) {
            if (x != v) {
              x = v;
              ++changed;
            }
          }
        }
      } else if (parent->isLongArray() && value.isNumeric()) {
        auto &vec = parent->asLongs();
        const std::int64_t v = numericTagAsInt64(value);
        if (vec.empty()) {
          vec.push_back(v);
          ++changed;
        } else {
          for (auto &x : vec) {
            if (x != v) {
              x = v;
              ++changed;
            }
          }
        }
      }
      break;
    case Segment::Kind::IndexedElement:
      if (parent->isList()) {
        auto &vec = parent->asList();
        const int sz = static_cast<int>(vec.size());
        const int idx = last.index < 0 ? sz + last.index : last.index;
        if (idx >= 0 && idx < sz &&
            !nbtEqualExact(vec[static_cast<std::size_t>(idx)], value)) {
          setListElementSafe(*parent, static_cast<std::size_t>(idx), value);
          ++changed;
        }
      } else if (parent->isByteArray() && value.isNumeric()) {
        auto &vec = parent->asBytes();
        const int sz = static_cast<int>(vec.size());
        const int idx = last.index < 0 ? sz + last.index : last.index;
        const auto v = static_cast<std::int8_t>(numericTagAsInt64(value));
        if (idx >= 0 && idx < sz && vec[static_cast<std::size_t>(idx)] != v) {
          vec[static_cast<std::size_t>(idx)] = v;
          ++changed;
        }
      } else if (parent->isIntArray() && value.isNumeric()) {
        auto &vec = parent->asInts();
        const int sz = static_cast<int>(vec.size());
        const int idx = last.index < 0 ? sz + last.index : last.index;
        const auto v = static_cast<std::int32_t>(numericTagAsInt64(value));
        if (idx >= 0 && idx < sz && vec[static_cast<std::size_t>(idx)] != v) {
          vec[static_cast<std::size_t>(idx)] = v;
          ++changed;
        }
      } else if (parent->isLongArray() && value.isNumeric()) {
        auto &vec = parent->asLongs();
        const int sz = static_cast<int>(vec.size());
        const int idx = last.index < 0 ? sz + last.index : last.index;
        const std::int64_t v = numericTagAsInt64(value);
        if (idx >= 0 && idx < sz && vec[static_cast<std::size_t>(idx)] != v) {
          vec[static_cast<std::size_t>(idx)] = v;
          ++changed;
        }
      }
      break;
    case Segment::Kind::MatchElement:
      // Matches Java MatchElementNode.setTag (NbtPathArgument.java:387-408):
      // empty list appends value (changedCount = 1); non-empty list updates
      // only elements matching pattern.
      if (parent->isList()) {
        auto &vec = parent->asList();
        if (vec.empty()) {
          vec.push_back(value);
          refreshListElementType(*parent);
          ++changed;
        } else {
          for (std::size_t i = 0; i < vec.size(); ++i) {
            if (compareNbt(last.pattern, vec[i], true) &&
                !nbtEqualExact(vec[i], value)) {
              setListElementSafe(*parent, i, value);
              ++changed;
            }
          }
        }
      }
      break;
    }
  }
  return changed;
}

int NbtPath::insert(int index, nbt::Tag &root,
                    const std::vector<nbt::Tag> &values,
                    std::string *outError) const {
  // Matches Java NbtPath.insert (NbtPathArgument.java:654-693):
  // validates depth, rejects any non-list/non-array matched target, and
  // enforces strict index bounds without clamping or partial mutation.
  if (outError)
    outError->clear();
  if (segments.empty())
    return 0;

  const int pathDepth = static_cast<int>(segments.size());
  for (const nbt::Tag &v : values) {
    if (isNbtTooDeep(v, pathDepth)) {
      if (outError)
        *outError = "arguments.nbtpath.too_deep";
      return -1;
    }
  }

  nbt::Tag working = root;
  std::vector<nbt::Tag *> targets =
      getOrCreate(working, nbt::Tag::makeList(0, {}));
  if (targets.empty())
    return 0;

  bool hasNumericSource = false;
  for (const nbt::Tag &v : values) {
    if (v.isNumeric()) {
      hasNumericSource = true;
      break;
    }
  }

  // Pass 1: validate every matched target BEFORE mutating any container.
  for (nbt::Tag *target : targets) {
    if (!target ||
        (!target->isList() && !target->isByteArray() && !target->isIntArray() &&
         !target->isLongArray())) {
      if (outError)
        *outError = "commands.data.modify.expected_list";
      return -1;
    }
    int sz = 0;
    bool willAttemptInsert = false;
    if (target->isList()) {
      sz = static_cast<int>(target->asList().size());
      willAttemptInsert = !values.empty();
    } else if (target->isByteArray()) {
      sz = static_cast<int>(target->asBytes().size());
      willAttemptInsert = hasNumericSource;
    } else if (target->isIntArray()) {
      sz = static_cast<int>(target->asInts().size());
      willAttemptInsert = hasNumericSource;
    } else {
      sz = static_cast<int>(target->asLongs().size());
      willAttemptInsert = hasNumericSource;
    }
    if (willAttemptInsert) {
      const int pos = index < 0 ? (sz + index + 1) : index;
      if (pos < 0 || pos > sz) {
        if (outError)
          *outError = "commands.data.modify.invalid_index";
        return -1;
      }
    }
  }

  // Pass 2: apply validated insertions.
  int modifiedCount = 0;
  for (nbt::Tag *target : targets) {
    bool modified = false;
    if (target->isList()) {
      const int sz = static_cast<int>(target->asList().size());
      const int pos = index < 0 ? (sz + index + 1) : index;
      if (!values.empty()) {
        insertListElementsSafe(*target, static_cast<std::size_t>(pos), values);
        modified = true;
      }
    } else if (target->isByteArray()) {
      auto &vec = target->asBytes();
      const int sz = static_cast<int>(vec.size());
      int pos = index < 0 ? (sz + index + 1) : index;
      for (const nbt::Tag &v : values) {
        if (!v.isNumeric())
          continue;
        vec.insert(vec.begin() + pos,
                   static_cast<std::int8_t>(numericTagAsInt64(v)));
        ++pos;
        modified = true;
      }
    } else if (target->isIntArray()) {
      auto &vec = target->asInts();
      const int sz = static_cast<int>(vec.size());
      int pos = index < 0 ? (sz + index + 1) : index;
      for (const nbt::Tag &v : values) {
        if (!v.isNumeric())
          continue;
        vec.insert(vec.begin() + pos,
                   static_cast<std::int32_t>(numericTagAsInt64(v)));
        ++pos;
        modified = true;
      }
    } else if (target->isLongArray()) {
      auto &vec = target->asLongs();
      const int sz = static_cast<int>(vec.size());
      int pos = index < 0 ? (sz + index + 1) : index;
      for (const nbt::Tag &v : values) {
        if (!v.isNumeric())
          continue;
        vec.insert(vec.begin() + pos, numericTagAsInt64(v));
        ++pos;
        modified = true;
      }
    }
    if (modified)
      ++modifiedCount;
  }

  root = std::move(working);
  return modifiedCount;
}

int NbtPath::remove(nbt::Tag &root) const {
  if (segments.empty())
    return 0;
  std::vector<nbt::Tag *> parents{&root};
  for (std::size_t i = 0; i + 1 < segments.size(); ++i) {
    const Segment &seg = segments[i];
    std::vector<nbt::Tag *> next;
    for (nbt::Tag *tag : parents) {
      if (!tag)
        continue;
      switch (seg.kind) {
      case Segment::Kind::MatchRootObject:
        if (compareNbt(seg.pattern, *tag, true))
          next.push_back(tag);
        break;
      case Segment::Kind::CompoundChild:
        if (tag->isCompound()) {
          if (nbt::Tag *child = tag->get(seg.name))
            next.push_back(child);
        }
        break;
      case Segment::Kind::MatchObject:
        if (tag->isCompound()) {
          if (nbt::Tag *child = tag->get(seg.name);
              child && compareNbt(seg.pattern, *child, true)) {
            next.push_back(child);
          }
        }
        break;
      case Segment::Kind::AllElements:
        if (tag->isList()) {
          for (nbt::Tag &elem : tag->asList())
            next.push_back(&elem);
        }
        break;
      case Segment::Kind::IndexedElement:
        if (tag->isList()) {
          auto &vec = tag->asList();
          const int sz = static_cast<int>(vec.size());
          const int idx = seg.index < 0 ? sz + seg.index : seg.index;
          if (idx >= 0 && idx < sz)
            next.push_back(&vec[static_cast<std::size_t>(idx)]);
        }
        break;
      case Segment::Kind::MatchElement:
        if (tag->isList()) {
          for (nbt::Tag &elem : tag->asList()) {
            if (compareNbt(seg.pattern, elem, true))
              next.push_back(&elem);
          }
        }
        break;
      }
    }
    parents = std::move(next);
    if (parents.empty())
      return 0;
  }

  const Segment &last = segments.back();
  int removed = 0;
  for (nbt::Tag *parent : parents) {
    if (!parent)
      continue;
    switch (last.kind) {
    case Segment::Kind::MatchRootObject:
      break;
    case Segment::Kind::CompoundChild:
      if (parent->isCompound() && parent->erase(last.name))
        ++removed;
      break;
    case Segment::Kind::MatchObject:
      if (parent->isCompound()) {
        if (const nbt::Tag *child = parent->get(last.name);
            child && compareNbt(last.pattern, *child, true)) {
          if (parent->erase(last.name))
            ++removed;
        }
      }
      break;
    case Segment::Kind::AllElements:
      if (parent->isList()) {
        removed += static_cast<int>(parent->asList().size());
        parent->asList().clear();
      } else if (parent->isByteArray()) {
        removed += static_cast<int>(parent->asBytes().size());
        parent->asBytes().clear();
      } else if (parent->isIntArray()) {
        removed += static_cast<int>(parent->asInts().size());
        parent->asInts().clear();
      } else if (parent->isLongArray()) {
        removed += static_cast<int>(parent->asLongs().size());
        parent->asLongs().clear();
      }
      break;
    case Segment::Kind::IndexedElement:
      if (parent->isList()) {
        auto &vec = parent->asList();
        const int sz = static_cast<int>(vec.size());
        const int idx = last.index < 0 ? sz + last.index : last.index;
        if (idx >= 0 && idx < sz) {
          vec.erase(vec.begin() + idx);
          ++removed;
        }
      } else if (parent->isByteArray()) {
        auto &vec = parent->asBytes();
        const int sz = static_cast<int>(vec.size());
        const int idx = last.index < 0 ? sz + last.index : last.index;
        if (idx >= 0 && idx < sz) {
          vec.erase(vec.begin() + idx);
          ++removed;
        }
      } else if (parent->isIntArray()) {
        auto &vec = parent->asInts();
        const int sz = static_cast<int>(vec.size());
        const int idx = last.index < 0 ? sz + last.index : last.index;
        if (idx >= 0 && idx < sz) {
          vec.erase(vec.begin() + idx);
          ++removed;
        }
      } else if (parent->isLongArray()) {
        auto &vec = parent->asLongs();
        const int sz = static_cast<int>(vec.size());
        const int idx = last.index < 0 ? sz + last.index : last.index;
        if (idx >= 0 && idx < sz) {
          vec.erase(vec.begin() + idx);
          ++removed;
        }
      }
      break;
    case Segment::Kind::MatchElement:
      if (parent->isList()) {
        auto &vec = parent->asList();
        const auto before = vec.size();
        std::erase_if(vec, [&](const nbt::Tag &elem) {
          return compareNbt(last.pattern, elem, true);
        });
        removed += static_cast<int>(before - vec.size());
      }
      break;
    }
  }
  return removed;
}

int NbtPath::countMatching(const nbt::Tag &root) const {
  return static_cast<int>(evaluate(root).size());
}

std::optional<NbtPath> parseNbtPath(StringReader &reader,
                                    CommandSyntaxError *err) {
  const std::size_t start = reader.cursor();
  if (!reader.canRead()) {
    reader.setError(err, "argument.nbtpath.invalid", {}, "Expected NBT path");
    return std::nullopt;
  }

  NbtPath path;
  bool first = true;
  while (reader.canRead() && reader.peek() != ' ') {
    const char c = reader.peek();
    if (c == '[' && !first) {
      reader.skip();
      if (!reader.canRead()) {
        reader.setCursor(start);
        reader.setError(err, "argument.nbtpath.invalid", {}, "Unterminated [");
        return std::nullopt;
      }
      if (reader.peek() == ']') {
        reader.skip();
        NbtPath::Segment seg;
        seg.kind = NbtPath::Segment::Kind::AllElements;
        path.segments.push_back(std::move(seg));
      } else if (reader.peek() == '{') {
        auto pat = parseSnbtCompound(reader, err);
        if (!pat || !reader.canRead() || reader.peek() != ']') {
          reader.setCursor(start);
          return std::nullopt;
        }
        reader.skip();
        NbtPath::Segment seg;
        seg.kind = NbtPath::Segment::Kind::MatchElement;
        seg.pattern = std::move(*pat);
        path.segments.push_back(std::move(seg));
      } else {
        auto idx = reader.readInt(err);
        if (!idx || !reader.canRead() || reader.peek() != ']') {
          reader.setCursor(start);
          return std::nullopt;
        }
        reader.skip();
        NbtPath::Segment seg;
        seg.kind = NbtPath::Segment::Kind::IndexedElement;
        seg.index = *idx;
        path.segments.push_back(std::move(seg));
      }
    } else if (c == '{') {
      if (!first) {
        reader.setCursor(start);
        reader.setError(err, "argument.nbtpath.invalid", {},
                        "Unexpected '{' in NBT path");
        return std::nullopt;
      }
      auto pat = parseSnbtCompound(reader, err);
      if (!pat) {
        reader.setCursor(start);
        return std::nullopt;
      }
      NbtPath::Segment seg;
      seg.kind = NbtPath::Segment::Kind::MatchRootObject;
      seg.pattern = std::move(*pat);
      path.segments.push_back(std::move(seg));
    } else {
      std::string name;
      if (c == '"' || c == '\'') {
        auto q = reader.readQuotedString(err);
        if (!q) {
          reader.setCursor(start);
          return std::nullopt;
        }
        name = std::move(*q);
      } else {
        const std::size_t keyStart = reader.cursor();
        while (reader.canRead() && isValidNbtPathUnquotedChar(reader.peek()))
          reader.skip();
        name = std::string(
            reader.string().substr(keyStart, reader.cursor() - keyStart));
        if (name.empty()) {
          reader.setCursor(start);
          reader.setError(err, "argument.nbtpath.invalid", {},
                          "Expected NBT key");
          return std::nullopt;
        }
      }
      NbtPath::Segment seg;
      seg.name = std::move(name);
      if (reader.canRead() && reader.peek() == '{') {
        auto pat = parseSnbtCompound(reader, err);
        if (!pat) {
          reader.setCursor(start);
          return std::nullopt;
        }
        seg.kind = NbtPath::Segment::Kind::MatchObject;
        seg.pattern = std::move(*pat);
      } else {
        seg.kind = NbtPath::Segment::Kind::CompoundChild;
      }
      path.segments.push_back(std::move(seg));
    }

    first = false;
    if (reader.canRead() && reader.peek() == '.') {
      reader.skip();
      if (!reader.canRead() || reader.peek() == ' ') {
        reader.setCursor(start);
        reader.setError(err, "argument.nbtpath.invalid", {},
                        "Trailing '.' in NBT path");
        return std::nullopt;
      }
    } else if (reader.canRead() && reader.peek() != '[' &&
               reader.peek() != ' ') {
      reader.setCursor(start);
      reader.setError(err, "argument.nbtpath.invalid", {}, "Invalid NBT path");
      return std::nullopt;
    }
  }

  if (path.segments.empty()) {
    reader.setCursor(start);
    return std::nullopt;
  }
  path.raw = std::string(reader.string().substr(start, reader.cursor() - start));
  return path;
}

std::string stringifyNbt(const nbt::Tag &tag) {
  std::string out;
  switch (tag.type()) {
  case 0:
    return "null";
  case 1:
    return std::to_string(tag.asNumber()) + "b";
  case 2:
    return std::to_string(tag.asNumber()) + "s";
  case 3:
    return std::to_string(tag.asNumber());
  case 4:
    return std::to_string(tag.asNumber()) + "L";
  case 5:
    formatDoubleCompact(out, tag.asReal());
    out.push_back('f');
    return out;
  case 6:
    formatDoubleCompact(out, tag.asReal());
    out.push_back('d');
    return out;
  case 7: {
    out = "[B;";
    const auto &v = tag.asBytes();
    for (std::size_t i = 0; i < v.size(); ++i) {
      if (i > 0)
        out += ", ";
      out += std::to_string(v[i]) + "b";
    }
    out.push_back(']');
    return out;
  }
  case 8:
    return quoteSnbtString(tag.asString());
  case 9: {
    out.push_back('[');
    const auto &v = tag.asList();
    for (std::size_t i = 0; i < v.size(); ++i) {
      if (i > 0)
        out += ", ";
      out += stringifyNbt(v[i]);
    }
    out.push_back(']');
    return out;
  }
  case 10: {
    out.push_back('{');
    bool firstEntry = true;
    for (const auto &[k, v] : tag.asCompound()) {
      if (!firstEntry)
        out += ", ";
      firstEntry = false;
      bool simpleKey = !k.empty();
      for (char ch : k) {
        if (!StringReader::isAllowedInUnquotedString(ch)) {
          simpleKey = false;
          break;
        }
      }
      out += simpleKey ? k : quoteSnbtString(k);
      out += ": ";
      out += stringifyNbt(v);
    }
    out.push_back('}');
    return out;
  }
  case 11: {
    out = "[I;";
    const auto &v = tag.asInts();
    for (std::size_t i = 0; i < v.size(); ++i) {
      if (i > 0)
        out += ", ";
      out += std::to_string(v[i]);
    }
    out.push_back(']');
    return out;
  }
  case 12: {
    out = "[L;";
    const auto &v = tag.asLongs();
    for (std::size_t i = 0; i < v.size(); ++i) {
      if (i > 0)
        out += ", ";
      out += std::to_string(v[i]) + "L";
    }
    out.push_back(']');
    return out;
  }
  default:
    return {};
  }
}

std::vector<std::string> ScoreHolderInput::resolve(
    const Context &ctx, const Source &src,
    const std::function<std::vector<std::string>()> &wildcardSupplier) const {
  if (isWildcard) {
    if (wildcardSupplier)
      return wildcardSupplier();
    const Scoreboard *sb =
        ctx.scoreboard ? ctx.scoreboard
                       : (src.world ? &src.world->scoreboard() : nullptr);
    return sb ? sb->getTrackedPlayers() : std::vector<std::string>{};
  }
  if (selector) {
    const auto entities = selector->findEntities(ctx, src);
    std::vector<std::string> out;
    out.reserve(entities.size());
    for (const Entity *e : entities) {
      if (e)
        out.push_back(entityScoreboardName(*e));
    }
    return out;
  }
  if (!literalName.empty())
    return {literalName};
  return {};
}

std::optional<ScoreHolderInput>
parseScoreHolder(StringReader &reader, bool allowMultiple,
                 CommandSyntaxError *err) {
  const std::size_t start = reader.cursor();
  if (!reader.canRead()) {
    reader.setError(err, "argument.scoreHolder.empty", {},
                    "Expected score holder");
    return std::nullopt;
  }
  if (reader.peek() == '@') {
    auto sel = parseEntitySelector(reader, !allowMultiple, false, err);
    if (!sel) {
      reader.setCursor(start);
      return std::nullopt;
    }
    ScoreHolderInput out;
    out.selector = std::move(*sel);
    return out;
  }
  std::string name;
  if (reader.peek() == '"' || reader.peek() == '\'') {
    auto q = reader.readQuotedString(err);
    if (!q || q->empty()) {
      reader.setCursor(start);
      return std::nullopt;
    }
    name = std::move(*q);
  } else {
    const std::size_t tokStart = reader.cursor();
    while (reader.canRead() && reader.peek() != ' ')
      reader.skip();
    name = std::string(
        reader.string().substr(tokStart, reader.cursor() - tokStart));
  }
  if (name.empty()) {
    reader.setCursor(start);
    return std::nullopt;
  }
  ScoreHolderInput out;
  if (name == "*") {
    if (!allowMultiple) {
      reader.setCursor(start);
      reader.setError(err, "argument.scoreHolder.empty", {},
                      "Wildcard not allowed for single score holder");
      return std::nullopt;
    }
    out.isWildcard = true;
  } else {
    out.literalName = std::move(name);
  }
  return out;
}

std::optional<ItemSlotInput> parseItemSlot(StringReader &reader,
                                           CommandSyntaxError *err) {
  const std::size_t start = reader.cursor();
  if (!reader.canRead()) {
    reader.setError(err, "slot.unknown", {""}, "Expected item slot");
    return std::nullopt;
  }
  while (reader.canRead() && reader.peek() != ' ')
    reader.skip();
  const std::string_view token =
      std::string_view(reader.string()).substr(start, reader.cursor() - start);
  auto parseIdx = [&](std::string_view prefix, int minV, int maxV,
                      ItemSlotInput::Kind kind) -> std::optional<ItemSlotInput> {
    if (!token.starts_with(prefix))
      return std::nullopt;
    const std::string_view rest = token.substr(prefix.size());
    int val = -1;
    auto [ptr, ec] =
        std::from_chars(rest.data(), rest.data() + rest.size(), val);
    if (ec != std::errc() || ptr != rest.data() + rest.size() || val < minV ||
        val > maxV) {
      return std::nullopt;
    }
    ItemSlotInput out;
    out.kind = kind;
    out.index = val;
    out.canonical = std::string(token);
    return out;
  };
  if (auto r = parseIdx("container.", 0, 53, ItemSlotInput::Kind::Container))
    return r;
  if (auto r = parseIdx("hotbar.", 0, 8, ItemSlotInput::Kind::Hotbar))
    return r;
  if (auto r = parseIdx("inventory.", 0, 26, ItemSlotInput::Kind::Inventory))
    return r;
  if (auto r = parseIdx("enderchest.", 0, 26, ItemSlotInput::Kind::EnderChest))
    return r;

  ItemSlotInput out;
  out.canonical = std::string(token);
  if (token == "weapon" || token == "weapon.mainhand") {
    out.kind = ItemSlotInput::Kind::Weapon;
    out.equipmentSlot = EquipmentSlot::MainHand;
    out.index = 0;
    return out;
  }
  if (token == "weapon.offhand") {
    out.kind = ItemSlotInput::Kind::Weapon;
    out.equipmentSlot = EquipmentSlot::OffHand;
    out.index = 1;
    return out;
  }
  if (token == "armor.feet") {
    out.kind = ItemSlotInput::Kind::Armor;
    out.equipmentSlot = EquipmentSlot::Feet;
    return out;
  }
  if (token == "armor.legs") {
    out.kind = ItemSlotInput::Kind::Armor;
    out.equipmentSlot = EquipmentSlot::Legs;
    return out;
  }
  if (token == "armor.chest") {
    out.kind = ItemSlotInput::Kind::Armor;
    out.equipmentSlot = EquipmentSlot::Chest;
    return out;
  }
  if (token == "armor.head") {
    out.kind = ItemSlotInput::Kind::Armor;
    out.equipmentSlot = EquipmentSlot::Head;
    return out;
  }
  if (token == "armor.body") {
    out.kind = ItemSlotInput::Kind::Armor;
    out.equipmentSlot = EquipmentSlot::Body;
    return out;
  }
  if (token == "saddle") {
    out.kind = ItemSlotInput::Kind::Saddle;
    out.equipmentSlot = EquipmentSlot::Saddle;
    return out;
  }
  if (token == "contents") {
    out.kind = ItemSlotInput::Kind::Contents;
    out.index = 0;
    return out;
  }
  reader.setCursor(start);
  reader.setError(err, "slot.unknown", {std::string(token)}, "Unknown slot");
  return std::nullopt;
}

std::optional<ScoreOperation>
parseScoreOperation(StringReader &reader, CommandSyntaxError *err) {
  const std::size_t start = reader.cursor();
  while (reader.canRead() && reader.peek() != ' ')
    reader.skip();
  const std::string_view token =
      std::string_view(reader.string()).substr(start, reader.cursor() - start);
  if (token == "=")
    return ScoreOperation::Assign;
  if (token == "+=")
    return ScoreOperation::Add;
  if (token == "-=")
    return ScoreOperation::Subtract;
  if (token == "*=")
    return ScoreOperation::Multiply;
  if (token == "/=")
    return ScoreOperation::Divide;
  if (token == "%=")
    return ScoreOperation::Modulo;
  if (token == "<")
    return ScoreOperation::Min;
  if (token == ">")
    return ScoreOperation::Max;
  if (token == "><")
    return ScoreOperation::Swap;
  reader.setCursor(start);
  reader.setError(err, "arguments.operation.invalid", {}, "Invalid operation");
  return std::nullopt;
}

} // namespace tuff::command
