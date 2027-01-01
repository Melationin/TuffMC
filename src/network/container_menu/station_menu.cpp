#ifdef TUFF_PLUGIN_LOADER
#include "mods/plugin_loader/bridge/production.hpp"
#endif
#include "network/inbound.hpp"
#include "network/container_menu/menu_internal.hpp"
#include "tuff/network/session_progression.hpp"
#include "tuff/world/entity/item/experience_orb.hpp"
#include "tuff/world/item/item_nbt_codec.hpp"
#include "tuff/world/item/item_tags.hpp"
#include "tuff/world/item/potion_brewing.hpp"
#include "tuff/world/level/level_effects.hpp"
#include "tuff/world/level/map_data.hpp"

#include <algorithm>
#include <array>
#include <cstdint>
#include <limits>
#include <map>
#include <optional>
#include <string>
#include <vector>

namespace tuff::net {
namespace {

constexpr std::int32_t enchantmentSlotSeed(std::int32_t seed, int slot) {
  return static_cast<std::int32_t>(static_cast<std::uint32_t>(seed) +
                                   static_cast<std::uint32_t>(slot));
}

static_assert(enchantmentSlotSeed(std::numeric_limits<std::int32_t>::max(), 1) ==
              std::numeric_limits<std::int32_t>::min());

struct SmithingPropertySets {
  phmap::flat_hash_set<const Item *> templates;
  phmap::flat_hash_set<const Item *> bases;
  phmap::flat_hash_set<const Item *> additions;
  phmap::flat_hash_set<const Item *> stonecutterInputs;
};

void collectIngredientItems(const RecipeIngredient &ing,
                            phmap::flat_hash_set<const Item *> &out) {
  for (const std::string &id : ing.itemIds) {
    if (const Item *it = itemByName(id))
      out.insert(it);
  }
  for (const std::string &tag : ing.tagIds) {
    for (std::string_view member : itemsInTag(tag)) {
      if (const Item *it = itemByName(member))
        out.insert(it);
    }
  }
}

const SmithingPropertySets &cachedStationPropertySets() {
  static const SmithingPropertySets *sets = []() {
    auto *s = new SmithingPropertySets();
    const RecipeRegistry &reg = defaultRecipeRegistry();
    for (const SmithingRecipe &rec : reg.smithingRecipes()) {
      if (rec.templateIngredient)
        collectIngredientItems(*rec.templateIngredient, s->templates);
      collectIngredientItems(rec.baseIngredient, s->bases);
      if (rec.additionIngredient)
        collectIngredientItems(*rec.additionIngredient, s->additions);
    }
    for (const StonecutterRecipe &rec : reg.stonecutterRecipes())
      collectIngredientItems(rec.ingredient, s->stonecutterInputs);
    return s;
  }();
  return *sets;
}

std::vector<int> expandIngredientProtocolIds(const RecipeIngredient &ing,
                                             const Registry &registry) {
  phmap::flat_hash_set<int> uniqueIds;
  auto addName = [&](std::string_view name) {
    const int id = registry.tryItemId(name);
    if (id >= 0)
      uniqueIds.insert(id);
  };
  for (const std::string &id : ing.itemIds)
    addName(id);
  for (const std::string &tag : ing.tagIds) {
    for (std::string_view member : itemsInTag(tag))
      addName(member);
  }
  std::vector<int> ids(uniqueIds.begin(), uniqueIds.end());
  std::sort(ids.begin(), ids.end());
  return ids;
}

std::optional<std::string> filterAnvilText(std::string_view input) {
  std::string out;
  out.reserve(input.size());
  std::size_t utf16Len = 0;
  std::size_t i = 0;
  while (i < input.size()) {
    const unsigned char b0 = static_cast<unsigned char>(input[i]);
    std::uint32_t cp = 0;
    std::size_t seqLen = 1;
    if ((b0 & 0x80u) == 0) {
      cp = b0;
      seqLen = 1;
    } else if ((b0 & 0xE0u) == 0xC0u && i + 1 < input.size()) {
      const unsigned char b1 = static_cast<unsigned char>(input[i + 1]);
      if ((b1 & 0xC0u) != 0x80u) {
        ++i;
        continue;
      }
      cp = ((b0 & 0x1Fu) << 6) | (b1 & 0x3Fu);
      seqLen = 2;
    } else if ((b0 & 0xF0u) == 0xE0u && i + 2 < input.size()) {
      const unsigned char b1 = static_cast<unsigned char>(input[i + 1]);
      const unsigned char b2 = static_cast<unsigned char>(input[i + 2]);
      if ((b1 & 0xC0u) != 0x80u || (b2 & 0xC0u) != 0x80u) {
        ++i;
        continue;
      }
      cp = ((b0 & 0x0Fu) << 12) | ((b1 & 0x3Fu) << 6) | (b2 & 0x3Fu);
      seqLen = 3;
    } else if ((b0 & 0xF8u) == 0xF0u && i + 3 < input.size()) {
      const unsigned char b1 = static_cast<unsigned char>(input[i + 1]);
      const unsigned char b2 = static_cast<unsigned char>(input[i + 2]);
      const unsigned char b3 = static_cast<unsigned char>(input[i + 3]);
      if ((b1 & 0xC0u) != 0x80u || (b2 & 0xC0u) != 0x80u ||
          (b3 & 0xC0u) != 0x80u) {
        ++i;
        continue;
      }
      cp = ((b0 & 0x07u) << 18) | ((b1 & 0x3Fu) << 12) | ((b2 & 0x3Fu) << 6) |
           (b3 & 0x3Fu);
      seqLen = 4;
    } else {
      ++i;
      continue;
    }
    if (cp != 167u && cp >= 32u && cp != 127u) {
      out.append(input.substr(i, seqLen));
      utf16Len += (cp > 0xFFFFu) ? 2u : 1u;
      if (utf16Len > 50u)
        return std::nullopt;
    }
    i += seqLen;
  }
  return out;
}

bool isBlankAnvilText(std::string_view s) {
  for (unsigned char ch : s) {
    if (ch != ' ' && ch != '\t' && ch != '\n' && ch != '\r' && ch != '\v' &&
        ch != '\f') {
      return false;
    }
  }
  return true;
}

// ItemStack.java:800-825: resolve default English item display name from item ID
// (e.g. "minecraft:diamond_sword" -> "Diamond Sword").
std::string formatDefaultItemDisplayName(std::string_view itemId) {
  if (const std::size_t colon = itemId.find(':');
      colon != std::string_view::npos) {
    itemId.remove_prefix(colon + 1);
  }
  std::string out;
  out.reserve(itemId.size());
  std::size_t pos = 0;
  bool firstWord = true;
  while (pos < itemId.size()) {
    std::size_t end = itemId.find('_', pos);
    if (end == std::string_view::npos)
      end = itemId.size();
    const std::string_view word = itemId.substr(pos, end - pos);
    if (!word.empty()) {
      if (!firstWord)
        out.push_back(' ');
      if (word == "tnt") {
        out.append("TNT");
      } else if (!firstWord &&
                 (word == "of" || word == "the" || word == "and" ||
                  word == "on" || word == "a" || word == "in" ||
                  word == "with")) {
        out.append(word);
      } else {
        const unsigned char firstCh = static_cast<unsigned char>(word[0]);
        out.push_back((firstCh >= 'a' && firstCh <= 'z')
                          ? static_cast<char>(firstCh - 'a' + 'A')
                          : word[0]);
        out.append(word.substr(1));
      }
      firstWord = false;
    }
    pos = (end < itemId.size()) ? (end + 1) : end;
  }
  return out;
}

std::string anvilHoverName(const ItemStack &st) {
  if (st.empty())
    return {};
  if (st.components) {
    if (const auto cn = st.components->customNamePlain(); cn && !cn->empty())
      return *cn;
    if (const auto *wb = st.components->get<ComponentId::WrittenBookContent>();
        wb && !isBlankAnvilText(wb->title)) {
      return wb->title;
    }
    if (const auto in = st.components->itemNamePlain(); in && !in->empty())
      return *in;
  }
  return formatDefaultItemDisplayName(st.id());
}

int repairCostOf(const ItemStack &st) {
  const auto *rc = st.components ? st.components->get<ComponentId::RepairCost>()
                                 : nullptr;
  if (st.empty() || !rc)
    return 0;
  return std::max(0, *rc);
}

int calculateIncreasedRepairCost(int baseCost) {
  return static_cast<int>(
      std::min<std::int64_t>(static_cast<std::int64_t>(baseCost) * 2 + 1,
                             std::numeric_limits<int>::max()));
}

const std::map<std::string, int> &
enchantmentsForCrafting(const ItemStack &st) {
  static const std::map<std::string, int> kEmpty;
  if (!EnchantmentHelper::canStoreEnchantments(st) || !st.components)
    return kEmpty;
  const auto *m = st.is(Items::ENCHANTED_BOOK)
                      ? st.components->get<ComponentId::StoredEnchantments>()
                      : st.components->get<ComponentId::Enchantments>();
  return m ? *m : kEmpty;
}

ItemStack setItemEnchantmentsForCrafting(ItemStack st,
                                         std::map<std::string, int> enchs) {
  if (st.empty())
    return st;
  ItemComponentData comp =
      st.components ? *st.components : ItemComponentData{};
  if (st.is(Items::ENCHANTED_BOOK)) {
    if (enchs.empty())
      comp.clear(ComponentId::StoredEnchantments);
    else
      comp.set<ComponentId::StoredEnchantments>(std::move(enchs));
  } else {
    if (enchs.empty())
      comp.clear(ComponentId::Enchantments);
    else
      comp.set<ComponentId::Enchantments>(std::move(enchs));
  }
  return withItemComponents(std::move(st), std::move(comp));
}

ItemStack removeItemCustomName(ItemStack st) {
  if (st.empty() || !st.components || !st.components->customNameTag())
    return st;
  ItemComponentData comp = *st.components;
  comp.clear(ComponentId::CustomName);
  return withItemComponents(std::move(st), std::move(comp));
}

ItemStack grindstoneRemoveNonCurses(ItemStack item) {
  if (item.empty())
    return {};
  std::map<std::string, int> kept;
  for (const auto &[eid, lvl] : enchantmentsForCrafting(item)) {
    if (lvl <= 0)
      continue;
    const EnchantmentSpec *spec = findEnchantmentSpec(eid);
    if (spec && spec->curse)
      kept[std::string(spec->id)] = lvl;
  }
  ItemComponentData comp =
      item.components ? *item.components : ItemComponentData{};
  if (item.is(Items::ENCHANTED_BOOK) && kept.empty()) {
    comp.clear(ComponentId::StoredEnchantments);
    comp.clear(ComponentId::Enchantments);
    comp.clear(ComponentId::RepairCost);
    return withItemComponents(itemStack(Items::BOOK, item.count),
                              std::move(comp));
  }
  if (item.is(Items::ENCHANTED_BOOK)) {
    if (kept.empty())
      comp.clear(ComponentId::StoredEnchantments);
    else
      comp.set<ComponentId::StoredEnchantments>(kept);
  } else {
    if (kept.empty())
      comp.clear(ComponentId::Enchantments);
    else
      comp.set<ComponentId::Enchantments>(kept);
  }

  int repairCost = 0;
  for (std::size_t i = 0; i < kept.size(); ++i)
    repairCost = calculateIncreasedRepairCost(repairCost);
  if (repairCost > 0)
    comp.set<ComponentId::RepairCost>(repairCost);
  else
    comp.clear(ComponentId::RepairCost);
  return withItemComponents(std::move(item), std::move(comp));
}

int grindstoneExperienceFromItem(const ItemStack &item) {
  int amount = 0;
  for (const auto &[eid, lvl] : enchantmentsForCrafting(item)) {
    if (lvl <= 0)
      continue;
    const EnchantmentSpec *spec = findEnchantmentSpec(eid);
    if (spec && !spec->curse)
      amount += spec->minCost(lvl);
  }
  return amount;
}

struct LoomDyeMapping {
  std::string_view itemId;
  std::string_view colorName;
};

constexpr std::array<LoomDyeMapping, 16> kLoomDyes{{
    {"minecraft:white_dye", "white"},
    {"minecraft:orange_dye", "orange"},
    {"minecraft:magenta_dye", "magenta"},
    {"minecraft:light_blue_dye", "light_blue"},
    {"minecraft:yellow_dye", "yellow"},
    {"minecraft:lime_dye", "lime"},
    {"minecraft:pink_dye", "pink"},
    {"minecraft:gray_dye", "gray"},
    {"minecraft:light_gray_dye", "light_gray"},
    {"minecraft:cyan_dye", "cyan"},
    {"minecraft:purple_dye", "purple"},
    {"minecraft:blue_dye", "blue"},
    {"minecraft:brown_dye", "brown"},
    {"minecraft:green_dye", "green"},
    {"minecraft:red_dye", "red"},
    {"minecraft:black_dye", "black"},
}};

// Exact order from 26.1 BannerPatternTagsProvider / configuration.bin update_tags.
constexpr std::array<std::string_view, 32> kNoItemRequiredPatterns{{
    "minecraft:square_bottom_left",
    "minecraft:square_bottom_right",
    "minecraft:square_top_left",
    "minecraft:square_top_right",
    "minecraft:stripe_bottom",
    "minecraft:stripe_top",
    "minecraft:stripe_left",
    "minecraft:stripe_right",
    "minecraft:stripe_center",
    "minecraft:stripe_middle",
    "minecraft:stripe_downright",
    "minecraft:stripe_downleft",
    "minecraft:small_stripes",
    "minecraft:cross",
    "minecraft:straight_cross",
    "minecraft:triangle_bottom",
    "minecraft:triangle_top",
    "minecraft:triangles_bottom",
    "minecraft:triangles_top",
    "minecraft:diagonal_left",
    "minecraft:diagonal_up_right",
    "minecraft:diagonal_up_left",
    "minecraft:diagonal_right",
    "minecraft:circle",
    "minecraft:rhombus",
    "minecraft:half_vertical",
    "minecraft:half_horizontal",
    "minecraft:half_vertical_right",
    "minecraft:half_horizontal_bottom",
    "minecraft:border",
    "minecraft:gradient",
    "minecraft:gradient_up",
}};

struct LoomPatternItemMapping {
  std::string_view itemId;
  std::string_view patternId;
};

constexpr std::array<LoomPatternItemMapping, 10> kLoomPatternItems{{
    {"minecraft:flower_banner_pattern", "minecraft:flower"},
    {"minecraft:creeper_banner_pattern", "minecraft:creeper"},
    {"minecraft:skull_banner_pattern", "minecraft:skull"},
    {"minecraft:mojang_banner_pattern", "minecraft:mojang"},
    {"minecraft:globe_banner_pattern", "minecraft:globe"},
    {"minecraft:piglin_banner_pattern", "minecraft:piglin"},
    {"minecraft:flow_banner_pattern", "minecraft:flow"},
    {"minecraft:guster_banner_pattern", "minecraft:guster"},
    {"minecraft:field_masoned_banner_pattern", "minecraft:bricks"},
    {"minecraft:bordure_indented_banner_pattern", "minecraft:curly_border"},
}};

std::optional<std::string_view> loomDyeColorName(const ItemStack &st) {
  if (st.empty())
    return std::nullopt;
  if (st.components) {
    if (const nbt::Tag *dyeTag = st.components->getExtra(ComponentId::Dye);
        dyeTag && dyeTag->isString()) {
      std::string_view col = dyeTag->asStringView();
      if (col.starts_with("minecraft:"))
        col.remove_prefix(10);
      for (const auto &m : kLoomDyes) {
        if (m.colorName == col)
          return m.colorName;
      }
      return std::nullopt;
    }
  }
  const std::string_view id = st.id();
  for (const auto &m : kLoomDyes) {
    if (m.itemId == id)
      return m.colorName;
  }
  return std::nullopt;
}

std::vector<std::string> loomPatternsForItem(const ItemStack &st) {
  if (st.empty())
    return {};
  if (st.components) {
    if (const nbt::Tag *pbp =
            st.components->getExtra(ComponentId::ProvidesBannerPatterns)) {
      if (pbp->isString() && !pbp->asStringView().empty()) {
        std::string_view s = pbp->asStringView();
        if (s.starts_with('#'))
          s.remove_prefix(1);
        if (s.find("pattern_item/") == std::string_view::npos)
          return {canonicalName(std::string(s))};
      } else if (pbp->isList()) {
        std::vector<std::string> out;
        for (const nbt::Tag &e : pbp->asList()) {
          if (e.isString() && !e.asStringView().empty())
            out.push_back(canonicalName(std::string(e.asStringView())));
        }
        return out;
      }
    }
  }
  const std::string_view id = st.id();
  for (const auto &m : kLoomPatternItems) {
    if (m.itemId == id)
      return {std::string(m.patternId)};
  }
  return {};
}

std::vector<std::string>
loomSelectablePatternsFor(const ItemStack &patternStack) {
  if (patternStack.empty()) {
    std::vector<std::string> out;
    out.reserve(kNoItemRequiredPatterns.size());
    for (std::string_view p : kNoItemRequiredPatterns)
      out.emplace_back(p);
    return out;
  }
  return loomPatternsForItem(patternStack);
}

std::size_t bannerLayerCount(const ItemStack &st) {
  if (st.empty() || !st.components)
    return 0;
  const nbt::Tag *bp = st.components->getExtra(ComponentId::BannerPatterns);
  if (!bp || !bp->isList())
    return 0;
  return bp->asList().size();
}

void finalizeStationResult(World &world, StationMenuKind kind,
                           ItemStack &stack) {
  if (kind == StationMenuKind::Cartography)
    applyMapPostProcessing(world, stack);
}

} // namespace

namespace menu_internal {

bool smithingTemplateAccepts(const ItemStack &st) {
  return !st.empty() && st.item() &&
         cachedStationPropertySets().templates.contains(st.item());
}

bool smithingBaseAccepts(const ItemStack &st) {
  return !st.empty() && st.item() &&
         cachedStationPropertySets().bases.contains(st.item());
}

bool smithingAdditionAccepts(const ItemStack &st) {
  return !st.empty() && st.item() &&
         cachedStationPropertySets().additions.contains(st.item());
}

bool stonecutterAcceptsInput(const ItemStack &st) {
  return !st.empty() && st.item() &&
         cachedStationPropertySets().stonecutterInputs.contains(st.item());
}

bool isLoomDyeItem(const ItemStack &st) {
  return !st.empty() && st.item() != nullptr &&
         loomDyeColorName(st).has_value() &&
         vanillaTagBundle()->hasTag(*st.item(), ItemTag::LoomDyes);
}

bool isLoomPatternItem(const ItemStack &st) {
  return !st.empty() && st.item() != nullptr &&
         !loomPatternsForItem(st).empty() &&
         vanillaTagBundle()->hasTag(*st.item(), ItemTag::LoomPatterns);
}

std::optional<int> mapIdOfStack(const ItemStack &st) {
  if (st.empty() || !st.components)
    return std::nullopt;
  if (const auto *mid = st.components->get<ComponentId::MapId>())
    return *mid;
  if (const nbt::Tag *midTag = st.components->getExtra(ComponentId::MapId);
      midTag && midTag->isInteger()) {
    return static_cast<int>(midTag->asNumber());
  }
  return std::nullopt;
}

ItemStack computeCrafterPreview(const ResolvedContainerView &view) {
  if (!view.valid() || view.size() != 9)
    return {};
  const auto *crafter = blockEntityCast<CrafterBlockEntity>(view.first.get());
  if (!crafter)
    return {};
  // TODO: Pass the session world through both preview callers for map extending.
  auto match = defaultRecipeRegistry().matchCrafting(3, 3, crafter->items);
  return (match && !match->result.empty()) ? match->result : ItemStack{};
}

bool canPlaceInStationSlot(BlockEntityType type, int menuSlot,
                           const ItemStack &st) {
  if (type == BlockEntityType::BrewingStand) {
    if (menuSlot == 3)
      return PotionBrewing::isIngredient(st);
    if (menuSlot == 4)
      return PotionBrewing::isBrewingFuel(st);
    return PotionBrewing::isContainer(st) ||
           st.is(Items::GLASS_BOTTLE);
  }
  if (isFurnaceType(type)) {
    if (menuSlot == 2)
      return false;
    if (menuSlot == 1)
      return isFuelItem(st) || st.is(Items::BUCKET);
    return true;
  }
  return true;
}

} // namespace menu_internal

void MenuController::sendEnchantmentMenuData() {
  if (!openContainer_ || !openContainer_->isEnchantmentMenu ||
      phase_ != Phase::Play) {
    return;
  }
  auto sendData = [&](int propId, int val) {
    Writer out;
    out.varInt(openContainer_->containerId);
    out.i16(static_cast<std::int16_t>(propId));
    out.i16(static_cast<std::int16_t>(val));
    send("container_set_data", std::move(out));
  };
  for (int i = 0; i < 3; ++i)
    sendData(i, openContainer_->enchantCosts[static_cast<std::size_t>(i)]);
  sendData(3, openContainer_->enchantmentSeed);
  for (int i = 0; i < 3; ++i)
    sendData(4 + i, openContainer_->enchantClues[static_cast<std::size_t>(i)]);
  for (int i = 0; i < 3; ++i)
    sendData(7 + i,
             openContainer_->enchantLevelClues[static_cast<std::size_t>(i)]);
}

void MenuController::sendBrewingStandMenuData(bool force) {
  if (!openContainer_ ||
      openContainer_->type != BlockEntityType::BrewingStand ||
      phase_ != Phase::Play || !world_) {
    return;
  }
  auto stand = brewingStandEntityAt(*world_, openContainer_->pos);
  if (!stand)
    return;
  auto sendData = [&](int propId, int val) {
    Writer out;
    out.varInt(openContainer_->containerId);
    out.i16(static_cast<std::int16_t>(propId));
    out.i16(static_cast<std::int16_t>(val));
    send("container_set_data", std::move(out));
  };
  if (force || stand->brewTime != openContainer_->lastBrewTime) {
    openContainer_->lastBrewTime = stand->brewTime;
    sendData(0, stand->brewTime);
  }
  if (force || stand->fuel != openContainer_->lastFuel) {
    openContainer_->lastFuel = stand->fuel;
    sendData(1, stand->fuel);
  }
}

void MenuController::sendFurnaceMenuData(bool force) {
  if (!openContainer_ || !isFurnaceType(openContainer_->type) ||
      phase_ != Phase::Play || !world_) {
    return;
  }
  auto furnace = furnaceEntityAt(*world_, openContainer_->pos);
  if (!furnace)
    return;
  auto sendData = [&](int propId, int val) {
    Writer out;
    out.varInt(openContainer_->containerId);
    out.i16(static_cast<std::int16_t>(propId));
    out.i16(static_cast<std::int16_t>(val));
    send("container_set_data", std::move(out));
  };
  if (force ||
      furnace->litTimeRemaining != openContainer_->lastFurnaceLitTime) {
    openContainer_->lastFurnaceLitTime = furnace->litTimeRemaining;
    sendData(0, furnace->litTimeRemaining);
  }
  if (force || furnace->litTotalTime != openContainer_->lastFurnaceLitTotal) {
    openContainer_->lastFurnaceLitTotal = furnace->litTotalTime;
    sendData(1, furnace->litTotalTime);
  }
  if (force || furnace->cookingTimer != openContainer_->lastFurnaceCookTime) {
    openContainer_->lastFurnaceCookTime = furnace->cookingTimer;
    sendData(2, furnace->cookingTimer);
  }
  if (force ||
      furnace->cookingTotalTime != openContainer_->lastFurnaceCookTotal) {
    openContainer_->lastFurnaceCookTotal = furnace->cookingTotalTime;
    sendData(3, furnace->cookingTotalTime);
  }
}

void MenuController::updateEnchantmentMenuSlots() {
  if (!openContainer_ || !openContainer_->isEnchantmentMenu || !world_)
    return;
  const ItemStack &target = openContainer_->transientSlots[0];
  auto &costs = openContainer_->enchantCosts;
  auto &clues = openContainer_->enchantClues;
  auto &levels = openContainer_->enchantLevelClues;
  costs = {0, 0, 0};
  clues = {-1, -1, -1};
  levels = {-1, -1, -1};
  if (target.count == 1 && EnchantmentHelper::isEnchantable(target)) {
    const int bookcases =
        EnchantmentHelper::countEnchantingTableBookshelves(*world_,
                                                          openContainer_->pos);
    Random rng(static_cast<std::int64_t>(openContainer_->enchantmentSeed));
    for (int i = 0; i < 3; ++i) {
      costs[static_cast<std::size_t>(i)] =
          EnchantmentHelper::getEnchantmentCost(rng, i, bookcases, target);
      if (costs[static_cast<std::size_t>(i)] < i + 1)
        costs[static_cast<std::size_t>(i)] = 0;
    }
    const auto filter = [](const EnchantmentSpec &spec) {
      return enchantmentInTag(spec, "#minecraft:in_enchanting_table");
    };
    for (int i = 0; i < 3; ++i) {
      if (costs[static_cast<std::size_t>(i)] <= 0)
        continue;
      rng.setSeed(enchantmentSlotSeed(openContainer_->enchantmentSeed, i));
      std::vector<EnchantmentInstance> list =
          EnchantmentHelper::selectEnchantment(
              rng, target, costs[static_cast<std::size_t>(i)], filter);
      if (target.is(Items::BOOK) && list.size() > 1) {
        const int dropIdx = rng.nextInt(static_cast<int>(list.size()));
        list.erase(list.begin() + dropIdx);
      }
      if (!list.empty()) {
        const EnchantmentInstance &clue = list[static_cast<std::size_t>(
            rng.nextInt(static_cast<int>(list.size())))];
        if (clue.spec) {
          clues[static_cast<std::size_t>(i)] = clue.spec->registryId;
          levels[static_cast<std::size_t>(i)] = clue.level;
        }
      }
    }
  }
  sendEnchantmentMenuData();
}

void Session::containerButtonClick(const InboundPacket &in) {
  const auto &[cid, buttonId] = in.get<inbound::Button>();
  pressButton(cid, buttonId);
}

void MenuController::pressButton(int cid, int buttonId) {
  if (!openContainer_ || cid != openContainer_->containerId ||
      phase_ != Phase::Play || !world_) {
    return;
  }
  if (openContainer_->isLecternMenu) {
    handleLecternButtonClick(buttonId);
    return;
  }
  if (openContainer_->stationKind == StationMenuKind::Stonecutter) {
    if (!world_->isLoaded(openContainer_->pos) ||
        !hasChunk(openContainer_->pos) ||
        !isWithinBlockInteractionRange(openContainer_->pos, 4.0) ||
        !world_->getBlock(openContainer_->pos).is(Blocks::STONECUTTER)) {
      closeOpenContainer(true);
      return;
    }
    if (buttonId == openContainer_->stonecutterSelectedRecipe)
      return;
    if (buttonId >= 0 &&
        buttonId <
            static_cast<int>(openContainer_->stonecutterVisibleRecipes.size())) {
      openContainer_->stonecutterSelectedRecipe = buttonId;
      openContainer_->stationSlots[1] =
          openContainer_->stonecutterVisibleRecipes
              [static_cast<std::size_t>(buttonId)]
                  ->result;
      ++openContainer_->stateId;
      sendStonecutterMenuData();
      sendContainerContent();
    }
    return;
  }
  if (openContainer_->stationKind == StationMenuKind::Loom) {
    if (!world_->isLoaded(openContainer_->pos) ||
        !hasChunk(openContainer_->pos) ||
        !isWithinBlockInteractionRange(openContainer_->pos, 4.0) ||
        !world_->getBlock(openContainer_->pos).is(Blocks::LOOM)) {
      closeOpenContainer(true);
      return;
    }
    const ItemStack &bannerStack = openContainer_->stationSlots[0];
    const ItemStack &dyeStack = openContainer_->stationSlots[1];
    if (!bannerStack.empty() && !dyeStack.empty() &&
        bannerLayerCount(bannerStack) < 6 && buttonId >= 0 &&
        buttonId <
            static_cast<int>(openContainer_->loomSelectablePatterns.size())) {
      openContainer_->loomSelectedPatternIndex = buttonId;
      setupLoomResultSlot(
          openContainer_->loomSelectablePatterns[static_cast<std::size_t>(
              buttonId)]);
      world_->playSound("minecraft:ui.loom.select_pattern", SoundSource::Blocks,
                        openContainer_->pos, 1.0f, 1.0f);
      ++openContainer_->stateId;
      sendLoomMenuData();
      sendContainerContent();
    }
    return;
  }
  if (!openContainer_->isEnchantmentMenu)
    return;
  if (!world_->isLoaded(openContainer_->pos) ||
      !hasChunk(openContainer_->pos) ||
      !isWithinBlockInteractionRange(openContainer_->pos, 4.0) ||
      !world_->getBlock(openContainer_->pos).is(Blocks::ENCHANTING_TABLE)) {
    closeOpenContainer(true);
    return;
  }
  if (buttonId < 0 || buttonId >= 3)
    return;
  ItemStack &target = openContainer_->transientSlots[0];
  ItemStack &currency = openContainer_->transientSlots[1];
  int enchantmentCost = buttonId + 1;
  const bool creativeMode =
      playerEntity_ ? playerEntity_->creative : (playerMode() == 1);
  if (!creativeMode && (currency.empty() || currency.count < enchantmentCost))
    return;
  const int cost =
      openContainer_->enchantCosts[static_cast<std::size_t>(buttonId)];
  const int playerLevels = playerEntity_ ? playerEntity_->experienceLevel : 0;
  if (cost <= 0 || target.count != 1 ||
      !EnchantmentHelper::isEnchantable(target))
    return;
  if (!creativeMode && (playerLevels < enchantmentCost || playerLevels < cost))
    return;

  Random rng(enchantmentSlotSeed(openContainer_->enchantmentSeed, buttonId));
  const auto filter = [](const EnchantmentSpec &spec) {
    return enchantmentInTag(spec, "#minecraft:in_enchanting_table");
  };
  std::vector<EnchantmentInstance> chosen =
      EnchantmentHelper::selectEnchantment(rng, target, cost, filter);
  if (target.is(Items::BOOK) && chosen.size() > 1) {
    const int dropIdx = rng.nextInt(static_cast<int>(chosen.size()));
    chosen.erase(chosen.begin() + dropIdx);
  }
  if (chosen.empty())
    return;
#ifdef TUFF_PLUGIN_LOADER
  plugin::Production enchant;
  std::string details;
  for (const auto &inst : chosen) {
    if (!details.empty())
      details += ',';
    details += inst.spec->id;
    details += "=" + std::to_string(inst.level);
  }
  // Preserve the displayed eligibility threshold and the seed-based roll.
  // Discount the actual level/lapis charge together, never below one.
  if (!enchant.allow(*world_, playerEntity_.get(), TP_ENCHANT, openContainer_->pos,
                     target.id(), details, buttonId, enchantmentCost, enchantmentCost))
    return;
#endif

  if (playerEntity_) {
    playerEntity_->onEnchantmentPerformed(*world_, enchantmentCost);
    openContainer_->enchantmentSeed = playerEntity_->enchantmentSeed;
  } else {
    openContainer_->enchantmentSeed = world_->random.nextInt();
  }

  const bool isBook = target.is(Items::BOOK);
  ItemComponentData comp =
      target.components ? *target.components : ItemComponentData{};
  ItemStack enchanted =
      isBook
          ? withItemComponents(
                itemStack(Items::ENCHANTED_BOOK, 1),
                std::move(comp))
          : std::move(target);
  ItemComponentData nextData =
      enchanted.components ? *enchanted.components : ItemComponentData{};
  if (EnchantmentHelper::canStoreEnchantments(enchanted)) {
    auto &enchantments =
        enchanted.is(Items::ENCHANTED_BOOK)
            ? nextData.getOrEmplace<ComponentId::StoredEnchantments>()
            : nextData.getOrEmplace<ComponentId::Enchantments>();
    for (const auto &inst : chosen) {
      auto &level = enchantments[std::string(inst.spec->id)];
      level = std::max(level, inst.level);
    }
  }
  target = withItemComponents(std::move(enchanted), std::move(nextData));

  if (!creativeMode) {
    currency.count -= enchantmentCost;
    if (currency.count <= 0)
      currency = {};
  }

  // EnchantmentMenu.java:180-188: trigger ENCHANTED_ITEM criterion and play sound.
  if (progression_ && progression_->advancementRegistry()) {
    TriggerContext trigCtx;
    trigCtx.item = target;
    trigCtx.enchantLevels = enchantmentCost;
    CriteriaTriggerEngine::onEnchantedItem(
        *progression_->advancementRegistry(), progression_->advancements(),
        trigCtx, &world_->tagBundle());
    for (const Bytes &frame : progression_->flushDirtyFrames(
             client()->data_, world_->rules.showAdvancementMessages)) {
      sendSyncedPacket(frame);
    }
  }
  const float pitch = world_->random.nextFloat() * 0.1f + 0.9f;
  world_->playSound("minecraft:block.enchantment_table.use",
                    SoundSource::Blocks, openContainer_->pos, 1.0f, pitch);

  ++openContainer_->stateId;
  updateEnchantmentMenuSlots();
#ifdef TUFF_PLUGIN_LOADER
  enchant.finish(true);
#endif
  sendContainerContent();
  if (playerEntity_)
    sendExperience();
}

void Session::containerSlotStateChanged(const InboundPacket &in) {
  const auto &[slotId, cid, newState] = in.get<inbound::SlotState>();
  setCrafterSlot(slotId, cid, newState);
}

void MenuController::setCrafterSlot(int slotId, int cid, bool newState) {
  if (!openContainer_ || cid != openContainer_->containerId ||
      phase_ != Phase::Play || !world_ ||
      openContainer_->stationKind != StationMenuKind::Crafter ||
      (playerEntity_ && playerEntity_->spectator)) {
    return;
  }
  if (!world_->isLoaded(openContainer_->pos) ||
      !hasChunk(openContainer_->pos) ||
      !isWithinBlockInteractionRange(openContainer_->pos, 4.0) ||
      !world_->getBlock(openContainer_->pos).is(Blocks::CRAFTER)) {
    closeOpenContainer(true);
    return;
  }
  if (auto crafter = crafterEntityAt(*world_, openContainer_->pos))
    crafter->setSlotState(*world_, slotId, newState);
  sendCrafterMenuData(false);
}

void MenuController::handleStationQuickMove(MenuClickContext &ctx, int slotNum,
                                     ItemStack &moving) {
  if (ctx.stationKind == StationMenuKind::Loom) {
    if (slotNum == 3) {
      handleStationResultQuickMove(ctx);
      return;
    }
    if (slotNum < 3) {
      insertMenuRange(ctx, moving, 4, 40);
      setMenuSlot(ctx, slotNum, moving);
      return;
    }
    if (moving.item() && moving.item()->behavior() == ItemBehaviorKind::Banner) {
      insertMenuRange(ctx, moving, 0, 1);
    } else if (isLoomDyeItem(moving)) {
      insertMenuRange(ctx, moving, 1, 2);
    } else if (isLoomPatternItem(moving)) {
      insertMenuRange(ctx, moving, 2, 3);
    } else if (slotNum < 31) {
      insertMenuRange(ctx, moving, 31, 40);
    } else {
      insertMenuRange(ctx, moving, 4, 31);
    }
    setMenuSlot(ctx, slotNum, moving);
    return;
  }
  if (ctx.stationKind == StationMenuKind::Cartography) {
    if (slotNum == 2) {
      handleStationResultQuickMove(ctx);
      return;
    }
    if (slotNum == 0 || slotNum == 1) {
      insertMenuRange(ctx, moving, 3, 39);
      setMenuSlot(ctx, slotNum, moving);
      return;
    }
    if (mapIdOfStack(moving).has_value()) {
      insertMenuRange(ctx, moving, 0, 1);
    } else if (moving.is(Items::PAPER) || moving.is(Items::MAP) ||
               moving.is(Items::GLASS_PANE)) {
      insertMenuRange(ctx, moving, 1, 2);
    } else if (slotNum < 30) {
      insertMenuRange(ctx, moving, 30, 39);
    } else {
      insertMenuRange(ctx, moving, 3, 30);
    }
    setMenuSlot(ctx, slotNum, moving);
    return;
  }
  if (ctx.stationKind == StationMenuKind::Anvil ||
      ctx.stationKind == StationMenuKind::Grindstone ||
      ctx.stationKind == StationMenuKind::Stonecutter ||
      ctx.stationKind == StationMenuKind::Smithing) {
    const int resultSlot = stationResultSlot(ctx.stationKind);
    if (slotNum == resultSlot) {
      handleStationResultQuickMove(ctx);
      return;
    }
    if (slotNum < resultSlot) {
      insertMenuRange(ctx, moving, ctx.externalCount, ctx.totalSlots);
      setMenuSlot(ctx, slotNum, moving);
      return;
    }
    // ItemCombinerMenu.java:149-161, GrindstoneMenu.java:242-252,
    // StonecutterMenu.java:208-218: when eligible to move into station inputs,
    // do NOT fall back to moving between main inventory and hotbar if blocked.
    bool tryMoveIntoInputs = true;
    if (ctx.stationKind == StationMenuKind::Stonecutter) {
      tryMoveIntoInputs = stonecutterAcceptsInput(moving);
    } else if (ctx.stationKind == StationMenuKind::Grindstone) {
      if (!openContainer_->stationSlots[0].empty() &&
          !openContainer_->stationSlots[1].empty()) {
        tryMoveIntoInputs = false;
      }
    } else if (ctx.stationKind == StationMenuKind::Smithing) {
      tryMoveIntoInputs =
          (smithingTemplateAccepts(moving) &&
           openContainer_->stationSlots[0].empty()) ||
          (smithingBaseAccepts(moving) &&
           openContainer_->stationSlots[1].empty()) ||
          (smithingAdditionAccepts(moving) &&
           openContainer_->stationSlots[2].empty());
    }
    if (tryMoveIntoInputs) {
      insertMenuRange(ctx, moving, 0, resultSlot);
    } else if (slotNum < ctx.externalCount + 27) {
      insertMenuRange(ctx, moving, ctx.externalCount + 27, ctx.totalSlots);
    } else {
      insertMenuRange(ctx, moving, ctx.externalCount, ctx.externalCount + 27);
    }
    setMenuSlot(ctx, slotNum, moving);
    return;
  }
  if (ctx.isEnchantmentMenu) {
    // EnchantmentMenu.java:240-260: moving out searches player inventory in reverse.
    if (slotNum == 0 || slotNum == 1) {
      insertMenuRange(ctx, moving, ctx.externalCount, ctx.totalSlots,
                      /*reverse=*/true);
    } else if (moving.is(Items::LAPIS_LAZULI)) {
      insertMenuRange(ctx, moving, 1, 2, /*reverse=*/true);
    } else if (getMenuSlot(ctx, 0).empty()) {
      ItemStack single = moving;
      single.count = 1;
      setMenuSlot(ctx, 0, std::move(single));
      --moving.count;
      if (moving.count <= 0)
        moving = {};
    }
    setMenuSlot(ctx, slotNum, moving);
    return;
  }
  if (openContainer_->type == BlockEntityType::BrewingStand) {
    // BrewingStandMenu.java:63-98: moving out uses reverseDirection=true;
    // blaze powder stops immediately if fuel slot accepted any items.
    if (slotNum < ctx.externalCount) {
      insertMenuRange(ctx, moving, ctx.externalCount, ctx.totalSlots,
                      /*reverse=*/true);
    } else if (PotionBrewing::isBrewingFuel(moving)) {
      const int beforeCount = moving.count;
      insertMenuRange(ctx, moving, 4, 5);
      if (moving.count == beforeCount && PotionBrewing::isIngredient(moving))
        insertMenuRange(ctx, moving, 3, 4);
    } else if (PotionBrewing::isIngredient(moving)) {
      insertMenuRange(ctx, moving, 3, 4);
    } else if (PotionBrewing::isContainer(moving) ||
               moving.is(Items::GLASS_BOTTLE)) {
      insertMenuRange(ctx, moving, 0, 3);
    } else if (slotNum < ctx.externalCount + 27) {
      insertMenuRange(ctx, moving, ctx.externalCount + 27, ctx.totalSlots);
    } else {
      insertMenuRange(ctx, moving, ctx.externalCount, ctx.externalCount + 27);
    }
    setMenuSlot(ctx, slotNum, moving);
    return;
  }
  // Furnace / BlastFurnace / Smoker
  if (slotNum == 2) {
    insertMenuRange(ctx, moving, ctx.externalCount, ctx.totalSlots,
                    /*reverse=*/true);
  } else if (slotNum == 0 || slotNum == 1) {
    insertMenuRange(ctx, moving, ctx.externalCount, ctx.totalSlots);
  } else if (defaultRecipeRegistry().matchCooking(
                 furnaceRecipeKind(openContainer_->type), moving) != nullptr) {
    insertMenuRange(ctx, moving, 0, 1);
  } else if (isFuelItem(moving)) {
    insertMenuRange(ctx, moving, 1, 2);
  } else if (slotNum < ctx.externalCount + 27) {
    insertMenuRange(ctx, moving, ctx.externalCount + 27, ctx.totalSlots);
  } else {
    insertMenuRange(ctx, moving, ctx.externalCount, ctx.externalCount + 27);
  }
  setMenuSlot(ctx, slotNum, moving);
}

void MenuController::awardFurnaceXpOnOutputTake(int furnaceSlot2Before,
                                         const MenuClickContext &ctx) {
  if (ctx.isPlayerInv || !openContainer_ ||
      !isFurnaceType(openContainer_->type)) {
    return;
  }
  const ItemStack after = getMenuSlot(ctx, 2);
  const int furnaceSlot2After = after.empty() ? 0 : after.count;
  if (furnaceSlot2After < furnaceSlot2Before) {
    if (auto furnace = furnaceEntityAt(*world_, openContainer_->pos)) {
      const Vec3 dropPos = playerPos();
      const std::vector<std::string> awardedRecipes =
          getFurnaceRecipesToAwardAndPopExperience(*world_, *furnace, dropPos);
      if (progression_ && !awardedRecipes.empty()) {
        std::vector<Bytes> frames;
        progression_->grantRecipes(awardedRecipes, client()->data_, frames);
        for (const Bytes &frame : frames)
          sendSyncedPacket(frame);
        // TODO(S3C-P1-11): CriteriaTriggerId::RecipeCrafted is not yet modeled
        // in advancement_system.hpp; grantRecipes dispatches RecipeUnlocked.
        for (const Bytes &frame : progression_->flushDirtyFrames(
                 client()->data_, world_ ? world_->rules.showAdvancementMessages : true)) {
          sendSyncedPacket(frame);
        }
      }
      furnace->recipesUsed.clear();
    }
  }
}

void Session::sendUpdateRecipes() {
  if (phase_ != Phase::Play)
    return;
  const RecipeRegistry &reg = defaultRecipeRegistry();

  auto collectUnique = [&](auto fn) {
    phmap::flat_hash_set<int> ids;
    fn(ids);
    std::vector<int> sorted(ids.begin(), ids.end());
    std::sort(sorted.begin(), sorted.end());
    return sorted;
  };
  auto addIng = [&](const RecipeIngredient &ing,
                    phmap::flat_hash_set<int> &dst) {
    for (int id : expandIngredientProtocolIds(ing, data_.registry))
      dst.insert(id);
  };

  std::array<std::pair<std::string_view, std::vector<int>>, 7> sets{{
      {"minecraft:smithing_addition",
       collectUnique([&](auto &dst) {
         for (const auto &r : reg.smithingRecipes())
           if (r.additionIngredient)
             addIng(*r.additionIngredient, dst);
       })},
      {"minecraft:smithing_base",
       collectUnique([&](auto &dst) {
         for (const auto &r : reg.smithingRecipes())
           addIng(r.baseIngredient, dst);
       })},
      {"minecraft:smithing_template",
       collectUnique([&](auto &dst) {
         for (const auto &r : reg.smithingRecipes())
           if (r.templateIngredient)
             addIng(*r.templateIngredient, dst);
       })},
      {"minecraft:furnace_input",
       collectUnique([&](auto &dst) {
         for (const auto &r : reg.cookingRecipes())
           if (r.kind == RecipeKind::Smelting)
             addIng(r.ingredient, dst);
       })},
      {"minecraft:blast_furnace_input",
       collectUnique([&](auto &dst) {
         for (const auto &r : reg.cookingRecipes())
           if (r.kind == RecipeKind::Blasting)
             addIng(r.ingredient, dst);
       })},
      {"minecraft:smoker_input",
       collectUnique([&](auto &dst) {
         for (const auto &r : reg.cookingRecipes())
           if (r.kind == RecipeKind::Smoking)
             addIng(r.ingredient, dst);
       })},
      {"minecraft:campfire_input",
       collectUnique([&](auto &dst) {
         for (const auto &r : reg.cookingRecipes())
           if (r.kind == RecipeKind::CampfireCooking)
             addIng(r.ingredient, dst);
       })},
  }};

  Writer out;
  out.varInt(static_cast<int>(sets.size()));
  for (const auto &[key, ids] : sets) {
    out.string(key);
    out.varInt(static_cast<int>(ids.size()));
    for (int id : ids)
      out.varInt(id);
  }

  struct StonecutterWireEntry {
    bool isTag = false;
    std::string tag;
    std::vector<int> itemIds;
    int resultItemId = -1;
    int resultCount = 1;
  };
  std::vector<StonecutterWireEntry> scEntries;
  scEntries.reserve(reg.stonecutterRecipes().size());
  for (const StonecutterRecipe &rec : reg.stonecutterRecipes()) {
    if (rec.result.empty() || !rec.result.item())
      continue;
    const int resId = data_.registry.tryItemId(rec.result.item()->name());
    if (resId < 0)
      continue;
    StonecutterWireEntry entry;
    entry.resultItemId = resId;
    entry.resultCount = std::max(1, rec.result.count);
    if (rec.ingredient.itemIds.empty() && rec.ingredient.tagIds.size() == 1) {
      entry.isTag = true;
      entry.tag = rec.ingredient.tagIds[0];
    } else {
      entry.itemIds =
          expandIngredientProtocolIds(rec.ingredient, data_.registry);
      if (entry.itemIds.empty())
        continue;
    }
    scEntries.push_back(std::move(entry));
  }

  out.varInt(static_cast<int>(scEntries.size()));
  for (const auto &entry : scEntries) {
    if (entry.isTag) {
      out.varInt(0);
      out.string(entry.tag);
    } else {
      out.varInt(static_cast<int>(entry.itemIds.size()) + 1);
      for (int id : entry.itemIds)
        out.varInt(id);
    }
    // SlotDisplay.ItemStackSlotDisplay = registry index 5
    out.varInt(5);
    out.varInt(entry.resultItemId);
    out.varInt(entry.resultCount);
    out.varInt(0);
    out.varInt(0);
  }
  send("update_recipes", std::move(out));
}

void MenuController::sendAnvilMenuData() {
  if (!openContainer_ || openContainer_->stationKind != StationMenuKind::Anvil ||
      phase_ != Phase::Play) {
    return;
  }
  Writer out;
  out.varInt(openContainer_->containerId);
  out.i16(0);
  out.i16(static_cast<std::int16_t>(
      std::clamp(openContainer_->anvilCost, -32768, 32767)));
  send("container_set_data", std::move(out));
}

void MenuController::sendStonecutterMenuData() {
  if (!openContainer_ ||
      openContainer_->stationKind != StationMenuKind::Stonecutter ||
      phase_ != Phase::Play) {
    return;
  }
  Writer out;
  out.varInt(openContainer_->containerId);
  out.i16(0);
  out.i16(static_cast<std::int16_t>(openContainer_->stonecutterSelectedRecipe));
  send("container_set_data", std::move(out));
}

void MenuController::sendSmithingMenuData() {
  if (!openContainer_ ||
      openContainer_->stationKind != StationMenuKind::Smithing ||
      phase_ != Phase::Play) {
    return;
  }
  Writer out;
  out.varInt(openContainer_->containerId);
  out.i16(0);
  out.i16(static_cast<std::int16_t>(openContainer_->smithingRecipeError));
  send("container_set_data", std::move(out));
}

void MenuController::sendLoomMenuData() {
  if (!openContainer_ || openContainer_->stationKind != StationMenuKind::Loom ||
      phase_ != Phase::Play) {
    return;
  }
  Writer out;
  out.varInt(openContainer_->containerId);
  out.i16(0);
  out.i16(static_cast<std::int16_t>(openContainer_->loomSelectedPatternIndex));
  send("container_set_data", std::move(out));
}

void MenuController::sendCrafterMenuData(bool force) {
  if (!openContainer_ ||
      openContainer_->stationKind != StationMenuKind::Crafter ||
      phase_ != Phase::Play || !world_) {
    return;
  }
  auto crafter = crafterEntityAt(*world_, openContainer_->pos);
  if (!crafter)
    return;
  auto sendData = [&](int propId, int val) {
    Writer out;
    out.varInt(openContainer_->containerId);
    out.i16(static_cast<std::int16_t>(propId));
    out.i16(static_cast<std::int16_t>(val));
    send("container_set_data", std::move(out));
  };
  for (int i = 0; i < 9; ++i) {
    const int stateVal = crafter->isSlotDisabled(i) ? 1 : 0;
    if (force ||
        stateVal !=
            openContainer_->lastCrafterSlotStates[static_cast<std::size_t>(i)]) {
      openContainer_->lastCrafterSlotStates[static_cast<std::size_t>(i)] =
          stateVal;
      sendData(i, stateVal);
    }
  }
  const int trigVal = crafter->triggered ? 1 : 0;
  if (force || trigVal != openContainer_->lastCrafterTriggered) {
    openContainer_->lastCrafterTriggered = trigVal;
    sendData(9, trigVal);
  }
}

void Session::renameItem(const InboundPacket &in) {
  const auto &rawName = in.get<std::string>();
  renameAnvil(rawName);
}

void MenuController::renameAnvil(const std::string &rawName) {
  if (!openContainer_ || openContainer_->stationKind != StationMenuKind::Anvil ||
      phase_ != Phase::Play || !world_) {
    return;
  }
  if (!world_->isLoaded(openContainer_->pos) ||
      !hasChunk(openContainer_->pos) ||
      !isWithinBlockInteractionRange(openContainer_->pos, 4.0) ||
      !isAnvilBlock(world_->getBlock(openContainer_->pos))) {
    closeOpenContainer(true);
    return;
  }
  const auto validated = filterAnvilText(rawName);
  if (!validated)
    return;
  if (!openContainer_->anvilItemName ||
      *openContainer_->anvilItemName != *validated) {
    openContainer_->anvilItemName = *validated;
    if (!openContainer_->stationSlots[2].empty()) {
      if (isBlankAnvilText(*validated)) {
        openContainer_->stationSlots[2] =
            removeItemCustomName(std::move(openContainer_->stationSlots[2]));
      } else {
        openContainer_->stationSlots[2] = withItemCustomName(
            std::move(openContainer_->stationSlots[2]), *validated);
      }
    }
    updateAnvilResult();
    ++openContainer_->stateId;
    sendAnvilMenuData();
    sendContainerContent();
  }
}

void MenuController::updateAnvilResult() {
  if (!openContainer_ || openContainer_->stationKind != StationMenuKind::Anvil)
    return;
  const ItemStack input = openContainer_->stationSlots[0];
  openContainer_->anvilOnlyRenaming = false;
  openContainer_->anvilCost = 1;
  int price = 0;
  std::int64_t tax = 0;
  int namingCost = 0;
  if (!EnchantmentHelper::canStoreEnchantments(input)) {
    openContainer_->stationSlots[2] = {};
    openContainer_->anvilCost = 0;
    return;
  }

  const bool creativeMode =
      playerEntity_ ? playerEntity_->creative : (playerMode() == 1);
  ItemStack result = input;
  const ItemStack addition = openContainer_->stationSlots[1];
  std::map<std::string, int> enchantments = enchantmentsForCrafting(result);
  tax += static_cast<std::int64_t>(repairCostOf(input)) +
         static_cast<std::int64_t>(repairCostOf(addition));
  openContainer_->anvilRepairItemCountCost = 0;

  if (!addition.empty()) {
    const bool usingBook =
        itemHasComponent(addition, "minecraft:stored_enchantments");
    if (result.isDamageableItem() && input.isValidRepairItem(addition)) {
      const int maxDmg = result.maxDamage();
      int repairAmount = std::min(result.damageValue(), maxDmg / 4);
      if (repairAmount <= 0) {
        openContainer_->stationSlots[2] = {};
        openContainer_->anvilCost = 0;
        return;
      }
      int count = 0;
      for (; repairAmount > 0 && count < addition.count; ++count) {
        const int resultDamage = result.damageValue() - repairAmount;
        result = withItemDamage(std::move(result), resultDamage);
        ++price;
        repairAmount = std::min(result.damageValue(), maxDmg / 4);
      }
      openContainer_->anvilRepairItemCountCost = count;
    } else {
      if (!usingBook &&
          (!result.isSameItem(addition) || !result.isDamageableItem())) {
        openContainer_->stationSlots[2] = {};
        openContainer_->anvilCost = 0;
        return;
      }

      if (result.isDamageableItem() && !usingBook) {
        const int maxDmg = result.maxDamage();
        const int maxDmgA = input.maxDamage();
        const int maxDmgB = addition.maxDamage();
        const int damageA = std::clamp(input.damageValue(), 0, maxDmgA);
        const int damageB = std::clamp(addition.damageValue(), 0, maxDmgB);
        const std::int64_t remA = std::int64_t{maxDmgA} - damageA;
        const std::int64_t remB = std::int64_t{maxDmgB} - damageB;
        const std::int64_t bonus = std::int64_t{maxDmg} * 12 / 100;
        const auto newDamage =
            std::clamp<std::int64_t>(maxDmg - (remA + remB + bonus), 0, maxDmg);
        if (newDamage < damageA) {
          const int resultDamage = static_cast<int>(newDamage);
          result = withItemDamage(std::move(result), resultDamage);
          price += 2;
        }
      }

      const auto &additionalEnchantments = enchantmentsForCrafting(addition);
      bool isAnyEnchantmentCompatible = false;
      bool isAnyEnchantmentNotCompatible = false;

      for (const auto &[enchId, addLvl] : additionalEnchantments) {
        if (addLvl <= 0)
          continue;
        const EnchantmentSpec *spec = findEnchantmentSpec(enchId);
        if (!spec)
          continue;
        const auto curIt = enchantments.find(std::string(spec->id));
        const int current = (curIt != enchantments.end()) ? curIt->second : 0;
        int level = (current == addLvl) ? (addLvl + 1) : std::max(addLvl, current);
        bool compatible = enchantmentCanApplyToItem(*spec, input, false);
        if (creativeMode || input.is(Items::ENCHANTED_BOOK))
          compatible = true;

        for (const auto &[otherId, otherLvl] : enchantments) {
          if (otherLvl <= 0)
            continue;
          const EnchantmentSpec *otherSpec = findEnchantmentSpec(otherId);
          if (otherSpec && otherSpec != spec &&
              !enchantmentsAreCompatible(*spec, *otherSpec)) {
            compatible = false;
            ++price;
          }
        }

        if (!compatible) {
          isAnyEnchantmentNotCompatible = true;
        } else {
          isAnyEnchantmentCompatible = true;
          if (level > spec->maxLevel)
            level = spec->maxLevel;
          enchantments[std::string(spec->id)] = level;
          int fee = spec->anvilCost;
          if (usingBook)
            fee = std::max(1, fee / 2);
          price += fee * level;
          if (input.count > 1)
            price = 40;
        }
      }

      if (isAnyEnchantmentNotCompatible && !isAnyEnchantmentCompatible) {
        openContainer_->stationSlots[2] = {};
        openContainer_->anvilCost = 0;
        return;
      }
    }
  }

  if (openContainer_->anvilItemName &&
      !isBlankAnvilText(*openContainer_->anvilItemName)) {
    if (*openContainer_->anvilItemName != anvilHoverName(input)) {
      namingCost = 1;
      price += namingCost;
      result = withItemCustomName(std::move(result),
                                  *openContainer_->anvilItemName);
    }
  } else if (const auto inputCn = input.components
                                      ? input.components->customNamePlain()
                                      : std::optional<std::string>{};
             inputCn && !inputCn->empty()) {
    namingCost = 1;
    price += namingCost;
    result = removeItemCustomName(std::move(result));
  }

  const int finalPrice =
      price <= 0
          ? 0
          : static_cast<int>(std::clamp<std::int64_t>(
                tax + price, 0, std::numeric_limits<int>::max()));
  openContainer_->anvilCost = finalPrice;
  if (price <= 0)
    result = {};

  if (namingCost == price && namingCost > 0) {
    if (openContainer_->anvilCost >= 40)
      openContainer_->anvilCost = 39;
    openContainer_->anvilOnlyRenaming = true;
  }

  if (openContainer_->anvilCost >= 40 && !creativeMode)
    result = {};

  if (!result.empty()) {
    int baseCost = std::max(repairCostOf(result), repairCostOf(addition));
    if (namingCost != price || namingCost == 0)
      baseCost = calculateIncreasedRepairCost(baseCost);
    result = setItemEnchantmentsForCrafting(std::move(result),
                                            std::move(enchantments));
    ItemComponentData comp =
        result.components ? *result.components : ItemComponentData{};
    if (baseCost > 0)
      comp.set<ComponentId::RepairCost>(baseCost);
    else
      comp.clear(ComponentId::RepairCost);
    result = withItemComponents(std::move(result), std::move(comp));
  }

  openContainer_->stationSlots[2] = std::move(result);
}

void MenuController::updateGrindstoneResult() {
  if (!openContainer_ ||
      openContainer_->stationKind != StationMenuKind::Grindstone) {
    return;
  }
  const ItemStack &input = openContainer_->stationSlots[0];
  const ItemStack &additional = openContainer_->stationSlots[1];
  if ((input.empty() && additional.empty()) || input.count > 1 ||
      additional.count > 1) {
    openContainer_->stationSlots[2] = {};
    return;
  }
  if (input.empty() || additional.empty()) {
    const ItemStack &single = !input.empty() ? input : additional;
    openContainer_->stationSlots[2] =
        EnchantmentHelper::hasAnyEnchantments(single)
            ? grindstoneRemoveNonCurses(single)
            : ItemStack{};
    return;
  }
  if (!input.isSameItem(additional)) {
    openContainer_->stationSlots[2] = {};
    return;
  }
  const int durability = std::max(input.maxDamage(), additional.maxDamage());
  const int remaining1 = input.maxDamage() - input.damageValue();
  const int remaining2 = additional.maxDamage() - additional.damageValue();
  const int remaining = remaining1 + remaining2 + durability * 5 / 100;
  int count = 1;
  if (!input.isDamageableItem()) {
    if (input.maxStackSize() < 2 || !input.isSameItemSameComponents(additional)) {
      openContainer_->stationSlots[2] = {};
      return;
    }
    count = 2;
  }
  ItemStack merged = input;
  merged.count = count;
  if (merged.isDamageableItem()) {
    ItemComponentData comp =
        merged.components ? *merged.components : ItemComponentData{};
    if (merged.item() && durability != merged.item()->maxDamage())
      comp.set<ComponentId::MaxDamage>(durability);
    const int newDmg = std::max(durability - remaining, 0);
    if (newDmg > 0)
      comp.set<ComponentId::Damage>(newDmg);
    else
      comp.clear(ComponentId::Damage);
    merged = withItemComponents(std::move(merged), std::move(comp));
  }
  std::map<std::string, int> mergedEnchants = enchantmentsForCrafting(merged);
  for (const auto &[eid, lvl] : enchantmentsForCrafting(additional)) {
    if (lvl <= 0)
      continue;
    const EnchantmentSpec *spec = findEnchantmentSpec(eid);
    if (!spec)
      continue;
    const int cur =
        mergedEnchants.contains(std::string(spec->id))
            ? mergedEnchants[std::string(spec->id)]
            : 0;
    if (!spec->curse || cur == 0)
      mergedEnchants[std::string(spec->id)] = std::max(cur, lvl);
  }
  merged = setItemEnchantmentsForCrafting(std::move(merged),
                                          std::move(mergedEnchants));
  openContainer_->stationSlots[2] = grindstoneRemoveNonCurses(std::move(merged));
}

void MenuController::updateStonecutterSlots(bool inputChanged) {
  if (!openContainer_ ||
      openContainer_->stationKind != StationMenuKind::Stonecutter) {
    return;
  }
  const ItemStack &input = openContainer_->stationSlots[0];
  if (inputChanged || !input.isSameItem(openContainer_->stonecutterLastInput)) {
    openContainer_->stonecutterSelectedRecipe = -1;
    openContainer_->stationSlots[1] = {};
    openContainer_->stonecutterLastInput = input;
    openContainer_->stonecutterVisibleRecipes =
        input.empty() ? std::vector<const StonecutterRecipe *>{}
                      : defaultRecipeRegistry().matchStonecutting(input);
  } else if (!input.empty() && openContainer_->stonecutterSelectedRecipe >= 0 &&
             openContainer_->stonecutterSelectedRecipe <
                 static_cast<int>(
                     openContainer_->stonecutterVisibleRecipes.size())) {
    openContainer_->stationSlots[1] =
        openContainer_->stonecutterVisibleRecipes
            [static_cast<std::size_t>(
                 openContainer_->stonecutterSelectedRecipe)]
                ->result;
  } else {
    openContainer_->stationSlots[1] = {};
  }
  sendStonecutterMenuData();
}

void MenuController::updateSmithingResult() {
  if (!openContainer_ ||
      openContainer_->stationKind != StationMenuKind::Smithing) {
    return;
  }
  const ItemStack &s0 = openContainer_->stationSlots[0];
  const ItemStack &s1 = openContainer_->stationSlots[1];
  const ItemStack &s2 = openContainer_->stationSlots[2];
  auto match = defaultRecipeRegistry().matchSmithing(s0, s1, s2);
  openContainer_->stationSlots[3] =
      match ? std::move(match->result) : ItemStack{};
  openContainer_->smithingRecipeError =
      (!s0.empty() && !s1.empty() && !s2.empty() &&
       openContainer_->stationSlots[3].empty())
          ? 1
          : 0;
  sendSmithingMenuData();
}

void MenuController::setupLoomResultSlot(std::string_view patternId) {
  if (!openContainer_ || openContainer_->stationKind != StationMenuKind::Loom)
    return;
  const ItemStack &bannerStack = openContainer_->stationSlots[0];
  const ItemStack &dyeStack = openContainer_->stationSlots[1];
  ItemStack result;
  if (!bannerStack.empty() && !dyeStack.empty()) {
    if (const auto colorName = loomDyeColorName(dyeStack)) {
      result = bannerStack;
      result.count = 1;
      ItemComponentData comp =
          result.components ? *result.components : ItemComponentData{};
      nbt::Tag listTag = nbt::Tag::makeList(10);
      if (const nbt::Tag *bp = comp.getExtra(ComponentId::BannerPatterns);
          bp && bp->isList()) {
        listTag = *bp;
      }
      nbt::Tag layer = nbt_util::compoundTag();
      nbt_util::putTag(layer, "pattern", nbt_util::strTag(patternId));
      nbt_util::putTag(layer, "color", nbt_util::strTag(*colorName));
      listTag.asList().push_back(std::move(layer));
      comp.setExtra(ComponentId::BannerPatterns, std::move(listTag));
      result = withItemComponents(std::move(result), std::move(comp));
    }
  }
  openContainer_->stationSlots[3] = std::move(result);
}

void MenuController::updateLoomSlots() {
  if (!openContainer_ || openContainer_->stationKind != StationMenuKind::Loom)
    return;
  const ItemStack &bannerStack = openContainer_->stationSlots[0];
  const ItemStack &dyeStack = openContainer_->stationSlots[1];
  const ItemStack &patternStack = openContainer_->stationSlots[2];
  if (!bannerStack.empty() && !dyeStack.empty()) {
    const int selectedPattern = openContainer_->loomSelectedPatternIndex;
    const bool validPatternIndex =
        selectedPattern >= 0 &&
        selectedPattern <
            static_cast<int>(openContainer_->loomSelectablePatterns.size());
    std::vector<std::string> previousSelectable =
        std::move(openContainer_->loomSelectablePatterns);
    openContainer_->loomSelectablePatterns =
        loomSelectablePatternsFor(patternStack);

    std::string patternToDisplay;
    if (openContainer_->loomSelectablePatterns.size() == 1) {
      openContainer_->loomSelectedPatternIndex = 0;
      patternToDisplay = openContainer_->loomSelectablePatterns[0];
    } else if (!validPatternIndex) {
      openContainer_->loomSelectedPatternIndex = -1;
    } else {
      const std::string &selectedVal =
          previousSelectable[static_cast<std::size_t>(selectedPattern)];
      auto it = std::find(openContainer_->loomSelectablePatterns.begin(),
                          openContainer_->loomSelectablePatterns.end(),
                          selectedVal);
      if (it != openContainer_->loomSelectablePatterns.end()) {
        patternToDisplay = *it;
        openContainer_->loomSelectedPatternIndex = static_cast<int>(
            std::distance(openContainer_->loomSelectablePatterns.begin(), it));
      } else {
        openContainer_->loomSelectedPatternIndex = -1;
      }
    }

    if (!patternToDisplay.empty()) {
      if (bannerLayerCount(bannerStack) >= 6) {
        openContainer_->loomSelectedPatternIndex = -1;
        openContainer_->stationSlots[3] = {};
      } else {
        setupLoomResultSlot(patternToDisplay);
      }
    } else {
      openContainer_->stationSlots[3] = {};
    }
  } else {
    openContainer_->stationSlots[3] = {};
    openContainer_->loomSelectablePatterns.clear();
    openContainer_->loomSelectedPatternIndex = -1;
  }
  sendLoomMenuData();
}

void MenuController::updateCartographyResult() {
  if (!openContainer_ ||
      openContainer_->stationKind != StationMenuKind::Cartography || !world_) {
    return;
  }
  const ItemStack &mapStack = openContainer_->stationSlots[0];
  const ItemStack &additionalStack = openContainer_->stationSlots[1];
  if (mapStack.empty() || additionalStack.empty()) {
    openContainer_->stationSlots[2] = {};
    return;
  }
  const auto mapId = mapIdOfStack(mapStack);
  const MapItemSavedData *mapData =
      mapId ? world_->getMapData(*mapId) : nullptr;
  if (!mapData) {
    openContainer_->stationSlots[2] = {};
    return;
  }
  if (additionalStack.is(Items::PAPER) && !mapData->locked &&
      mapData->scale < 4) {
    ItemStack result = mapStack;
    result.count = 1;
    ItemComponentData comp =
        result.components ? *result.components : ItemComponentData{};
    comp.setExtra(ComponentId::MapPostProcessing, nbt_util::int32Tag(1));
    openContainer_->stationSlots[2] =
        withItemComponents(std::move(result), std::move(comp));
  } else if (additionalStack.is(Items::GLASS_PANE) && !mapData->locked) {
    ItemStack result = mapStack;
    result.count = 1;
    ItemComponentData comp =
        result.components ? *result.components : ItemComponentData{};
    comp.setExtra(ComponentId::MapPostProcessing, nbt_util::int32Tag(0));
    openContainer_->stationSlots[2] =
        withItemComponents(std::move(result), std::move(comp));
  } else if (additionalStack.is(Items::MAP)) {
    ItemStack result = mapStack;
    result.count = 2;
    if (result.components &&
        result.components->has(ComponentId::MapPostProcessing)) {
      ItemComponentData comp = *result.components;
      comp.clear(ComponentId::MapPostProcessing);
      result = withItemComponents(std::move(result), std::move(comp));
    }
    openContainer_->stationSlots[2] = std::move(result);
  } else {
    openContainer_->stationSlots[2] = {};
  }
}

void MenuController::updateOpenStationAfterMutation(bool slot0ItemChanged) {
  if (!openContainer_)
    return;
  switch (openContainer_->stationKind) {
  case StationMenuKind::Anvil:
    updateAnvilResult();
    sendAnvilMenuData();
    break;
  case StationMenuKind::Grindstone:
    updateGrindstoneResult();
    break;
  case StationMenuKind::Stonecutter:
    updateStonecutterSlots(slot0ItemChanged);
    break;
  case StationMenuKind::Smithing:
    updateSmithingResult();
    break;
  case StationMenuKind::Loom:
    updateLoomSlots();
    break;
  case StationMenuKind::Cartography:
    updateCartographyResult();
    break;
  default:
    break;
  }
}

bool MenuController::canTakeStationResult(int slotNum) const {
  if (!openContainer_ || slotNum != stationResultSlot(openContainer_->stationKind))
    return false;
  const ItemStack &res =
      openContainer_->stationSlots[static_cast<std::size_t>(slotNum)];
  if (res.empty())
    return false;
  if (openContainer_->stationKind == StationMenuKind::Anvil) {
    const bool creativeMode =
        playerEntity_ ? playerEntity_->creative : (playerMode() == 1);
    const int playerLevels =
        playerEntity_ ? playerEntity_->experienceLevel : 0;
    return (creativeMode || playerLevels >= openContainer_->anvilCost) &&
           openContainer_->anvilCost > 0;
  }
  return true;
}

void MenuController::takeStationResult(MenuClickContext &ctx) {
  if (!openContainer_ || !world_)
    return;
  const Pos pos = openContainer_->pos;
  switch (openContainer_->stationKind) {
  case StationMenuKind::Anvil: {
    if (!ctx.creativeMode && playerEntity_) {
      playerEntity_->giveExperienceLevels(-openContainer_->anvilCost);
      sendExperience();
    }
    if (openContainer_->anvilRepairItemCountCost > 0) {
      ItemStack &addition = openContainer_->stationSlots[1];
      if (!addition.empty() &&
          addition.count > openContainer_->anvilRepairItemCountCost) {
        addition.count -= openContainer_->anvilRepairItemCountCost;
      } else {
        addition = {};
      }
    } else if (!openContainer_->anvilOnlyRenaming) {
      openContainer_->stationSlots[1] = {};
    }
    openContainer_->anvilCost = 0;
    openContainer_->stationSlots[0] = {};
    const BlockState state = world_->getBlock(pos);
    if (!ctx.creativeMode && isAnvilBlock(state) &&
        world_->random.nextFloat() < 0.12f) {
      const auto nextState = damageAnvilState(state);
      if (!nextState) {
        world_->removeBlock(pos, false);
        world_->levelEvent(LevelEvents::SOUND_ANVIL_BROKEN, pos, 0);
      } else {
        world_->setBlock(pos, *nextState, 2);
        world_->levelEvent(LevelEvents::SOUND_ANVIL_USED, pos, 0);
      }
    } else {
      world_->levelEvent(LevelEvents::SOUND_ANVIL_USED, pos, 0);
    }
    updateAnvilResult();
    sendAnvilMenuData();
    break;
  }
  case StationMenuKind::Grindstone: {
    const int xpBase =
        grindstoneExperienceFromItem(openContainer_->stationSlots[0]) +
        grindstoneExperienceFromItem(openContainer_->stationSlots[1]);
    if (xpBase > 0) {
      const int half = (xpBase + 1) / 2;
      const int xp = half + world_->random.nextInt(half);
      ExperienceOrb::award(*world_,
                           Vec3{pos.x + 0.5, pos.y + 0.5, pos.z + 0.5}, xp);
    }
    world_->levelEvent(LevelEvents::SOUND_GRINDSTONE_USED, pos, 0);
    openContainer_->stationSlots[0] = {};
    openContainer_->stationSlots[1] = {};
    updateGrindstoneResult();
    break;
  }
  case StationMenuKind::Stonecutter: {
    ItemStack &inSlot = openContainer_->stationSlots[0];
    bool hadInput = false;
    if (!inSlot.empty()) {
      hadInput = true;
      --inSlot.count;
      if (inSlot.count <= 0)
        inSlot = {};
    }
    const std::int64_t gt = world_->gameTime();
    if (openContainer_->stonecutterLastSoundTime != gt) {
      world_->playSound("minecraft:ui.stonecutter.take_result",
                        SoundSource::Blocks, pos, 1.0f, 1.0f);
      openContainer_->stonecutterLastSoundTime = gt;
    }
    if (hadInput)
      updateStonecutterSlots(inSlot.empty());
    break;
  }
  case StationMenuKind::Smithing: {
    for (int i = 0; i < 3; ++i) {
      ItemStack &s = openContainer_->stationSlots[static_cast<std::size_t>(i)];
      if (!s.empty()) {
        --s.count;
        if (s.count <= 0)
          s = {};
      }
    }
    world_->levelEvent(LevelEvents::SOUND_SMITHING_TABLE_USED, pos, 0);
    updateSmithingResult();
    break;
  }
  case StationMenuKind::Loom: {
    for (int i = 0; i < 2; ++i) {
      ItemStack &s = openContainer_->stationSlots[static_cast<std::size_t>(i)];
      if (!s.empty()) {
        --s.count;
        if (s.count <= 0)
          s = {};
      }
    }
    if (openContainer_->stationSlots[0].empty() ||
        openContainer_->stationSlots[1].empty()) {
      openContainer_->loomSelectedPatternIndex = -1;
    }
    const std::int64_t gt = world_->gameTime();
    if (openContainer_->loomLastSoundTime != gt) {
      world_->playSound("minecraft:ui.loom.take_result", SoundSource::Blocks,
                        pos, 1.0f, 1.0f);
      openContainer_->loomLastSoundTime = gt;
    }
    updateLoomSlots();
    break;
  }
  case StationMenuKind::Cartography: {
    for (int i = 0; i < 2; ++i) {
      ItemStack &s = openContainer_->stationSlots[static_cast<std::size_t>(i)];
      if (!s.empty()) {
        --s.count;
        if (s.count <= 0)
          s = {};
      }
    }
    const std::int64_t gt = world_->gameTime();
    if (openContainer_->cartographyLastSoundTime != gt) {
      world_->playSound("minecraft:ui.cartography_table.take_result",
                        SoundSource::Blocks, pos, 1.0f, 1.0f);
      openContainer_->cartographyLastSoundTime = gt;
    }
    updateCartographyResult();
    break;
  }
  default:
    break;
  }
}

void MenuController::handleStationResultPickup(MenuClickContext &ctx, int buttonNum) {
  const int rSlot = stationResultSlot(ctx.stationKind);
  if (rSlot < 0 || !canTakeStationResult(rSlot))
    return;
  ItemStack preview =
      openContainer_->stationSlots[static_cast<std::size_t>(rSlot)];
  const bool allocatesNewMap =
      ctx.stationKind == StationMenuKind::Cartography && preview.components &&
      preview.components->has(ComponentId::MapPostProcessing);
  const bool canHold =
      carriedItem_.empty() ||
      (!allocatesNewMap && carriedItem_.isSameItemSameComponents(preview) &&
       carriedItem_.count + preview.count <= carriedItem_.maxStackSize());
  if ((buttonNum == 0 || buttonNum == 1) && canHold) {
    finalizeStationResult(*world_, ctx.stationKind, preview);
    if (carriedItem_.empty())
      carriedItem_ = std::move(preview);
    else
      carriedItem_.count += preview.count;
    takeStationResult(ctx);
  }
}

void MenuController::handleStationResultSwap(MenuClickContext &ctx, int invIdx) {
  const int rSlot = stationResultSlot(ctx.stationKind);
  if (rSlot < 0 || !canTakeStationResult(rSlot) || !playerInventory()[invIdx].empty())
    return;
  ItemStack taken =
      openContainer_->stationSlots[static_cast<std::size_t>(rSlot)];
  finalizeStationResult(*world_, ctx.stationKind, taken);
  playerInventory()[invIdx] = std::move(taken);
  takeStationResult(ctx);
}

void MenuController::handleStationResultThrow(MenuClickContext &ctx) {
  const int rSlot = stationResultSlot(ctx.stationKind);
  if (rSlot < 0 || !canTakeStationResult(rSlot) ||
      !world_->isChunkLoaded(chunkCoord(playerPos().x),
                             chunkCoord(playerPos().z))) {
    return;
  }
  ItemStack drop =
      openContainer_->stationSlots[static_cast<std::size_t>(rSlot)];
  if (drop.empty())
    return;
  const ItemStack firstPreview = drop;
  finalizeStationResult(*world_, ctx.stationKind, drop);
  dropFromHand(drop);
  takeStationResult(ctx);
  // AbstractContainerMenu.java:531-541: Ctrl+Q (button 1) repeats on
  // Stonecutter result while output remains the same item/components.
  if (ctx.throwButtonNum != 1 ||
      ctx.stationKind != StationMenuKind::Stonecutter) {
    return;
  }
  constexpr int kMaxThrowBatches = 128;
  for (int iter = 1; iter < kMaxThrowBatches && canTakeStationResult(rSlot);
       ++iter) {
    ItemStack nextDrop =
        openContainer_->stationSlots[static_cast<std::size_t>(rSlot)];
    if (nextDrop.empty() || !nextDrop.isSameItemSameComponents(firstPreview))
      break;
    finalizeStationResult(*world_, ctx.stationKind, nextDrop);
    dropFromHand(nextDrop);
    takeStationResult(ctx);
  }
}

void MenuController::handleStationResultQuickMove(MenuClickContext &ctx) {
  const int rSlot = stationResultSlot(ctx.stationKind);
  if (rSlot < 0)
    return;
  std::optional<ItemStack> expected;
  while (canTakeStationResult(rSlot)) {
    ItemStack preview =
        openContainer_->stationSlots[static_cast<std::size_t>(rSlot)];
    if (preview.empty())
      break;
    if (expected && !preview.isSameItem(*expected))
      break;
    const bool allocatesNewMap =
        ctx.stationKind == StationMenuKind::Cartography && preview.components &&
        preview.components->has(ComponentId::MapPostProcessing);
    if (allocatesNewMap) {
      bool hasEmptySlot = false;
      for (int s = ctx.externalCount; s < ctx.totalSlots; ++s) {
        if (getMenuSlot(ctx, s).empty()) {
          hasEmptySlot = true;
          break;
        }
      }
      if (!hasEmptySlot)
        break;
    } else if (ctx.stationKind == StationMenuKind::Stonecutter) {
      // StonecutterMenu.java:197-233: partial fit (>= 1 item) crafts and drops
      // any leftover remainder of that batch at the player.
      if (spaceForMenuStackInRange(ctx, preview, ctx.externalCount,
                                   ctx.totalSlots) == 0) {
        break;
      }
    } else if (spaceForMenuStackInRange(ctx, preview, ctx.externalCount,
                                        ctx.totalSlots) < preview.count) {
      break;
    }
    if (!expected)
      expected = preview;
    finalizeStationResult(*world_, ctx.stationKind, preview);
    const int beforeCount = preview.count;
    insertMenuRange(ctx, preview, ctx.externalCount, ctx.totalSlots,
                    /*reverse=*/true);
    if (preview.count == beforeCount)
      break;
    takeStationResult(ctx);
    if (!preview.empty()) {
      if (ctx.stationKind == StationMenuKind::Stonecutter) {
        if (world_ && world_->isChunkLoaded(chunkCoord(playerPos().x),
                                            chunkCoord(playerPos().z))) {
          if (playerEntity_)
            playerEntity_->drop(*world_, preview, false, false);
          else
            world_->spawnItemAt(playerPos() + Vec3{0, 1.3, 0}, std::move(preview));
        } else {
          unreturnedOverflowItems_.push_back(std::move(preview));
        }
      } else {
        returnItemToInventory(std::move(preview));
      }
    }
  }
}

} // namespace tuff::net
