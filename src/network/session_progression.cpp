#include "tuff/network/session_progression.hpp"

#include "tuff/core/json.hpp"
#include "tuff/core/tag_registry.hpp"
#include "tuff/world/block/block.hpp"
#include "tuff/world/entity/item/item_entity.hpp"
#include "tuff/world/entity/player.hpp"
#include "tuff/world/entity/projectile/projectile.hpp"
#include "tuff/world/entity/mob/piglin_bartering.hpp"
#include "tuff/world/item/item.hpp"
#include "tuff/world/item/item_tags.hpp"
#include "tuff/world/level/world.hpp"
#include "tuff/world/loot/loot_table_registry.hpp"

#include <algorithm>
#include <cctype>
#include <fstream>
#include <iterator>
#include <limits>
#include <memory>
#include <mutex>
#include <set>
#include <sstream>

#ifdef TUFF_SERVUX
#include <tuff/world/item/recipe_json.hpp>
#endif

namespace tuff::net {
namespace {

std::string normalizeId(std::string_view raw) {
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

std::string sanitizeUuidFilename(std::string_view uuid) {
  std::string out;
  out.reserve(uuid.size());
  for (char c : uuid) {
    if ((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') ||
        (c >= 'A' && c <= 'F') || c == '-') {
      out.push_back(static_cast<char>(
          (c >= 'A' && c <= 'F') ? (c - 'A' + 'a') : c));
    }
  }
  return out;
}

std::string trimAscii(std::string_view sv) {
  std::size_t start = 0;
  while (start < sv.size() &&
         std::isspace(static_cast<unsigned char>(sv[start]))) {
    ++start;
  }
  std::size_t end = sv.size();
  while (end > start &&
         std::isspace(static_cast<unsigned char>(sv[end - 1]))) {
    --end;
  }
  return std::string(sv.substr(start, end - start));
}

bool parseIngredientSpec(JsonVal v, RecipeIngredient &outIng,
                         SlotDisplay &outDisplay,
                         RecipeIngredientWire &outWire) {
  outIng = RecipeIngredient{};
  outDisplay = SlotDisplay::empty();
  outWire = RecipeIngredientWire{};

  if (v.isString()) {
    const std::string_view s = v.asStringView();
    if (s.empty())
      return false;
    if (s.front() == '#') {
      const std::string tagId = normalizeId(s.substr(1));
      outIng.tagIds.push_back(tagId);
      outDisplay = SlotDisplay::itemTag(tagId);
      outWire.tag = tagId;
    } else {
      const std::string itemId = normalizeId(s);
      outIng.itemIds.push_back(itemId);
      outDisplay = SlotDisplay::item(itemId);
      outWire.items.push_back(itemId);
    }
    return true;
  }

  if (v.isArray()) {
    std::vector<SlotDisplay> children;
    for (JsonVal el : v.items()) {
      if (el.isString()) {
        const std::string itemId = normalizeId(el.asStringView());
        if (!itemId.empty()) {
          outIng.itemIds.push_back(itemId);
          outWire.items.push_back(itemId);
          children.push_back(SlotDisplay::item(itemId));
        }
      } else if (el.isObject()) {
        if (JsonVal itemVal = el["item"]; itemVal.isString()) {
          const std::string itemId = normalizeId(itemVal.asStringView());
          outIng.itemIds.push_back(itemId);
          outWire.items.push_back(itemId);
          children.push_back(SlotDisplay::item(itemId));
        } else if (JsonVal tagVal = el["tag"]; tagVal.isString()) {
          const std::string tagId = normalizeId(tagVal.asStringView());
          outIng.tagIds.push_back(tagId);
          children.push_back(SlotDisplay::itemTag(tagId));
        }
      }
    }
    if (children.empty())
      return false;
    if (children.size() == 1) {
      outDisplay = std::move(children.front());
      if (outWire.items.empty() && !outIng.tagIds.empty())
        outWire.tag = outIng.tagIds.front();
    } else {
      outDisplay = SlotDisplay::composite(std::move(children));
    }
    return true;
  }

  if (v.isObject()) {
    if (JsonVal itemVal = v["item"]; itemVal.isString()) {
      const std::string itemId = normalizeId(itemVal.asStringView());
      outIng.itemIds.push_back(itemId);
      outDisplay = SlotDisplay::item(itemId);
      outWire.items.push_back(itemId);
      return true;
    }
    if (JsonVal tagVal = v["tag"]; tagVal.isString()) {
      const std::string tagId = normalizeId(tagVal.asStringView());
      outIng.tagIds.push_back(tagId);
      outDisplay = SlotDisplay::itemTag(tagId);
      outWire.tag = tagId;
      return true;
    }
  }
  return false;
}

bool parseResultDisplay(JsonVal v, SlotDisplay &outDisplay,
                        ItemStack &outStack) {
  outDisplay = SlotDisplay::empty();
  outStack = ItemStack{};
  if (v.isString()) {
    const std::string itemId = normalizeId(v.asStringView());
    if (itemByName(itemId) != nullptr) {
      outStack = itemStack(itemId, 1);
      outDisplay = SlotDisplay::stack(outStack);
    } else {
      outDisplay = SlotDisplay::item(itemId);
    }
    return true;
  }
  if (!v.isObject())
    return false;
  JsonVal idVal = v["id"];
  if (!idVal.isString())
    return false;
  const std::string itemId = normalizeId(idVal.asStringView());
  int count = 1;
  if (JsonVal cntVal = v["count"]; cntVal.isNumber()) {
    count = std::max(1, cntVal.asInt());
  }
  if (itemByName(itemId) != nullptr) {
    outStack = itemStack(itemId, count);
    outDisplay = SlotDisplay::stack(outStack);
  } else {
    outDisplay = SlotDisplay::item(itemId);
  }
  return true;
}

RecipeBookCategoryId categoryFromStrings(std::string_view recipeType,
                                         std::string_view category) {
  if (recipeType == "minecraft:smelting") {
    if (category == "food")
      return RecipeBookCategoryId::FurnaceFood;
    if (category == "blocks")
      return RecipeBookCategoryId::FurnaceBlocks;
    return RecipeBookCategoryId::FurnaceMisc;
  }
  if (recipeType == "minecraft:blasting") {
    if (category == "blocks")
      return RecipeBookCategoryId::BlastFurnaceBlocks;
    return RecipeBookCategoryId::BlastFurnaceMisc;
  }
  if (recipeType == "minecraft:smoking")
    return RecipeBookCategoryId::SmokerFood;
  if (recipeType == "minecraft:campfire_cooking")
    return RecipeBookCategoryId::Campfire;
  if (recipeType == "minecraft:stonecutting")
    return RecipeBookCategoryId::Stonecutter;
  if (recipeType == "minecraft:smithing_transform" ||
      recipeType == "minecraft:smithing_trim") {
    return RecipeBookCategoryId::Smithing;
  }
  if (category == "building")
    return RecipeBookCategoryId::CraftingBuildingBlocks;
  if (category == "redstone")
    return RecipeBookCategoryId::CraftingRedstone;
  if (category == "equipment")
    return RecipeBookCategoryId::CraftingEquipment;
  return RecipeBookCategoryId::CraftingMisc;
}

// Inventory.isUsableForCrafting: only automatic inventory selection is
// restricted. Manual crafting still accepts named, damaged or enchanted items.
bool usableForRecipeBook(const ItemStack &stack) {
  if (stack.empty() || stack.isDamaged() ||
      itemHasComponent(stack, "minecraft:custom_name"))
    return false;
  const auto *ench = stack.components
                         ? stack.components->get<ComponentId::Enchantments>()
                         : nullptr;
  return !ench || ench->empty() ||
         !itemHasComponent(stack, "minecraft:enchantments");
}

bool ingredientMatchesWithTags(const RecipeIngredient &ing,
                               const ItemStack &stack,
                               const WorldTagBundle &tags) {
  if (stack.empty())
    return false;
  const std::string id = normalizeId(stack.id());
  for (const auto &item : ing.itemIds) {
    if (item == id)
      return true;
  }
  for (const auto &tag : ing.tagIds) {
    if (const auto res = tags.items.containsByName(tag, id);
        res.has_value() && *res) {
      return true;
    }
    if (const auto res = itemHasTag(stack.id(), tag);
        res.has_value() && *res) {
      return true;
    }
  }
  return false;
}

ItemStack returnStackToInventory(std::array<ItemStack, 41> &inv,
                                 ItemStack stack) {
  if (stack.empty())
    return {};
  const int maxStack = stack.maxStackSize();
  for (int i = 0; i < 36 && !stack.empty(); ++i) {
    if (!inv[static_cast<std::size_t>(i)].empty() &&
        inv[static_cast<std::size_t>(i)].isSameItemSameComponents(stack) &&
        inv[static_cast<std::size_t>(i)].count < maxStack) {
      const int add = std::min(
          stack.count, maxStack - inv[static_cast<std::size_t>(i)].count);
      inv[static_cast<std::size_t>(i)].count += add;
      stack.count -= add;
    }
  }
  for (int i = 0; i < 36 && !stack.empty(); ++i) {
    if (inv[static_cast<std::size_t>(i)].empty()) {
      const int put = std::min(stack.count, maxStack);
      inv[static_cast<std::size_t>(i)] = stack;
      inv[static_cast<std::size_t>(i)].count = put;
      stack.count -= put;
    }
  }
  if (stack.count <= 0)
    return {};
  return stack;
}

struct TrackedPlayerContext {
  std::string dimension = "minecraft:overworld";
  double x = 0.0;
  double y = 0.0;
  double z = 0.0;
  std::vector<std::string> activeEffects;
};

struct TrackedPlayerContextTable {
  std::mutex mutex;
  phmap::flat_hash_map<const SessionProgression *,
                       std::shared_ptr<TrackedPlayerContext>>
      entries;
};

TrackedPlayerContextTable &trackedPlayerContexts() {
  static TrackedPlayerContextTable *table = new TrackedPlayerContextTable();
  return *table;
}

struct TrackedPlayerContextGuard {
  const SessionProgression *owner = nullptr;
  std::shared_ptr<TrackedPlayerContext> state;
  ~TrackedPlayerContextGuard() {
    if (!owner || !state)
      return;
    auto &table = trackedPlayerContexts();
    std::lock_guard<std::mutex> lock(table.mutex);
    auto it = table.entries.find(owner);
    if (it != table.entries.end() && it->second == state)
      table.entries.erase(it);
  }
};

std::shared_ptr<TrackedPlayerContextGuard>
ensureTrackedContextGuard(const SessionProgression *owner, bool resetValues) {
  auto &table = trackedPlayerContexts();
  std::shared_ptr<TrackedPlayerContext> state;
  {
    std::lock_guard<std::mutex> lock(table.mutex);
    auto it = table.entries.find(owner);
    if (resetValues || it == table.entries.end() || !it->second) {
      state = std::make_shared<TrackedPlayerContext>();
      table.entries[owner] = state;
    } else {
      state = it->second;
    }
  }
  return std::make_shared<TrackedPlayerContextGuard>(
      TrackedPlayerContextGuard{owner, std::move(state)});
}

void updateTrackedDimension(const SessionProgression *owner,
                            std::string_view dim) {
  if (dim.empty())
    return;
  const std::string norm = normalizeId(dim);
  if (norm.empty())
    return;
  auto &table = trackedPlayerContexts();
  std::lock_guard<std::mutex> lock(table.mutex);
  auto &slot = table.entries[owner];
  if (!slot)
    slot = std::make_shared<TrackedPlayerContext>();
  slot->dimension = norm;
}

void updateTrackedPosition(const SessionProgression *owner, double x, double y,
                           double z) {
  auto &table = trackedPlayerContexts();
  std::lock_guard<std::mutex> lock(table.mutex);
  auto &slot = table.entries[owner];
  if (!slot)
    slot = std::make_shared<TrackedPlayerContext>();
  slot->x = x;
  slot->y = y;
  slot->z = z;
}

void updateTrackedFromPlayer(const SessionProgression *owner,
                             const ServerPlayer &player,
                             const World *world = nullptr) {
  std::vector<std::string> effects;
  effects.reserve(player.activeEffects().size());
  for (const auto &[id, _] : player.activeEffects()) {
    effects.emplace_back(mobEffectDef(id).name);
  }
  std::string dim;
  if (world != nullptr && !world->dimensionId().empty())
    dim = normalizeId(world->dimensionId());
  auto &table = trackedPlayerContexts();
  std::lock_guard<std::mutex> lock(table.mutex);
  auto &slot = table.entries[owner];
  if (!slot)
    slot = std::make_shared<TrackedPlayerContext>();
  slot->x = player.position.x;
  slot->y = player.position.y;
  slot->z = player.position.z;
  slot->activeEffects = std::move(effects);
  if (!dim.empty())
    slot->dimension = std::move(dim);
}

void applyTrackedContext(const SessionProgression *owner, TriggerContext &ctx) {
  auto &table = trackedPlayerContexts();
  std::lock_guard<std::mutex> lock(table.mutex);
  auto it = table.entries.find(owner);
  if (it == table.entries.end() || !it->second)
    return;
  const TrackedPlayerContext &state = *it->second;
  ctx.dimension = state.dimension;
  ctx.x = state.x;
  ctx.y = state.y;
  ctx.z = state.z;
  ctx.activeEffects = state.activeEffects;
}

std::filesystem::path resolveRecipeDirectoryWithFallback() {
  return discoverDefaultRecipeDirectory();
}

} // namespace

// ---------------------------------------------------------------------------
// RecipeDisplayCatalog
// ---------------------------------------------------------------------------

void RecipeDisplayCatalog::clear() {
  entries_.clear();
  byId_.clear();
  byDisplayId_.clear();
}

bool RecipeDisplayCatalog::loadSingleJson(std::string_view recipeId,
                                          std::string_view jsonText,
                                          std::string *outError) {
  std::string err;
  JsonDoc doc = JsonDoc::parse(jsonText, &err);
  if (!doc || !doc.root().isObject()) {
    if (outError)
      *outError = err.empty() ? "recipe JSON must be an object" : err;
    return false;
  }
  JsonVal obj = doc.root();
  JsonVal typeVal = obj["type"];
  if (!typeVal.isString()) {
    if (outError)
      *outError = "missing recipe type";
    return false;
  }
  const std::string type = normalizeId(typeVal.asStringView());
  std::string category;
  if (JsonVal catVal = obj["category"]; catVal.isString()) {
    category = catVal.asString();
  }

  RecipeDisplayCatalogEntry entry;
  entry.recipeId = normalizeId(recipeId);
  entry.displayEntry.category = categoryFromStrings(type, category);
  if (JsonVal grpVal = obj["group"]; grpVal.isString()) {
    entry.groupName = grpVal.asString();
  }
  if (JsonVal notifVal = obj["show_notification"]; notifVal.isBool()) {
    entry.showNotification = notifVal.asBool();
  }

  std::vector<RecipeIngredientWire> requirements;
  auto &disp = entry.displayEntry.display;

  if (type == "minecraft:crafting_shaped") {
    JsonVal patVal = obj["pattern"];
    JsonVal keyVal = obj["key"];
    JsonVal resVal = obj["result"];
    if (!patVal.isArray() || !keyVal.isObject() || !resVal) {
      if (outError)
        *outError = "invalid crafting_shaped recipe";
      return false;
    }
    if (patVal.empty() || patVal.size() > 3) {
      if (outError)
        *outError = "invalid shaped pattern height";
      return false;
    }
    int width = 0;
    std::vector<std::string> rows;
    for (JsonVal rowVal : patVal.items()) {
      if (!rowVal.isString())
        return false;
      rows.push_back(rowVal.asString());
      width = std::max(width, static_cast<int>(rows.back().size()));
    }
    const int height = static_cast<int>(rows.size());
    if (width <= 0 || width > 3)
      return false;

    entry.isCrafting = true;
    entry.isShaped = true;
    entry.shapedWidth = width;
    entry.shapedHeight = height;
    entry.shapedSlots.resize(static_cast<std::size_t>(width * height));

    disp.kind = RecipeDisplayKind::CraftingShaped;
    disp.width = width;
    disp.height = height;
    disp.ingredients.resize(static_cast<std::size_t>(width * height),
                            SlotDisplay::empty());
    disp.craftingStation = SlotDisplay::item("minecraft:crafting_table");
    if (!parseResultDisplay(resVal, disp.result, entry.resultStack))
      return false;

    for (int y = 0; y < height; ++y) {
      const std::string &row = rows[static_cast<std::size_t>(y)];
      for (int x = 0; x < width; ++x) {
        const char ch =
            (x < static_cast<int>(row.size())) ? row[static_cast<std::size_t>(x)]
                                               : ' ';
        const std::size_t idx = static_cast<std::size_t>(y * width + x);
        if (ch == ' ')
          continue;
        JsonVal kVal = keyVal[std::string_view(&ch, 1)];
        if (!kVal)
          return false;
        RecipeIngredient ing;
        SlotDisplay sdisp;
        RecipeIngredientWire wire;
        if (!parseIngredientSpec(kVal, ing, sdisp, wire))
          return false;
        entry.shapedSlots[idx] = std::move(ing);
        disp.ingredients[idx] = std::move(sdisp);
        requirements.push_back(std::move(wire));
      }
    }
    entry.displayEntry.craftingRequirements = std::move(requirements);
  } else if (type == "minecraft:crafting_shapeless") {
    JsonVal ingVal = obj["ingredients"];
    JsonVal resVal = obj["result"];
    if (!ingVal.isArray() || !resVal) {
      return false;
    }
    entry.isCrafting = true;
    entry.isShaped = false;
    disp.kind = RecipeDisplayKind::CraftingShapeless;
    disp.craftingStation = SlotDisplay::item("minecraft:crafting_table");
    if (!parseResultDisplay(resVal, disp.result, entry.resultStack))
      return false;

    for (JsonVal el : ingVal.items()) {
      RecipeIngredient ing;
      SlotDisplay sdisp;
      RecipeIngredientWire wire;
      if (!parseIngredientSpec(el, ing, sdisp, wire))
        return false;
      entry.shapelessIngredients.push_back(std::move(ing));
      disp.ingredients.push_back(std::move(sdisp));
      requirements.push_back(std::move(wire));
    }
    entry.displayEntry.craftingRequirements = std::move(requirements);
  } else if (type == "minecraft:crafting_transmute") {
    JsonVal inVal = obj["input"];
    JsonVal matVal = obj["material"];
    JsonVal resVal = obj["result"];
    if (!inVal || !matVal || !resVal)
      return false;
    entry.isCrafting = true;
    entry.isShaped = false;
    disp.kind = RecipeDisplayKind::CraftingShapeless;
    disp.craftingStation = SlotDisplay::item("minecraft:crafting_table");
    if (!parseResultDisplay(resVal, disp.result, entry.resultStack))
      return false;
    for (JsonVal src : {inVal, matVal}) {
      RecipeIngredient ing;
      SlotDisplay sdisp;
      RecipeIngredientWire wire;
      if (!parseIngredientSpec(src, ing, sdisp, wire))
        return false;
      entry.shapelessIngredients.push_back(std::move(ing));
      disp.ingredients.push_back(std::move(sdisp));
      requirements.push_back(std::move(wire));
    }
    entry.displayEntry.craftingRequirements = std::move(requirements);
  } else if (type == "minecraft:crafting_imbue") {
    JsonVal srcVal = obj["source"];
    JsonVal matVal = obj["material"];
    JsonVal resVal = obj["result"];
    if (!srcVal || !matVal || !resVal)
      return false;
    RecipeIngredient srcIng, matIng;
    SlotDisplay srcDisp, matDisp;
    RecipeIngredientWire srcWire, matWire;
    if (!parseIngredientSpec(srcVal, srcIng, srcDisp, srcWire) ||
        !parseIngredientSpec(matVal, matIng, matDisp, matWire)) {
      return false;
    }
    entry.isCrafting = true;
    entry.isShaped = true;
    entry.shapedWidth = 3;
    entry.shapedHeight = 3;
    entry.shapedSlots.resize(9);
    disp.kind = RecipeDisplayKind::CraftingShaped;
    disp.width = 3;
    disp.height = 3;
    disp.craftingStation = SlotDisplay::item("minecraft:crafting_table");
    if (!parseResultDisplay(resVal, disp.result, entry.resultStack))
      return false;
    for (int i = 0; i < 9; ++i) {
      if (i == 4) {
        entry.shapedSlots[i] = srcIng;
        disp.ingredients.push_back(srcDisp);
        requirements.push_back(srcWire);
      } else {
        entry.shapedSlots[i] = matIng;
        disp.ingredients.push_back(matDisp);
        requirements.push_back(matWire);
      }
    }
    entry.displayEntry.craftingRequirements = std::move(requirements);
  } else if (type == "minecraft:smelting" || type == "minecraft:blasting" ||
             type == "minecraft:smoking" ||
             type == "minecraft:campfire_cooking") {
    JsonVal ingVal = obj["ingredient"];
    JsonVal resVal = obj["result"];
    if (!ingVal || !resVal)
      return false;
    RecipeIngredient ing;
    RecipeIngredientWire wire;
    if (!parseIngredientSpec(ingVal, ing, disp.input, wire))
      return false;
    if (!parseResultDisplay(resVal, disp.result, entry.resultStack))
      return false;
    disp.kind = RecipeDisplayKind::Furnace;
    disp.fuel = SlotDisplay::anyFuel();
    if (type == "minecraft:blasting") {
      disp.craftingStation = SlotDisplay::item("minecraft:blast_furnace");
      disp.duration = 100;
    } else if (type == "minecraft:smoking") {
      disp.craftingStation = SlotDisplay::item("minecraft:smoker");
      disp.duration = 100;
    } else if (type == "minecraft:campfire_cooking") {
      disp.craftingStation = SlotDisplay::item("minecraft:campfire");
      disp.duration = 600;
    } else {
      disp.craftingStation = SlotDisplay::item("minecraft:furnace");
      disp.duration = 200;
    }
    if (JsonVal timeVal = obj["cookingtime"]; timeVal.isNumber()) {
      disp.duration = std::max(1, timeVal.asInt());
    }
    if (JsonVal expVal = obj["experience"]; expVal.isNumber()) {
      disp.experience = static_cast<float>(expVal.asDouble());
    }
    requirements.push_back(std::move(wire));
    entry.displayEntry.craftingRequirements = std::move(requirements);
  } else if (type == "minecraft:stonecutting") {
    JsonVal ingVal = obj["ingredient"];
    JsonVal resVal = obj["result"];
    if (!ingVal || !resVal)
      return false;
    RecipeIngredient ing;
    RecipeIngredientWire wire;
    if (!parseIngredientSpec(ingVal, ing, disp.input, wire))
      return false;
    if (!parseResultDisplay(resVal, disp.result, entry.resultStack))
      return false;
    disp.kind = RecipeDisplayKind::Stonecutter;
    disp.craftingStation = SlotDisplay::item("minecraft:stonecutter");
    requirements.push_back(std::move(wire));
    entry.displayEntry.craftingRequirements = std::move(requirements);
  } else if (type == "minecraft:smithing_transform" ||
             type == "minecraft:smithing_trim") {
    JsonVal baseVal = obj["base"];
    if (!baseVal)
      return false;
    RecipeIngredient baseIng;
    RecipeIngredientWire baseWire;
    if (!parseIngredientSpec(baseVal, baseIng, disp.baseSlot, baseWire))
      return false;
    requirements.push_back(std::move(baseWire));

    if (JsonVal tmplVal = obj["template"]; tmplVal) {
      RecipeIngredient tmplIng;
      RecipeIngredientWire tmplWire;
      if (parseIngredientSpec(tmplVal, tmplIng, disp.templateSlot, tmplWire)) {
        requirements.push_back(std::move(tmplWire));
      }
    }
    if (JsonVal addVal = obj["addition"]; addVal) {
      RecipeIngredient addIng;
      RecipeIngredientWire addWire;
      if (parseIngredientSpec(addVal, addIng, disp.additionSlot, addWire)) {
        requirements.push_back(std::move(addWire));
      }
    }
    if (JsonVal resVal = obj["result"]; resVal) {
      (void)parseResultDisplay(resVal, disp.result, entry.resultStack);
    } else {
      disp.result = disp.baseSlot;
    }
    disp.kind = RecipeDisplayKind::Smithing;
    disp.craftingStation = SlotDisplay::item("minecraft:smithing_table");
    entry.displayEntry.craftingRequirements = std::move(requirements);
  } else if (type == "minecraft:crafting_dye") {
    // Matches Java 26.1 DyeRecipe extends NormalCraftingRecipe (isSpecial == false,
    // DyeRecipe.java:20,133-148; VanillaRecipeProvider.java:2244-2249):
    // leather/wolf armor dyeing is unlockable in the recipe book under limited_crafting.
    JsonVal targetVal = obj["target"];
    JsonVal dyeVal = obj["dye"];
    JsonVal resVal = obj["result"];
    if (!targetVal || !dyeVal || !resVal)
      return false;
    entry.isCrafting = true;
    entry.isShaped = false;
    disp.kind = RecipeDisplayKind::CraftingShapeless;
    disp.craftingStation = SlotDisplay::item("minecraft:crafting_table");
    if (!parseResultDisplay(resVal, disp.result, entry.resultStack))
      return false;
    for (JsonVal src : {targetVal, dyeVal}) {
      RecipeIngredient ing;
      SlotDisplay sdisp;
      RecipeIngredientWire wire;
      if (!parseIngredientSpec(src, ing, sdisp, wire))
        return false;
      entry.shapelessIngredients.push_back(std::move(ing));
      disp.ingredients.push_back(std::move(sdisp));
      requirements.push_back(std::move(wire));
    }
    entry.displayEntry.craftingRequirements = std::move(requirements);
  } else {
    // crafting_special_* / crafting_decorated_pot (extend CustomRecipe -> isSpecial() == true)
    entry.isSpecial = true;
    disp.kind = RecipeDisplayKind::CraftingShapeless;
    disp.result = SlotDisplay::empty();
    disp.craftingStation = SlotDisplay::item("minecraft:crafting_table");
  }

#ifdef TUFF_SERVUX
  if (auto tag = recipeJsonToNbt(obj))
    entry.servuxRecipe = std::move(*tag);
#endif
  addCustomEntry(std::move(entry));
  return true;
}

void RecipeDisplayCatalog::addCustomEntry(RecipeDisplayCatalogEntry entry) {
  entry.recipeId = normalizeId(entry.recipeId);
  if (entry.recipeId.empty())
    return;
  if (auto it = byId_.find(entry.recipeId); it != byId_.end()) {
    entries_[it->second] = std::move(entry);
  } else {
    byId_.emplace(entry.recipeId, entries_.size());
    entries_.push_back(std::move(entry));
  }
}

void RecipeDisplayCatalog::finalize() {
  std::sort(entries_.begin(), entries_.end(),
            [](const RecipeDisplayCatalogEntry &a,
               const RecipeDisplayCatalogEntry &b) {
              return a.recipeId < b.recipeId;
            });
  byId_.clear();
  byDisplayId_.clear();
  byDisplayId_.resize(entries_.size());

  phmap::flat_hash_map<std::string, std::int32_t> groupIds;
  std::int32_t nextGroupId = 0;

  for (std::size_t i = 0; i < entries_.size(); ++i) {
    auto &e = entries_[i];
    e.displayEntry.id = static_cast<std::int32_t>(i);
    if (!e.groupName.empty()) {
      auto [git, inserted] = groupIds.emplace(e.groupName, nextGroupId);
      if (inserted)
        ++nextGroupId;
      e.displayEntry.group = git->second;
    } else {
      e.displayEntry.group.reset();
    }
    byId_[e.recipeId] = i;
    byDisplayId_[i] = i;
  }
}

bool RecipeDisplayCatalog::loadDirectory(const std::filesystem::path &dir) {
  std::error_code ec;
  if (!std::filesystem::is_directory(dir, ec))
    return false;
  std::vector<std::filesystem::path> files;
  for (const auto &entry :
       std::filesystem::recursive_directory_iterator(dir, ec)) {
    if (ec)
      break;
    if (entry.is_regular_file() && entry.path().extension() == ".json")
      files.push_back(entry.path());
  }
  std::sort(files.begin(), files.end());
  bool allOk = true;
  for (const auto &path : files) {
    std::ifstream ifs(path, std::ios::binary);
    if (!ifs) {
      allOk = false;
      continue;
    }
    std::string content((std::istreambuf_iterator<char>(ifs)),
                        std::istreambuf_iterator<char>());
    auto rel = std::filesystem::relative(path, dir, ec);
    if (ec) {
      allOk = false;
      continue;
    }
    rel.replace_extension();
    const std::string id = "minecraft:" + rel.generic_string();
    std::string err;
    if (!loadSingleJson(id, content, &err))
      allOk = false;
  }
  finalize();
  return allOk;
}

bool RecipeDisplayCatalog::loadDatapackDirectory(
    const std::filesystem::path &packRoot) {
  std::error_code statEc;
  std::filesystem::path dataDir = packRoot;
  if (std::filesystem::is_directory(packRoot / "data", statEc))
    dataDir = packRoot / "data";
  if (!std::filesystem::is_directory(dataDir, statEc))
    return true;

  bool allOk = true;
  std::error_code dirEc;
  for (const auto &nsEntry :
       std::filesystem::directory_iterator(dataDir, dirEc)) {
    if (dirEc)
      break;
    if (!nsEntry.is_directory())
      continue;
    const std::string ns = nsEntry.path().filename().string();
    for (std::string_view folder : {"recipe", "recipes"}) {
      const auto recDir = nsEntry.path() / folder;
      if (!std::filesystem::is_directory(recDir, statEc))
        continue;
      std::error_code recEc;
      for (const auto &fileEntry :
           std::filesystem::recursive_directory_iterator(recDir, recEc)) {
        if (recEc)
          break;
        if (!fileEntry.is_regular_file() ||
            fileEntry.path().extension() != ".json") {
          continue;
        }
        std::error_code relEc;
        auto rel = std::filesystem::relative(fileEntry.path(), recDir, relEc);
        if (relEc)
          continue;
        rel.replace_extension();
        const std::string id = ns + ":" + rel.generic_string();
        std::ifstream ifs(fileEntry.path(), std::ios::binary);
        if (!ifs) {
          allOk = false;
          continue;
        }
        std::string content((std::istreambuf_iterator<char>(ifs)),
                            std::istreambuf_iterator<char>());
        std::string err;
        if (!loadSingleJson(id, content, &err))
          allOk = false;
      }
    }
  }
  finalize();
  return allOk;
}

const RecipeDisplayCatalogEntry *
RecipeDisplayCatalog::findById(std::string_view recipeId) const {
  const std::string norm = normalizeId(recipeId);
  const auto it = byId_.find(norm);
  if (it == byId_.end())
    return nullptr;
  return &entries_[it->second];
}

const RecipeDisplayCatalogEntry *
RecipeDisplayCatalog::findByDisplayId(std::int32_t displayId) const {
  if (displayId < 0 ||
      static_cast<std::size_t>(displayId) >= byDisplayId_.size()) {
    return nullptr;
  }
  return &entries_[byDisplayId_[static_cast<std::size_t>(displayId)]];
}

std::vector<std::string> RecipeDisplayCatalog::allUnlockableRecipeIds() const {
  std::vector<std::string> out;
  out.reserve(entries_.size());
  for (const auto &e : entries_) {
    if (!e.isSpecial)
      out.push_back(e.recipeId);
  }
  return out;
}

const RecipeDisplayCatalog &RecipeDisplayCatalog::defaultCatalog() {
  static const RecipeDisplayCatalog *instance = []() {
    auto *cat = new RecipeDisplayCatalog();
    (void)cat->loadDirectory(resolveRecipeDirectoryWithFallback());
    return cat;
  }();
  return *instance;
}

// ---------------------------------------------------------------------------
// SessionProgression
// ---------------------------------------------------------------------------

SessionProgression::SessionProgression()
    : recipeCatalog_(&RecipeDisplayCatalog::defaultCatalog()) {
  (void)ensureTrackedContextGuard(this, /*resetValues=*/true);
  bindCallbacks();
}

SessionProgression::SessionProgression(const AdvancementRegistry &registry,
                                       const RecipeDisplayCatalog *recipes)
    : advancementRegistry_(&registry),
      recipeCatalog_(recipes ? recipes
                             : &RecipeDisplayCatalog::defaultCatalog()) {
  (void)ensureTrackedContextGuard(this, /*resetValues=*/true);
  bindCallbacks();
}

SessionProgression::SessionProgression(const AdvancementRegistry *registry,
                                       const RecipeDisplayCatalog *recipes)
    : advancementRegistry_(registry),
      recipeCatalog_(recipes ? recipes
                             : &RecipeDisplayCatalog::defaultCatalog()) {
  (void)ensureTrackedContextGuard(this, /*resetValues=*/true);
  bindCallbacks();
}

void SessionProgression::bindCallbacks() {
  auto lifetimeGuard = ensureTrackedContextGuard(this, /*resetValues=*/false);
  advancements_.setRewardCallback(
      [this, lifetimeGuard = std::move(lifetimeGuard)](
          const tuff::adv::AdvancementDefinition &def) {
        if (def.rewards.experience > 0)
          pendingRewardXp_ += def.rewards.experience;
        if (!def.rewards.recipes.empty()) {
          (void)awardRecipes(def.rewards.recipes, /*queueForDirtyFlush=*/true);
        }
        if (!def.rewards.loot.empty()) {
          for (const auto &lt : def.rewards.loot)
            pendingRewardLoot_.push_back(lt);
        }
        if (def.rewards.function && !def.rewards.function->empty())
          pendingRewardFunctions_.push_back(*def.rewards.function);
      });
  advancements_.setAnnounceCallback(
      [this](const tuff::adv::AdvancementDefinition &def) {
        pendingAnnouncements_.push_back(def);
      });
}

void SessionProgression::resetForSession() {
  advancements_.reset();
  stats_.clear();
  recipeBook_.clear();
  selectedAdvancementTab_.reset();
  tabDirty_ = false;
  pendingAddedRecipes_.clear();
  pendingRemovedDisplayIds_.clear();
  pendingRewardXp_ = 0;
  pendingRewardFunctions_.clear();
  pendingRewardLoot_.clear();
  pendingAnnouncements_.clear();
  lastPlacedGrid_.fill(ItemStack{});
  lastPlacedOutput_ = ItemStack{};
  lastPlacedGridWidth_ = 0;
  lastPlacedGridHeight_ = 0;
  tickCounter_ = 0;
  (void)ensureTrackedContextGuard(this, /*resetValues=*/true);
  bindCallbacks();
}

void SessionProgression::loadForPlayer(const std::filesystem::path &worldDir,
                                       std::string_view uuidStr,
                                       const nbt::Tag *playerDataRoot) {
  resetForSession();
  const std::string cleanUuid = sanitizeUuidFilename(uuidStr);

  if (!worldDir.empty() && !cleanUuid.empty()) {
    if (advancementRegistry_ != nullptr) {
      const auto advPath =
          PlayerAdvancements::advancementFilePath(worldDir, cleanUuid);
      (void)advancements_.loadFromFile(advPath, *advancementRegistry_);
      advancements_.markAllDirty(*advancementRegistry_);
    }
    const auto statsPath =
        ServerStatsCounter::statsFilePath(worldDir, cleanUuid);
    (void)stats_.loadFromFile(statsPath);
  }

  const auto &catalog = recipeCatalog();
  const ServerRecipeBook::RecipeValidator validator =
      catalog.empty() ? ServerRecipeBook::RecipeValidator{}
                      : ServerRecipeBook::RecipeValidator{
                            [&catalog](std::string_view id) {
                              const auto *entry = catalog.findById(id);
                              return entry != nullptr && !entry->isSpecial;
                            }};

  if (playerDataRoot && playerDataRoot->isCompound()) {
    if (const nbt::Tag *dimTag = playerDataRoot->get("Dimension");
        dimTag && dimTag->isString() && !dimTag->asStringView().empty()) {
      updateTrackedDimension(this, dimTag->asStringView());
    }
    if (const nbt::Tag *posTag = playerDataRoot->get("Pos");
        posTag && posTag->isList() && posTag->asList().size() >= 3) {
      const auto &pl = posTag->asList();
      if (pl[0].isNumeric() && pl[1].isNumeric() && pl[2].isNumeric()) {
        auto toDouble = [](const nbt::Tag &t) noexcept {
          return t.isInteger() ? static_cast<double>(t.asNumber()) : t.asReal();
        };
        updateTrackedPosition(this, toDouble(pl[0]), toDouble(pl[1]),
                              toDouble(pl[2]));
      }
    }
    if (const nbt::Tag *rb =
            playerDataRoot->get(ServerRecipeBook::kPlayerDataTag);
        rb && rb->isCompound()) {
      recipeBook_.loadNbt(*rb, validator);
    } else if (playerDataRoot->get("recipes") != nullptr ||
               playerDataRoot->get("isGuiOpen") != nullptr) {
      recipeBook_.loadNbt(*playerDataRoot, validator);
    }
  }

  // Re-bind callbacks after loadFromFile (loadJson does not clear callbacks,
  // but re-binding ensures deterministic state without triggering rewards on load).
  pendingAddedRecipes_.clear();
  pendingRemovedDisplayIds_.clear();
  pendingRewardXp_ = 0;
  pendingRewardFunctions_.clear();
  pendingRewardLoot_.clear();
  pendingAnnouncements_.clear();
  bindCallbacks();
}

void SessionProgression::saveForPlayer(const std::filesystem::path &worldDir,
                                       std::string_view uuidStr) const {
  if (worldDir.empty())
    return;
  const std::string cleanUuid = sanitizeUuidFilename(uuidStr);
  if (cleanUuid.empty())
    return;
  advancements_.saveToFile(
      PlayerAdvancements::advancementFilePath(worldDir, cleanUuid));
  stats_.saveToFile(
      ServerStatsCounter::statsFilePath(worldDir, cleanUuid));
}

nbt::Tag SessionProgression::saveRecipeBookNbt() const {
  return recipeBook_.saveNbt();
}

std::vector<Bytes>
SessionProgression::buildInitialSyncFrames(const ProtocolData &protocol,
                                           bool showAdvancements) {
  std::vector<Bytes> frames;

  if (advancementRegistry_ != nullptr) {
    advancements_.markAllDirty(*advancementRegistry_);
    const AdvancementSyncUpdate update =
        advancements_.consumeDirtyUpdate(*advancementRegistry_);
    frames.push_back(encodeUpdateAdvancements(protocol, update,
                                              *advancementRegistry_,
                                              showAdvancements));
  }

  frames.push_back(encodeRecipeBookSettings(protocol, recipeBook_));

  const auto &catalog = recipeCatalog();
  std::vector<RecipeDisplayEntry> knownEntries;
  knownEntries.reserve(recipeBook_.knownRecipes().size());
  for (const auto &recipeId : recipeBook_.knownRecipes()) {
    if (const auto *catEntry = catalog.findById(recipeId)) {
      if (catEntry->isSpecial)
        continue;
      RecipeDisplayEntry wireEntry = catEntry->displayEntry;
      wireEntry.notification = false;
      wireEntry.highlight = recipeBook_.isHighlighted(recipeId);
      knownEntries.push_back(std::move(wireEntry));
    }
  }
  frames.push_back(encodeRecipeBookAdd(protocol, knownEntries, /*replace=*/true));
  pendingAddedRecipes_.clear();
  pendingRemovedDisplayIds_.clear();
  return frames;
}

std::vector<Bytes>
SessionProgression::flushDirtyFrames(const ProtocolData &protocol,
                                     bool showAdvancements) {
  std::vector<Bytes> frames;

  if (advancementRegistry_ != nullptr) {
    const AdvancementSyncUpdate update =
        advancements_.consumeDirtyUpdate(*advancementRegistry_);
    if (!update.empty()) {
      frames.push_back(encodeUpdateAdvancements(protocol, update,
                                                *advancementRegistry_,
                                                showAdvancements));
    }
  }

  if (tabDirty_) {
    frames.push_back(
        encodeSelectAdvancementsTab(protocol, selectedAdvancementTab_));
    tabDirty_ = false;
  }

  if (!pendingAddedRecipes_.empty()) {
    const auto &catalog = recipeCatalog();
    std::vector<RecipeDisplayEntry> entries;
    for (const auto &rid : pendingAddedRecipes_) {
      if (const auto *catEntry = catalog.findById(rid)) {
        if (catEntry->isSpecial)
          continue;
        RecipeDisplayEntry wireEntry = catEntry->displayEntry;
        wireEntry.notification = catEntry->showNotification;
        wireEntry.highlight = recipeBook_.isHighlighted(rid);
        entries.push_back(std::move(wireEntry));
      }
    }
    pendingAddedRecipes_.clear();
    if (!entries.empty())
      frames.push_back(encodeRecipeBookAdd(protocol, entries, /*replace=*/false));
  }

  if (!pendingRemovedDisplayIds_.empty()) {
    frames.push_back(
        encodeRecipeBookRemove(protocol, pendingRemovedDisplayIds_));
    pendingRemovedDisplayIds_.clear();
  }

  return frames;
}

Bytes SessionProgression::buildStatsResponseFrame(
    const ProtocolData &protocol) {
  const auto all = stats_.allStats();
  std::vector<StatEntry> encodable;
  encodable.reserve(all.size());
  for (const auto &entry : all) {
    if (canEncodeStatEntry(protocol, entry))
      encodable.push_back(entry);
  }
  stats_.clearDirty();
  return encodeAwardStats(protocol, encodable);
}

std::vector<Bytes>
SessionProgression::handleRecipeBookChangeSettings(const ProtocolData &protocol,
                                                   Reader &in) {
  const RecipeBookChangeSettingsPacket pkt = decodeRecipeBookChangeSettings(in);
  if (!in.empty())
    throw ProtocolError("trailing bytes in recipe_book_change_settings");
  return handleRecipeBookChangeSettings(protocol, pkt);
}

std::vector<Bytes>
SessionProgression::handleRecipeBookChangeSettings(const ProtocolData &protocol,
                                                   const RecipeBookChangeSettingsPacket &pkt) {
  (void)protocol;
  recipeBook_.setBookSetting(pkt.bookType, pkt.open, pkt.filtering);
  return {};
}

void SessionProgression::handleRecipeBookSeenRecipe(Reader &in) {
  const RecipeBookSeenRecipePacket pkt = decodeRecipeBookSeenRecipe(in);
  if (!in.empty())
    throw ProtocolError("trailing bytes in recipe_book_seen_recipe");
  handleRecipeBookSeenRecipe(pkt);
}

void SessionProgression::handleRecipeBookSeenRecipe(const RecipeBookSeenRecipePacket &pkt) {
  if (const auto *catEntry = recipeCatalog().findByDisplayId(pkt.displayId)) {
    (void)recipeBook_.removeHighlight(catEntry->recipeId);
  }
}

void SessionProgression::handleSeenAdvancements(Reader &in) {
  const SeenAdvancementsPacket pkt = decodeSeenAdvancements(in);
  if (!in.empty())
    throw ProtocolError("trailing bytes in seen_advancements");
  handleSeenAdvancements(pkt);
}

void SessionProgression::handleSeenAdvancements(const SeenAdvancementsPacket &pkt) {
  if (pkt.action == SeenAdvancementsAction::OpenedTab && pkt.tab) {
    const std::string tabId = normalizeId(*pkt.tab);
    const tuff::adv::AdvancementDefinition *def =
        advancementRegistry_ ? advancementRegistry_->get(tabId) : nullptr;
    std::optional<std::string> nextTab;
    if (def != nullptr && def->isRoot() && def->display.has_value())
      nextTab = def->id;
    else if (advancementRegistry_ == nullptr)
      nextTab = tabId;
    if (nextTab != selectedAdvancementTab_) {
      selectedAdvancementTab_ = std::move(nextTab);
      tabDirty_ = true;
    }
  }
}

SessionProgression::PlaceRecipeOutcome
SessionProgression::placeRecipeIntoGrid(const PlaceRecipePacket &pkt,
                                        ServerPlayer &player, World &world,
                                        bool limitedCrafting, int gridWidth,
                                        int gridHeight,
                                        std::span<ItemStack> craftingGrid) {
  PlaceRecipeOutcome outcome;
  if (player.isSpectator())
    return outcome;

  const auto *catEntry = recipeCatalog().findByDisplayId(pkt.recipeDisplayId);
  if (!catEntry || catEntry->isSpecial)
    return outcome;

  // Matches Java 26.1 ServerGamePacketListenerImpl.handlePlaceRecipe
  // (ServerGamePacketListenerImpl.java:1944): recipe-book placement always
  // requires the recipe to be unlocked in the player's recipe book regardless
  // of doLimitedCrafting.
  (void)limitedCrafting;
  if (!recipeBook_.contains(catEntry->recipeId))
    return outcome;

  const std::size_t gridLen =
      (gridWidth > 0 && gridHeight > 0)
          ? static_cast<std::size_t>(gridWidth * gridHeight)
          : 0;
  if (!catEntry->isCrafting || gridLen == 0 || craftingGrid.size() < gridLen) {
    outcome.sendGhostRecipe = true;
    outcome.ghostDisplay = catEntry->displayEntry.display;
    return outcome;
  }

  // Build slot placement plan (gridIdx -> ingredient).
  struct GridPlacementSlot {
    int gridIdx = 0;
    const RecipeIngredient *ingredient = nullptr;
  };
  std::vector<GridPlacementSlot> plan;
  if (catEntry->isShaped) {
    if (catEntry->shapedWidth > gridWidth ||
        catEntry->shapedHeight > gridHeight) {
      outcome.sendGhostRecipe = true;
      outcome.ghostDisplay = catEntry->displayEntry.display;
      return outcome;
    }
    for (int y = 0; y < catEntry->shapedHeight; ++y) {
      for (int x = 0; x < catEntry->shapedWidth; ++x) {
        const auto &optIng = catEntry->shapedSlots[static_cast<std::size_t>(
            y * catEntry->shapedWidth + x)];
        if (optIng.has_value()) {
          plan.push_back(GridPlacementSlot{y * gridWidth + x, &*optIng});
        }
      }
    }
  } else {
    if (catEntry->shapelessIngredients.size() > gridLen) {
      outcome.sendGhostRecipe = true;
      outcome.ghostDisplay = catEntry->displayEntry.display;
      return outcome;
    }
    for (std::size_t i = 0; i < catEntry->shapelessIngredients.size(); ++i) {
      plan.push_back(GridPlacementSlot{static_cast<int>(i),
                                       &catEntry->shapelessIngredients[i]});
    }
  }
  if (plan.empty())
    return outcome;

  const WorldTagBundle &tags = world.tagBundle();

  // Matches ServerPlaceRecipe.java:91-100: detect whether the crafting grid
  // already matches this recipe BEFORE clearing the grid.
  bool recipeMatchesPlaced = false;
  if (auto matched = defaultRecipeRegistry().matchCrafting(
          gridWidth, gridHeight,
          std::span<const ItemStack>(craftingGrid.data(), gridLen), &world);
      matched && matched->recipeId == catEntry->recipeId) {
    recipeMatchesPlaced = true;
  } else {
    std::vector<bool> plannedSlot(gridLen, false);
    bool allMatched = true;
    for (const auto &ps : plan) {
      plannedSlot[static_cast<std::size_t>(ps.gridIdx)] = true;
      const ItemStack &cur = craftingGrid[static_cast<std::size_t>(ps.gridIdx)];
      if (cur.empty() || !ingredientMatchesWithTags(*ps.ingredient, cur, tags)) {
        allMatched = false;
        break;
      }
    }
    if (allMatched) {
      for (std::size_t i = 0; i < gridLen; ++i) {
        if (!plannedSlot[i] && !craftingGrid[i].empty()) {
          allMatched = false;
          break;
        }
      }
    }
    recipeMatchesPlaced = allMatched;
  }

  int existingMinCount = 0;
  if (recipeMatchesPlaced) {
    int minExisting = std::numeric_limits<int>::max();
    for (std::size_t i = 0; i < gridLen; ++i) {
      if (!craftingGrid[i].empty())
        minExisting = std::min(minExisting, craftingGrid[i].count);
    }
    if (minExisting != std::numeric_limits<int>::max())
      existingMinCount = minExisting;
  }

  // Stage 1: return current craftingGrid items into working copy of inventory[0..35]
  // (matching ServerPlaceRecipe.testClearGrid / clearGrid / Inventory.placeItemBackInInventory).
  std::array<ItemStack, 41> workingInv = player.inventory;
  std::vector<ItemStack> overflowToDrop;
  bool hadGridItems = false;
  for (std::size_t i = 0; i < gridLen; ++i) {
    if (!craftingGrid[i].empty()) {
      hadGridItems = true;
      ItemStack remainder = returnStackToInventory(workingInv, craftingGrid[i]);
      if (!remainder.empty()) {
        if (!player.creative) {
          // Not enough space in survival inventory to clear grid -> PostPlaceAction.NOTHING.
          return outcome;
        }
        overflowToDrop.push_back(std::move(remainder));
      }
    }
  }

  // Consume 1 craft round from grid-overflow items first (so Creative full-inventory
  // re-placement reuses already-placed grid ingredients instead of ejecting them)
  // and then from workingInv[0..35].
  auto tryConsumeOneRound = [&](std::array<ItemStack, 41> &invCopy,
                                std::vector<ItemStack> &overflowCopy,
                                std::vector<ItemStack> &gridCopy) -> bool {
    std::array<ItemStack, 41> rollbackInv = invCopy;
    std::vector<ItemStack> rollbackOverflow = overflowCopy;
    std::vector<ItemStack> rollbackGrid = gridCopy;
    for (const auto &ps : plan) {
      ItemStack &dst = gridCopy[static_cast<std::size_t>(ps.gridIdx)];
      const int maxDst = dst.empty() ? 64 : dst.maxStackSize();
      if (!dst.empty() && dst.count >= maxDst) {
        invCopy = std::move(rollbackInv);
        overflowCopy = std::move(rollbackOverflow);
        gridCopy = std::move(rollbackGrid);
        return false;
      }
      ItemStack *srcPtr = nullptr;
      for (ItemStack &cand : overflowCopy) {
        if (!usableForRecipeBook(cand))
          continue;
        if (!ingredientMatchesWithTags(*ps.ingredient, cand, tags))
          continue;
        if (!dst.empty() && !dst.isSameItemSameComponents(cand))
          continue;
        srcPtr = &cand;
        break;
      }
      if (!srcPtr) {
        for (int s = 0; s < 36; ++s) {
          ItemStack &cand = invCopy[static_cast<std::size_t>(s)];
          if (!usableForRecipeBook(cand))
            continue;
          if (!ingredientMatchesWithTags(*ps.ingredient, cand, tags))
            continue;
          if (!dst.empty() && !dst.isSameItemSameComponents(cand))
            continue;
          srcPtr = &cand;
          break;
        }
      }
      if (!srcPtr) {
        invCopy = std::move(rollbackInv);
        overflowCopy = std::move(rollbackOverflow);
        gridCopy = std::move(rollbackGrid);
        return false;
      }
      if (dst.empty()) {
        dst = *srcPtr;
        dst.count = 1;
      } else {
        ++dst.count;
      }
      --srcPtr->count;
      if (srcPtr->count <= 0)
        *srcPtr = ItemStack{};
    }
    return true;
  };

  // Account for ingredients across BOTH inventory and crafting grid
  // (ServerPlaceRecipe.java:43-46, 69-100).
  int biggestCraftableStack = 0;
  {
    auto probeInv = workingInv;
    auto probeOverflow = overflowToDrop;
    std::vector<ItemStack> probeGrid(gridLen);
    while (biggestCraftableStack < 64 &&
           tryConsumeOneRound(probeInv, probeOverflow, probeGrid)) {
      ++biggestCraftableStack;
    }
  }

  if (biggestCraftableStack <= 0) {
    // ServerPlaceRecipe.java:74-87 + Inventory.java:306-316: clear grid back into
    // inventory (dropping any Creative overflow as ItemEntity) even when
    // ingredients are missing, then emit PLACE_GHOST_RECIPE.
    if (hadGridItems) {
      for (int s = 0; s < 36; ++s)
        player.setInventoryItem(s, workingInv[static_cast<std::size_t>(s)]);
      for (std::size_t i = 0; i < gridLen; ++i)
        craftingGrid[i] = ItemStack{};
      for (const ItemStack &rem : overflowToDrop) {
        if (!rem.empty()) {
          (void)player.drop(world, rem, /*randomly=*/false,
                            /*thrownFromHand=*/false);
        }
      }
      outcome.mutated = true;
    }
    outcome.sendGhostRecipe = true;
    outcome.ghostDisplay = catEntry->displayEntry.display;
    return outcome;
  }

  // Matches ServerPlaceRecipe.java:93-100: when the grid already holds this
  // recipe and cannot increment any slot by +1 (either maxed out or no more
  // ingredients available), return immediately without clearing or dropping.
  if (recipeMatchesPlaced) {
    for (std::size_t i = 0; i < gridLen; ++i) {
      const ItemStack &cur = craftingGrid[i];
      if (!cur.empty() &&
          std::min(biggestCraftableStack, cur.maxStackSize()) < cur.count + 1) {
        return outcome;
      }
    }
  }

  // Stage 2: allocate targetRounds crafts (max if useMaxItems, else existingMinCount + 1).
  std::vector<ItemStack> placedGrid(gridLen);
  const int targetRounds =
      pkt.useMaxItems ? biggestCraftableStack
                      : std::min(biggestCraftableStack,
                                 std::max(1, existingMinCount + 1));
  for (int r = 0; r < targetRounds; ++r) {
    if (!tryConsumeOneRound(workingInv, overflowToDrop, placedGrid))
      break;
  }

  // Commit workingInv and placedGrid to authoritative ServerPlayer & active grid,
  // dropping any Creative overflow remainders as ItemEntity at the player.
  for (int s = 0; s < 36; ++s)
    player.setInventoryItem(s, workingInv[static_cast<std::size_t>(s)]);
  for (std::size_t i = 0; i < placedGrid.size(); ++i)
    craftingGrid[i] = placedGrid[i];
  for (const ItemStack &rem : overflowToDrop) {
    if (!rem.empty()) {
      (void)player.drop(world, rem, /*randomly=*/false,
                        /*thrownFromHand=*/false);
    }
  }

  auto match = defaultRecipeRegistry().matchCrafting(
      gridWidth, gridHeight,
      std::span<const ItemStack>(placedGrid.data(), placedGrid.size()), &world);
  outcome.craftingOutput = match ? match->result : catEntry->resultStack;
  lastPlacedOutput_ = outcome.craftingOutput;
  outcome.mutated = true;
  return outcome;
}

std::vector<Bytes>
SessionProgression::handlePlaceRecipe(const ProtocolData &protocol, Reader &in,
                                        ServerPlayer &player, World &world,
                                        bool limitedCrafting) {
  const std::size_t savedPos = in.pos;
  const PlaceRecipePacket peekPkt = decodePlaceRecipe(in);
  if (!in.empty())
    throw ProtocolError("trailing bytes in place_recipe");
  in.pos = savedPos;

  const int gw = (peekPkt.containerId == 0) ? 2 : 3;
  const int gh = (peekPkt.containerId == 0) ? 2 : 3;
  const std::size_t gridLen = static_cast<std::size_t>(gw * gh);
  lastPlacedGridWidth_ = gw;
  lastPlacedGridHeight_ = gh;
  return handlePlaceRecipe(protocol, in, player, world, limitedCrafting, gw, gh,
                           std::span<ItemStack>(lastPlacedGrid_.data(), gridLen),
                           1, ItemStack{});
}

std::vector<Bytes> SessionProgression::handlePlaceRecipe(
    const ProtocolData &protocol, Reader &in, ServerPlayer &player,
    World &world, bool limitedCrafting, int gridWidth, int gridHeight,
    std::span<ItemStack> craftingGrid, std::int32_t stateId,
    const ItemStack &carriedItem) {
  const PlaceRecipePacket pkt = decodePlaceRecipe(in);
  if (!in.empty())
    throw ProtocolError("trailing bytes in place_recipe");

  const PlaceRecipeOutcome outcome = placeRecipeIntoGrid(
      pkt, player, world, limitedCrafting, gridWidth, gridHeight, craftingGrid);

  std::vector<Bytes> frames;
  if (outcome.mutated) {
    // Build container_set_content frame matching protocol 775 slot layout.
    std::vector<ItemStack> wireSlots;
    if (pkt.containerId == 0 && gridWidth == 2 && gridHeight == 2) {
      wireSlots.reserve(46);
      wireSlots.push_back(outcome.craftingOutput);
      for (std::size_t i = 0; i < 4; ++i)
        wireSlots.push_back(craftingGrid[i]);
      for (int i = 5; i <= 8; ++i)
        wireSlots.push_back(
            player.inventory[static_cast<std::size_t>(39 - (i - 5))]);
      for (int i = 9; i <= 35; ++i)
        wireSlots.push_back(player.inventory[static_cast<std::size_t>(i)]);
      for (int i = 0; i <= 8; ++i)
        wireSlots.push_back(player.inventory[static_cast<std::size_t>(i)]);
      wireSlots.push_back(player.inventory[40]);
    } else {
      wireSlots.reserve(10 + 36);
      wireSlots.push_back(outcome.craftingOutput);
      for (std::size_t i = 0; i < 9; ++i) {
        wireSlots.push_back(i < craftingGrid.size() ? craftingGrid[i]
                                                    : ItemStack{});
      }
      for (int i = 9; i <= 35; ++i)
        wireSlots.push_back(player.inventory[static_cast<std::size_t>(i)]);
      for (int i = 0; i <= 8; ++i)
        wireSlots.push_back(player.inventory[static_cast<std::size_t>(i)]);
    }
    frames.push_back(encodeContainerSetContent(
        protocol, pkt.containerId, stateId, wireSlots, carriedItem));
  }
  if (outcome.sendGhostRecipe && outcome.ghostDisplay) {
    frames.push_back(
        encodePlaceGhostRecipe(protocol, pkt.containerId, *outcome.ghostDisplay));
  }
  return frames;
}

// ---------------------------------------------------------------------------
// Action Hooks
// ---------------------------------------------------------------------------

void SessionProgression::onBlockMined(std::string_view blockId,
                                      const WorldTagBundle *tags) {
  (void)tags;
  if (!blockId.empty())
    stats_.increment(StatCategory::Mined, blockId, 1);
}

void SessionProgression::onBlockMined(const Block &block,
                                      const WorldTagBundle *tags) {
  onBlockMined(block.name(), tags);
}

void SessionProgression::onItemCrafted(std::string_view itemId, int count,
                                       const ServerPlayer *player,
                                       const WorldTagBundle *tags) {
  const int n = std::max(1, count);
  if (!itemId.empty())
    stats_.increment(StatCategory::Crafted, itemId, n);
  if (advancementRegistry_ == nullptr)
    return;
  if (player != nullptr) {
    if (!itemId.empty() && itemByName(normalizeId(itemId)) != nullptr) {
      onInventoryChanged(*player, itemStack(normalizeId(itemId), n), tags);
    } else {
      onInventoryChanged(*player, tags);
    }
  } else if (!itemId.empty() && itemByName(normalizeId(itemId)) != nullptr) {
    const ItemStack crafted = itemStack(normalizeId(itemId), n);
    TriggerContext ctx;
    applyTrackedContext(this, ctx);
    ctx.inventoryItems.push_back(crafted);
    ctx.changedStack = crafted;
    ctx.occupiedSlots = 1;
    ctx.emptySlots = 40;
    CriteriaTriggerEngine::onInventoryChanged(*advancementRegistry_,
                                              advancements_, ctx, tags);
  }
}

void SessionProgression::onItemCrafted(const Item &item, int count,
                                       const ServerPlayer *player,
                                       const WorldTagBundle *tags) {
  onItemCrafted(item.name(), count, player, tags);
}

void SessionProgression::onItemUsed(std::string_view itemId, int count,
                                    const WorldTagBundle *tags) {
  (void)tags;
  if (!itemId.empty())
    stats_.increment(StatCategory::Used, itemId, std::max(1, count));
}

void SessionProgression::onItemUsed(const Item &item, int count,
                                    const WorldTagBundle *tags) {
  onItemUsed(item.name(), count, tags);
}

void SessionProgression::onEntityKilled(
    std::string_view entityTypeId, const std::vector<std::string> &damageTags,
    std::string_view directEntity, std::string_view sourceEntity,
    const WorldTagBundle *tags) {
  if (!entityTypeId.empty()) {
    const std::string norm = normalizeId(entityTypeId);
    stats_.increment(StatCategory::Killed, norm, 1);
    if (norm == "minecraft:player")
      stats_.increment(StatCategory::Custom, "minecraft:player_kills", 1);
    else
      stats_.increment(StatCategory::Custom, "minecraft:mob_kills", 1);
  }
  if (advancementRegistry_ == nullptr)
    return;
  TriggerContext ctx;
  applyTrackedContext(this, ctx);
  ctx.entityType = normalizeId(entityTypeId);
  ctx.damageTags = damageTags;
  ctx.directDamageEntityType = normalizeId(directEntity);
  ctx.sourceDamageEntityType = normalizeId(sourceEntity);
  CriteriaTriggerEngine::onPlayerKilledEntity(*advancementRegistry_,
                                              advancements_, ctx, tags);
}

void SessionProgression::onPlayerKilledBy(std::string_view entityTypeId,
                                          const WorldTagBundle *tags) {
  stats_.increment(StatCategory::Custom, "minecraft:deaths", 1);
  if (!entityTypeId.empty())
    stats_.increment(StatCategory::KilledBy, entityTypeId, 1);
  if (advancementRegistry_ == nullptr)
    return;
  TriggerContext ctx;
  applyTrackedContext(this, ctx);
  ctx.entityType = normalizeId(entityTypeId);
  CriteriaTriggerEngine::onEntityKilledPlayer(*advancementRegistry_,
                                              advancements_, ctx, tags);
}

void SessionProgression::onInventoryChanged(const ServerPlayer &player,
                                            const WorldTagBundle *tags) {
  updateTrackedFromPlayer(this, player);
  if (advancementRegistry_ == nullptr)
    return;
  TriggerContext ctx;
  applyTrackedContext(this, ctx);
  ctx.x = player.position.x;
  ctx.y = player.position.y;
  ctx.z = player.position.z;
  for (const auto &st : player.inventory) {
    if (st.empty()) {
      ++ctx.emptySlots;
    } else {
      ++ctx.occupiedSlots;
      if (st.count >= st.maxStackSize())
        ++ctx.fullSlots;
      ctx.inventoryItems.push_back(st);
    }
  }
  CriteriaTriggerEngine::onInventoryChanged(*advancementRegistry_,
                                            advancements_, ctx, tags);
}

void SessionProgression::onInventoryChanged(const ServerPlayer &player,
                                            const ItemStack &changedStack,
                                            const WorldTagBundle *tags) {
  updateTrackedFromPlayer(this, player);
  if (advancementRegistry_ == nullptr)
    return;
  TriggerContext ctx;
  applyTrackedContext(this, ctx);
  ctx.x = player.position.x;
  ctx.y = player.position.y;
  ctx.z = player.position.z;
  ctx.changedStack = changedStack;
  for (const auto &st : player.inventory) {
    if (st.empty()) {
      ++ctx.emptySlots;
    } else {
      ++ctx.occupiedSlots;
      if (st.count >= st.maxStackSize())
        ++ctx.fullSlots;
      ctx.inventoryItems.push_back(st);
    }
  }
  CriteriaTriggerEngine::onInventoryChanged(*advancementRegistry_,
                                            advancements_, ctx, tags);
}

void SessionProgression::onDimensionChanged(std::string_view from,
                                            std::string_view to,
                                            const WorldTagBundle *tags) {
  updateTrackedDimension(this, to);
  if (advancementRegistry_ == nullptr)
    return;
  TriggerContext ctx;
  applyTrackedContext(this, ctx);
  ctx.fromDimension = normalizeId(from);
  ctx.toDimension = normalizeId(to);
  ctx.dimension = ctx.toDimension;
  CriteriaTriggerEngine::onChangedDimension(*advancementRegistry_,
                                            advancements_, ctx, tags);
}

void SessionProgression::onFishingRodHooked(const ItemStack &rod,
                                            const Entity &target,
                                            std::span<const ItemStack> loot,
                                            const WorldTagBundle *tags) {
  if (!advancementRegistry_)
    return;
  TriggerContext ctx;
  applyTrackedContext(this, ctx);
  ctx.item = rod;
  ctx.entityType = normalizeId(target.typeName());
  if (const auto *living = dynamic_cast<const LivingEntity *>(&target))
    ctx.pickupEntityBaby = living->isBaby();
  if (const auto *hook = dynamic_cast<const FishingHook *>(&target))
    ctx.fishingOpenWater = hook->isOpenWaterFishing();
  if (const auto *drop = dynamic_cast<const ItemEntity *>(&target))
    ctx.fishingItems = std::span<const ItemStack>(&drop->item, 1);
  else
    ctx.fishingItems = loot;
  CriteriaTriggerEngine::dispatch(CriteriaTriggerId::FishingRodHooked,
                                  *advancementRegistry_, advancements_, ctx, tags);
}

void SessionProgression::onThrownItemPickup(CriteriaTriggerId trigger,
                                             const ItemStack &stack,
                                             const ServerPlayer &player,
                                             const Entity &other,
                                             const WorldTagBundle *tags) {
  if (!advancementRegistry_)
    return;
  TriggerContext ctx;
  applyTrackedContext(this, ctx);
  ctx.item = stack;
  ctx.entityType = normalizeId(other.typeName());
  if (const auto *living = dynamic_cast<const LivingEntity *>(&other))
    ctx.pickupEntityBaby = living->isBaby();
  if (trigger == CriteriaTriggerId::ThrownItemPickedUpByEntity)
    ctx.wearingPiglinSafeArmor = isWearingGold(player);
  CriteriaTriggerEngine::dispatch(trigger, *advancementRegistry_, advancements_,
                                  ctx, tags);
}

void SessionProgression::onConsumeItem(const ItemStack &stack,
                                       const WorldTagBundle *tags) {
  if (!stack.empty())
    stats_.increment(StatCategory::Used, stack.id(), 1);
  if (advancementRegistry_ == nullptr)
    return;
  TriggerContext ctx;
  applyTrackedContext(this, ctx);
  ctx.item = stack;
  CriteriaTriggerEngine::onConsumeItem(*advancementRegistry_, advancements_, ctx,
                                       tags);
}

void SessionProgression::onBlockPlaced(std::string_view blockId,
                                       const WorldTagBundle *tags) {
  if (!blockId.empty())
    stats_.increment(StatCategory::Used, blockId, 1);
  if (advancementRegistry_ == nullptr)
    return;
  TriggerContext ctx;
  applyTrackedContext(this, ctx);
  ctx.blockId = normalizeId(blockId);
  CriteriaTriggerEngine::onPlacedBlock(*advancementRegistry_, advancements_, ctx,
                                       tags);
}

void SessionProgression::onBlockPlaced(const BlockState &state,
                                       const ServerPlayer &player,
                                       const WorldTagBundle *tags) {
  updateTrackedFromPlayer(this, player);
  const std::string blockId = state.name();
  if (!blockId.empty())
    stats_.increment(StatCategory::Used, blockId, 1);
  if (advancementRegistry_ == nullptr)
    return;
  TriggerContext ctx;
  applyTrackedContext(this, ctx);
  ctx.blockId = blockId;
  ctx.blockStateProperties = state.properties();
  ctx.x = player.position.x;
  ctx.y = player.position.y;
  ctx.z = player.position.z;
  CriteriaTriggerEngine::onPlacedBlock(*advancementRegistry_, advancements_, ctx,
                                       tags);
}

void SessionProgression::onSummonedEntity(std::string_view entityTypeId,
                                          const WorldTagBundle *tags) {
  if (advancementRegistry_ == nullptr)
    return;
  TriggerContext ctx;
  applyTrackedContext(this, ctx);
  ctx.entityType = normalizeId(entityTypeId);
  CriteriaTriggerEngine::onSummonedEntity(*advancementRegistry_, advancements_,
                                          ctx, tags);
}

void SessionProgression::onCuredZombieVillager(std::string_view zombieTypeId,
                                               std::string_view villagerTypeId,
                                               const WorldTagBundle *tags) {
  if (advancementRegistry_ == nullptr)
    return;
  TriggerContext ctx;
  applyTrackedContext(this, ctx);
  ctx.zombieEntityType =
      zombieTypeId.empty() ? std::string("minecraft:zombie_villager")
                           : normalizeId(zombieTypeId);
  ctx.villagerEntityType =
      villagerTypeId.empty() ? std::string("minecraft:villager")
                             : normalizeId(villagerTypeId);
  CriteriaTriggerEngine::onCuredZombieVillager(*advancementRegistry_,
                                               advancements_, ctx, tags);
}

void SessionProgression::onTick(const ServerPlayer &player, const World *world) {
  // Matches 26.1 ServerGamePacketListenerImpl.tickPlayer + ServerPlayer.doTick
  // (ServerGamePacketListenerImpl.java:319-327, ServerPlayer.java:651-674):
  // advance player time stats once per server tick even while /tick freeze holds
  // world.gameTime() constant, and skip TIME_SINCE_REST while sleeping.
  ++tickCounter_;
  stats_.increment(StatCategory::Custom, "minecraft:play_time", 1);
  stats_.increment(StatCategory::Custom, "minecraft:total_world_time", 1);
  if (player.isAlive())
    stats_.increment(StatCategory::Custom, "minecraft:time_since_death", 1);
  if (!player.isSleeping())
    stats_.increment(StatCategory::Custom, "minecraft:time_since_rest", 1);
  if (player.isShiftKeyDown())
    stats_.increment(StatCategory::Custom, "minecraft:sneak_time", 1);

  updateTrackedFromPlayer(this, player, world);
  if (advancementRegistry_ != nullptr) {
    TriggerContext ctx;
    applyTrackedContext(this, ctx);
    ctx.x = player.position.x;
    ctx.y = player.position.y;
    ctx.z = player.position.z;
    if (world != nullptr && !world->dimensionId().empty())
      ctx.dimension = normalizeId(world->dimensionId());
    const WorldTagBundle *tags = world ? &world->tagBundle() : nullptr;
    CriteriaTriggerEngine::onTick(*advancementRegistry_, advancements_, ctx,
                                  tags);
    CriteriaTriggerEngine::onLocation(*advancementRegistry_, advancements_, ctx,
                                      tags);
  }

  // Matches 26.1 AdvancementRewards.grant (AdvancementRewards.java:37-73):
  // roll queued reward loot tables, insert into player inventory [0..35], and
  // drop any overflow as an ItemEntity owned by the player with 0 pickup delay.
  if (world != nullptr && !pendingRewardLoot_.empty()) {
    std::vector<std::string> lootIds;
    lootIds.swap(pendingRewardLoot_);
    World &mutWorld = const_cast<World &>(*world);
    ServerPlayer &mutPlayer = const_cast<ServerPlayer &>(player);
    LootParams params;
    params.world = &mutWorld;
    params.thisEntity = &mutPlayer;
    params.origin = mutPlayer.position;
    for (const std::string &rawId : lootIds) {
      const std::string normId = normalizeId(rawId);
      if (normId.empty())
        continue;
      const LootTable *table = mutWorld.lootTables().find(normId);
      if (!table)
        continue;
      for (ItemStack &rolled : table->getRandomItems(params)) {
        if (rolled.empty())
          continue;
        ItemStack remaining = std::move(rolled);
        const int maxStack = std::max(1, remaining.maxStackSize());
        bool addedAny = false;
        for (int slot = 0; slot < 36 && !remaining.empty(); ++slot) {
          const ItemStack &cur =
              mutPlayer.inventory[static_cast<std::size_t>(slot)];
          if (!cur.empty() && cur.isSameItemSameComponents(remaining) &&
              cur.count < maxStack) {
            const int add = std::min(remaining.count, maxStack - cur.count);
            ItemStack updated = cur;
            updated.count += add;
            mutPlayer.setInventoryItem(slot, std::move(updated));
            remaining.count -= add;
            addedAny = true;
          }
        }
        for (int slot = 0; slot < 36 && !remaining.empty(); ++slot) {
          if (mutPlayer.inventory[static_cast<std::size_t>(slot)].empty()) {
            const int add = std::min(remaining.count, maxStack);
            ItemStack put = remaining;
            put.count = add;
            mutPlayer.setInventoryItem(slot, std::move(put));
            remaining.count -= add;
            addedAny = true;
          }
        }
        if (addedAny) {
          const float pitch =
              ((mutWorld.random.nextFloat() - mutWorld.random.nextFloat()) *
                   0.7f +
               1.0f) *
              2.0f;
          mutWorld.playSound("minecraft:entity.item.pickup",
                             SoundSource::Players, mutPlayer.position, 0.2f,
                             pitch);
        }
        if (!remaining.empty()) {
          if (ItemEntity *drop =
                  mutPlayer.drop(mutWorld, remaining, /*randomly=*/false,
                                 /*thrownFromHand=*/false)) {
            drop->pickupDelay = 0;
            drop->setTarget(mutPlayer.uuid);
          }
        }
      }
    }
  }
}

// ---------------------------------------------------------------------------
// /recipe give|take
// ---------------------------------------------------------------------------

std::vector<std::string> SessionProgression::expandRecipeTargets(
    const std::vector<std::string> &ids, bool onlyKnown) const {
  const auto &catalog = recipeCatalog();
  std::vector<std::string> expanded;
  for (const auto &raw : ids) {
    if (raw == "*") {
      if (onlyKnown) {
        for (const auto &knownId : recipeBook_.knownRecipes())
          expanded.push_back(knownId);
      } else {
        for (const auto &rid : catalog.allUnlockableRecipeIds())
          expanded.push_back(rid);
      }
      continue;
    }
    const std::string norm = normalizeId(raw);
    if (!norm.empty())
      expanded.push_back(norm);
  }
  return expanded;
}

std::vector<std::string>
SessionProgression::awardRecipes(std::span<const std::string> ids,
                                 bool queueForDirtyFlush) {
  const auto &catalog = recipeCatalog();
  const ServerRecipeBook::RecipeValidator validator =
      [&catalog](std::string_view id) {
        const auto *entry = catalog.findById(id);
        return entry != nullptr && !entry->isSpecial;
      };
  const std::vector<std::string> newlyAdded =
      recipeBook_.addRecipes(ids, /*markHighlight=*/true, validator);
  if (newlyAdded.empty())
    return {};

  if (queueForDirtyFlush) {
    for (const auto &rid : newlyAdded)
      pendingAddedRecipes_.push_back(rid);
  }
  if (advancementRegistry_ != nullptr) {
    for (const auto &rid : newlyAdded) {
      TriggerContext ctx;
      applyTrackedContext(this, ctx);
      ctx.recipeId = rid;
      CriteriaTriggerEngine::onRecipeUnlocked(*advancementRegistry_,
                                              advancements_, ctx);
    }
  }
  return newlyAdded;
}

int SessionProgression::grantRecipes(const std::vector<std::string> &ids,
                                     const ProtocolData &protocol,
                                     std::vector<Bytes> &outFrames) {
  const auto &catalog = recipeCatalog();
  const std::vector<std::string> candidates = expandRecipeTargets(ids, false);
  const std::vector<std::string> newlyAdded =
      awardRecipes(candidates, /*queueForDirtyFlush=*/false);
  if (newlyAdded.empty())
    return 0;

  std::vector<RecipeDisplayEntry> wireEntries;
  wireEntries.reserve(newlyAdded.size());
  for (const auto &rid : newlyAdded) {
    if (const auto *entry = catalog.findById(rid)) {
      RecipeDisplayEntry wire = entry->displayEntry;
      wire.notification = entry->showNotification;
      wire.highlight = true;
      wireEntries.push_back(std::move(wire));
    }
  }
  if (!wireEntries.empty()) {
    outFrames.push_back(
        encodeRecipeBookAdd(protocol, wireEntries, /*replace=*/false));
  }
  return static_cast<int>(newlyAdded.size());
}

int SessionProgression::revokeRecipes(const std::vector<std::string> &ids,
                                      const ProtocolData &protocol,
                                      std::vector<Bytes> &outFrames) {
  const auto &catalog = recipeCatalog();
  const std::vector<std::string> candidates = expandRecipeTargets(ids, true);
  const std::vector<std::string> removed = recipeBook_.removeRecipes(candidates);
  if (removed.empty())
    return 0;

  std::vector<std::int32_t> displayIds;
  displayIds.reserve(removed.size());
  for (const auto &rid : removed) {
    if (const auto *entry = catalog.findById(rid)) {
      if (!entry->isSpecial)
        displayIds.push_back(entry->displayEntry.id);
    }
  }
  if (!displayIds.empty())
    outFrames.push_back(encodeRecipeBookRemove(protocol, displayIds));
  return static_cast<int>(removed.size());
}

int SessionProgression::takePendingRewardExperience() noexcept {
  const int xp = pendingRewardXp_;
  pendingRewardXp_ = 0;
  return xp;
}

std::vector<std::string> SessionProgression::takePendingRewardFunctions() {
  std::vector<std::string> out;
  out.swap(pendingRewardFunctions_);
  return out;
}

std::vector<tuff::adv::AdvancementDefinition>
SessionProgression::takePendingAnnouncements() {
  std::vector<tuff::adv::AdvancementDefinition> out;
  out.swap(pendingAnnouncements_);
  return out;
}

// ---------------------------------------------------------------------------
// Datapack Functions + Transactional /reload
// ---------------------------------------------------------------------------

DataPackFunctionLoadResult
loadDataPackFunctions(const std::vector<std::filesystem::path> &packs) {
  DataPackFunctionLoadResult result;

  TagLoader::Definitions tagDefs;

  for (const auto &pack : packs) {
    std::error_code statEc;
    if (std::filesystem::is_regular_file(pack, statEc))
      continue;
    if (!std::filesystem::is_directory(pack, statEc)) {
      result.ok = false;
      result.errors.push_back("datapack is not a directory: " + pack.string());
      return result;
    }
    const auto dataDir = pack / "data";
    if (!std::filesystem::is_directory(dataDir, statEc))
      continue;

    std::error_code dirEc;
    for (const auto &nsEntry :
         std::filesystem::directory_iterator(dataDir, dirEc)) {
      if (dirEc) {
        result.ok = false;
        result.errors.push_back("error iterating datapack data dir: " +
                                dirEc.message());
        return result;
      }
      if (!nsEntry.is_directory())
        continue;
      const std::string ns = nsEntry.path().filename().string();

      // 1. Functions: data/<ns>/function(s)/**/*.mcfunction
      for (std::string_view fnFolder : {"function", "functions"}) {
        const auto fnDir = nsEntry.path() / fnFolder;
        if (!std::filesystem::is_directory(fnDir, statEc))
          continue;
        std::error_code recEc;
        for (const auto &fileEntry :
             std::filesystem::recursive_directory_iterator(fnDir, recEc)) {
          if (recEc) {
            result.ok = false;
            result.errors.push_back("error scanning function dir: " +
                                    recEc.message());
            return result;
          }
          if (!fileEntry.is_regular_file() ||
              fileEntry.path().extension() != ".mcfunction") {
            continue;
          }
          std::error_code relEc;
          auto rel = std::filesystem::relative(fileEntry.path(), fnDir, relEc);
          if (relEc)
            continue;
          rel.replace_extension();
          std::string fnId = ns + ":" + rel.generic_string();
          if (!TagLoader::canonicalizeIdentifier(fnId)) {
            result.ok = false;
            result.errors.push_back("invalid function id: " + fnId);
            return result;
          }

          std::ifstream ifs(fileEntry.path(), std::ios::binary);
          if (!ifs) {
            result.ok = false;
            result.errors.push_back("cannot open function: " +
                                    fileEntry.path().string());
            return result;
          }
          std::vector<std::string> commands;
          std::string rawLine;
          std::string continued;
          bool inContinuation = false;
          while (std::getline(ifs, rawLine)) {
            if (!rawLine.empty() && rawLine.back() == '\r')
              rawLine.pop_back();
            std::string trimmed = trimAscii(rawLine);
            if (!inContinuation) {
              if (trimmed.empty() || trimmed.front() == '#')
                continue;
              continued = std::move(trimmed);
            } else {
              continued += trimmed;
              inContinuation = false;
            }
            if (!continued.empty() && continued.back() == '\\') {
              continued.pop_back();
              inContinuation = true;
              continue;
            }
            if (!continued.empty() && continued.front() == '/') {
              result.ok = false;
              result.errors.push_back("leading slash not allowed in " + fnId);
              return result;
            }
            commands.push_back(std::move(continued));
            continued.clear();
          }
          if (inContinuation) {
            result.ok = false;
            result.errors.push_back("unterminated line continuation in " +
                                    fnId);
            return result;
          }
          result.functions[fnId] = std::move(commands);
        }
      }

      // 2. Function tags: data/<ns>/tags/function(s)/**/*.json
      for (std::string_view tagFolder : {"function", "functions"}) {
        const auto tagDir = nsEntry.path() / "tags" / tagFolder;
        if (!std::filesystem::is_directory(tagDir, statEc))
          continue;
        std::error_code recEc;
        for (const auto &fileEntry :
             std::filesystem::recursive_directory_iterator(tagDir, recEc)) {
          if (recEc) {
            result.ok = false;
            result.errors.push_back("error scanning function tag dir: " +
                                    recEc.message());
            return result;
          }
          if (!fileEntry.is_regular_file() ||
              fileEntry.path().extension() != ".json") {
            continue;
          }
          std::error_code relEc;
          auto rel = std::filesystem::relative(fileEntry.path(), tagDir, relEc);
          if (relEc)
            continue;
          rel.replace_extension();
          std::string tagId = ns + ":" + rel.generic_string();
          if (!TagLoader::canonicalizeIdentifier(tagId)) {
            result.ok = false;
            result.errors.push_back("invalid function tag id: " + tagId);
            return result;
          }
          std::ifstream ifs(fileEntry.path(), std::ios::binary);
          if (!ifs) {
            result.ok = false;
            result.errors.push_back("cannot open function tag: " +
                                    fileEntry.path().string());
            return result;
          }
          std::string json{std::istreambuf_iterator<char>(ifs), {}};
          bool replace = false;
          std::vector<TagLoader::Entry> entries;
          std::string parseErr;
          if (!TagLoader::parseTagJson(json, replace, entries, parseErr)) {
            result.ok = false;
            result.errors.push_back("invalid function tag " + tagId + ": " +
                                    parseErr);
            return result;
          }
          auto &target = tagDefs[tagId];
          if (replace)
            target.clear();
          target.insert(target.end(), entries.begin(), entries.end());
        }
      }
    }
  }

  // Validate function tag cycles and required targets.
  for (const auto &[tagId, entries] : tagDefs) {
    std::vector<std::string> resolvedTargets;
    for (const auto &entry : entries) {
      if (entry.tag) {
        if (entry.required && !tagDefs.contains(entry.id)) {
          result.ok = false;
          result.errors.push_back("missing required function tag #" + entry.id +
                                  " referenced by #" + tagId);
          return result;
        }
        if (tagDefs.contains(entry.id))
          resolvedTargets.push_back("#" + entry.id);
      } else {
        if (entry.required && !result.functions.contains(entry.id)) {
          result.ok = false;
          result.errors.push_back("missing required function " + entry.id +
                                  " referenced by #" + tagId);
          return result;
        }
        if (result.functions.contains(entry.id))
          resolvedTargets.push_back(entry.id);
      }
    }
    result.functionTags[tagId] = std::move(resolvedTargets);
  }

  // Detect function tag cycles.
  std::function<bool(const std::string &, std::set<std::string> &,
                     std::set<std::string> &)>
      hasCycle = [&](const std::string &cur, std::set<std::string> &visiting,
                     std::set<std::string> &visited) -> bool {
    if (visited.contains(cur))
      return false;
    if (!visiting.insert(cur).second)
      return true;
    if (auto it = result.functionTags.find(cur);
        it != result.functionTags.end()) {
      for (const auto &ref : it->second) {
        if (ref.starts_with('#') &&
            hasCycle(ref.substr(1), visiting, visited)) {
          return true;
        }
      }
    }
    visiting.erase(cur);
    visited.insert(cur);
    return false;
  };
  std::set<std::string> visited;
  for (const auto &[tagId, _] : result.functionTags) {
    std::set<std::string> visiting;
    if (hasCycle(tagId, visiting, visited)) {
      result.ok = false;
      result.errors.push_back("cyclic function tag detected at #" + tagId);
      return result;
    }
  }

  return result;
}

TransactionalReloadResult reloadDataPacksTransactional(
    const TransactionalReloadTargets &targets,
    const std::vector<std::filesystem::path> &nextPacks) {
  TransactionalReloadResult result;

  // 1. Pre-load functions & function tags (non-mutating).
  DataPackFunctionLoadResult fnRes = loadDataPackFunctions(nextPacks);
  if (!fnRes.ok) {
    result.diagnostics = std::move(fnRes.errors);
    return result;
  }

  // 2. Pre-load advancements (non-mutating).
  AdvancementRegistry candidateAdv;
  if (targets.advancements != nullptr) {
    candidateAdv = AdvancementRegistry::createBuiltinVanilla();
    for (const auto &pack : nextPacks) {
      const auto advStats = candidateAdv.loadDatapackDirectory(pack);
      if (advStats.parseErrors > 0) {
        result.diagnostics = advStats.errors;
        return result;
      }
    }
  }

  // 3. Pre-load recipe catalog (non-mutating).
  RecipeDisplayCatalog candidateRecipes;
  if (targets.recipeCatalog != nullptr) {
    candidateRecipes = RecipeDisplayCatalog::defaultCatalog();
    for (const auto &pack : nextPacks) {
      if (!candidateRecipes.loadDatapackDirectory(pack)) {
        result.diagnostics.push_back("failed to load recipes from pack: " +
                                     pack.string());
        return result;
      }
    }
  }

  // 4. Reload all 5 tag registries across all dimensions, rolling back on any failure.
  std::vector<World *> mutatedWorlds;
  auto rollbackWorlds = [&]() {
    for (World *w : mutatedWorlds) {
      if (w != nullptr)
        (void)w->reloadTags(targets.previousPacks);
    }
  };

  for (World *w : targets.worlds) {
    if (!w)
      continue;
    const TagReloadResult tagRes = w->reloadTags(nextPacks);
    for (const auto &diag : tagRes.diagnostics)
      result.diagnostics.push_back(diag);
    if (!tagRes.applied) {
      rollbackWorlds();
      return result;
    }
    mutatedWorlds.push_back(w);
    if (targets.extraWorldValidator) {
      std::string err;
      if (!targets.extraWorldValidator(*w, nextPacks, &err)) {
        if (!err.empty())
          result.diagnostics.push_back(std::move(err));
        rollbackWorlds();
        return result;
      }
    }
  }

  // 5. All worlds succeeded: commit functions, functionTags, advancements, recipes.
  for (World *w : targets.worlds) {
    if (!w)
      continue;
    w->functions = fnRes.functions;
    w->functionTags = fnRes.functionTags;
  }
  if (targets.advancements != nullptr)
    *targets.advancements = std::move(candidateAdv);
  if (targets.recipeCatalog != nullptr)
    *targets.recipeCatalog = std::move(candidateRecipes);

  result.applied = true;
  result.activePacks = nextPacks;
  return result;
}

} // namespace tuff::net
