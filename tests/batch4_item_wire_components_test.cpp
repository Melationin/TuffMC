#include "tuff/core/nbt.hpp"
#include "tuff/network/session.hpp"
#include "tuff/network/wire.hpp"
#include "tuff/world/entity/item/item_entity.hpp"
#include "tuff/world/entity/player.hpp"
#include "tuff/world/item/item.hpp"
#include "tuff/world/item/item_nbt_codec.hpp"
#include "tuff/world/item/item_wire_codec.hpp"
#include "tuff/world/level/world.hpp"

#include <array>
#include <cassert>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <iostream>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

using namespace tuff;
using namespace tuff::net;

namespace {

void roundTripWireAndNbt(const Registry &registry, const ItemStack &original,
                         int expectedComponentId = -1) {
  assert(!original.empty());
  if (!original.components) {
    std::cerr << "FAIL: original.components is null for expectedComponentId="
              << expectedComponentId << "\n";
  }
  assert(original.components != nullptr);

  if (expectedComponentId >= 0) {
    std::vector<std::pair<int, Writer>> parts;
    encodeItemComponents(registry, *original.components, parts);
    bool found = false;
    for (const auto &[cid, w] : parts) {
      if (cid == expectedComponentId)
        found = true;
    }
    if (!found) {
      std::cerr << "FAIL: expectedComponentId=" << expectedComponentId << " ("
                << dataComponentNameById(expectedComponentId)
                << ") not emitted; parts.size()=" << parts.size() << "\n";
    }
    assert(found);
  }

  // 1. Undelimited ItemStack wire round-trip (`writeItemStack` -> `readItemStack` -> `writeItemStack`)
  Writer w1;
  writeItemStack(w1, registry, original);

  Reader r1(w1.data);
  const ItemStack decoded = readItemStack(r1, registry);
  assert(r1.empty());
  assert(decoded.item() == original.item());
  assert(decoded.count == original.count);
  assert(decoded.components != nullptr);
  assert(*decoded.components == *original.components);

  Writer w2;
  writeItemStack(w2, registry, decoded);
  assert(w2.data == w1.data);

  // 2. Delimited component patch round-trip (creative_slot path)
  {
    std::vector<std::pair<int, Writer>> encoded;
    encodeItemComponents(registry, *original.components, encoded);
    Writer dw;
    dw.varInt(static_cast<int>(encoded.size()));
    dw.varInt(0);
    for (const auto &[cid, cw] : encoded) {
      dw.varInt(cid);
      dw.varInt(static_cast<int>(cw.data.size()));
      dw.raw(cw.data);
    }
    Reader dr(dw.data);
    ItemComponentData dcomp;
    bool hasUnsupported = false;
    assert(decodeComponentPatch(dr, registry, /*delimited=*/true, dcomp,
                                hasUnsupported));
    assert(!hasUnsupported);
    assert(dr.empty());
    assert(dcomp == *original.components);
  }

  // 3. NBT round-trip (`encodeItemStackNbt` -> `decodeItemStackNbt` -> `writeItemStack`)
  {
    const nbt::Tag nbtTag = encodeItemStackNbt(decoded, /*modernLowercase=*/true);
    const auto nbtBack = decodeItemStackNbt(nbtTag);
    assert(nbtBack.has_value());
    assert(nbtBack->components != nullptr);
    assert(*nbtBack->components == *decoded.components);
    Writer w3;
    writeItemStack(w3, registry, *nbtBack);
    assert(w3.data == w1.data);
  }
}

void roundTripExtra(const Registry &registry, std::string_view itemName,
                    std::string_view key, nbt::Tag val, int compId) {
  ItemComponentData comp;
  comp.setExtra(key, std::move(val));
  roundTripWireAndNbt(registry, withItemComponents(itemStack(itemName, 1), comp),
                      compId);
}

void testAll110Registered() {
  static constexpr std::array<std::string_view, 110> kExpectedComponents{{
      "minecraft:custom_data",
      "minecraft:max_stack_size",
      "minecraft:max_damage",
      "minecraft:damage",
      "minecraft:unbreakable",
      "minecraft:use_effects",
      "minecraft:custom_name",
      "minecraft:minimum_attack_charge",
      "minecraft:damage_type",
      "minecraft:item_name",
      "minecraft:item_model",
      "minecraft:lore",
      "minecraft:rarity",
      "minecraft:enchantments",
      "minecraft:can_place_on",
      "minecraft:can_break",
      "minecraft:attribute_modifiers",
      "minecraft:custom_model_data",
      "minecraft:tooltip_display",
      "minecraft:repair_cost",
      "minecraft:creative_slot_lock",
      "minecraft:enchantment_glint_override",
      "minecraft:intangible_projectile",
      "minecraft:food",
      "minecraft:consumable",
      "minecraft:use_remainder",
      "minecraft:use_cooldown",
      "minecraft:damage_resistant",
      "minecraft:tool",
      "minecraft:weapon",
      "minecraft:attack_range",
      "minecraft:enchantable",
      "minecraft:equippable",
      "minecraft:repairable",
      "minecraft:glider",
      "minecraft:tooltip_style",
      "minecraft:death_protection",
      "minecraft:blocks_attacks",
      "minecraft:piercing_weapon",
      "minecraft:kinetic_weapon",
      "minecraft:swing_animation",
      "minecraft:additional_trade_cost",
      "minecraft:stored_enchantments",
      "minecraft:dye",
      "minecraft:dyed_color",
      "minecraft:map_color",
      "minecraft:map_id",
      "minecraft:map_decorations",
      "minecraft:map_post_processing",
      "minecraft:charged_projectiles",
      "minecraft:bundle_contents",
      "minecraft:potion_contents",
      "minecraft:potion_duration_scale",
      "minecraft:suspicious_stew_effects",
      "minecraft:writable_book_content",
      "minecraft:written_book_content",
      "minecraft:trim",
      "minecraft:debug_stick_state",
      "minecraft:entity_data",
      "minecraft:bucket_entity_data",
      "minecraft:block_entity_data",
      "minecraft:instrument",
      "minecraft:provides_trim_material",
      "minecraft:ominous_bottle_amplifier",
      "minecraft:jukebox_playable",
      "minecraft:provides_banner_patterns",
      "minecraft:recipes",
      "minecraft:lodestone_tracker",
      "minecraft:firework_explosion",
      "minecraft:fireworks",
      "minecraft:profile",
      "minecraft:note_block_sound",
      "minecraft:banner_patterns",
      "minecraft:base_color",
      "minecraft:pot_decorations",
      "minecraft:container",
      "minecraft:block_state",
      "minecraft:bees",
      "minecraft:lock",
      "minecraft:container_loot",
      "minecraft:break_sound",
      "minecraft:villager/variant",
      "minecraft:wolf/variant",
      "minecraft:wolf/sound_variant",
      "minecraft:wolf/collar",
      "minecraft:fox/variant",
      "minecraft:salmon/size",
      "minecraft:parrot/variant",
      "minecraft:tropical_fish/pattern",
      "minecraft:tropical_fish/base_color",
      "minecraft:tropical_fish/pattern_color",
      "minecraft:mooshroom/variant",
      "minecraft:rabbit/variant",
      "minecraft:pig/variant",
      "minecraft:pig/sound_variant",
      "minecraft:cow/variant",
      "minecraft:cow/sound_variant",
      "minecraft:chicken/variant",
      "minecraft:chicken/sound_variant",
      "minecraft:zombie_nautilus/variant",
      "minecraft:frog/variant",
      "minecraft:horse/variant",
      "minecraft:painting/variant",
      "minecraft:llama/variant",
      "minecraft:axolotl/variant",
      "minecraft:cat/variant",
      "minecraft:cat/sound_variant",
      "minecraft:cat/collar",
      "minecraft:sheep/color",
      "minecraft:shulker/color",
  }};

  const auto ids = registeredComponentWireIds();
  assert(ids.size() == kExpectedComponents.size());

  std::set<int> expectedIds;
  for (std::size_t i = 0; i < ids.size(); ++i) {
    if (i > 0)
      assert(ids[i - 1] < ids[i]);
  }
  for (std::string_view name : kExpectedComponents) {
    const auto cid = dataComponentIdByName(name);
    assert(cid.has_value());
    assert(isComponentWireSupported(*cid));
    expectedIds.insert(*cid);
  }
  assert(expectedIds.size() == kExpectedComponents.size());
  for (int id : ids)
    assert(expectedIds.contains(id));
}

void testNbtBackedComponents(const Registry &registry) {
  using nbt::Tag;
  Tag custom = Tag::makeCompound();
  custom.put("enabled", Tag::makeByte(1));
  Tag decorations = Tag::makeCompound();
  Tag marker = Tag::makeCompound();
  marker.put("type", Tag::makeString("minecraft:player"));
  marker.put("x", Tag::makeDouble(11.0));
  marker.put("z", Tag::makeDouble(-5.0));
  marker.put("rotation", Tag::makeFloat(90.0f));
  decorations.put("marker", std::move(marker));
  Tag debug = Tag::makeCompound();
  debug.put("minecraft:oak_stairs", Tag::makeString("facing"));
  Tag lock = Tag::makeCompound();
  lock.put("items", Tag::makeString("minecraft:stone"));
  Tag loot = Tag::makeCompound();
  loot.put("loot_table", Tag::makeString("minecraft:chests/simple_dungeon"));
  loot.put("seed", Tag::makeLong(5));
  const std::array<std::pair<int, Tag>, 7> components{{
      {0, std::move(custom)}, {22, Tag::makeCompound()},
      {47, std::move(decorations)}, {57, std::move(debug)},
      {66, Tag::makeList(8, {Tag::makeString("minecraft:crafting_table")})},
      {78, std::move(lock)}, {79, std::move(loot)},
  }};
  Tag exact = Tag::makeCompound();
  for (const auto &[id, value] : components) {
    const auto name = dataComponentNameById(id);
    roundTripExtra(registry, "minecraft:stone", name, value, id);
    exact.put(std::string(name), value);
  }
  Tag predicate = Tag::makeCompound();
  predicate.put("components", std::move(exact));
  roundTripExtra(registry, "minecraft:stone", "minecraft:can_place_on",
                 Tag::makeList(10, {std::move(predicate)}), 14);
}

void testModifiedUtf8(const Registry &registry) {
  using nbt::Tag;
  const std::string text("A\0\xe4\xb8\xad\xf0\x90\x80\x80\xf4\x8f\xbf\xbf", 13);
  const Bytes javaBytes{8, 0, 18, 'A', 0xc0, 0x80, 0xe4, 0xb8, 0xad,
                        0xed, 0xa0, 0x80, 0xed, 0xb0, 0x80,
                        0xed, 0xaf, 0xbf, 0xed, 0xbf, 0xbf};
  assert(nbt::writeNetworkAny(Tag::makeString(text)) == javaBytes);
  assert(nbt::readNetworkAny(javaBytes).asString() == text);

  Tag compound = Tag::makeCompound();
  compound.put(text, Tag::makeString(text));
  const auto compoundWire = nbt::writeNetworkAny(compound);
  assert(nbt::readNetworkAny(compoundWire).get(text)->asString() == text);
  const auto rootBytes = nbt::writeRoot({text, compound});
  const auto root = nbt::parseRoot(rootBytes);
  assert(root.name == text && root.value.get(text)->asString() == text);

  // The 16-bit NBT length measures the encoded bytes.
  bool tooLong = false;
  try {
    (void)nbt::writeNetworkAny(Tag::makeString(std::string(32768, '\0')));
  } catch (const nbt::Error &) {
    tooLong = true;
  }
  assert(tooLong);

  ItemComponentData patch;
  patch.setCustomName(text);
  std::vector<std::pair<int, Writer>> entries;
  encodeItemComponents(registry, patch, entries);
  assert(entries.size() == 1 && entries[0].first == 6);
  assert(entries[0].second.data == javaBytes);
  roundTripWireAndNbt(registry, withItemComponents(itemStack(Items::STONE, 1), patch), 6);

  Writer protocolString;
  protocolString.string(text);
  assert(protocolString.data.front() == text.size());
  assert(protocolString.data[2] == 0);
  Reader reader(protocolString.data);
  assert(reader.string() == text && reader.empty());
}

void testRichTextAndBooks(const Registry &registry) {
  using nbt::Tag;
  Tag styled = Tag::makeCompound();
  styled.put("text", Tag::makeString("Colored"));
  styled.put("color", Tag::makeString("red"));
  styled.put("bold", Tag::makeByte(1));
  ItemComponentData names;
  names.setCustomNameTag(styled);
  names.setItemNameTag(styled);
  roundTripWireAndNbt(registry, withItemComponents(itemStack(Items::STONE, 1), names), 9);

  ItemComponentData draft;
  WritableBookContent wb;
  wb.pages = {"plain", "raw", "last"};
  wb.filteredPages = {std::nullopt, "", std::nullopt};
  draft.set<ComponentId::WritableBookContent>(std::move(wb));
  roundTripWireAndNbt(registry, withItemComponents(itemStack(Items::WRITABLE_BOOK, 1), draft), 54);

  WrittenBookContent book;
  book.title = "Raw title";
  book.filteredTitle = "Filtered title";
  book.author = "Author";
  book.pages = {"Colored", "plain", "end"};
  book.rawPageTags = {styled, std::nullopt, std::nullopt};
  book.filteredPageTags = {Tag::makeString("filtered"), styled, std::nullopt};
  book.resolved = true;
  roundTripWireAndNbt(registry, withItemWrittenBook(itemStack(Items::WRITTEN_BOOK, 1), book), 55);
}

void testCanonicalComponentHashes(const Registry &registry) {
  ItemComponentData patch;
  nbt::Tag tooltip = nbt::Tag::makeCompound();
  tooltip.put("hide_tooltip", nbt::Tag::makeByte(1));
  patch.setExtra(ComponentId::TooltipDisplay, tooltip);
  const auto item = withItemComponents(itemStack(Items::STONE, 1), patch);
  const auto hashed = hashItemStack(registry, item);
  assert(hashed.components.addedComponents.at(18) == 0x00d5e0d2);
  Writer encoded;
  writeItemStack(encoded, registry, item);
  Reader reader(encoded.data);
  assert(hashedStackMatches(registry, hashed, readItemStack(reader, registry)));
  assert(reader.empty());

  tooltip.put("hide_tooltip", nbt::Tag::makeInt(1));
  tooltip.put("hidden_components", nbt::Tag::makeList(8));
  patch.setExtra(ComponentId::TooltipDisplay, std::move(tooltip));
  assert(hashItemComponents(registry, patch).addedComponents.at(18) == 0x00d5e0d2);
  patch.setExtra(ComponentId::EnchantmentGlintOverride, nbt::Tag::makeByte(1));
  assert(hashItemComponents(registry, patch).addedComponents.at(21) ==
         hash_ops::boolean(true));

  // Java hashes a component array as its first component with siblings.
  patch.setCustomNameTag(nbt::Tag::makeList(
      8, {nbt::Tag::makeString("one"), nbt::Tag::makeString("two")}));
  const auto arrayHash = hashItemComponents(registry, patch).addedComponents.at(6);
  auto expanded = nbt::Tag::makeCompound();
  expanded.put("text", nbt::Tag::makeString("one"));
  expanded.put("extra", nbt::Tag::makeList(8, {nbt::Tag::makeString("two")}));
  patch.setCustomNameTag(std::move(expanded));
  assert(hashItemComponents(registry, patch).addedComponents.at(6) == arrayHash);
}

void testWirePatchNormalization(const Registry &registry) {
  const auto roundTrip = [&](const ItemStack &stack) {
    Writer output;
    writeItemStack(output, registry, stack);
    Reader reader(output.data);
    auto decoded = readItemStack(reader, registry);
    assert(reader.empty());
    Writer reencoded;
    writeItemStack(reencoded, registry, decoded);
    assert(reencoded.data == output.data);
    assert(hashedStackMatches(registry, hashItemStack(registry, stack), decoded));
    return decoded;
  };

  ItemComponentData emptyPotion;
  emptyPotion.set<ComponentId::PotionContents>(PotionContentsData{});
  const auto stone = itemStack(Items::STONE, 1);
  const auto decoded = roundTrip(withItemComponents(stone, emptyPotion));
  assert(itemHasComponent(decoded, "minecraft:potion_contents"));
  assert(hashItemStack(registry, decoded).components.addedComponents.at(51) ==
         hash_ops::map({}));
  assert(!hashedStackMatches(registry, hashItemStack(registry, stone), decoded));
  assert(!roundTrip(withItemComponents(itemStack(Items::TIPPED_ARROW, 1), emptyPotion))
              .components);

  for (int id : {42, 49, 51, 54, 76}) {
    const auto name = dataComponentNameById(id);
    auto rawStack = nbt::Tag::makeCompound();
    rawStack.put("id", nbt::Tag::makeString("minecraft:stick"));
    rawStack.put("count", nbt::Tag::makeInt(1));
    auto rawComponents = nbt::Tag::makeCompound();
    rawComponents.put(std::string(name),
                      id == 49 ? nbt::Tag::makeList(10) : nbt::Tag::makeCompound());
    rawStack.put("components", std::move(rawComponents));
    const auto stack = decodeItemStackNbt(rawStack);
    assert(stack && stack->components);
    assert(stack->components->has(static_cast<ComponentId>(id)));
    const auto hashed = hashItemStack(registry, *stack);
    assert(hashed.components.addedComponents.at(id) ==
           (id == 49 ? hash_ops::list({}) : hash_ops::map({})));
    assert(itemHasComponent(roundTrip(*stack), name));
  }

  for (const auto &[name, id] : std::array<std::pair<std::string_view, int>, 3>{{
           {"minecraft:tipped_arrow", 52},
           {"minecraft:red_shulker_box", 75},
           {"minecraft:music_disc_cat", 64},
       }}) {
    ItemStack stack = itemStack(name, 1);
    auto patch = std::make_shared<ItemComponentData>();
    const auto componentName = dataComponentNameById(id);
    patch->markComponentRemoved(componentName);
    stack.components = std::move(patch);
    const auto result = roundTrip(stack);
    assert(itemIsComponentRemoved(result, componentName));
    assert(hashItemStack(registry, result).components.removedComponents ==
           std::vector<int>{id});
  }
}

void testAllRemaining77ComponentsRoundTrip(const Registry &registry) {
  // 5: use_effects
  {
    nbt::Tag ue = nbt::Tag::makeCompound();
    ue.put("can_sprint", nbt::Tag::makeByte(1));
    ue.put("interact_vibrations", nbt::Tag::makeByte(0));
    ue.put("speed_multiplier", nbt::Tag::makeFloat(0.45f));
    roundTripExtra(registry, "minecraft:apple", "minecraft:use_effects",
                   std::move(ue), 5);
  }

  // 7: minimum_attack_charge
  roundTripExtra(registry, "minecraft:diamond_sword",
                 "minecraft:minimum_attack_charge", nbt::Tag::makeFloat(0.75f),
                 7);

  // 8: damage_type
  roundTripExtra(registry, "minecraft:diamond_sword", "minecraft:damage_type",
                 nbt::Tag::makeString("minecraft:player_attack"), 8);

  // 10: item_model
  roundTripExtra(registry, "minecraft:stick", "minecraft:item_model",
                 nbt::Tag::makeString("minecraft:blaze_rod"), 10);

  // 11: lore (plain, rich compound, AND heterogeneous list!)
  {
    nbt::Tag lorePlain = nbt::Tag::makeList(8);
    lorePlain.asList().push_back(nbt::Tag::makeString("First line"));
    lorePlain.asList().push_back(nbt::Tag::makeString("Second line"));
    roundTripExtra(registry, "minecraft:diamond", "minecraft:lore",
                   std::move(lorePlain), 11);

    nbt::Tag rich = nbt::Tag::makeCompound();
    rich.put("text", nbt::Tag::makeString("Mythic"));
    rich.put("color", nbt::Tag::makeString("gold"));
    rich.put("bold", nbt::Tag::makeByte(1));
    nbt::Tag loreMixed = nbt::Tag::makeList(10);
    nbt::Tag wrappedStr = nbt::Tag::makeCompound();
    wrappedStr.put("", nbt::Tag::makeString("Plain line"));
    nbt::Tag wrappedRich = nbt::Tag::makeCompound();
    wrappedRich.put("", std::move(rich));
    loreMixed.asList().push_back(std::move(wrappedStr));
    loreMixed.asList().push_back(std::move(wrappedRich));
    roundTripExtra(registry, "minecraft:diamond", "minecraft:lore",
                   std::move(loreMixed), 11);
  }

  // 12: rarity (choose an item whose prototype rarity differs from r)
  for (std::string_view r : {"common", "uncommon", "rare", "epic"}) {
    const std::string_view host =
        (r == "common") ? "minecraft:nether_star" : "minecraft:stone";
    roundTripExtra(registry, host, "minecraft:rarity",
                   nbt::Tag::makeString(r), 12);
  }

  // 14 / 15: can_place_on / can_break (blocks tag & list, state exact & ranged, nbt, components, predicates)
  {
    nbt::Tag exactComps = nbt::Tag::makeCompound();
    exactComps.put("minecraft:damage", nbt::Tag::makeInt(0));
    exactComps.put("minecraft:custom_name", nbt::Tag::makeString("Marked"));

    nbt::Tag partialPreds = nbt::Tag::makeCompound();
    nbt::Tag dmgPred = nbt::Tag::makeCompound();
    nbt::Tag dmgRange = nbt::Tag::makeCompound();
    dmgRange.put("min", nbt::Tag::makeInt(1));
    dmgPred.put("durability", std::move(dmgRange));
    partialPreds.put("minecraft:damage", std::move(dmgPred));
    partialPreds.put("minecraft:glider", nbt::Tag::makeCompound()); // AnyValue

    nbt::Tag state = nbt::Tag::makeCompound();
    state.put("facing", nbt::Tag::makeString("north"));
    nbt::Tag powerRange = nbt::Tag::makeCompound();
    powerRange.put("min", nbt::Tag::makeString("1"));
    powerRange.put("max", nbt::Tag::makeString("15"));
    state.put("power", std::move(powerRange));

    nbt::Tag beNbt = nbt::Tag::makeCompound();
    beNbt.put("CustomName", nbt::Tag::makeString("LockedChest"));

    nbt::Tag blocksList = nbt::Tag::makeList(8);
    blocksList.asList().push_back(nbt::Tag::makeString("minecraft:stone"));
    blocksList.asList().push_back(nbt::Tag::makeString("minecraft:oak_planks"));

    nbt::Tag pred1 = nbt::Tag::makeCompound();
    pred1.put("blocks", std::move(blocksList));
    pred1.put("state", std::move(state));
    pred1.put("nbt", std::move(beNbt));
    pred1.put("components", std::move(exactComps));
    pred1.put("predicates", std::move(partialPreds));

    nbt::Tag pred2 = nbt::Tag::makeCompound();
    pred2.put("blocks", nbt::Tag::makeString("#minecraft:mineable/pickaxe"));

    nbt::Tag predList = nbt::Tag::makeList(10);
    predList.asList().push_back(pred1);
    predList.asList().push_back(pred2);

    roundTripExtra(registry, "minecraft:stone", "minecraft:can_place_on",
                   predList, 14);
    roundTripExtra(registry, "minecraft:iron_pickaxe", "minecraft:can_break",
                   std::move(predList), 15);
  }

  // 16: attribute_modifiers (default, hidden, override)
  {
    nbt::Tag mods = nbt::Tag::makeList(10);
    {
      nbt::Tag e = nbt::Tag::makeCompound();
      e.put("type", nbt::Tag::makeString("minecraft:attack_damage"));
      e.put("id", nbt::Tag::makeString("minecraft:base_attack_damage"));
      e.put("amount", nbt::Tag::makeDouble(7.5));
      e.put("operation", nbt::Tag::makeString("add_value"));
      e.put("slot", nbt::Tag::makeString("mainhand"));
      mods.asList().push_back(std::move(e));
    }
    {
      nbt::Tag e = nbt::Tag::makeCompound();
      e.put("type", nbt::Tag::makeString("minecraft:movement_speed"));
      e.put("id", nbt::Tag::makeString("tuff:swift"));
      e.put("amount", nbt::Tag::makeDouble(0.15));
      e.put("operation", nbt::Tag::makeString("add_multiplied_base"));
      e.put("slot", nbt::Tag::makeString("feet"));
      nbt::Tag disp = nbt::Tag::makeCompound();
      disp.put("type", nbt::Tag::makeString("hidden"));
      e.put("display", std::move(disp));
      mods.asList().push_back(std::move(e));
    }
    {
      nbt::Tag e = nbt::Tag::makeCompound();
      e.put("type", nbt::Tag::makeString("minecraft:armor"));
      e.put("id", nbt::Tag::makeString("tuff:plate"));
      e.put("amount", nbt::Tag::makeDouble(4.0));
      e.put("operation", nbt::Tag::makeString("add_value"));
      e.put("slot", nbt::Tag::makeString("chest"));
      nbt::Tag disp = nbt::Tag::makeCompound();
      disp.put("type", nbt::Tag::makeString("override"));
      nbt::Tag txt = nbt::Tag::makeCompound();
      txt.put("text", nbt::Tag::makeString("+4 Plate"));
      txt.put("color", nbt::Tag::makeString("aqua"));
      disp.put("value", std::move(txt));
      e.put("display", std::move(disp));
      mods.asList().push_back(std::move(e));
    }
    roundTripExtra(registry, "minecraft:diamond_chestplate",
                   "minecraft:attribute_modifiers", std::move(mods), 16);
  }

  // 17: custom_model_data
  {
    nbt::Tag cmd = nbt::Tag::makeCompound();
    nbt::Tag fl = nbt::Tag::makeList(5);
    fl.asList().push_back(nbt::Tag::makeFloat(1.5f));
    nbt::Tag fg = nbt::Tag::makeList(1);
    fg.asList().push_back(nbt::Tag::makeByte(1));
    nbt::Tag st = nbt::Tag::makeList(8);
    st.asList().push_back(nbt::Tag::makeString("variant_a"));
    nbt::Tag cl = nbt::Tag::makeList(3);
    cl.asList().push_back(nbt::Tag::makeInt(0x112233));
    cmd.put("floats", std::move(fl));
    cmd.put("flags", std::move(fg));
    cmd.put("strings", std::move(st));
    cmd.put("colors", std::move(cl));
    roundTripExtra(registry, "minecraft:emerald", "minecraft:custom_model_data",
                   std::move(cmd), 17);
  }

  // 18: tooltip_display
  {
    nbt::Tag td = nbt::Tag::makeCompound();
    td.put("hide_tooltip", nbt::Tag::makeByte(0));
    nbt::Tag hc = nbt::Tag::makeList(8);
    hc.asList().push_back(nbt::Tag::makeString("minecraft:enchantments"));
    hc.asList().push_back(nbt::Tag::makeString("minecraft:attribute_modifiers"));
    td.put("hidden_components", std::move(hc));
    roundTripExtra(registry, "minecraft:diamond_sword",
                   "minecraft:tooltip_display", std::move(td), 18);
  }

  // 20: creative_slot_lock
  roundTripExtra(registry, "minecraft:barrier", "minecraft:creative_slot_lock",
                 nbt::Tag::makeCompound(), 20);

  // 21: enchantment_glint_override
  roundTripExtra(registry, "minecraft:stick",
                 "minecraft:enchantment_glint_override", nbt::Tag::makeByte(1),
                 21);

  // 23: food
  {
    nbt::Tag food = nbt::Tag::makeCompound();
    food.put("nutrition", nbt::Tag::makeInt(8));
    food.put("saturation", nbt::Tag::makeFloat(12.8f));
    food.put("can_always_eat", nbt::Tag::makeByte(1));
    roundTripExtra(registry, "minecraft:cooked_beef", "minecraft:food",
                   std::move(food), 23);
  }

  // 24: consumable (covering all 5 ConsumeEffect types + direct SoundEvent)
  {
    nbt::Tag effs = nbt::Tag::makeList(10);
    {
      nbt::Tag ae = nbt::Tag::makeCompound();
      ae.put("type", nbt::Tag::makeString("minecraft:apply_effects"));
      nbt::Tag meList = nbt::Tag::makeList(10);
      MobEffectInstance inst(MobEffectId::Regeneration, 200, 1, false, true,
                             true);
      inst.hiddenEffect =
          std::make_unique<MobEffectInstance>(MobEffectId::Regeneration, 400, 0);
      meList.asList().push_back(codec::NbtCodec<MobEffectInstance>::encode(inst));
      ae.put("effects", std::move(meList));
      ae.put("probability", nbt::Tag::makeFloat(0.8f));
      effs.asList().push_back(std::move(ae));
    }
    {
      nbt::Tag re = nbt::Tag::makeCompound();
      re.put("type", nbt::Tag::makeString("minecraft:remove_effects"));
      nbt::Tag rlist = nbt::Tag::makeList(8);
      rlist.asList().push_back(nbt::Tag::makeString("minecraft:poison"));
      re.put("effects", std::move(rlist));
      effs.asList().push_back(std::move(re));
    }
    {
      nbt::Tag ce = nbt::Tag::makeCompound();
      ce.put("type", nbt::Tag::makeString("minecraft:clear_all_effects"));
      effs.asList().push_back(std::move(ce));
    }
    {
      nbt::Tag te = nbt::Tag::makeCompound();
      te.put("type", nbt::Tag::makeString("minecraft:teleport_randomly"));
      te.put("diameter", nbt::Tag::makeFloat(24.0f));
      effs.asList().push_back(std::move(te));
    }
    {
      nbt::Tag ps = nbt::Tag::makeCompound();
      ps.put("type", nbt::Tag::makeString("minecraft:play_sound"));
      nbt::Tag directSnd = nbt::Tag::makeCompound();
      directSnd.put("sound_id", nbt::Tag::makeString("tuff:custom_burp"));
      directSnd.put("range", nbt::Tag::makeFloat(12.0f));
      ps.put("sound", std::move(directSnd));
      effs.asList().push_back(std::move(ps));
    }
    nbt::Tag cons = nbt::Tag::makeCompound();
    cons.put("consume_seconds", nbt::Tag::makeFloat(2.0f));
    cons.put("animation", nbt::Tag::makeString("drink"));
    cons.put("sound", nbt::Tag::makeString("minecraft:entity.generic.drink"));
    cons.put("has_consume_particles", nbt::Tag::makeByte(1));
    cons.put("on_consume_effects", std::move(effs));
    roundTripExtra(registry, "minecraft:honey_bottle", "minecraft:consumable",
                   std::move(cons), 24);
  }

  // 25: use_remainder (nested ItemStack with components)
  {
    ItemStack rem = withItemCustomName(itemStack("minecraft:glass_bottle", 2),
                                       "Empty Vial");
    roundTripExtra(registry, "minecraft:potion", "minecraft:use_remainder",
                   encodeItemStackNbt(rem, true), 25);
  }

  // 27: damage_resistant (tag & list)
  {
    nbt::Tag dr1 = nbt::Tag::makeCompound();
    dr1.put("types", nbt::Tag::makeString("#minecraft:is_fire"));
    roundTripExtra(registry, "minecraft:diamond_sword",
                   "minecraft:damage_resistant", std::move(dr1), 27);

    nbt::Tag dr2 = nbt::Tag::makeCompound();
    nbt::Tag list = nbt::Tag::makeList(8);
    list.asList().push_back(nbt::Tag::makeString("minecraft:arrow"));
    list.asList().push_back(nbt::Tag::makeString("minecraft:fall"));
    dr2.put("types", std::move(list));
    roundTripExtra(registry, "minecraft:netherite_boots",
                   "minecraft:damage_resistant", std::move(dr2), 27);
  }

  // 28: tool
  {
    nbt::Tag rules = nbt::Tag::makeList(10);
    {
      nbt::Tag r = nbt::Tag::makeCompound();
      r.put("blocks", nbt::Tag::makeString("#minecraft:mineable/pickaxe"));
      r.put("speed", nbt::Tag::makeFloat(8.0f));
      r.put("correct_for_drops", nbt::Tag::makeByte(1));
      rules.asList().push_back(std::move(r));
    }
    {
      nbt::Tag r = nbt::Tag::makeCompound();
      nbt::Tag bl = nbt::Tag::makeList(8);
      bl.asList().push_back(nbt::Tag::makeString("minecraft:obsidian"));
      r.put("blocks", std::move(bl));
      rules.asList().push_back(std::move(r));
    }
    nbt::Tag tool = nbt::Tag::makeCompound();
    tool.put("rules", std::move(rules));
    tool.put("default_mining_speed", nbt::Tag::makeFloat(1.5f));
    tool.put("damage_per_block", nbt::Tag::makeInt(2));
    tool.put("can_destroy_blocks_in_creative", nbt::Tag::makeByte(0));
    roundTripExtra(registry, "minecraft:diamond_pickaxe", "minecraft:tool",
                   std::move(tool), 28);
  }

  // 29: weapon
  {
    nbt::Tag wp = nbt::Tag::makeCompound();
    wp.put("item_damage_per_attack", nbt::Tag::makeInt(2));
    wp.put("disable_blocking_for_seconds", nbt::Tag::makeFloat(5.0f));
    roundTripExtra(registry, "minecraft:stick", "minecraft:weapon",
                   std::move(wp), 29);
  }

  // 30: attack_range
  {
    nbt::Tag ar = nbt::Tag::makeCompound();
    ar.put("min_reach", nbt::Tag::makeFloat(0.5f));
    ar.put("max_reach", nbt::Tag::makeFloat(4.5f));
    ar.put("min_creative_reach", nbt::Tag::makeFloat(0.0f));
    ar.put("max_creative_reach", nbt::Tag::makeFloat(6.0f));
    ar.put("hitbox_margin", nbt::Tag::makeFloat(0.25f));
    ar.put("mob_factor", nbt::Tag::makeFloat(1.25f));
    roundTripExtra(registry, "minecraft:trident", "minecraft:attack_range",
                   std::move(ar), 30);
  }

  // 31: enchantable
  {
    nbt::Tag enc = nbt::Tag::makeCompound();
    enc.put("value", nbt::Tag::makeInt(15));
    roundTripExtra(registry, "minecraft:golden_sword", "minecraft:enchantable",
                   std::move(enc), 31);
  }

  // 32: equippable (including offhand id=5, allowed_entities, asset_id, overlay)
  {
    nbt::Tag eq = nbt::Tag::makeCompound();
    eq.put("slot", nbt::Tag::makeString("offhand"));
    eq.put("equip_sound",
           nbt::Tag::makeString("minecraft:item.armor.equip_diamond"));
    eq.put("asset_id", nbt::Tag::makeString("minecraft:diamond"));
    eq.put("camera_overlay",
           nbt::Tag::makeString("minecraft:misc/pumpkinblur"));
    nbt::Tag ents = nbt::Tag::makeList(8);
    ents.asList().push_back(nbt::Tag::makeString("minecraft:player"));
    ents.asList().push_back(nbt::Tag::makeString("minecraft:zombie"));
    eq.put("allowed_entities", std::move(ents));
    eq.put("dispensable", nbt::Tag::makeByte(1));
    eq.put("swappable", nbt::Tag::makeByte(1));
    eq.put("damage_on_hurt", nbt::Tag::makeByte(0));
    eq.put("equip_on_interact", nbt::Tag::makeByte(1));
    eq.put("can_be_sheared", nbt::Tag::makeByte(1));
    eq.put("shearing_sound", nbt::Tag::makeString("minecraft:item.shears.snip"));
    roundTripExtra(registry, "minecraft:carved_pumpkin", "minecraft:equippable",
                   std::move(eq), 32);
  }

  // 33: repairable
  {
    nbt::Tag rep = nbt::Tag::makeCompound();
    nbt::Tag items = nbt::Tag::makeList(8);
    items.asList().push_back(nbt::Tag::makeString("minecraft:diamond"));
    rep.put("items", std::move(items));
    roundTripExtra(registry, "minecraft:diamond_sword", "minecraft:repairable",
                   std::move(rep), 33);
  }

  // 34: glider (use non-glider item so prototype elision does not drop it)
  roundTripExtra(registry, "minecraft:leather_chestplate", "minecraft:glider",
                 nbt::Tag::makeCompound(), 34);

  // 35: tooltip_style
  roundTripExtra(registry, "minecraft:diamond", "minecraft:tooltip_style",
                 nbt::Tag::makeString("tuff:royal"), 35);

  // 36: death_protection
  {
    nbt::Tag dp = nbt::Tag::makeCompound();
    nbt::Tag effs = nbt::Tag::makeList(10);
    nbt::Tag ce = nbt::Tag::makeCompound();
    ce.put("type", nbt::Tag::makeString("minecraft:clear_all_effects"));
    effs.asList().push_back(std::move(ce));
    dp.put("death_effects", std::move(effs));
    roundTripExtra(registry, "minecraft:totem_of_undying",
                   "minecraft:death_protection", std::move(dp), 36);
  }

  // 37: blocks_attacks
  {
    nbt::Tag ba = nbt::Tag::makeCompound();
    ba.put("block_delay_seconds", nbt::Tag::makeFloat(0.25f));
    ba.put("disable_cooldown_scale", nbt::Tag::makeFloat(1.5f));
    nbt::Tag reds = nbt::Tag::makeList(10);
    nbt::Tag r = nbt::Tag::makeCompound();
    r.put("horizontal_blocking_angle", nbt::Tag::makeFloat(120.0f));
    r.put("type", nbt::Tag::makeString("#minecraft:is_projectile"));
    r.put("base", nbt::Tag::makeFloat(1.0f));
    r.put("factor", nbt::Tag::makeFloat(0.5f));
    reds.asList().push_back(std::move(r));
    ba.put("damage_reductions", std::move(reds));
    nbt::Tag idmg = nbt::Tag::makeCompound();
    idmg.put("threshold", nbt::Tag::makeFloat(3.0f));
    idmg.put("base", nbt::Tag::makeFloat(1.0f));
    idmg.put("factor", nbt::Tag::makeFloat(1.0f));
    ba.put("item_damage", std::move(idmg));
    ba.put("bypassed_by", nbt::Tag::makeString("#minecraft:bypasses_shield"));
    ba.put("block_sound", nbt::Tag::makeString("minecraft:item.shield.block"));
    ba.put("disabled_sound",
           nbt::Tag::makeString("minecraft:item.shield.break"));
    roundTripExtra(registry, "minecraft:shield", "minecraft:blocks_attacks",
                   std::move(ba), 37);
  }

  // 38: piercing_weapon
  {
    nbt::Tag pw = nbt::Tag::makeCompound();
    pw.put("deals_knockback", nbt::Tag::makeByte(1));
    pw.put("dismounts", nbt::Tag::makeByte(1));
    pw.put("sound", nbt::Tag::makeString("minecraft:item.trident.throw"));
    pw.put("hit_sound", nbt::Tag::makeString("minecraft:item.trident.hit"));
    roundTripExtra(registry, "minecraft:trident", "minecraft:piercing_weapon",
                   std::move(pw), 38);
  }

  // 39: kinetic_weapon
  {
    nbt::Tag kw = nbt::Tag::makeCompound();
    kw.put("contact_cooldown_ticks", nbt::Tag::makeInt(12));
    kw.put("delay_ticks", nbt::Tag::makeInt(4));
    nbt::Tag cond = nbt::Tag::makeCompound();
    cond.put("max_duration_ticks", nbt::Tag::makeInt(40));
    cond.put("min_speed", nbt::Tag::makeFloat(0.5f));
    cond.put("min_relative_speed", nbt::Tag::makeFloat(0.25f));
    kw.put("dismount_conditions", cond);
    kw.put("knockback_conditions", cond);
    kw.put("damage_conditions", std::move(cond));
    kw.put("forward_movement", nbt::Tag::makeFloat(0.75f));
    kw.put("damage_multiplier", nbt::Tag::makeFloat(2.0f));
    kw.put("sound", nbt::Tag::makeString("minecraft:item.trident.throw"));
    roundTripExtra(registry, "minecraft:trident", "minecraft:kinetic_weapon",
                   std::move(kw), 39);
  }

  // 40: swing_animation
  {
    nbt::Tag sa = nbt::Tag::makeCompound();
    sa.put("type", nbt::Tag::makeString("stab"));
    sa.put("duration", nbt::Tag::makeInt(10));
    roundTripExtra(registry, "minecraft:trident", "minecraft:swing_animation",
                   std::move(sa), 40);
  }

  // 41: additional_trade_cost
  roundTripExtra(registry, "minecraft:emerald",
                 "minecraft:additional_trade_cost", nbt::Tag::makeInt(5), 41);

  // 43: dye (use non-default color so prototype elision does not drop it)
  roundTripExtra(registry, "minecraft:red_dye", "minecraft:dye",
                 nbt::Tag::makeString("blue"), 43);

  // 45: map_color
  roundTripExtra(registry, "minecraft:filled_map", "minecraft:map_color",
                 nbt::Tag::makeInt(0x2288FF), 45);

  // 52: potion_duration_scale
  roundTripExtra(registry, "minecraft:potion",
                 "minecraft:potion_duration_scale", nbt::Tag::makeFloat(0.25f),
                 52);

  // 53: suspicious_stew_effects
  {
    nbt::Tag list = nbt::Tag::makeList(10);
    nbt::Tag e = nbt::Tag::makeCompound();
    e.put("id", nbt::Tag::makeString("minecraft:night_vision"));
    e.put("duration", nbt::Tag::makeInt(100));
    list.asList().push_back(std::move(e));
    roundTripExtra(registry, "minecraft:suspicious_stew",
                   "minecraft:suspicious_stew_effects", std::move(list), 53);
  }

  // 58: entity_data
  {
    nbt::Tag ed = nbt::Tag::makeCompound();
    ed.put("id", nbt::Tag::makeString("minecraft:creeper"));
    ed.put("powered", nbt::Tag::makeByte(1));
    roundTripExtra(registry, "minecraft:creeper_spawn_egg",
                   "minecraft:entity_data", std::move(ed), 58);
  }

  // 59: bucket_entity_data
  {
    nbt::Tag bed = nbt::Tag::makeCompound();
    bed.put("Age", nbt::Tag::makeInt(5000));
    bed.put("NoAI", nbt::Tag::makeByte(1));
    roundTripExtra(registry, "minecraft:axolotl_bucket",
                   "minecraft:bucket_entity_data", std::move(bed), 59);
  }

  // 60: block_entity_data
  {
    nbt::Tag be = nbt::Tag::makeCompound();
    be.put("id", nbt::Tag::makeString("minecraft:lectern"));
    be.put("Page", nbt::Tag::makeInt(3));
    roundTripExtra(registry, "minecraft:lectern",
                   "minecraft:block_entity_data", std::move(be), 60);
  }

  // 62: provides_trim_material (registered AND direct; non-default material)
  roundTripExtra(registry, "minecraft:stick",
                 "minecraft:provides_trim_material",
                 nbt::Tag::makeString("minecraft:diamond"), 62);
  {
    nbt::Tag directTm = nbt::Tag::makeCompound();
    directTm.put("asset_name", nbt::Tag::makeString("custom_alloy"));
    nbt::Tag ovr = nbt::Tag::makeCompound();
    ovr.put("minecraft:iron", nbt::Tag::makeString("custom_alloy_dark"));
    directTm.put("override_armor_assets", std::move(ovr));
    directTm.put("description", nbt::Tag::makeString("Custom Alloy"));
    roundTripExtra(registry, "minecraft:iron_ingot",
                   "minecraft:provides_trim_material", std::move(directTm), 62);
  }

  // 63: ominous_bottle_amplifier
  roundTripExtra(registry, "minecraft:ominous_bottle",
                 "minecraft:ominous_bottle_amplifier", nbt::Tag::makeInt(4), 63);

  // 64: jukebox_playable (registered AND direct; non-default song)
  roundTripExtra(registry, "minecraft:stick",
                 "minecraft:jukebox_playable",
                 nbt::Tag::makeString("minecraft:cat"), 64);
  {
    nbt::Tag directSong = nbt::Tag::makeCompound();
    directSong.put("sound_event",
                   nbt::Tag::makeString("minecraft:music_disc.blocks"));
    directSong.put("description", nbt::Tag::makeString("Custom Disc"));
    directSong.put("length_in_seconds", nbt::Tag::makeFloat(120.0f));
    directSong.put("comparator_output", nbt::Tag::makeInt(7));
    roundTripExtra(registry, "minecraft:music_disc_13",
                   "minecraft:jukebox_playable", std::move(directSong), 64);
  }

  // 65: provides_banner_patterns (non-default item)
  roundTripExtra(registry, "minecraft:stick",
                 "minecraft:provides_banner_patterns",
                 nbt::Tag::makeString("#minecraft:pattern_item/flower"), 65);

  // 70: profile (full GameProfile + Skin Patch AND partial name-only)
  {
    nbt::Tag full = nbt::Tag::makeCompound();
    full.put("id", nbt::Tag::makeIntArray({1, 2, 3, 4}));
    full.put("name", nbt::Tag::makeString("Alex"));
    nbt::Tag props = nbt::Tag::makeList(10);
    nbt::Tag prop = nbt::Tag::makeCompound();
    prop.put("name", nbt::Tag::makeString("textures"));
    prop.put("value", nbt::Tag::makeString("e30="));
    prop.put("signature", nbt::Tag::makeString("sigABC"));
    props.asList().push_back(std::move(prop));
    full.put("properties", std::move(props));
    full.put("texture", nbt::Tag::makeString("minecraft:entity/player/slim/alex"));
    full.put("model", nbt::Tag::makeString("slim"));
    roundTripExtra(registry, "minecraft:player_head", "minecraft:profile",
                   std::move(full), 70);

    nbt::Tag partial = nbt::Tag::makeCompound();
    partial.put("name", nbt::Tag::makeString("Steve"));
    roundTripExtra(registry, "minecraft:player_head", "minecraft:profile",
                   std::move(partial), 70);
  }

  // 71: note_block_sound
  roundTripExtra(registry, "minecraft:zombie_head",
                 "minecraft:note_block_sound",
                 nbt::Tag::makeString("minecraft:entity.zombie.ambient"), 71);

  // 73: base_color
  roundTripExtra(registry, "minecraft:shield", "minecraft:base_color",
                 nbt::Tag::makeString("cyan"), 73);

  // 74: pot_decorations
  {
    nbt::Tag sherds = nbt::Tag::makeList(8);
    sherds.asList().push_back(nbt::Tag::makeString("minecraft:brick"));
    sherds.asList().push_back(
        nbt::Tag::makeString("minecraft:angler_pottery_sherd"));
    sherds.asList().push_back(nbt::Tag::makeString("minecraft:brick"));
    sherds.asList().push_back(
        nbt::Tag::makeString("minecraft:blade_pottery_sherd"));
    roundTripExtra(registry, "minecraft:decorated_pot",
                   "minecraft:pot_decorations", std::move(sherds), 74);
  }

  // 77: bees
  {
    nbt::Tag bees = nbt::Tag::makeList(10);
    nbt::Tag occ = nbt::Tag::makeCompound();
    nbt::Tag ed = nbt::Tag::makeCompound();
    ed.put("id", nbt::Tag::makeString("minecraft:bee"));
    ed.put("HasNectar", nbt::Tag::makeByte(1));
    occ.put("entity_data", std::move(ed));
    occ.put("ticks_in_hive", nbt::Tag::makeInt(120));
    occ.put("min_ticks_in_hive", nbt::Tag::makeInt(2400));
    bees.asList().push_back(std::move(occ));
    roundTripExtra(registry, "minecraft:beehive", "minecraft:bees",
                   std::move(bees), 77);
  }

  // 80: break_sound (use non-default sound; every item defaults to entity.item.break)
  roundTripExtra(registry, "minecraft:egg", "minecraft:break_sound",
                 nbt::Tag::makeString("minecraft:block.glass.break"), 80);

  // 81..109: ALL 29 mob/painting variant/collar/color components
  roundTripExtra(registry, "minecraft:villager_spawn_egg",
                 "minecraft:villager/variant",
                 nbt::Tag::makeString("minecraft:snow"), 81);
  roundTripExtra(registry, "minecraft:wolf_spawn_egg", "minecraft:wolf/variant",
                 nbt::Tag::makeString("minecraft:spotted"), 82);
  roundTripExtra(registry, "minecraft:wolf_spawn_egg",
                 "minecraft:wolf/sound_variant",
                 nbt::Tag::makeString("minecraft:puglin"), 83);
  roundTripExtra(registry, "minecraft:wolf_spawn_egg", "minecraft:wolf/collar",
                 nbt::Tag::makeString("blue"), 84);
  roundTripExtra(registry, "minecraft:fox_spawn_egg", "minecraft:fox/variant",
                 nbt::Tag::makeString("snow"), 85);
  roundTripExtra(registry, "minecraft:salmon_bucket", "minecraft:salmon/size",
                 nbt::Tag::makeString("large"), 86);
  roundTripExtra(registry, "minecraft:parrot_spawn_egg",
                 "minecraft:parrot/variant", nbt::Tag::makeString("green"), 87);
  roundTripExtra(registry, "minecraft:tropical_fish_bucket",
                 "minecraft:tropical_fish/pattern",
                 nbt::Tag::makeString("glitter"), 88);
  roundTripExtra(registry, "minecraft:tropical_fish_bucket",
                 "minecraft:tropical_fish/pattern",
                 nbt::Tag::makeString("clayfish"), 88);
  roundTripExtra(registry, "minecraft:tropical_fish_bucket",
                 "minecraft:tropical_fish/base_color",
                 nbt::Tag::makeString("cyan"), 89);
  roundTripExtra(registry, "minecraft:tropical_fish_bucket",
                 "minecraft:tropical_fish/pattern_color",
                 nbt::Tag::makeString("yellow"), 90);
  roundTripExtra(registry, "minecraft:mooshroom_spawn_egg",
                 "minecraft:mooshroom/variant", nbt::Tag::makeString("brown"),
                 91);
  roundTripExtra(registry, "minecraft:rabbit_spawn_egg",
                 "minecraft:rabbit/variant", nbt::Tag::makeString("evil"), 92);
  roundTripExtra(registry, "minecraft:pig_spawn_egg", "minecraft:pig/variant",
                 nbt::Tag::makeString("minecraft:warm"), 93);
  roundTripExtra(registry, "minecraft:pig_spawn_egg",
                 "minecraft:pig/sound_variant",
                 nbt::Tag::makeString("minecraft:mini"), 94);
  roundTripExtra(registry, "minecraft:cow_spawn_egg", "minecraft:cow/variant",
                 nbt::Tag::makeString("minecraft:cold"), 95);
  roundTripExtra(registry, "minecraft:cow_spawn_egg",
                 "minecraft:cow/sound_variant",
                 nbt::Tag::makeString("minecraft:moody"), 96);
  roundTripExtra(registry, "minecraft:chicken_spawn_egg",
                 "minecraft:chicken/variant",
                 nbt::Tag::makeString("minecraft:warm"), 97);
  roundTripExtra(registry, "minecraft:chicken_spawn_egg",
                 "minecraft:chicken/sound_variant",
                 nbt::Tag::makeString("minecraft:picky"), 98);
  roundTripExtra(registry, "minecraft:zombie_nautilus_spawn_egg",
                 "minecraft:zombie_nautilus/variant",
                 nbt::Tag::makeString("minecraft:warm"), 99);
  roundTripExtra(registry, "minecraft:frog_spawn_egg", "minecraft:frog/variant",
                 nbt::Tag::makeString("minecraft:temperate"), 100);
  roundTripExtra(registry, "minecraft:horse_spawn_egg",
                 "minecraft:horse/variant", nbt::Tag::makeString("chestnut"),
                 101);
  roundTripExtra(registry, "minecraft:painting", "minecraft:painting/variant",
                 nbt::Tag::makeString("minecraft:kebab"), 102);
  {
    nbt::Tag directPaint = nbt::Tag::makeCompound();
    directPaint.put("width", nbt::Tag::makeInt(2));
    directPaint.put("height", nbt::Tag::makeInt(2));
    directPaint.put("asset_id", nbt::Tag::makeString("tuff:mural"));
    directPaint.put("title", nbt::Tag::makeString("Mural"));
    directPaint.put("author", nbt::Tag::makeString("Tuff"));
    roundTripExtra(registry, "minecraft:painting", "minecraft:painting/variant",
                   std::move(directPaint), 102);
  }
  roundTripExtra(registry, "minecraft:llama_spawn_egg",
                 "minecraft:llama/variant", nbt::Tag::makeString("gray"), 103);
  roundTripExtra(registry, "minecraft:axolotl_bucket",
                 "minecraft:axolotl/variant", nbt::Tag::makeString("blue"),
                 104);
  roundTripExtra(registry, "minecraft:cat_spawn_egg", "minecraft:cat/variant",
                 nbt::Tag::makeString("minecraft:ragdoll"), 105);
  roundTripExtra(registry, "minecraft:cat_spawn_egg",
                 "minecraft:cat/sound_variant",
                 nbt::Tag::makeString("minecraft:royal"), 106);
  roundTripExtra(registry, "minecraft:cat_spawn_egg", "minecraft:cat/collar",
                 nbt::Tag::makeString("magenta"), 107);
  roundTripExtra(registry, "minecraft:sheep_spawn_egg",
                 "minecraft:sheep/color", nbt::Tag::makeString("pink"), 108);
  roundTripExtra(registry, "minecraft:shulker_box", "minecraft:shulker/color",
                 nbt::Tag::makeString("purple"), 109);
}

void testInvalidPayloadsRejected(const Registry &registry) {
  auto expectReject = [&](int compId, std::function<void(Writer &)> fill) {
    Writer w;
    w.varInt(1); // count
    w.varInt(registry.itemId("minecraft:stone"));
    w.varInt(1); // added
    w.varInt(0); // removed
    w.varInt(compId);
    fill(w);
    Reader r(w.data);
    bool threw = false;
    try {
      (void)readItemStack(r, registry);
    } catch (const ProtocolError &) {
      threw = true;
    }
    assert(threw);
  };

  expectReject(12, [](Writer &w) { w.varInt(99); }); // invalid Rarity
  expectReject(92, [](Writer &w) { w.varInt(42); }); // invalid Rabbit.Variant
  expectReject(88, [](Writer &w) { w.varInt(999); }); // invalid TropicalFish.Pattern
  expectReject(63, [](Writer &w) { w.varInt(5); }); // OminousBottleAmplifier > 4
}

void testCollectionBounds(const Registry &registry) {
  const auto roundTrip = [&](const ItemComponentData &components) {
    Writer out;
    const auto stackToWrite = withItemComponents(itemStack(Items::STONE), components);
    writeItemStack(out, registry, stackToWrite);
    Reader in(out.data);
    const auto stack = readItemStack(in, registry);
    assert(in.empty() && stack.components && *stack.components == components);
  };
  const auto rejectWrite = [&](const ItemComponentData &components) {
    Writer out;
    try {
      writeComponentPatch(out, registry, components);
      assert(false);
    } catch (const ProtocolError &) {
      assert(out.data.empty());
    }
  };

  ItemComponentData unbounded;
  unbounded.getOrEmplace<ComponentId::PotionContents>().customEffects.assign(
      257, MobEffectInstance{MobEffectId::Speed, 20, 0});
  unbounded.getOrEmplace<ComponentId::ChargedProjectiles>().assign(
      257, itemStack(Items::ARROW));
  unbounded.getOrEmplace<ComponentId::BundleContents>().assign(
      257, itemStack(Items::STONE));
  unbounded.getOrEmplace<ComponentId::WrittenBookContent>().pages.assign(
      1025, "page");
  auto &fe = unbounded.getOrEmplace<ComponentId::FireworkExplosion>();
  fe.colors.assign(257, 0xff00ff);
  fe.fadeColors.assign(257, 0xabcdef);
  roundTrip(unbounded);

  const auto lore = [](std::size_t count) {
    return nbt::Tag::makeList(8, std::vector<nbt::Tag>(count, nbt::Tag::makeString("line")));
  };
  ItemComponentData bounded;
  bounded.setExtra(ComponentId::Lore, lore(256));
  bounded.getOrEmplace<ComponentId::Fireworks>().explosions.resize(256);
  bounded.getOrEmplace<ComponentId::Container>().resize(256);
  bounded.getOrEmplace<ComponentId::WritableBookContent>().pages.resize(100);
  roundTrip(bounded);

  for (const auto mutate : {
           +[](ItemComponentData &c) { c.getOrEmplace<ComponentId::Fireworks>().explosions.emplace_back(); },
           +[](ItemComponentData &c) { c.getOrEmplace<ComponentId::Container>().emplace_back(); },
           +[](ItemComponentData &c) { c.getOrEmplace<ComponentId::WritableBookContent>().pages.emplace_back(); },
       }) {
    auto copy = bounded;
    mutate(copy);
    rejectWrite(copy);
  }
  bounded.setExtra(ComponentId::Lore, lore(257));
  rejectWrite(bounded);
}

void testDirectHolders(const Registry &registry) {
  auto inlineSound = nbt::Tag::makeCompound();
  inlineSound.put("sound_id", nbt::Tag::makeString("tuff:custom_horn"));
  inlineSound.put("range", nbt::Tag::makeFloat(96.0f));
  auto description = nbt::Tag::makeCompound();
  description.put("translate", nbt::Tag::makeString("tuff.instrument.horn"));
  description.put("color", nbt::Tag::makeString("gold"));
  constexpr std::string_view registeredSound = "minecraft:item.shield.block";
  for (const auto &sound :
       std::array{nbt::Tag::makeString(registeredSound), inlineSound}) {
    auto instrument = nbt::Tag::makeCompound();
    instrument.put("sound_event", sound);
    instrument.put("use_duration", nbt::Tag::makeFloat(2.5f));
    instrument.put("range", nbt::Tag::makeFloat(128.0f));
    instrument.put("description", description);
    roundTripExtra(registry, "minecraft:goat_horn", "minecraft:instrument",
                   instrument, 61);

    ItemComponentData components;
    components.setExtra(ComponentId::Instrument, instrument);
    std::vector<std::pair<int, Writer>> encoded;
    encodeItemComponents(registry, components, encoded);
    assert(encoded.size() == 1 && encoded.front().first == 61);
    Reader reader(encoded.front().second.data);
    assert(reader.varInt() == 0);
    if (sound.isCompound()) {
      assert(reader.varInt() == 0 && reader.string() == "tuff:custom_horn");
      assert(reader.bool_() && reader.f32() == 96.0f);
    } else {
      const int soundId = registry.soundEventId(registeredSound);
      assert(soundId >= 0 && reader.varInt() == soundId + 1);
    }
    assert(reader.f32() == 2.5f && reader.f32() == 128.0f);
    assert(hashItemComponents(registry, components).addedComponents.contains(61));
  }

  nbt::Tag directMaterial = nbt::Tag::makeCompound();
  directMaterial.put("asset_name", nbt::Tag::makeString("tuff_alloy"));
  nbt::Tag overrides = nbt::Tag::makeCompound();
  overrides.put("minecraft:iron", nbt::Tag::makeString("tuff_dark"));
  directMaterial.put("override_armor_assets", std::move(overrides));
  directMaterial.put("description", nbt::Tag::makeString("Tuff Alloy"));

  nbt::Tag directPattern = nbt::Tag::makeCompound();
  directPattern.put("asset_id", nbt::Tag::makeString("tuff:pattern"));
  directPattern.put("description", nbt::Tag::makeString("Tuff Pattern"));
  directPattern.put("decal", nbt::Tag::makeByte(1));
  const auto materialRef = nbt::Tag::makeString("minecraft:iron");
  const auto patternRef = nbt::Tag::makeString("minecraft:sentry");

  for (int direct = 1; direct <= 3; ++direct) {
    nbt::Tag trim = nbt::Tag::makeCompound();
    trim.put("material", direct & 1 ? directMaterial : materialRef);
    trim.put("pattern", direct & 2 ? directPattern : patternRef);
    roundTripExtra(registry, "minecraft:iron_chestplate", "minecraft:trim", trim, 56);

    std::vector<std::pair<int, Writer>> encoded;
    ItemComponentData components;
    components.setExtra(ComponentId::Trim, std::move(trim));
    encodeItemComponents(registry, components, encoded);
    assert(encoded.size() == 1 && encoded.front().first == 56);
    assert(hashItemStack(registry, withItemComponents(itemStack(Items::STONE), components))
               .components.addedComponents.contains(56));
    Reader in(encoded.front().second.data);
    assert(in.varInt() == (direct & 1 ? 0 : registry.trimMaterialId("minecraft:iron") + 1));
    if (direct & 1) {
      assert(in.string() == "tuff_alloy" && in.varInt() == 1);
      assert(in.string() == "minecraft:iron" && in.string() == "tuff_dark");
      assert(in.u8() == 8 && in.i16() == 10);
      (void)in.raw(10);
    }
    assert(in.varInt() == (direct & 2 ? 0 : registry.trimPatternId("minecraft:sentry") + 1));
  }

  nbt::Tag bannerDirect = nbt::Tag::makeCompound();
  bannerDirect.put("asset_id", nbt::Tag::makeString("tuff:flag"));
  bannerDirect.put("translation_key", nbt::Tag::makeString("block.tuff.flag"));
  nbt::Tag banner = nbt::Tag::makeList(10);
  for (int i = 0; i < 257; ++i) {
    nbt::Tag layer = nbt::Tag::makeCompound();
    layer.put("pattern", i == 0 ? bannerDirect : nbt::Tag::makeString("minecraft:stripe_top"));
    layer.put("color", nbt::Tag::makeString("white"));
    banner.asList().push_back(std::move(layer));
  }
  roundTripExtra(registry, "minecraft:white_banner", "minecraft:banner_patterns",
                 std::move(banner), 72);
}

void testNestedDepthBudget(const Registry &registry) {
  constexpr std::array ids{25, 49, 50, 75};
  const auto makeNested = [&](int depth, std::size_t first) {
    ItemStack stack = itemStack(Items::STONE);
    for (int i = depth - 1; i >= 0; --i) {
      ItemComponentData components;
      switch (ids[(first + static_cast<std::size_t>(i)) % ids.size()]) {
      case 25:
        components.setExtra(ComponentId::UseRemainder,
                            encodeItemStackNbt(stack, /*modernLowercase=*/true));
        break;
      case 49: components.getOrEmplace<ComponentId::ChargedProjectiles>().push_back(stack); break;
      case 50: components.getOrEmplace<ComponentId::BundleContents>().push_back(stack); break;
      case 75: components.getOrEmplace<ComponentId::Container>().push_back(stack); break;
      }
      stack = withItemComponents(itemStack(Items::STONE), std::move(components));
    }
    return stack;
  };
  for (std::size_t first = 0; first < ids.size(); ++first) {
    Writer valid;
    writeItemStack(valid, registry, makeNested(4, first));
    Reader in(valid.data);
    const auto decoded = readItemStack(in, registry);
    Writer encodedAgain;
    writeItemStack(encodedAgain, registry, decoded);
    assert(in.empty() && encodedAgain.data == valid.data);

    try {
      Writer oversized;
      writeItemStack(oversized, registry, makeNested(5, first));
      assert(false);
    } catch (const ProtocolError &) {
    }

    Writer oversized;
    oversized.varInt(1);
    const int stone = registry.itemId("minecraft:stone");
    oversized.varInt(stone);
    for (int i = 0; i < 5; ++i) {
      oversized.varInt(1);
      oversized.varInt(0);
      const int id = ids[(first + static_cast<std::size_t>(i)) % ids.size()];
      oversized.varInt(id);
      if (id != 25)
        oversized.varInt(1);
      if (id == 75)
        oversized.bool_(true);
      oversized.varInt(stone);
      oversized.varInt(1);
    }
    oversized.varInt(0);
    oversized.varInt(0);
    Reader overDepth(oversized.data);
    assert(!StreamCodec<ItemStack>::read(overDepth, registry));
  }
}

void testComponentRemovalPatchSemantics(const Registry &registry) {
  auto roundTripWithRemovals = [&](const ItemStack &original,
                                   const std::vector<int> &expectedRemovedIds) {
    assert(!original.empty());
    assert(original.components != nullptr);
    assert(original.components->hasAnyRemoved());

    // 1. Undelimited protocol 775 ItemStack wire round-trip
    Writer w1;
    writeItemStack(w1, registry, original);
    Reader r1(w1.data);
    const ItemStack wireDecoded = readItemStack(r1, registry);
    assert(r1.empty());
    assert(wireDecoded.item() == original.item());
    assert(wireDecoded.count == original.count);
    assert(wireDecoded.components != nullptr);
    assert(*wireDecoded.components == *original.components);

    Writer w2;
    writeItemStack(w2, registry, wireDecoded);
    assert(w2.data == w1.data);

    // 2. Delimited component patch round-trip (creative_slot path)
    {
      std::vector<std::pair<int, Writer>> encoded;
      encodeItemComponents(registry, *original.components, encoded);
      Writer dw;
      dw.varInt(static_cast<int>(encoded.size()));
      dw.varInt(static_cast<int>(expectedRemovedIds.size()));
      for (const auto &[cid, cw] : encoded) {
        dw.varInt(cid);
        dw.varInt(static_cast<int>(cw.data.size()));
        dw.raw(cw.data);
      }
      for (int rid : expectedRemovedIds)
        dw.varInt(rid);

      Reader dr(dw.data);
      ItemComponentData dcomp;
      bool hasUnsupported = false;
      assert(decodeComponentPatch(dr, registry, /*delimited=*/true, dcomp,
                                  hasUnsupported));
      assert(!hasUnsupported);
      assert(dr.empty());
      assert(dcomp == *original.components);
    }

    // 3. HashedStack round-trip & match
    {
      const HashedStack hashed = hashItemStack(registry, original);
      assert(hashed.present);
      assert(hashed.components.removedComponents == expectedRemovedIds);
      Writer hw;
      writeHashedStack(hw, hashed);
      Reader hr(hw.data);
      const HashedStack decodedHashed = readHashedStack(hr);
      assert(hr.empty());
      assert(decodedHashed == hashed);
      assert(hashedStackMatches(registry, decodedHashed, original));
      assert(!hashedStackMatches(registry, decodedHashed,
                                 itemStack(original.item(), original.count)));
    }

    // 4. NBT round-trip (`!minecraft:<id>: {}`)
    {
      const nbt::Tag nbtTag = encodeItemStackNbt(original, /*modernLowercase=*/true);
      const nbt::Tag *compTag = nbtTag.get("components");
      assert(compTag != nullptr && compTag->isCompound());
      original.components->forEachRemoved([&](std::string_view remId) {
        const std::string bangKey = "!" + std::string(remId);
        const nbt::Tag *remVal = compTag->get(bangKey);
        assert(remVal != nullptr && remVal->isCompound() &&
               remVal->asCompound().empty());
        assert(compTag->get(remId) == nullptr);
      });
      const auto nbtDecoded = decodeItemStackNbt(nbtTag);
      assert(nbtDecoded.has_value());
      assert(nbtDecoded->components != nullptr);
      assert(*nbtDecoded->components == *original.components);
      Writer w3;
      writeItemStack(w3, registry, *nbtDecoded);
      assert(w3.data == w1.data);
    }
  };

  // A. `!minecraft:max_damage` on diamond_pickaxe: no longer damageable, maxDamage == 0
  {
    const ItemStack basePick = itemStack(Items::DIAMOND_PICKAXE, 1);
    assert(basePick.maxDamage() > 0 && basePick.isDamageableItem());
    assert(itemHasComponent(basePick, "minecraft:max_damage"));

    ItemStack noMaxDmg =
        withRemovedItemComponent(basePick, "minecraft:max_damage");
    assert(!noMaxDmg.isSameItemSameComponents(basePick));
    assert(itemIsComponentRemoved(noMaxDmg, "minecraft:max_damage"));
    assert(!itemHasComponent(noMaxDmg, "minecraft:max_damage"));
    assert(noMaxDmg.maxDamage() == 0);
    assert(!noMaxDmg.isDamageableItem());
    assert(!noMaxDmg.hurtAndBreak(5, false));
    assert(noMaxDmg.damageValue() == 0);

    const auto maxDmgId = dataComponentIdByName("minecraft:max_damage");
    assert(maxDmgId.has_value());
    roundTripWithRemovals(noMaxDmg, {*maxDmgId});
  }

  // B. `!minecraft:food` on apple: no longer food, nutrition/saturation == 0
  {
    const ItemStack baseApple = itemStack(Items::APPLE, 1);
    assert(itemIsFood(baseApple) && itemFoodNutrition(baseApple) > 0 &&
           itemFoodSaturation(baseApple) > 0.0f);
    assert(itemHasComponent(baseApple, "minecraft:food"));

    const ItemStack nonFoodApple =
        withRemovedItemComponent(baseApple, "minecraft:food");
    assert(!nonFoodApple.isSameItemSameComponents(baseApple));
    assert(itemIsComponentRemoved(nonFoodApple, "minecraft:food"));
    assert(!itemHasComponent(nonFoodApple, "minecraft:food"));
    assert(!itemIsFood(nonFoodApple));
    assert(itemFoodNutrition(nonFoodApple) == 0);
    assert(itemFoodSaturation(nonFoodApple) == 0.0f);

    const auto foodId = dataComponentIdByName("minecraft:food");
    assert(foodId.has_value());
    roundTripWithRemovals(nonFoodApple, {*foodId});
  }

  // C. `!minecraft:attribute_modifiers` on diamond_sword and diamond_chestplate
  {
    const ItemStack baseSword = itemStack(Items::DIAMOND_SWORD, 1);
    assert(itemAttackDamageBonus(baseSword) > 0.0f);
    assert(itemHasComponent(baseSword, "minecraft:attribute_modifiers"));

    const ItemStack bluntSword =
        withRemovedItemComponent(baseSword, "minecraft:attribute_modifiers");
    assert(itemIsComponentRemoved(bluntSword, "minecraft:attribute_modifiers"));
    assert(!itemHasComponent(bluntSword, "minecraft:attribute_modifiers"));
    assert(itemAttackDamageBonus(bluntSword) == 0.0f);
    assert(itemAttackSpeedModifier(bluntSword) == 0.0f);

    const ItemStack baseChest = itemStack(Items::DIAMOND_CHESTPLATE, 1);
    assert(itemArmorValue(baseChest) > 0.0f &&
           itemArmorToughness(baseChest) > 0.0f);
    const ItemStack softChest =
        withRemovedItemComponent(baseChest, "minecraft:attribute_modifiers");
    assert(itemArmorValue(softChest) == 0.0f &&
           itemArmorToughness(softChest) == 0.0f);

    const auto attrId = dataComponentIdByName("minecraft:attribute_modifiers");
    assert(attrId.has_value());
    roundTripWithRemovals(bluntSword, {*attrId});
    roundTripWithRemovals(softChest, {*attrId});
  }

  // D. Combined added + multiple removed components (including `!minecraft:tool`
  //    and `!minecraft:max_stack_size`) + nested inside bundle_contents
  {
    ItemStack pick = itemStack(Items::DIAMOND_PICKAXE, 1);
    pick = withItemCustomName(std::move(pick), "Ceremonial Pick");
    pick = withRemovedItemComponent(std::move(pick), "minecraft:max_damage");
    pick = withRemovedItemComponent(std::move(pick), "minecraft:attribute_modifiers");
    pick = withRemovedItemComponent(std::move(pick), "minecraft:tool");

    assert(pick.maxDamage() == 0);
    assert(!pick.isDamageableItem());
    assert(itemAttackDamageBonus(pick) == 0.0f);
    assert(itemDestroySpeed(pick, Blocks::STONE.defaultState()) == 1.0f);
    assert(!itemIsCorrectToolForDrops(pick, Blocks::STONE.defaultState()));

    std::vector<int> expectedIds{
        *dataComponentIdByName("minecraft:max_damage"),
        *dataComponentIdByName("minecraft:attribute_modifiers"),
        *dataComponentIdByName("minecraft:tool"),
    };
    std::sort(expectedIds.begin(), expectedIds.end());
    roundTripWithRemovals(pick, expectedIds);

    // Nested inside a bundle
    const ItemStack bundle =
        withItemBundleContents(itemStack(Items::BUNDLE, 1), {pick});
    Writer bw;
    writeItemStack(bw, registry, bundle);
    Reader br(bw.data);
    const ItemStack bundleBack = readItemStack(br, registry);
    assert(br.empty());
    assert(bundleBack == bundle);
    const auto *bc = bundleBack.components
                         ? bundleBack.components->get<ComponentId::BundleContents>()
                         : nullptr;
    assert(bc && bc->size() == 1);
    assert((*bc)[0].maxDamage() == 0);
    assert(itemIsComponentRemoved((*bc)[0], "minecraft:tool"));
  }

  // E. Decode NBT with raw `"!max_damage": {}` (un-namespaced) normalizes to
  //    `"minecraft:max_damage"` and does NOT pollute `extraComponents`.
  {
    nbt::Tag raw = nbt::Tag::makeCompound();
    raw.put("id", nbt::Tag::makeString("minecraft:iron_shovel"));
    raw.put("count", nbt::Tag::makeInt(1));
    nbt::Tag comps = nbt::Tag::makeCompound();
    comps.put("!max_damage", nbt::Tag::makeCompound());
    raw.put("components", std::move(comps));

    const auto decoded = decodeItemStackNbt(raw);
    assert(decoded.has_value());
    assert(decoded->components != nullptr);
    assert(!decoded->components->hasAnyExtra());
    assert(decoded->components->isRemoved(ComponentId::MaxDamage));
    assert(decoded->components->entries.size() == 1);
    assert(decoded->maxDamage() == 0 && !decoded->isDamageableItem());
  }

  // F. Out-of-range removed component ID still rejected in wire codec.
  {
    Writer bad;
    bad.varInt(1);
    bad.varInt(registry.itemId("minecraft:stone"));
    bad.varInt(0);    // added
    bad.varInt(1);    // removed
    bad.varInt(9999); // invalid component type id
    Reader r(bad.data);
    bool threw = false;
    try {
      (void)readItemStack(r, registry);
    } catch (const ProtocolError &) {
      threw = true;
    }
    assert(threw);
  }

  // G (Wave 2 #4): Redundant `!removal` against prototype defaults normalizes
  //    to plain stack across construction, mutation, comparison, wire & hashing.
  {
    const ItemStack plainStone = itemStack(Items::STONE, 4);
    assert(!itemPrototypeHasComponent(Items::STONE, "minecraft:food"));
    assert(!itemPrototypeHasComponent(Items::STONE, "minecraft:max_damage"));

    // 1. withRemovedItemComponent normalizes redundant `!minecraft:food` away.
    const ItemStack normStone =
        withRemovedItemComponent(plainStone, "minecraft:food");
    assert(normStone.components == nullptr);
    assert(normStone == plainStone);
    assert(normStone.isSameItemSameComponents(plainStone));
    assert(!normStone.hasNonEmptyComponents());

    // 2. Direct `.components` assignment with redundant `!minecraft:food` still
    //    compares equal, merges identically, and produces identical wire/hashes.
    ItemStack rawStone = plainStone;
    auto rawComp = std::make_shared<ItemComponentData>();
    rawComp->markRemoved(ComponentId::Food);
    rawStone.components = rawComp;
    assert(rawStone == plainStone);
    assert(rawStone.isSameItemSameComponents(plainStone));
    assert(!rawStone.hasNonEmptyComponents());

    const HashedStack plainHash = hashItemStack(registry, plainStone);
    const HashedStack rawHash = hashItemStack(registry, rawStone);
    assert(rawHash == plainHash);
    assert(rawHash.components.removedComponents.empty());
    assert(hashedStackMatches(registry, plainHash, rawStone));
    assert(hashedStackMatches(registry, rawHash, plainStone));

    Writer wPlain, wRaw;
    writeItemStack(wPlain, registry, plainStone);
    writeItemStack(wRaw, registry, rawStone);
    assert(wRaw.data == wPlain.data);

    const nbt::Tag nbtRaw = encodeItemStackNbt(rawStone, true);
    assert(nbtRaw.get("components") == nullptr);

    // 3. Constructor also normalizes redundant removals on construction.
    const ItemStack ctorStone(&Items::STONE, 4, rawComp);
    assert(ctorStone.components == nullptr);
    assert(ctorStone == plainStone);
  }

  // H (Wave 2 #5): Non-persistent (transient) component removals are filtered
  //    during NBT encode & decode while remaining supported in protocol 775 wire.
  {
    assert(!isItemComponentPersistent("minecraft:creative_slot_lock"));
    assert(!isItemComponentPersistent("minecraft:additional_trade_cost"));
    assert(!isItemComponentPersistent("minecraft:map_post_processing"));
    assert(isItemComponentPersistent("minecraft:max_damage"));
    assert(isItemComponentPersistent("minecraft:food"));

    // 1. Wire patch codec accepts and round-trips `!minecraft:creative_slot_lock` (id 20).
    const auto lockId = dataComponentIdByName("minecraft:creative_slot_lock");
    assert(lockId.has_value());
    ItemComponentData wirePatch;
    wirePatch.markComponentRemoved("minecraft:creative_slot_lock");
    Writer pw;
    writeComponentPatch(pw, registry, wirePatch);
    Reader pr(pw.data);
    ItemComponentData decodedPatch;
    bool hasUnsup = false;
    assert(decodeComponentPatch(pr, registry, /*delimited=*/false, decodedPatch,
                                hasUnsup));
    assert(!hasUnsup && pr.empty());
    assert(decodedPatch.isRemoved(ComponentId::CreativeSlotLock));
    assert(decodedPatch.entries.size() == 1);

    // 2. NBT encode strips non-persistent `!minecraft:creative_slot_lock` while
    //    preserving persistent `!minecraft:max_damage`.
    ItemStack pick = itemStack(Items::DIAMOND_PICKAXE, 1);
    auto mixed = std::make_shared<ItemComponentData>();
    mixed->markRemoved(ComponentId::CreativeSlotLock);
    mixed->markRemoved(ComponentId::MaxDamage);
    pick.components = mixed;
    const nbt::Tag encoded = encodeItemStackNbt(pick, true);
    const nbt::Tag *compTag = encoded.get("components");
    assert(compTag != nullptr && compTag->isCompound());
    assert(compTag->get("!minecraft:max_damage") != nullptr);
    assert(compTag->get("!minecraft:creative_slot_lock") == nullptr);

    // 3. NBT decode filters non-persistent `!minecraft:creative_slot_lock`
    //    (does not land in removedComponents OR extraComponents).
    nbt::Tag rawNbt = nbt::Tag::makeCompound();
    rawNbt.put("id", nbt::Tag::makeString("minecraft:diamond_pickaxe"));
    rawNbt.put("count", nbt::Tag::makeInt(1));
    nbt::Tag rawComps = nbt::Tag::makeCompound();
    rawComps.put("!minecraft:creative_slot_lock", nbt::Tag::makeCompound());
    rawComps.put("!minecraft:additional_trade_cost", nbt::Tag::makeCompound());
    rawComps.put("!minecraft:map_post_processing", nbt::Tag::makeCompound());
    rawComps.put("!minecraft:max_damage", nbt::Tag::makeCompound());
    rawNbt.put("components", std::move(rawComps));
    const auto decodedNbt = decodeItemStackNbt(rawNbt);
    assert(decodedNbt.has_value() && decodedNbt->components != nullptr);
    assert(!decodedNbt->components->hasAnyExtra());
    assert(decodedNbt->components->isRemoved(ComponentId::MaxDamage));
    assert(decodedNbt->components->entries.size() == 1);
  }
}

void testCraftingTableAndAnvilResults(const ProtocolData &data) {
  World world;
  world.loadChunk(0, 0);
  const Pos table{4, 64, 4};
  const Pos anvil{5, 64, 4};
  for (const Pos pos : {table, anvil})
    world.setBlock(pos.relative(Direction::Down), Blocks::STONE.defaultState(), 3);
  world.setBlock(table, Blocks::CRAFTING_TABLE.defaultState(), 3);
  world.setBlock(anvil, Blocks::ANVIL.defaultState(), 3);

  ServerOptions options;
  options.spawn = {4.5, 64.0, 5.5};
  options.chunks = {{0, 0}};
  options.spawnPlayerEntity = true;
  Session session(world, data, options);
  const auto send = [&](int packet, const Writer &payload) {
    session.receive(frame(packet, payload.data));
    (void)session.takeOutput();
  };
  const auto play = [&](std::string_view packet, const Writer &payload) {
    send(data.packet("play", "serverbound", packet), payload);
  };

  Writer handshake;
  handshake.varInt(775);
  handshake.string("localhost");
  handshake.i16(25565);
  handshake.varInt(2);
  send(0, handshake);
  Writer login;
  login.string("StationResults");
  login.raw(Uuid{});
  send(0, login);
  send(3, {});
  Writer packs;
  packs.varInt(0);
  send(7, packs);
  send(3, {});
  assert(session.phase() == Phase::Play && session.playerEntity());
  Writer teleport;
  teleport.varInt(1);
  play("accept_teleportation", teleport);
  session.setGameMode(0);
  auto &player = *session.playerEntity();

  const auto open = [&](Pos pos, int sequence) {
    Writer out;
    out.varInt(0);
    out.position(pos);
    out.varInt(static_cast<int>(Direction::Up));
    out.f32(0.5f);
    out.f32(0.5f);
    out.f32(0.5f);
    out.bool_(false);
    out.bool_(false);
    out.varInt(sequence);
    play("use_item_on", out);
    assert(session.openContainerId() > 0);
  };
  const auto click = [&](std::int16_t slot, int mode = 0) {
    Writer out;
    out.varInt(session.openContainerId());
    out.varInt(1);
    out.i16(slot);
    out.u8(0);
    out.varInt(mode);
    out.varInt(0);
    out.bool_(false);
    play("container_click", out);
  };

  player.setInventoryItem(9, itemStack(Items::OAK_LOG, 2));
  open(table, 1);
  click(10);
  click(1);
  for (int slot = 0; slot < 36; ++slot)
    player.setInventoryItem(slot, itemStack(Items::STONE, 64));
  player.setInventoryItem(0, itemStack(Items::OAK_PLANKS, 63));
  click(0, 1);
  assert(session.inventory()[0].count == 64);
  click(0, 1); // With no room, the remaining log stays in the grid.
  int droppedPlanks = 0;
  for (const auto &entity : world.entities) {
    const auto *drop = dynamic_cast<const ItemEntity *>(entity.get());
    if (drop && drop->item.is(Items::OAK_PLANKS))
      droppedPlanks += drop->item.count;
  }
  assert(droppedPlanks == 3);
  player.setInventoryItem(9, {});
  Writer close;
  close.varInt(session.openContainerId());
  play("container_close", close);
  assert(session.inventory()[9].is(Items::OAK_LOG) &&
         session.inventory()[9].count == 1);

  player.experienceLevel = 10;
  player.setInventoryItem(9, withItemDamage(itemStack(Items::IRON_PICKAXE), 20));
  player.setInventoryItem(10, itemStack(Items::ENCHANTED_BOOK));
  open(anvil, 2);
  click(3);
  click(0);
  click(4);
  click(1);
  Writer name;
  name.string("Workshop Pickaxe");
  play("rename_item", name);
  click(2);
  const auto &result = session.carriedItem();
  assert(result.is(Items::IRON_PICKAXE) && result.damageValue() == 20);
  assert(result.components && result.components->customNamePlain() == "Workshop Pickaxe");
  assert(player.experienceLevel == 9);
}

} // namespace

int main(int argc, char **argv) {
  const std::filesystem::path assets =
      argc > 1 ? std::filesystem::path(argv[1])
               : std::filesystem::path("assets/protocol775");
  const Registry registry(assets);

  testAll110Registered();
  testNbtBackedComponents(registry);
  testModifiedUtf8(registry);
  testRichTextAndBooks(registry);
  testCanonicalComponentHashes(registry);
  testWirePatchNormalization(registry);
  testAllRemaining77ComponentsRoundTrip(registry);
  testInvalidPayloadsRejected(registry);
  testCollectionBounds(registry);
  testDirectHolders(registry);
  testNestedDepthBudget(registry);
  testComponentRemovalPatchSemantics(registry);
  testCraftingTableAndAnvilResults(ProtocolData(assets));

  std::cout << "batch4_item_wire_components_test passed (110/110 components + patches)\n";
  return 0;
}
