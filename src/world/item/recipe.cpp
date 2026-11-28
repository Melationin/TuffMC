#include "redstone/world/item/recipe.hpp"

#include "picojson.h"
#include "redstone/world/item/enchantment.hpp"
#include "redstone/world/item/item.hpp"
#include "redstone/world/item/item_tags.hpp"

#include <algorithm>
#include <fstream>
#include <iterator>
#include <limits>
#include <map>
#include <unordered_set>

namespace redstone {
namespace {

std::string normalizeId(std::string_view raw) {
  std::string s(raw);
  if (!s.empty() && s.find(':') == std::string::npos)
    s.insert(0, "minecraft:");
  return s;
}

bool parseIngredientNode(const picojson::value &node, RecipeIngredient &out,
                         std::string &err) {
  auto addToken = [&](std::string_view token) -> bool {
    if (token.empty()) {
      err = "empty ingredient token";
      return false;
    }
    if (token.front() == '#') {
      out.tagIds.push_back(normalizeId(token.substr(1)));
    } else {
      out.itemIds.push_back(normalizeId(token));
    }
    return true;
  };
  if (node.is<std::string>()) {
    return addToken(node.get<std::string>());
  }
  if (node.is<picojson::array>()) {
    const auto &arr = node.get<picojson::array>();
    if (arr.empty()) {
      err = "empty ingredient array";
      return false;
    }
    for (const auto &el : arr) {
      if (!el.is<std::string>() || !addToken(el.get<std::string>())) {
        if (err.empty())
          err = "invalid element in ingredient array";
        return false;
      }
    }
    return true;
  }
  err = "expected string or array for ingredient";
  return false;
}

bool parseResultNode(const picojson::value &node, ItemStack &out,
                     std::string &err) {
  if (node.is<std::string>()) {
    const std::string id = normalizeId(node.get<std::string>());
    out = itemStack(id, 1);
    if (out.empty()) {
      err = "unknown result item: " + id;
      return false;
    }
    return true;
  }
  if (!node.is<picojson::object>()) {
    err = "expected object or string for result";
    return false;
  }
  const auto &obj = node.get<picojson::object>();
  const auto idIt = obj.find("id");
  if (idIt == obj.end() || !idIt->second.is<std::string>()) {
    err = "result missing string id";
    return false;
  }
  int count = 1;
  if (const auto countIt = obj.find("count"); countIt != obj.end()) {
    if (!countIt->second.is<double>()) {
      err = "result count is not numeric";
      return false;
    }
    count = static_cast<int>(countIt->second.get<double>());
    if (count < 1 || count > 99) {
      err = "result count out of range";
      return false;
    }
  }
  const std::string id = normalizeId(idIt->second.get<std::string>());
  if (!itemByName(id)) {
    err = "unknown result item: " + id;
    return false;
  }
  out = itemStack(id, count);
  return !out.empty();
}

bool parseMaterialCount(const picojson::value &node, int &outMin, int &outMax) {
  if (node.is<double>()) {
    const int v = static_cast<int>(node.get<double>());
    outMin = v;
    outMax = v;
    return true;
  }
  if (node.is<picojson::object>()) {
    const auto &obj = node.get<picojson::object>();
    outMin = 1;
    outMax = 8;
    if (const auto it = obj.find("min"); it != obj.end() && it->second.is<double>())
      outMin = static_cast<int>(it->second.get<double>());
    if (const auto it = obj.find("max"); it != obj.end() && it->second.is<double>())
      outMax = static_cast<int>(it->second.get<double>());
    return outMin <= outMax;
  }
  return false;
}

bool shrinkPattern(const std::vector<std::string> &rawLines,
                   std::vector<std::string> &shrunkOut, std::string &err) {
  if (rawLines.empty() || rawLines.size() > 3) {
    err = "invalid shaped pattern row count";
    return false;
  }
  const std::size_t rowLen = rawLines.front().size();
  if (rowLen == 0 || rowLen > 3) {
    err = "invalid shaped pattern column count";
    return false;
  }
  for (const auto &line : rawLines) {
    if (line.size() != rowLen) {
      err = "inconsistent shaped pattern line lengths";
      return false;
    }
  }

  int left = std::numeric_limits<int>::max();
  int right = -1;
  int top = 0;
  int bottom = 0;
  for (int i = 0; i < static_cast<int>(rawLines.size()); ++i) {
    const std::string &line = rawLines[static_cast<std::size_t>(i)];
    int firstNonSpace = -1;
    int lastNonSpace = -1;
    for (int x = 0; x < static_cast<int>(line.size()); ++x) {
      if (line[static_cast<std::size_t>(x)] != ' ') {
        if (firstNonSpace < 0)
          firstNonSpace = x;
        lastNonSpace = x;
      }
    }
    if (lastNonSpace < 0) {
      if (top == i)
        ++top;
      ++bottom;
    } else {
      left = std::min(left, firstNonSpace);
      right = std::max(right, lastNonSpace);
      bottom = 0;
    }
  }
  const int height = static_cast<int>(rawLines.size()) - top - bottom;
  if (height <= 0 || right < left) {
    shrunkOut.assign(1, std::string{});
    return true;
  }
  shrunkOut.clear();
  for (int r = 0; r < height; ++r) {
    const std::string &line = rawLines[static_cast<std::size_t>(top + r)];
    shrunkOut.push_back(line.substr(static_cast<std::size_t>(left),
                                    static_cast<std::size_t>(right - left + 1)));
  }
  return true;
}

bool matchShapedGrid(const CraftingRecipe &recipe, int subW, int subH,
                     int minX, int minY, int gridWidth,
                     std::span<const ItemStack> slots, bool mirror) {
  if (subW != recipe.width || subH != recipe.height)
    return false;
  for (int y = 0; y < subH; ++y) {
    for (int x = 0; x < subW; ++x) {
      const int rx = mirror ? (recipe.width - 1 - x) : x;
      const auto &expected =
          recipe.shapedSlots[static_cast<std::size_t>(y * recipe.width + rx)];
      const ItemStack &actual =
          slots[static_cast<std::size_t>((minY + y) * gridWidth + (minX + x))];
      if (!expected) {
        if (!actual.empty())
          return false;
      } else {
        if (!expected->matches(actual))
          return false;
      }
    }
  }
  return true;
}

bool matchShapelessRecursive(
    const std::vector<RecipeIngredient> &ingredients, std::size_t ingIdx,
    const std::vector<const ItemStack *> &nonEmpty, std::uint16_t usedMask) {
  if (ingIdx == ingredients.size())
    return true;
  const RecipeIngredient &ing = ingredients[ingIdx];
  for (std::size_t s = 0; s < nonEmpty.size(); ++s) {
    if ((usedMask & (1u << s)) != 0)
      continue;
    if (ing.matches(*nonEmpty[s]) &&
        matchShapelessRecursive(ingredients, ingIdx + 1, nonEmpty,
                                static_cast<std::uint16_t>(usedMask | (1u << s)))) {
      return true;
    }
  }
  return false;
}

std::optional<ItemStack>
tryRepairItem(const std::vector<const ItemStack *> &nonEmpty) {
  if (nonEmpty.size() != 2)
    return std::nullopt;
  const ItemStack &first = *nonEmpty[0];
  const ItemStack &second = *nonEmpty[1];
  const Item *itemDef = first.item();
  if (!itemDef || second.item() != itemDef || first.count != 1 ||
      second.count != 1 || !first.isDamageableItem() ||
      !second.isDamageableItem()) {
    return std::nullopt;
  }
  const int maxDmg = std::max(first.maxDamage(), second.maxDamage());
  if (maxDmg <= 0)
    return std::nullopt;
  const int rem1 = maxDmg - first.damageValue();
  const int rem2 = maxDmg - second.damageValue();
  const int rem = rem1 + rem2 + maxDmg * 5 / 100;
  const int newDmg = std::max(maxDmg - rem, 0);

  ItemStack result = itemStack(*itemDef, 1);
  ItemComponentData comp;
  if (newDmg > 0)
    comp.damage = newDmg;
  auto preserveCurse = [&](std::string_view enchId) {
    if (enchId != "minecraft:binding_curse" &&
        enchId != "minecraft:vanishing_curse") {
      return;
    }
    const int lvl =
        std::max(first.enchantmentLevel(enchId), second.enchantmentLevel(enchId));
    if (lvl > 0)
      comp.enchantments[std::string(enchId)] = lvl;
  };
  preserveCurse("minecraft:binding_curse");
  preserveCurse("minecraft:vanishing_curse");
  if (!comp.empty())
    result = withItemComponents(std::move(result), std::move(comp));
  return result;
}

} // namespace

bool RecipeIngredient::matches(const ItemStack &stack) const {
  if (stack.empty())
    return false;
  for (const auto &id : itemIds) {
    if (stack.id() == id)
      return true;
  }
  for (const auto &tag : tagIds) {
    const auto res = itemHasTag(stack.id(), tag);
    if (res && *res)
      return true;
  }
  return false;
}

bool RecipeRegistry::loadSingleJson(std::string_view recipeId,
                                    std::string_view jsonText,
                                    std::string &outError) {
  outError.clear();
  ++diagnostics_.filesScanned;
  picojson::value rootVal;
  std::string jsonErr;
  const char *it = jsonText.data();
  picojson::parse(rootVal, it, it + jsonText.size(), &jsonErr);
  if (!jsonErr.empty() || !rootVal.is<picojson::object>()) {
    ++diagnostics_.parseErrors;
    outError = jsonErr.empty() ? "recipe root is not a JSON object" : jsonErr;
    diagnostics_.errors.push_back(std::string(recipeId) + ": " + outError);
    return false;
  }

  const auto &root = rootVal.get<picojson::object>();
  const auto typeIt = root.find("type");
  if (typeIt == root.end() || !typeIt->second.is<std::string>()) {
    ++diagnostics_.parseErrors;
    outError = "recipe missing string type";
    diagnostics_.errors.push_back(std::string(recipeId) + ": " + outError);
    return false;
  }
  const std::string type = normalizeId(typeIt->second.get<std::string>());
  ++diagnostics_.typeCounts[type];
  const std::string normId = normalizeId(recipeId);

  if (type == "minecraft:crafting_shaped") {
    const auto patIt = root.find("pattern");
    const auto keyIt = root.find("key");
    const auto resIt = root.find("result");
    if (patIt == root.end() || !patIt->second.is<picojson::array>() ||
        keyIt == root.end() || !keyIt->second.is<picojson::object>() ||
        resIt == root.end()) {
      ++diagnostics_.parseErrors;
      outError = "invalid crafting_shaped fields";
      diagnostics_.errors.push_back(normId + ": " + outError);
      return false;
    }
    std::vector<std::string> lines;
    for (const auto &rowVal : patIt->second.get<picojson::array>()) {
      if (!rowVal.is<std::string>()) {
        ++diagnostics_.parseErrors;
        outError = "non-string pattern row";
        diagnostics_.errors.push_back(normId + ": " + outError);
        return false;
      }
      lines.push_back(rowVal.get<std::string>());
    }
    std::vector<std::string> shrunk;
    if (!shrinkPattern(lines, shrunk, outError)) {
      ++diagnostics_.parseErrors;
      diagnostics_.errors.push_back(normId + ": " + outError);
      return false;
    }
    std::map<char, RecipeIngredient> keyMap;
    for (const auto &[kStr, kVal] : keyIt->second.get<picojson::object>()) {
      if (kStr.size() != 1 || kStr[0] == ' ') {
        ++diagnostics_.parseErrors;
        outError = "invalid shaped key symbol";
        diagnostics_.errors.push_back(normId + ": " + outError);
        return false;
      }
      RecipeIngredient ing;
      if (!parseIngredientNode(kVal, ing, outError)) {
        ++diagnostics_.parseErrors;
        diagnostics_.errors.push_back(normId + ": " + outError);
        return false;
      }
      keyMap.emplace(kStr[0], std::move(ing));
    }
    CraftingRecipe rec;
    rec.id = normId;
    rec.kind = RecipeKind::CraftingShaped;
    rec.height = static_cast<int>(shrunk.size());
    rec.width = static_cast<int>(shrunk.front().size());
    for (const auto &line : shrunk) {
      for (char ch : line) {
        if (ch == ' ') {
          rec.shapedSlots.push_back(std::nullopt);
        } else {
          const auto symIt = keyMap.find(ch);
          if (symIt == keyMap.end()) {
            ++diagnostics_.parseErrors;
            outError = std::string("undefined pattern symbol: ") + ch;
            diagnostics_.errors.push_back(normId + ": " + outError);
            return false;
          }
          rec.shapedSlots.push_back(symIt->second);
          ++rec.ingredientCount;
        }
      }
    }
    if (!parseResultNode(resIt->second, rec.result, outError)) {
      ++diagnostics_.parseErrors;
      diagnostics_.errors.push_back(normId + ": " + outError);
      return false;
    }
    craftingRecipes_.push_back(std::move(rec));
    ++diagnostics_.loadedCount;
    return true;
  }

  if (type == "minecraft:crafting_shapeless") {
    const auto ingIt = root.find("ingredients");
    const auto resIt = root.find("result");
    if (ingIt == root.end() || !ingIt->second.is<picojson::array>() ||
        resIt == root.end()) {
      ++diagnostics_.parseErrors;
      outError = "invalid crafting_shapeless fields";
      diagnostics_.errors.push_back(normId + ": " + outError);
      return false;
    }
    CraftingRecipe rec;
    rec.id = normId;
    rec.kind = RecipeKind::CraftingShapeless;
    for (const auto &el : ingIt->second.get<picojson::array>()) {
      RecipeIngredient ing;
      if (!parseIngredientNode(el, ing, outError)) {
        ++diagnostics_.parseErrors;
        diagnostics_.errors.push_back(normId + ": " + outError);
        return false;
      }
      rec.shapelessIngredients.push_back(std::move(ing));
    }
    rec.ingredientCount = static_cast<int>(rec.shapelessIngredients.size());
    if (!parseResultNode(resIt->second, rec.result, outError)) {
      ++diagnostics_.parseErrors;
      diagnostics_.errors.push_back(normId + ": " + outError);
      return false;
    }
    craftingRecipes_.push_back(std::move(rec));
    ++diagnostics_.loadedCount;
    return true;
  }

  if (type == "minecraft:crafting_transmute") {
    const auto inIt = root.find("input");
    const auto matIt = root.find("material");
    const auto resIt = root.find("result");
    if (inIt == root.end() || matIt == root.end() || resIt == root.end()) {
      ++diagnostics_.parseErrors;
      outError = "invalid crafting_transmute fields";
      diagnostics_.errors.push_back(normId + ": " + outError);
      return false;
    }
    CraftingRecipe rec;
    rec.id = normId;
    rec.kind = RecipeKind::CraftingTransmute;
    if (!parseIngredientNode(inIt->second, rec.transmuteInput, outError) ||
        !parseIngredientNode(matIt->second, rec.transmuteMaterial, outError) ||
        !parseResultNode(resIt->second, rec.result, outError)) {
      ++diagnostics_.parseErrors;
      diagnostics_.errors.push_back(normId + ": " + outError);
      return false;
    }
    if (const auto mcIt = root.find("material_count"); mcIt != root.end()) {
      if (!parseMaterialCount(mcIt->second, rec.minMaterialCount,
                              rec.maxMaterialCount)) {
        ++diagnostics_.parseErrors;
        outError = "invalid material_count";
        diagnostics_.errors.push_back(normId + ": " + outError);
        return false;
      }
    }
    if (const auto addIt = root.find("add_material_count_to_result");
        addIt != root.end() && addIt->second.is<bool>()) {
      rec.addMaterialCountToResult = addIt->second.get<bool>();
    }
    craftingRecipes_.push_back(std::move(rec));
    ++diagnostics_.loadedCount;
    return true;
  }

  if (type == "minecraft:crafting_imbue") {
    const auto srcIt = root.find("source");
    const auto matIt = root.find("material");
    const auto resIt = root.find("result");
    if (srcIt == root.end() || matIt == root.end() || resIt == root.end()) {
      ++diagnostics_.parseErrors;
      outError = "invalid crafting_imbue fields";
      diagnostics_.errors.push_back(normId + ": " + outError);
      return false;
    }
    CraftingRecipe rec;
    rec.id = normId;
    rec.kind = RecipeKind::CraftingImbue;
    if (!parseIngredientNode(srcIt->second, rec.imbueSource, outError) ||
        !parseIngredientNode(matIt->second, rec.imbueMaterial, outError) ||
        !parseResultNode(resIt->second, rec.result, outError)) {
      ++diagnostics_.parseErrors;
      diagnostics_.errors.push_back(normId + ": " + outError);
      return false;
    }
    craftingRecipes_.push_back(std::move(rec));
    ++diagnostics_.loadedCount;
    return true;
  }

  if (type == "minecraft:crafting_special_repairitem") {
    hasRepairItemRecipe_ = true;
    ++diagnostics_.loadedCount;
    return true;
  }

  if (type == "minecraft:smelting" || type == "minecraft:blasting" ||
      type == "minecraft:smoking") {
    const auto ingIt = root.find("ingredient");
    const auto resIt = root.find("result");
    if (ingIt == root.end() || resIt == root.end()) {
      ++diagnostics_.parseErrors;
      outError = "invalid cooking recipe fields";
      diagnostics_.errors.push_back(normId + ": " + outError);
      return false;
    }
    CookingRecipe rec;
    rec.id = normId;
    rec.kind = (type == "minecraft:smelting")
                   ? RecipeKind::Smelting
                   : (type == "minecraft:blasting" ? RecipeKind::Blasting
                                                   : RecipeKind::Smoking);
    rec.cookingTime = (rec.kind == RecipeKind::Smelting) ? 200 : 100;
    if (const auto expIt = root.find("experience");
        expIt != root.end() && expIt->second.is<double>()) {
      rec.experience = static_cast<float>(expIt->second.get<double>());
    }
    if (const auto timeIt = root.find("cookingtime");
        timeIt != root.end() && timeIt->second.is<double>()) {
      rec.cookingTime =
          std::max(1, static_cast<int>(timeIt->second.get<double>()));
    }
    if (!parseIngredientNode(ingIt->second, rec.ingredient, outError) ||
        !parseResultNode(resIt->second, rec.result, outError)) {
      ++diagnostics_.parseErrors;
      diagnostics_.errors.push_back(normId + ": " + outError);
      return false;
    }
    cookingRecipes_.push_back(std::move(rec));
    ++diagnostics_.loadedCount;
    return true;
  }

  // TODO(Batch3-tail): stonecutting, smithing_transform, smithing_trim,
  // campfire_cooking, crafting_dye (leather armor dyeing),
  // crafting_special_{bannerduplicate,bookcloning,firework_rocket,firework_star,
  // firework_star_fade,mapextending,shielddecoration}, and crafting_decorated_pot.
  ++diagnostics_.deferredCounts[type];
  return true;
}

bool RecipeRegistry::load(const std::filesystem::path &dir) {
  craftingRecipes_.clear();
  cookingRecipes_.clear();
  hasRepairItemRecipe_ = false;
  diagnostics_ = Diagnostics{};

  if (!std::filesystem::exists(dir) || !std::filesystem::is_directory(dir))
    return false;

  std::vector<std::filesystem::path> files;
  for (const auto &entry : std::filesystem::recursive_directory_iterator(dir)) {
    if (entry.is_regular_file() && entry.path().extension() == ".json")
      files.push_back(entry.path());
  }
  std::sort(files.begin(), files.end());

  for (const auto &path : files) {
    std::ifstream ifs(path, std::ios::binary);
    if (!ifs) {
      ++diagnostics_.parseErrors;
      diagnostics_.errors.push_back(path.string() + ": failed to open");
      continue;
    }
    std::string content((std::istreambuf_iterator<char>(ifs)),
                        std::istreambuf_iterator<char>());
    auto rel = std::filesystem::relative(path, dir);
    rel.replace_extension();
    std::string id = "minecraft:" + rel.generic_string();
    std::string err;
    (void)loadSingleJson(id, content, err);
  }
  return diagnostics_.parseErrors == 0;
}

std::optional<CraftingRecipeMatch>
RecipeRegistry::matchCrafting(int gridWidth, int gridHeight,
                              std::span<const ItemStack> slots) const {
  if (gridWidth <= 0 || gridHeight <= 0 ||
      slots.size() < static_cast<std::size_t>(gridWidth * gridHeight)) {
    return std::nullopt;
  }

  std::vector<const ItemStack *> nonEmpty;
  int minX = gridWidth;
  int minY = gridHeight;
  int maxX = -1;
  int maxY = -1;
  for (int y = 0; y < gridHeight; ++y) {
    for (int x = 0; x < gridWidth; ++x) {
      const ItemStack &s =
          slots[static_cast<std::size_t>(y * gridWidth + x)];
      if (!s.empty()) {
        nonEmpty.push_back(&s);
        minX = std::min(minX, x);
        minY = std::min(minY, y);
        maxX = std::max(maxX, x);
        maxY = std::max(maxY, y);
      }
    }
  }
  if (nonEmpty.empty())
    return std::nullopt;

  const int subW = maxX - minX + 1;
  const int subH = maxY - minY + 1;
  const int ingCount = static_cast<int>(nonEmpty.size());

  for (const CraftingRecipe &rec : craftingRecipes_) {
    if (rec.kind == RecipeKind::CraftingShaped) {
      if (ingCount != rec.ingredientCount)
        continue;
      if (matchShapedGrid(rec, subW, subH, minX, minY, gridWidth, slots, false) ||
          matchShapedGrid(rec, subW, subH, minX, minY, gridWidth, slots, true)) {
        return CraftingRecipeMatch{rec.id, rec.result, false};
      }
    } else if (rec.kind == RecipeKind::CraftingShapeless) {
      if (ingCount != rec.ingredientCount)
        continue;
      if (matchShapelessRecursive(rec.shapelessIngredients, 0, nonEmpty, 0)) {
        return CraftingRecipeMatch{rec.id, rec.result, false};
      }
    } else if (rec.kind == RecipeKind::CraftingTransmute) {
      if (ingCount < 1 + rec.minMaterialCount ||
          ingCount > 1 + rec.maxMaterialCount) {
        continue;
      }
      const ItemStack *matchedInput = nullptr;
      int matMatches = 0;
      bool valid = true;
      for (const ItemStack *s : nonEmpty) {
        if (!matchedInput && rec.transmuteInput.matches(*s)) {
          matchedInput = s;
        } else if (rec.transmuteMaterial.matches(*s)) {
          ++matMatches;
        } else {
          valid = false;
          break;
        }
      }
      if (valid && matchedInput && matMatches >= rec.minMaterialCount &&
          matMatches <= rec.maxMaterialCount &&
          !matchedInput->isSameItem(rec.result)) {
        ItemStack out = rec.result;
        if (matchedInput->components)
          out.components = matchedInput->components;
        if (rec.addMaterialCountToResult)
          out.count += matMatches;
        return CraftingRecipeMatch{rec.id, std::move(out), false};
      }
    } else if (rec.kind == RecipeKind::CraftingImbue) {
      if (gridWidth == 3 && gridHeight == 3 && ingCount == 9) {
        const ItemStack &center = slots[4];
        if (rec.imbueSource.matches(center)) {
          bool outerOk = true;
          for (int i = 0; i < 9; ++i) {
            if (i != 4 && !rec.imbueMaterial.matches(slots[static_cast<std::size_t>(i)])) {
              outerOk = false;
              break;
            }
          }
          if (outerOk) {
            ItemStack out = rec.result;
            if (center.components) {
              ItemComponentData comp;
              comp.potionId = center.components->potionId;
              comp.potionCustomColor = center.components->potionCustomColor;
              comp.potionCustomEffects = center.components->potionCustomEffects;
              comp.potionCustomName = center.components->potionCustomName;
              if (!comp.empty())
                out = withItemComponents(std::move(out), std::move(comp));
            }
            return CraftingRecipeMatch{rec.id, std::move(out), false};
          }
        }
      }
    }
  }

  if (hasRepairItemRecipe_) {
    if (auto repaired = tryRepairItem(nonEmpty)) {
      return CraftingRecipeMatch{"minecraft:repair_item", std::move(*repaired),
                                 true};
    }
  }
  return std::nullopt;
}

const CookingRecipe *RecipeRegistry::matchCooking(RecipeKind kind,
                                                  const ItemStack &input) const {
  if (input.empty())
    return nullptr;
  for (const CookingRecipe &rec : cookingRecipes_) {
    if (rec.kind == kind && rec.ingredient.matches(input))
      return &rec;
  }
  return nullptr;
}

std::vector<ItemStack>
RecipeRegistry::remainingItemsForCrafting(std::span<const ItemStack> slots,
                                          bool repairSpecial) {
  std::vector<ItemStack> rem(slots.size());
  if (repairSpecial)
    return rem;
  for (std::size_t i = 0; i < slots.size(); ++i) {
    const Item *def = slots[i].item();
    if (!def)
      continue;
    const std::string_view remId = def->craftingRemainderItem();
    if (!remId.empty())
      rem[i] = itemStack(std::string(remId), 1);
  }
  return rem;
}

float RecipeRegistry::cookingRecipeExperience(std::string_view recipeId) const {
  for (const auto &r : cookingRecipes_) {
    if (r.id == recipeId)
      return r.experience;
  }
  return 0.0f;
}

std::filesystem::path discoverDefaultRecipeDirectory() {
  std::vector<std::filesystem::path> candidates;
#ifdef REDSTONE_ASSET_DIR
  candidates.push_back(std::filesystem::path(REDSTONE_ASSET_DIR) / "recipe26_1");
#endif
  candidates.push_back("assets/recipe26_1");
  candidates.push_back("../assets/recipe26_1");
  candidates.push_back("../../assets/recipe26_1");
  for (const auto &p : candidates) {
    if (std::filesystem::exists(p) && std::filesystem::is_directory(p))
      return p;
  }
  return "assets/recipe26_1";
}

const RecipeRegistry &defaultRecipeRegistry() {
  static const RecipeRegistry *instance = []() {
    auto *reg = new RecipeRegistry();
    (void)reg->load(discoverDefaultRecipeDirectory());
    return reg;
  }();
  return *instance;
}

} // namespace redstone
