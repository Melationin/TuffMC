#include "tuff/world/item/recipe.hpp"

#include "picojson.h"
#include "tuff/world/item/enchantment.hpp"
#include "tuff/world/item/item.hpp"
#include "tuff/world/item/item_tags.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <fstream>
#include <iterator>
#include <limits>
#include <map>
#include <stdexcept>
#include <unordered_set>

namespace tuff {
namespace {

constexpr std::size_t kMaxShapelessIngredients = 9;

std::string normalizeId(std::string_view raw) {
  std::string s(raw);
  if (!s.empty() && s.find(':') == std::string::npos)
    s.insert(0, "minecraft:");
  return s;
}

std::string_view stripMinecraftPrefix(std::string_view raw) {
  constexpr std::string_view kPrefix = "minecraft:";
  if (raw.starts_with(kPrefix))
    raw.remove_prefix(kPrefix.size());
  return raw;
}

struct DyeColorInfo {
  std::string_view name;
  std::string_view dyeItemId;
  std::string_view bannerItemId;
  std::uint32_t textureDiffuseColor;
  std::int32_t fireworkColor;
};

constexpr std::array<DyeColorInfo, 16> kDyeColors{{
    {"white", "minecraft:white_dye", "minecraft:white_banner", 16383998u, 15790320},
    {"orange", "minecraft:orange_dye", "minecraft:orange_banner", 16351261u, 15435844},
    {"magenta", "minecraft:magenta_dye", "minecraft:magenta_banner", 13061821u, 12801229},
    {"light_blue", "minecraft:light_blue_dye", "minecraft:light_blue_banner", 3847130u, 6719955},
    {"yellow", "minecraft:yellow_dye", "minecraft:yellow_banner", 16701501u, 14602026},
    {"lime", "minecraft:lime_dye", "minecraft:lime_banner", 8439583u, 4312372},
    {"pink", "minecraft:pink_dye", "minecraft:pink_banner", 15961002u, 14188952},
    {"gray", "minecraft:gray_dye", "minecraft:gray_banner", 4673362u, 4408131},
    {"light_gray", "minecraft:light_gray_dye", "minecraft:light_gray_banner", 10329495u, 11250603},
    {"cyan", "minecraft:cyan_dye", "minecraft:cyan_banner", 1481884u, 2651799},
    {"purple", "minecraft:purple_dye", "minecraft:purple_banner", 8991416u, 8073150},
    {"blue", "minecraft:blue_dye", "minecraft:blue_banner", 3949738u, 2437522},
    {"brown", "minecraft:brown_dye", "minecraft:brown_banner", 8606770u, 5320730},
    {"green", "minecraft:green_dye", "minecraft:green_banner", 6192150u, 3887386},
    {"red", "minecraft:red_dye", "minecraft:red_banner", 11546150u, 11743532},
    {"black", "minecraft:black_dye", "minecraft:black_banner", 1908001u, 1973019},
}};

const DyeColorInfo *findDyeByName(std::string_view name) {
  const std::string_view shortName = stripMinecraftPrefix(name);
  for (const auto &info : kDyeColors) {
    if (info.name == shortName)
      return &info;
  }
  return nullptr;
}

const DyeColorInfo *dyeColorForStack(const ItemStack &stack) {
  if (stack.empty())
    return nullptr;
  if (stack.components) {
    const auto &extra = stack.components->extraComponents;
    if (auto it = extra.find("minecraft:dye"); it != extra.end()) {
      if (it->second.isString())
        return findDyeByName(it->second.asStringView());
      return nullptr;
    }
  }
  const std::string_view id = stack.id();
  for (const auto &info : kDyeColors) {
    if (info.dyeItemId == id)
      return &info;
  }
  return nullptr;
}

const DyeColorInfo *bannerColorForStack(const ItemStack &stack) {
  if (stack.empty() || !stack.item() ||
      stack.item()->behavior() != ItemBehaviorKind::Banner) {
    return nullptr;
  }
  const std::string_view id = stack.id();
  for (const auto &info : kDyeColors) {
    if (info.bannerItemId == id)
      return &info;
  }
  return nullptr;
}

std::uint32_t applyDyesRgb(std::optional<std::uint32_t> currentDye,
                           std::span<const std::uint32_t> dyeDiffuseColors) {
  int redTotal = 0;
  int greenTotal = 0;
  int blueTotal = 0;
  int intensityTotal = 0;
  int colorCount = 0;
  auto addRgb = [&](std::uint32_t rgb) {
    const int r = static_cast<int>((rgb >> 16) & 0xFFu);
    const int g = static_cast<int>((rgb >> 8) & 0xFFu);
    const int b = static_cast<int>(rgb & 0xFFu);
    intensityTotal += std::max(r, std::max(g, b));
    redTotal += r;
    greenTotal += g;
    blueTotal += b;
    ++colorCount;
  };
  if (currentDye)
    addRgb(*currentDye);
  for (std::uint32_t rgb : dyeDiffuseColors)
    addRgb(rgb);
  if (colorCount == 0)
    return 0;
  int r = redTotal / colorCount;
  int g = greenTotal / colorCount;
  int b = blueTotal / colorCount;
  const float avgIntensity =
      static_cast<float>(intensityTotal) / static_cast<float>(colorCount);
  const float resultIntensity = static_cast<float>(std::max(r, std::max(g, b)));
  if (resultIntensity > 0.0f) {
    r = static_cast<int>(static_cast<float>(r) * avgIntensity / resultIntensity);
    g = static_cast<int>(static_cast<float>(g) * avgIntensity / resultIntensity);
    b = static_cast<int>(static_cast<float>(b) * avgIntensity / resultIntensity);
  }
  return (static_cast<std::uint32_t>(r & 0xFF) << 16) |
         (static_cast<std::uint32_t>(g & 0xFF) << 8) |
         static_cast<std::uint32_t>(b & 0xFF);
}

struct TrimMaterialMapping {
  std::string_view itemId;
  std::string_view materialId;
};

constexpr std::array<TrimMaterialMapping, 11> kVanillaTrimMaterials{{
    {"minecraft:amethyst_shard", "minecraft:amethyst"},
    {"minecraft:copper_ingot", "minecraft:copper"},
    {"minecraft:diamond", "minecraft:diamond"},
    {"minecraft:emerald", "minecraft:emerald"},
    {"minecraft:gold_ingot", "minecraft:gold"},
    {"minecraft:iron_ingot", "minecraft:iron"},
    {"minecraft:lapis_lazuli", "minecraft:lapis"},
    {"minecraft:netherite_ingot", "minecraft:netherite"},
    {"minecraft:quartz", "minecraft:quartz"},
    {"minecraft:redstone", "minecraft:redstone"},
    {"minecraft:resin_brick", "minecraft:resin"},
}};

std::optional<std::string> trimMaterialForStack(const ItemStack &stack) {
  if (stack.empty())
    return std::nullopt;
  if (stack.components) {
    const auto &extra = stack.components->extraComponents;
    if (auto it = extra.find("minecraft:provides_trim_material");
        it != extra.end() && it->second.isString() &&
        !it->second.asStringView().empty()) {
      return normalizeId(it->second.asStringView());
    }
  }
  const std::string_view id = stack.id();
  for (const auto &entry : kVanillaTrimMaterials) {
    if (entry.itemId == id)
      return std::string(entry.materialId);
  }
  return std::nullopt;
}

std::size_t bannerPatternCount(const ItemStack &stack) {
  if (stack.empty() || !stack.components)
    return 0;
  const auto &extra = stack.components->extraComponents;
  auto it = extra.find("minecraft:banner_patterns");
  if (it == extra.end() || !it->second.isList())
    return 0;
  return it->second.asList().size();
}

std::optional<int> writtenBookGeneration(const ItemStack &stack) {
  if (stack.empty() || !stack.components)
    return std::nullopt;
  if (stack.components->writtenBookContent)
    return stack.components->writtenBookContent->generation;
  const auto &extra = stack.components->extraComponents;
  auto it = extra.find("minecraft:written_book_content");
  if (it == extra.end() || !it->second.isCompound())
    return std::nullopt;
  return static_cast<int>(nbt_util::getInt(it->second, "generation").value_or(0));
}

bool isValidFireworkShape(std::string_view shape) {
  return shape == "small_ball" || shape == "large_ball" || shape == "star" ||
         shape == "creeper" || shape == "burst";
}

std::uint8_t fireworkShapeIdFromName(std::string_view shape) noexcept {
  if (shape == "large_ball")
    return 1;
  if (shape == "star")
    return 2;
  if (shape == "creeper")
    return 3;
  if (shape == "burst")
    return 4;
  return 0; // small_ball
}

std::optional<std::string> extractFilterableText(const nbt::Tag &tag) {
  if (tag.isString())
    return tag.asString();
  if (tag.isCompound()) {
    if (const nbt::Tag *raw = nbt_util::getField(tag, "raw")) {
      if (raw->isString())
        return raw->asString();
      if (raw->isCompound()) {
        if (auto txt = nbt_util::getString(*raw, "text"))
          return std::string(*txt);
      }
    }
    if (auto txt = nbt_util::getString(tag, "text"))
      return std::string(*txt);
  }
  return std::nullopt;
}

std::optional<FireworkExplosionData>
extractLegacyFireworkExplosion(const nbt::Tag &tag) {
  if (!tag.isCompound())
    return std::nullopt;
  FireworkExplosionData exp;
  if (auto shape = nbt_util::getString(tag, "shape"))
    exp.shape = fireworkShapeIdFromName(*shape);
  auto readInts = [](const nbt::Tag &arr, std::vector<std::int32_t> &out) {
    if (arr.isIntArray()) {
      const auto &v = arr.asInts();
      out.assign(v.begin(), v.end());
    } else if (arr.isList()) {
      for (const nbt::Tag &el : arr.asList()) {
        if (el.isInteger())
          out.push_back(static_cast<std::int32_t>(el.asNumber()));
      }
    }
  };
  if (const nbt::Tag *colors = nbt_util::getField(tag, "colors"))
    readInts(*colors, exp.colors);
  if (const nbt::Tag *fade = nbt_util::getField(tag, "fade_colors"))
    readInts(*fade, exp.fadeColors);
  exp.hasTrail = nbt_util::getBool(tag, "has_trail").value_or(false);
  exp.hasTwinkle = nbt_util::getBool(tag, "has_twinkle").value_or(false);
  return exp;
}

nbt::Tag stringListTag(std::span<const std::string> vals) {
  std::vector<nbt::Tag> items;
  items.reserve(vals.size());
  for (const std::string &v : vals)
    items.push_back(nbt_util::strTag(v));
  return nbt::Tag::makeList(8, std::move(items));
}

ItemStack copyWithOriginalComponents(const ItemStack &resultTemplate,
                                     const ItemStack &source,
                                     int extraCount = 0) {
  ItemStack out = resultTemplate;
  out.count = resultTemplate.count + extraCount;
  if (source.components)
    out.components = source.components;
  return out;
}

bool matchOptionalIngredient(const std::optional<RecipeIngredient> &ing,
                             const ItemStack &slot) {
  return ing ? ing->matches(slot) : slot.empty();
}

bool isMapLocked(const ItemStack &mapStack) {
  if (!mapStack.components)
    return false;
  const auto &extra = mapStack.components->extraComponents;
  if (auto it = extra.find("minecraft:map_post_processing"); it != extra.end()) {
    if (it->second.isInteger() && it->second.asNumber() == 0)
      return true;
    if (it->second.isString() &&
        stripMinecraftPrefix(it->second.asStringView()) == "lock")
      return true;
  }
  if (auto it = extra.find("minecraft:custom_data");
      it != extra.end() && it->second.isCompound()) {
    if (nbt_util::getBool(it->second, "locked").value_or(false))
      return true;
  }
  return false;
}

int mapScaleOf(const ItemStack &mapStack) {
  if (!mapStack.components)
    return 0;
  const auto &extra = mapStack.components->extraComponents;
  if (auto it = extra.find("minecraft:custom_data");
      it != extra.end() && it->second.isCompound()) {
    if (auto s = nbt_util::getInt(it->second, "scale"))
      return static_cast<int>(*s);
  }
  return 0;
}

const std::string *findFireworkShape(const CraftingRecipe &rec,
                                     const ItemStack &stack) {
  for (const auto &[shapeName, ing] : rec.fireworkShapes) {
    if (ing.matches(stack))
      return &shapeName;
  }
  return nullptr;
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

bool parseBoundedInteger(const picojson::value &node, int min, int max,
                        int &out) {
  if (!node.is<double>())
    return false;
  const double value = node.get<double>();
  if (!std::isfinite(value) || value < min || value > max ||
      std::trunc(value) != value) {
    return false;
  }
  out = static_cast<int>(value);
  return true;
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
    if (!parseBoundedInteger(countIt->second, 1, 99, count)) {
      err = "result count must be an integer in [1, 99]";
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
    if (!parseBoundedInteger(node, 1, 8, outMin))
      return false;
    outMax = outMin;
    return true;
  }
  if (!node.is<picojson::object>())
    return false;
  const auto &obj = node.get<picojson::object>();
  const auto minIt = obj.find("min");
  const auto maxIt = obj.find("max");
  return minIt != obj.end() && maxIt != obj.end() &&
         parseBoundedInteger(minIt->second, 1, 8, outMin) &&
         parseBoundedInteger(maxIt->second, 1, 8, outMax) && outMin <= outMax;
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
      second.count != 1 || !itemHasComponent(first, "minecraft:max_damage") ||
      !itemHasComponent(second, "minecraft:max_damage") ||
      !itemHasComponent(first, "minecraft:damage") ||
      !itemHasComponent(second, "minecraft:damage")) {
    return std::nullopt;
  }
  const std::int64_t maxA = first.maxDamage();
  const std::int64_t maxB = second.maxDamage();
  const std::int64_t maxOut = std::max(maxA, maxB);
  const auto remA = std::max<std::int64_t>(0, maxA - first.damageValue());
  const auto remB = std::max<std::int64_t>(0, maxB - second.damageValue());
  const std::int64_t bonus = maxOut * 5 / 100;
  const std::int64_t combined = remA + remB + bonus;
  const auto newDamage =
      std::clamp<std::int64_t>(maxOut - combined, 0, maxOut);

  ItemStack result = itemStack(*itemDef, 1);
  ItemComponentData comp;
  if (maxOut != itemDef->maxDamage())
    comp.maxDamage = static_cast<int>(maxOut);
  comp.damage = static_cast<int>(newDamage);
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

std::optional<ItemStack>
tryMatchCraftingDye(const CraftingRecipe &rec,
                    const std::vector<const ItemStack *> &nonEmpty) {
  if (nonEmpty.size() < 2)
    return std::nullopt;
  const ItemStack *target = nullptr;
  std::vector<std::uint32_t> dyeColors;
  for (const ItemStack *s : nonEmpty) {
    if (rec.targetIngredient.matches(*s)) {
      if (target)
        return std::nullopt;
      target = s;
    } else {
      const DyeColorInfo *dye =
          rec.dyeIngredient.matches(*s) ? dyeColorForStack(*s) : nullptr;
      if (!dye)
        return std::nullopt;
      dyeColors.push_back(dye->textureDiffuseColor);
    }
  }
  if (!target || dyeColors.empty())
    return std::nullopt;
  ItemStack out = copyWithOriginalComponents(rec.result, *target);
  ItemComponentData comp =
      out.components ? *out.components : ItemComponentData{};
  comp.dyedColor = applyDyesRgb(comp.dyedColor, dyeColors);
  return withItemComponents(std::move(out), std::move(comp));
}

std::optional<ItemStack>
tryMatchDecoratedPot(const CraftingRecipe &rec, int gridWidth, int gridHeight,
                     int ingCount, std::span<const ItemStack> slots) {
  if (gridWidth != 3 || gridHeight != 3 || ingCount != 4)
    return std::nullopt;
  const ItemStack &back = slots[1];
  const ItemStack &left = slots[3];
  const ItemStack &right = slots[5];
  const ItemStack &front = slots[7];
  if (!rec.potBack.matches(back) || !rec.potLeft.matches(left) ||
      !rec.potRight.matches(right) || !rec.potFront.matches(front)) {
    return std::nullopt;
  }
  ItemStack out = rec.result;
  ItemComponentData comp =
      out.components ? *out.components : ItemComponentData{};
  const std::array<std::string, 4> sherds{
      std::string(back.id()),
      std::string(left.id()),
      std::string(right.id()),
      std::string(front.id()),
  };
  comp.extraComponents["minecraft:pot_decorations"] = stringListTag(sherds);
  return withItemComponents(std::move(out), std::move(comp));
}

std::optional<ItemStack>
tryMatchBannerDuplicate(const CraftingRecipe &rec,
                        const std::vector<const ItemStack *> &nonEmpty) {
  if (nonEmpty.size() != 2)
    return std::nullopt;
  const DyeColorInfo *color = nullptr;
  const ItemStack *source = nullptr;
  const ItemStack *target = nullptr;
  for (const ItemStack *s : nonEmpty) {
    if (!rec.bannerIngredient.matches(*s))
      return std::nullopt;
    const DyeColorInfo *c = bannerColorForStack(*s);
    if (!c)
      return std::nullopt;
    if (!color)
      color = c;
    else if (color != c)
      return std::nullopt;
    const std::size_t patterns = bannerPatternCount(*s);
    if (patterns > 6)
      return std::nullopt;
    if (patterns > 0) {
      if (source)
        return std::nullopt;
      source = s;
    } else {
      if (target)
        return std::nullopt;
      target = s;
    }
  }
  if (!source || !target)
    return std::nullopt;
  return copyWithOriginalComponents(rec.result, *source);
}

std::optional<ItemStack>
tryMatchBookCloning(const CraftingRecipe &rec,
                    const std::vector<const ItemStack *> &nonEmpty) {
  if (nonEmpty.size() < 2)
    return std::nullopt;
  const ItemStack *source = nullptr;
  int materialCount = 0;
  int sourceGen = 0;
  for (const ItemStack *s : nonEmpty) {
    if (rec.imbueSource.matches(*s)) {
      if (source)
        return std::nullopt;
      const auto gen = writtenBookGeneration(*s);
      if (!gen || *gen < rec.minAllowedGeneration ||
          *gen > rec.maxAllowedGeneration || *gen >= 3) {
        return std::nullopt;
      }
      source = s;
      sourceGen = *gen;
    } else if (rec.imbueMaterial.matches(*s)) {
      ++materialCount;
    } else {
      return std::nullopt;
    }
  }
  if (!source || materialCount <= 0)
    return std::nullopt;
  ItemStack out =
      copyWithOriginalComponents(rec.result, *source, materialCount - 1);
  ItemComponentData comp =
      out.components ? *out.components : ItemComponentData{};
  if (comp.writtenBookContent) {
    comp.writtenBookContent->generation = sourceGen + 1;
    comp.extraComponents.erase("minecraft:written_book_content");
  } else if (auto it =
                 comp.extraComponents.find("minecraft:written_book_content");
             it != comp.extraComponents.end() && it->second.isCompound()) {
    WrittenBookContent wb;
    if (const nbt::Tag *titleTag = nbt_util::getField(it->second, "title")) {
      if (auto title = extractFilterableText(*titleTag))
        wb.title = std::move(*title);
    }
    if (auto author = nbt_util::getString(it->second, "author"))
      wb.author = std::string(*author);
    wb.generation = sourceGen + 1;
    if (const nbt::Tag *pages = nbt_util::getField(it->second, "pages");
        pages && pages->isList()) {
      for (const nbt::Tag &entry : pages->asList()) {
        if (auto page = extractFilterableText(entry))
          wb.pages.push_back(std::move(*page));
      }
    }
    wb.resolved = nbt_util::getBool(it->second, "resolved").value_or(false);
    comp.writtenBookContent = std::move(wb);
    comp.extraComponents.erase(it);
  } else {
    return std::nullopt;
  }
  return withItemComponents(std::move(out), std::move(comp));
}

std::optional<ItemStack>
tryMatchFireworkRocket(const CraftingRecipe &rec,
                       std::span<const ItemStack> slots, int ingCount) {
  if (ingCount < 2)
    return std::nullopt;
  bool hasShell = false;
  int fuelCount = 0;
  std::vector<FireworkExplosionData> explosions;
  for (const ItemStack &s : slots) {
    if (s.empty())
      continue;
    if (rec.shellIngredient.matches(s)) {
      if (hasShell)
        return std::nullopt;
      hasShell = true;
    } else if (rec.fuelIngredient.matches(s)) {
      if (++fuelCount > 3)
        return std::nullopt;
    } else if (rec.starIngredient.matches(s)) {
      if (s.components) {
        if (s.components->fireworkExplosion) {
          explosions.push_back(*s.components->fireworkExplosion);
        } else if (auto it = s.components->extraComponents.find(
                       "minecraft:firework_explosion");
                   it != s.components->extraComponents.end()) {
          if (auto exp = extractLegacyFireworkExplosion(it->second))
            explosions.push_back(std::move(*exp));
        }
      }
    } else {
      return std::nullopt;
    }
  }
  if (!hasShell || fuelCount < 1)
    return std::nullopt;
  ItemStack out = rec.result;
  ItemComponentData comp =
      out.components ? *out.components : ItemComponentData{};
  FireworksData fw;
  fw.flightDuration = static_cast<std::uint8_t>(fuelCount);
  fw.explosions = std::move(explosions);
  comp.fireworks = std::move(fw);
  comp.extraComponents.erase("minecraft:fireworks");
  return withItemComponents(std::move(out), std::move(comp));
}

std::optional<ItemStack>
tryMatchFireworkStar(const CraftingRecipe &rec,
                     std::span<const ItemStack> slots, int ingCount) {
  if (ingCount < 2)
    return std::nullopt;
  bool hasFuel = false;
  bool hasShape = false;
  bool hasTrail = false;
  bool hasTwinkle = false;
  std::string shape = "small_ball";
  std::vector<std::int32_t> colors;
  for (const ItemStack &s : slots) {
    if (s.empty())
      continue;
    if (rec.twinkleIngredient.matches(s)) {
      if (hasTwinkle)
        return std::nullopt;
      hasTwinkle = true;
    } else if (rec.trailIngredient.matches(s)) {
      if (hasTrail)
        return std::nullopt;
      hasTrail = true;
    } else if (rec.fuelIngredient.matches(s)) {
      if (hasFuel)
        return std::nullopt;
      hasFuel = true;
    } else if (rec.dyeIngredient.matches(s)) {
      const DyeColorInfo *dye = dyeColorForStack(s);
      if (!dye)
        return std::nullopt;
      colors.push_back(dye->fireworkColor);
    } else {
      const std::string *maybeShape = findFireworkShape(rec, s);
      if (!maybeShape || hasShape)
        return std::nullopt;
      shape = *maybeShape;
      hasShape = true;
    }
  }
  if (!hasFuel || colors.empty())
    return std::nullopt;
  ItemStack out = rec.result;
  ItemComponentData comp =
      out.components ? *out.components : ItemComponentData{};
  FireworkExplosionData exp;
  exp.shape = fireworkShapeIdFromName(shape);
  exp.colors = std::move(colors);
  exp.hasTrail = hasTrail;
  exp.hasTwinkle = hasTwinkle;
  comp.fireworkExplosion = std::move(exp);
  comp.extraComponents.erase("minecraft:firework_explosion");
  return withItemComponents(std::move(out), std::move(comp));
}

std::optional<ItemStack>
tryMatchFireworkStarFade(const CraftingRecipe &rec,
                         std::span<const ItemStack> slots, int ingCount) {
  if (ingCount < 2)
    return std::nullopt;
  const ItemStack *target = nullptr;
  std::vector<std::int32_t> fadeColors;
  for (const ItemStack &s : slots) {
    if (s.empty())
      continue;
    if (rec.dyeIngredient.matches(s)) {
      const DyeColorInfo *dye = dyeColorForStack(s);
      if (!dye)
        return std::nullopt;
      fadeColors.push_back(dye->fireworkColor);
    } else if (rec.targetIngredient.matches(s)) {
      if (target)
        return std::nullopt;
      target = &s;
    } else {
      return std::nullopt;
    }
  }
  if (!target || fadeColors.empty())
    return std::nullopt;
  ItemStack out = copyWithOriginalComponents(rec.result, *target);
  ItemComponentData comp =
      out.components ? *out.components : ItemComponentData{};
  FireworkExplosionData exp;
  if (comp.fireworkExplosion) {
    exp = *comp.fireworkExplosion;
  } else if (auto it = comp.extraComponents.find("minecraft:firework_explosion");
             it != comp.extraComponents.end()) {
    if (auto legacy = extractLegacyFireworkExplosion(it->second))
      exp = std::move(*legacy);
    comp.extraComponents.erase(it);
  }
  exp.fadeColors = std::move(fadeColors);
  comp.fireworkExplosion = std::move(exp);
  return withItemComponents(std::move(out), std::move(comp));
}

std::optional<ItemStack>
tryMatchMapExtending(const CraftingRecipe &rec, int gridWidth, int gridHeight,
                     int ingCount, std::span<const ItemStack> slots) {
  if (gridWidth != 3 || gridHeight != 3 || ingCount != 9)
    return std::nullopt;
  const ItemStack &center = slots[4];
  if (!rec.imbueSource.matches(center))
    return std::nullopt;
  for (int i = 0; i < 9; ++i) {
    if (i != 4 && !rec.imbueMaterial.matches(slots[static_cast<std::size_t>(i)]))
      return std::nullopt;
  }
  std::optional<int> mapId;
  if (center.components) {
    if (center.components->mapId) {
      mapId = center.components->mapId;
    } else if (auto it =
                   center.components->extraComponents.find("minecraft:map_id");
               it != center.components->extraComponents.end() &&
               it->second.isInteger()) {
      mapId = static_cast<int>(it->second.asNumber());
    }
  }
  if (!mapId) {
    return std::nullopt;
  }
  if (isMapLocked(center) || mapScaleOf(center) >= 4)
    return std::nullopt;
  ItemStack out = copyWithOriginalComponents(rec.result, center);
  ItemComponentData comp =
      out.components ? *out.components : ItemComponentData{};
  comp.mapId = *mapId;
  comp.extraComponents.erase("minecraft:map_id");
  comp.extraComponents["minecraft:map_post_processing"] =
      nbt_util::int32Tag(1);
  return withItemComponents(std::move(out), std::move(comp));
}

std::optional<ItemStack>
tryMatchShieldDecoration(const CraftingRecipe &rec,
                         const std::vector<const ItemStack *> &nonEmpty) {
  if (nonEmpty.size() != 2)
    return std::nullopt;
  const ItemStack *banner = nullptr;
  const ItemStack *target = nullptr;
  const DyeColorInfo *bannerColor = nullptr;
  for (const ItemStack *s : nonEmpty) {
    if (rec.bannerIngredient.matches(*s)) {
      const DyeColorInfo *c = bannerColorForStack(*s);
      if (!c)
        return std::nullopt;
      if (banner)
        return std::nullopt;
      banner = s;
      bannerColor = c;
    } else if (rec.targetIngredient.matches(*s)) {
      if (target || bannerPatternCount(*s) > 0)
        return std::nullopt;
      target = s;
    } else {
      return std::nullopt;
    }
  }
  if (!banner || !target || !bannerColor)
    return std::nullopt;
  ItemStack out = copyWithOriginalComponents(rec.result, *target);
  ItemComponentData comp =
      out.components ? *out.components : ItemComponentData{};
  comp.extraComponents["minecraft:base_color"] =
      nbt_util::strTag(std::string(bannerColor->name));
  if (banner->components) {
    const auto &bExtra = banner->components->extraComponents;
    if (auto it = bExtra.find("minecraft:banner_patterns");
        it != bExtra.end() && it->second.isList() &&
        !it->second.asList().empty()) {
      comp.extraComponents["minecraft:banner_patterns"] = it->second;
    } else {
      comp.extraComponents.erase("minecraft:banner_patterns");
    }
  } else {
    comp.extraComponents.erase("minecraft:banner_patterns");
  }
  return withItemComponents(std::move(out), std::move(comp));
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
  try {
    picojson::parse(rootVal, it, it + jsonText.size(), &jsonErr);
  } catch (const std::overflow_error &) {
    ++diagnostics_.parseErrors;
    outError = "JSON number overflow";
    diagnostics_.errors.push_back(std::string(recipeId) + ": " + outError);
    return false;
  }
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
    const auto &ingredients = ingIt->second.get<picojson::array>();
    if (ingredients.empty() || ingredients.size() > kMaxShapelessIngredients) {
      ++diagnostics_.parseErrors;
      outError = "shapeless recipe must have 1 to 9 ingredients";
      diagnostics_.errors.push_back(normId + ": " + outError);
      return false;
    }
    CraftingRecipe rec;
    rec.id = normId;
    rec.kind = RecipeKind::CraftingShapeless;
    for (const auto &el : ingredients) {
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

  auto failParse = [&](std::string msg) -> bool {
    ++diagnostics_.parseErrors;
    outError = std::move(msg);
    diagnostics_.errors.push_back(normId + ": " + outError);
    return false;
  };

  if (type == "minecraft:crafting_special_repairitem") {
    hasRepairItemRecipe_ = true;
    ++diagnostics_.loadedCount;
    return true;
  }

  if (type == "minecraft:crafting_dye") {
    const auto tgtIt = root.find("target");
    const auto dyeIt = root.find("dye");
    const auto resIt = root.find("result");
    if (tgtIt == root.end() || dyeIt == root.end() || resIt == root.end())
      return failParse("invalid crafting_dye fields");
    CraftingRecipe rec;
    rec.id = normId;
    rec.kind = RecipeKind::CraftingDye;
    if (!parseIngredientNode(tgtIt->second, rec.targetIngredient, outError) ||
        !parseIngredientNode(dyeIt->second, rec.dyeIngredient, outError) ||
        !parseResultNode(resIt->second, rec.result, outError)) {
      return failParse(outError);
    }
    craftingRecipes_.push_back(std::move(rec));
    ++diagnostics_.loadedCount;
    return true;
  }

  if (type == "minecraft:crafting_decorated_pot") {
    const auto backIt = root.find("back");
    const auto leftIt = root.find("left");
    const auto rightIt = root.find("right");
    const auto frontIt = root.find("front");
    const auto resIt = root.find("result");
    if (backIt == root.end() || leftIt == root.end() || rightIt == root.end() ||
        frontIt == root.end() || resIt == root.end()) {
      return failParse("invalid crafting_decorated_pot fields");
    }
    CraftingRecipe rec;
    rec.id = normId;
    rec.kind = RecipeKind::CraftingDecoratedPot;
    if (!parseIngredientNode(backIt->second, rec.potBack, outError) ||
        !parseIngredientNode(leftIt->second, rec.potLeft, outError) ||
        !parseIngredientNode(rightIt->second, rec.potRight, outError) ||
        !parseIngredientNode(frontIt->second, rec.potFront, outError) ||
        !parseResultNode(resIt->second, rec.result, outError)) {
      return failParse(outError);
    }
    craftingRecipes_.push_back(std::move(rec));
    ++diagnostics_.loadedCount;
    return true;
  }

  if (type == "minecraft:crafting_special_bannerduplicate") {
    const auto banIt = root.find("banner");
    const auto resIt = root.find("result");
    if (banIt == root.end() || resIt == root.end())
      return failParse("invalid bannerduplicate fields");
    CraftingRecipe rec;
    rec.id = normId;
    rec.kind = RecipeKind::CraftingSpecialBannerDuplicate;
    if (!parseIngredientNode(banIt->second, rec.bannerIngredient, outError) ||
        !parseResultNode(resIt->second, rec.result, outError)) {
      return failParse(outError);
    }
    craftingRecipes_.push_back(std::move(rec));
    ++diagnostics_.loadedCount;
    return true;
  }

  if (type == "minecraft:crafting_special_bookcloning") {
    const auto srcIt = root.find("source");
    const auto matIt = root.find("material");
    const auto resIt = root.find("result");
    if (srcIt == root.end() || matIt == root.end() || resIt == root.end())
      return failParse("invalid bookcloning fields");
    CraftingRecipe rec;
    rec.id = normId;
    rec.kind = RecipeKind::CraftingSpecialBookCloning;
    if (!parseIngredientNode(srcIt->second, rec.imbueSource, outError) ||
        !parseIngredientNode(matIt->second, rec.imbueMaterial, outError) ||
        !parseResultNode(resIt->second, rec.result, outError)) {
      return failParse(outError);
    }
    if (const auto genIt = root.find("allowed_generations");
        genIt != root.end()) {
      if (!parseMaterialCount(genIt->second, rec.minAllowedGeneration,
                              rec.maxAllowedGeneration) ||
          rec.minAllowedGeneration < 0 || rec.maxAllowedGeneration > 2) {
        return failParse("invalid allowed_generations");
      }
    }
    craftingRecipes_.push_back(std::move(rec));
    ++diagnostics_.loadedCount;
    return true;
  }

  if (type == "minecraft:crafting_special_firework_rocket") {
    const auto shellIt = root.find("shell");
    const auto fuelIt = root.find("fuel");
    const auto starIt = root.find("star");
    const auto resIt = root.find("result");
    if (shellIt == root.end() || fuelIt == root.end() ||
        starIt == root.end() || resIt == root.end()) {
      return failParse("invalid firework_rocket fields");
    }
    CraftingRecipe rec;
    rec.id = normId;
    rec.kind = RecipeKind::CraftingSpecialFireworkRocket;
    if (!parseIngredientNode(shellIt->second, rec.shellIngredient, outError) ||
        !parseIngredientNode(fuelIt->second, rec.fuelIngredient, outError) ||
        !parseIngredientNode(starIt->second, rec.starIngredient, outError) ||
        !parseResultNode(resIt->second, rec.result, outError)) {
      return failParse(outError);
    }
    craftingRecipes_.push_back(std::move(rec));
    ++diagnostics_.loadedCount;
    return true;
  }

  if (type == "minecraft:crafting_special_firework_star") {
    const auto shapesIt = root.find("shapes");
    const auto trailIt = root.find("trail");
    const auto twinkleIt = root.find("twinkle");
    const auto fuelIt = root.find("fuel");
    const auto dyeIt = root.find("dye");
    const auto resIt = root.find("result");
    if (shapesIt == root.end() || !shapesIt->second.is<picojson::object>() ||
        trailIt == root.end() || twinkleIt == root.end() ||
        fuelIt == root.end() || dyeIt == root.end() || resIt == root.end()) {
      return failParse("invalid firework_star fields");
    }
    CraftingRecipe rec;
    rec.id = normId;
    rec.kind = RecipeKind::CraftingSpecialFireworkStar;
    for (const auto &[shapeName, shapeVal] :
         shapesIt->second.get<picojson::object>()) {
      if (!isValidFireworkShape(shapeName))
        return failParse("unknown firework shape: " + shapeName);
      RecipeIngredient ing;
      if (!parseIngredientNode(shapeVal, ing, outError))
        return failParse(outError);
      rec.fireworkShapes.emplace(shapeName, std::move(ing));
    }
    if (!parseIngredientNode(trailIt->second, rec.trailIngredient, outError) ||
        !parseIngredientNode(twinkleIt->second, rec.twinkleIngredient,
                             outError) ||
        !parseIngredientNode(fuelIt->second, rec.fuelIngredient, outError) ||
        !parseIngredientNode(dyeIt->second, rec.dyeIngredient, outError) ||
        !parseResultNode(resIt->second, rec.result, outError)) {
      return failParse(outError);
    }
    craftingRecipes_.push_back(std::move(rec));
    ++diagnostics_.loadedCount;
    return true;
  }

  if (type == "minecraft:crafting_special_firework_star_fade") {
    const auto tgtIt = root.find("target");
    const auto dyeIt = root.find("dye");
    const auto resIt = root.find("result");
    if (tgtIt == root.end() || dyeIt == root.end() || resIt == root.end())
      return failParse("invalid firework_star_fade fields");
    CraftingRecipe rec;
    rec.id = normId;
    rec.kind = RecipeKind::CraftingSpecialFireworkStarFade;
    if (!parseIngredientNode(tgtIt->second, rec.targetIngredient, outError) ||
        !parseIngredientNode(dyeIt->second, rec.dyeIngredient, outError) ||
        !parseResultNode(resIt->second, rec.result, outError)) {
      return failParse(outError);
    }
    craftingRecipes_.push_back(std::move(rec));
    ++diagnostics_.loadedCount;
    return true;
  }

  if (type == "minecraft:crafting_special_mapextending") {
    const auto mapIt = root.find("map");
    const auto matIt = root.find("material");
    const auto resIt = root.find("result");
    if (mapIt == root.end() || matIt == root.end() || resIt == root.end())
      return failParse("invalid mapextending fields");
    CraftingRecipe rec;
    rec.id = normId;
    rec.kind = RecipeKind::CraftingSpecialMapExtending;
    if (!parseIngredientNode(mapIt->second, rec.imbueSource, outError) ||
        !parseIngredientNode(matIt->second, rec.imbueMaterial, outError) ||
        !parseResultNode(resIt->second, rec.result, outError)) {
      return failParse(outError);
    }
    craftingRecipes_.push_back(std::move(rec));
    ++diagnostics_.loadedCount;
    return true;
  }

  if (type == "minecraft:crafting_special_shielddecoration") {
    const auto banIt = root.find("banner");
    const auto tgtIt = root.find("target");
    const auto resIt = root.find("result");
    if (banIt == root.end() || tgtIt == root.end() || resIt == root.end())
      return failParse("invalid shielddecoration fields");
    CraftingRecipe rec;
    rec.id = normId;
    rec.kind = RecipeKind::CraftingSpecialShieldDecoration;
    if (!parseIngredientNode(banIt->second, rec.bannerIngredient, outError) ||
        !parseIngredientNode(tgtIt->second, rec.targetIngredient, outError) ||
        !parseResultNode(resIt->second, rec.result, outError)) {
      return failParse(outError);
    }
    craftingRecipes_.push_back(std::move(rec));
    ++diagnostics_.loadedCount;
    return true;
  }

  if (type == "minecraft:smelting" || type == "minecraft:blasting" ||
      type == "minecraft:smoking" || type == "minecraft:campfire_cooking") {
    const auto ingIt = root.find("ingredient");
    const auto resIt = root.find("result");
    if (ingIt == root.end() || resIt == root.end())
      return failParse("invalid cooking recipe fields");
    CookingRecipe rec;
    rec.id = normId;
    if (type == "minecraft:smelting")
      rec.kind = RecipeKind::Smelting;
    else if (type == "minecraft:blasting")
      rec.kind = RecipeKind::Blasting;
    else if (type == "minecraft:smoking")
      rec.kind = RecipeKind::Smoking;
    else
      rec.kind = RecipeKind::CampfireCooking;
    rec.cookingTime = (rec.kind == RecipeKind::Smelting) ? 200 : 100;
    if (const auto expIt = root.find("experience"); expIt != root.end()) {
      if (!expIt->second.is<double>())
        return failParse("invalid experience");
      const double experience = expIt->second.get<double>();
      if (!std::isfinite(experience) || experience < 0 ||
          experience > std::numeric_limits<float>::max()) {
        return failParse("invalid experience");
      }
      rec.experience = static_cast<float>(experience);
    }
    if (const auto timeIt = root.find("cookingtime"); timeIt != root.end()) {
      if (!timeIt->second.is<double>())
        return failParse("invalid cookingtime");
      const double cookingTime = timeIt->second.get<double>();
      if (!std::isfinite(cookingTime) || cookingTime < 0 ||
          cookingTime > std::numeric_limits<int>::max()) {
        return failParse("invalid cookingtime");
      }
      rec.cookingTime = std::max(1, static_cast<int>(cookingTime));
    }
    if (!parseIngredientNode(ingIt->second, rec.ingredient, outError) ||
        !parseResultNode(resIt->second, rec.result, outError)) {
      return failParse(outError);
    }
    cookingRecipes_.push_back(std::move(rec));
    ++diagnostics_.loadedCount;
    return true;
  }

  if (type == "minecraft:stonecutting") {
    const auto ingIt = root.find("ingredient");
    const auto resIt = root.find("result");
    if (ingIt == root.end() || resIt == root.end())
      return failParse("invalid stonecutting fields");
    StonecutterRecipe rec;
    rec.id = normId;
    if (!parseIngredientNode(ingIt->second, rec.ingredient, outError) ||
        !parseResultNode(resIt->second, rec.result, outError)) {
      return failParse(outError);
    }
    stonecutterRecipes_.push_back(std::move(rec));
    ++diagnostics_.loadedCount;
    return true;
  }

  if (type == "minecraft:smithing_transform") {
    const auto baseIt = root.find("base");
    const auto resIt = root.find("result");
    if (baseIt == root.end() || resIt == root.end())
      return failParse("invalid smithing_transform fields");
    SmithingRecipe rec;
    rec.id = normId;
    rec.kind = RecipeKind::SmithingTransform;
    if (!parseIngredientNode(baseIt->second, rec.baseIngredient, outError) ||
        !parseResultNode(resIt->second, rec.result, outError)) {
      return failParse(outError);
    }
    if (const auto tmplIt = root.find("template"); tmplIt != root.end()) {
      RecipeIngredient ing;
      if (!parseIngredientNode(tmplIt->second, ing, outError))
        return failParse(outError);
      rec.templateIngredient = std::move(ing);
    }
    if (const auto addIt = root.find("addition"); addIt != root.end()) {
      RecipeIngredient ing;
      if (!parseIngredientNode(addIt->second, ing, outError))
        return failParse(outError);
      rec.additionIngredient = std::move(ing);
    }
    smithingRecipes_.push_back(std::move(rec));
    ++diagnostics_.loadedCount;
    return true;
  }

  if (type == "minecraft:smithing_trim") {
    const auto tmplIt = root.find("template");
    const auto baseIt = root.find("base");
    const auto addIt = root.find("addition");
    const auto patIt = root.find("pattern");
    if (tmplIt == root.end() || baseIt == root.end() ||
        addIt == root.end() || patIt == root.end() ||
        !patIt->second.is<std::string>()) {
      return failParse("invalid smithing_trim fields");
    }
    SmithingRecipe rec;
    rec.id = normId;
    rec.kind = RecipeKind::SmithingTrim;
    RecipeIngredient tmplIng;
    RecipeIngredient addIng;
    if (!parseIngredientNode(tmplIt->second, tmplIng, outError) ||
        !parseIngredientNode(baseIt->second, rec.baseIngredient, outError) ||
        !parseIngredientNode(addIt->second, addIng, outError)) {
      return failParse(outError);
    }
    rec.templateIngredient = std::move(tmplIng);
    rec.additionIngredient = std::move(addIng);
    rec.pattern = normalizeId(patIt->second.get<std::string>());
    if (rec.pattern.empty())
      return failParse("empty smithing_trim pattern");
    smithingRecipes_.push_back(std::move(rec));
    ++diagnostics_.loadedCount;
    return true;
  }

  ++diagnostics_.deferredCounts[type];
  return true;
}

bool RecipeRegistry::load(const std::filesystem::path &dir) {
  craftingRecipes_.clear();
  cookingRecipes_.clear();
  stonecutterRecipes_.clear();
  smithingRecipes_.clear();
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
  if (gridWidth <= 0 || gridHeight <= 0 || gridWidth > 3 || gridHeight > 3)
    return std::nullopt;
  const auto gridSize = static_cast<std::size_t>(gridWidth * gridHeight);
  if (slots.size() < gridSize)
    return std::nullopt;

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
  const std::span<const ItemStack> activeSlots = slots.first(gridSize);

  for (const CraftingRecipe &rec : craftingRecipes_) {
    switch (rec.kind) {
    case RecipeKind::CraftingShaped: {
      if (ingCount != rec.ingredientCount)
        break;
      if (matchShapedGrid(rec, subW, subH, minX, minY, gridWidth, slots, false) ||
          matchShapedGrid(rec, subW, subH, minX, minY, gridWidth, slots, true)) {
        return CraftingRecipeMatch{rec.id, rec.result, false, rec.kind};
      }
      break;
    }
    case RecipeKind::CraftingShapeless: {
      if (rec.shapelessIngredients.size() != nonEmpty.size() ||
          nonEmpty.size() > std::numeric_limits<std::uint16_t>::digits)
        break;
      if (matchShapelessRecursive(rec.shapelessIngredients, 0, nonEmpty, 0))
        return CraftingRecipeMatch{rec.id, rec.result, false, rec.kind};
      break;
    }
    case RecipeKind::CraftingTransmute: {
      if (ingCount < 1 + rec.minMaterialCount ||
          ingCount > 1 + rec.maxMaterialCount) {
        break;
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
        ItemStack out = copyWithOriginalComponents(
            rec.result, *matchedInput,
            rec.addMaterialCountToResult ? matMatches : 0);
        return CraftingRecipeMatch{rec.id, std::move(out), false, rec.kind};
      }
      break;
    }
    case RecipeKind::CraftingImbue: {
      if (gridWidth == 3 && gridHeight == 3 && ingCount == 9) {
        const ItemStack &center = slots[4];
        if (rec.imbueSource.matches(center)) {
          bool outerOk = true;
          for (int i = 0; i < 9; ++i) {
            if (i != 4 &&
                !rec.imbueMaterial.matches(slots[static_cast<std::size_t>(i)])) {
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
            return CraftingRecipeMatch{rec.id, std::move(out), false, rec.kind};
          }
        }
      }
      break;
    }
    case RecipeKind::CraftingDye:
      if (auto out = tryMatchCraftingDye(rec, nonEmpty))
        return CraftingRecipeMatch{rec.id, std::move(*out), false, rec.kind};
      break;
    case RecipeKind::CraftingDecoratedPot:
      if (auto out = tryMatchDecoratedPot(rec, gridWidth, gridHeight, ingCount,
                                          activeSlots)) {
        return CraftingRecipeMatch{rec.id, std::move(*out), false, rec.kind};
      }
      break;
    case RecipeKind::CraftingSpecialBannerDuplicate:
      if (auto out = tryMatchBannerDuplicate(rec, nonEmpty))
        return CraftingRecipeMatch{rec.id, std::move(*out), false, rec.kind};
      break;
    case RecipeKind::CraftingSpecialBookCloning:
      if (auto out = tryMatchBookCloning(rec, nonEmpty))
        return CraftingRecipeMatch{rec.id, std::move(*out), false, rec.kind};
      break;
    case RecipeKind::CraftingSpecialFireworkRocket:
      if (auto out = tryMatchFireworkRocket(rec, activeSlots, ingCount))
        return CraftingRecipeMatch{rec.id, std::move(*out), false, rec.kind};
      break;
    case RecipeKind::CraftingSpecialFireworkStar:
      if (auto out = tryMatchFireworkStar(rec, activeSlots, ingCount))
        return CraftingRecipeMatch{rec.id, std::move(*out), false, rec.kind};
      break;
    case RecipeKind::CraftingSpecialFireworkStarFade:
      if (auto out = tryMatchFireworkStarFade(rec, activeSlots, ingCount))
        return CraftingRecipeMatch{rec.id, std::move(*out), false, rec.kind};
      break;
    case RecipeKind::CraftingSpecialMapExtending:
      if (auto out = tryMatchMapExtending(rec, gridWidth, gridHeight, ingCount,
                                          activeSlots)) {
        return CraftingRecipeMatch{rec.id, std::move(*out), false, rec.kind};
      }
      break;
    case RecipeKind::CraftingSpecialShieldDecoration:
      if (auto out = tryMatchShieldDecoration(rec, nonEmpty))
        return CraftingRecipeMatch{rec.id, std::move(*out), false, rec.kind};
      break;
    default:
      break;
    }
  }

  if (hasRepairItemRecipe_) {
    if (auto repaired = tryRepairItem(nonEmpty)) {
      return CraftingRecipeMatch{"minecraft:repair_item", std::move(*repaired),
                                 true, RecipeKind::CraftingRepairItem};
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

std::vector<const StonecutterRecipe *>
RecipeRegistry::matchStonecutting(const ItemStack &input) const {
  std::vector<const StonecutterRecipe *> matches;
  if (input.empty())
    return matches;
  for (const StonecutterRecipe &rec : stonecutterRecipes_) {
    if (rec.ingredient.matches(input))
      matches.push_back(&rec);
  }
  return matches;
}

std::optional<SmithingRecipeMatch>
RecipeRegistry::matchSmithing(const ItemStack &templateSlot,
                              const ItemStack &baseSlot,
                              const ItemStack &additionSlot) const {
  if (baseSlot.empty())
    return std::nullopt;
  for (const SmithingRecipe &rec : smithingRecipes_) {
    if (!matchOptionalIngredient(rec.templateIngredient, templateSlot) ||
        !rec.baseIngredient.matches(baseSlot) ||
        !matchOptionalIngredient(rec.additionIngredient, additionSlot)) {
      continue;
    }
    if (rec.kind == RecipeKind::SmithingTransform) {
      ItemStack out = copyWithOriginalComponents(rec.result, baseSlot);
      return SmithingRecipeMatch{rec.id, rec.kind, std::move(out)};
    }
    if (rec.kind == RecipeKind::SmithingTrim) {
      const auto material = trimMaterialForStack(additionSlot);
      if (!material)
        continue;
      if (baseSlot.components) {
        const auto &extra = baseSlot.components->extraComponents;
        if (auto it = extra.find("minecraft:trim");
            it != extra.end() && it->second.isCompound()) {
          const auto curMat = nbt_util::getString(it->second, "material");
          const auto curPat = nbt_util::getString(it->second, "pattern");
          if (curMat && curPat && normalizeId(*curMat) == *material &&
              normalizeId(*curPat) == rec.pattern) {
            continue;
          }
        }
      }
      ItemStack out = baseSlot;
      out.count = 1;
      ItemComponentData comp =
          out.components ? *out.components : ItemComponentData{};
      nbt::Tag trimTag = nbt_util::compoundTag();
      nbt_util::putTag(trimTag, "material", nbt_util::strTag(*material));
      nbt_util::putTag(trimTag, "pattern", nbt_util::strTag(rec.pattern));
      comp.extraComponents["minecraft:trim"] = std::move(trimTag);
      out = withItemComponents(std::move(out), std::move(comp));
      return SmithingRecipeMatch{rec.id, rec.kind, std::move(out)};
    }
  }
  return std::nullopt;
}

std::vector<ItemStack>
RecipeRegistry::remainingItemsForCrafting(std::span<const ItemStack> slots,
                                          bool repairSpecial) {
  CraftingRecipeMatch m;
  m.repairSpecial = repairSpecial;
  m.kind = repairSpecial ? RecipeKind::CraftingRepairItem
                         : RecipeKind::CraftingShaped;
  return remainingItemsForCrafting(slots, m);
}

std::vector<ItemStack>
RecipeRegistry::remainingItemsForCrafting(std::span<const ItemStack> slots,
                                          const CraftingRecipeMatch &match) {
  std::vector<ItemStack> rem(slots.size());
  if (match.repairSpecial || match.kind == RecipeKind::CraftingRepairItem)
    return rem;
  for (std::size_t i = 0; i < slots.size(); ++i) {
    if (slots[i].empty())
      continue;
    const Item *def = slots[i].item();
    if (!def)
      continue;
    const std::string_view remId = def->craftingRemainderItem();
    if (!remId.empty()) {
      rem[i] = itemStack(std::string(remId), 1);
    } else if (match.kind == RecipeKind::CraftingSpecialBannerDuplicate) {
      if (bannerPatternCount(slots[i]) > 0) {
        rem[i] = slots[i];
        rem[i].count = 1;
      }
    } else if (match.kind == RecipeKind::CraftingSpecialBookCloning) {
      if (writtenBookGeneration(slots[i]).has_value()) {
        rem[i] = slots[i];
        rem[i].count = 1;
        break;
      }
    }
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
#ifdef TUFF_ASSET_DIR
  candidates.push_back(std::filesystem::path(TUFF_ASSET_DIR) / "recipe26_1");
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

} // namespace tuff
