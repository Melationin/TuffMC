#include "tuff/world/item/recipe.hpp"

#include "tuff/world/item/recipe_json.hpp"
#include "tuff/world/item/enchantment.hpp"
#include "tuff/world/item/item.hpp"
#include "tuff/world/item/item_nbt_codec.hpp"
#include "tuff/world/item/item_tags.hpp"
#include "tuff/world/level/world.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <fstream>
#include <iterator>
#include <limits>
#include <map>
#include <memory>
#include <stdexcept>
#include <unordered_set>
#include <utility>

namespace tuff {

namespace detail {
const nbt::Tag &itemPrototypeData();
}

namespace {

// Copies with the same immutable recipe list can share a revision. Every
// mutation (including failed reloads) invalidates it, even at a reused address.
std::uint64_t nextCraftingRevision() {
  static std::atomic<std::uint64_t> next{1};
  return next.fetch_add(1, std::memory_order_relaxed);
}

// RecipeCache.java: match the cropped grid, including internal holes. The key
// owns immutable components. Counts are ignored, never copied into the result.
struct CrafterCache {
  struct Entry {
    std::array<ItemStack, 9> slots{};
    int width = 0, height = 0;
    std::size_t candidate = 0;
  };
  std::array<Entry, 10> entries{};
  std::array<unsigned, 10> order{0, 1, 2, 3, 4, 5, 6, 7, 8, 9};
  std::size_t used = 0;
  std::uint64_t revision = 0;

  Entry *lookup(std::uint64_t current, int width, int height,
                std::span<const ItemStack> grid) {
    if (revision != current) {
      for (std::size_t i = 0; i < used; ++i)
        entries[order[i]] = {};
      used = 0;
      revision = current;
    }
    for (std::size_t i = 0; i < used; ++i) {
      auto &entry = entries[order[i]];
      if (entry.width != width || entry.height != height ||
          !std::equal(grid.begin(), grid.end(), entry.slots.begin(),
                      [](const ItemStack &a, const ItemStack &b) {
                        return a.isSameItemSameComponents(b);
                      }))
        continue;
      std::rotate(order.begin(), order.begin() + i, order.begin() + i + 1);
      return &entry;
    }
    return nullptr;
  }

  void remember(int width, int height, std::span<const ItemStack> grid,
                std::size_t candidate) {
    used = std::min(entries.size(), used + 1);
    std::rotate(order.begin(), order.begin() + used - 1, order.begin() + used);
    auto &entry = entries[order.front()];
    entry = {};
    entry.width = width;
    entry.height = height;
    entry.candidate = candidate;
    for (std::size_t i = 0; i < grid.size(); ++i) {
      if (!grid[i].empty()) {
        entry.slots[i] = grid[i];
        entry.slots[i].count = 1;
      }
    }
  }
};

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
  std::string_view bannerItemId;
  std::uint32_t textureDiffuseColor;
  std::int32_t fireworkColor;
};

constexpr std::array<DyeColorInfo, 16> kDyeColors{{
    {"white", "minecraft:white_banner", 16383998u, 15790320},
    {"orange", "minecraft:orange_banner", 16351261u, 15435844},
    {"magenta", "minecraft:magenta_banner", 13061821u, 12801229},
    {"light_blue", "minecraft:light_blue_banner", 3847130u, 6719955},
    {"yellow", "minecraft:yellow_banner", 16701501u, 14602026},
    {"lime", "minecraft:lime_banner", 8439583u, 4312372},
    {"pink", "minecraft:pink_banner", 15961002u, 14188952},
    {"gray", "minecraft:gray_banner", 4673362u, 4408131},
    {"light_gray", "minecraft:light_gray_banner", 10329495u, 11250603},
    {"cyan", "minecraft:cyan_banner", 1481884u, 2651799},
    {"purple", "minecraft:purple_banner", 8991416u, 8073150},
    {"blue", "minecraft:blue_banner", 3949738u, 2437522},
    {"brown", "minecraft:brown_banner", 8606770u, 5320730},
    {"green", "minecraft:green_banner", 6192150u, 3887386},
    {"red", "minecraft:red_banner", 11546150u, 11743532},
    {"black", "minecraft:black_banner", 1908001u, 1973019},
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
  if (stack.empty() || itemIsComponentRemoved(stack, "minecraft:dye"))
    return nullptr;
  if (stack.components) {
    if (const nbt::Tag *dyeTag = stack.components->getExtra(ComponentId::Dye)) {
      if (dyeTag->isString())
        return findDyeByName(dyeTag->asStringView());
      return nullptr;
    }
  }
  const auto &prototypes = detail::itemPrototypeData();
  const auto *itemPatch = prototypes.get("items")->get(stack.id());
  const nbt::Tag *dye = itemPatch ? itemPatch->get("minecraft:dye") : nullptr;
  if (!dye)
    dye = prototypes.get("common")->get("minecraft:dye");
  return dye && dye->isString() ? findDyeByName(dye->asStringView()) : nullptr;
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

constexpr std::string_view kTrimMaterialComponent =
    "minecraft:provides_trim_material";

std::optional<nbt::Tag> trimMaterialHolder(const nbt::Tag &tag) {
  if (tag.isString() && !tag.asStringView().empty())
    return nbt_util::strTag(normalizeId(tag.asStringView()));
  if (tag.isCompound() && nbt_util::getString(tag, "asset_name") &&
      nbt_util::getField(tag, "description"))
    return tag;
  return std::nullopt;
}

const TrimMaterialMapping *prototypeTrimMaterial(const ItemStack &stack) {
  const auto it = std::ranges::find(kVanillaTrimMaterials, stack.id(),
                                    &TrimMaterialMapping::itemId);
  return it == kVanillaTrimMaterials.end() ? nullptr : &*it;
}

std::optional<nbt::Tag> trimMaterialForStack(const ItemStack &stack) {
  if (stack.empty())
    return std::nullopt;
  // TODO: Shared item prototype lookup must recognize this component so
  // non-recipe codecs retain explicit removals on vanilla trim materials.
  if (itemIsComponentRemoved(stack, kTrimMaterialComponent))
    return std::nullopt;
  if (stack.components) {
    if (const nbt::Tag *ptm = stack.components->getExtra(ComponentId::ProvidesTrimMaterial))
      return trimMaterialHolder(*ptm);
  }
  if (const auto *entry = prototypeTrimMaterial(stack))
    return nbt_util::strTag(std::string(entry->materialId));
  return std::nullopt;
}

std::size_t bannerPatternCount(const ItemStack &stack) {
  if (stack.empty() || !stack.components)
    return 0;
  const nbt::Tag *bp = stack.components->getExtra(ComponentId::BannerPatterns);
  if (!bp || !bp->isList())
    return 0;
  return bp->asList().size();
}

std::optional<int> writtenBookGeneration(const ItemStack &stack) {
  if (stack.empty() || !stack.components)
    return std::nullopt;
  if (const auto *wb = stack.components->get<ComponentId::WrittenBookContent>())
    return wb->generation;
  const nbt::Tag *wbTag = stack.components->getExtra(ComponentId::WrittenBookContent);
  if (!wbTag || !wbTag->isCompound())
    return std::nullopt;
  return static_cast<int>(nbt_util::getInt(*wbTag, "generation").value_or(0));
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

bool isValidRecipeResult(const ItemStack &stack) {
  const int maxStackSize = stack.maxStackSize();
  if (stack.empty() || stack.count > maxStackSize ||
      (maxStackSize > 1 && itemHasComponent(stack, "minecraft:max_damage"))) {
    return false;
  }
  if (!stack.components)
    return true;
  const auto fits = [](const ItemStack &item) {
    return item.empty() || item.count <= item.maxStackSize();
  };
  const auto &comp = *stack.components;
  const auto *ci = comp.get<ComponentId::Container>();
  const auto *bc = comp.get<ComponentId::BundleContents>();
  const auto *cp = comp.get<ComponentId::ChargedProjectiles>();
  return (!ci || std::ranges::all_of(*ci, fits)) &&
         (!bc || std::ranges::all_of(*bc, fits)) &&
         (!cp || std::ranges::all_of(*cp, fits));
}

codec::CodecResult<ItemStack> decodeRecipeStack(const nbt::Tag &tag) {
  auto result = codec::NbtCodec<ItemStack>::decode(tag);
  if (result && prototypeTrimMaterial(result.value())) {
    const auto *patch = nbt_util::getField(tag, "components");
    if (patch && patch->contains("!minecraft:provides_trim_material")) {
      auto &stack = result.value();
      auto components = std::make_shared<ItemComponentData>(
          stack.components ? *stack.components : ItemComponentData{});
      components->markComponentRemoved(kTrimMaterialComponent);
      stack.components = std::move(components);
    }
  }
  return result;
}

ItemStack copyWithOriginalComponents(const ItemStack &resultTemplate,
                                     const nbt::Tag &templatePatch,
                                     const ItemStack &source,
                                     int extraCount = 0) {
  ItemStack out = resultTemplate;
  out.count += extraCount;
  if (source.components) {
    if (!templatePatch.isCompound() || templatePatch.asCompound().empty()) {
      out.components = source.components;
    } else {
      const auto sourceTag = encodeItemStackNbt(source);
      const auto *sourcePatch = nbt_util::getField(sourceTag, "components");
      auto patch = sourcePatch ? *sourcePatch : nbt_util::compoundTag();
      if (itemIsComponentRemoved(source, kTrimMaterialComponent))
        patch.put("!minecraft:provides_trim_material", nbt_util::compoundTag());
      for (const auto &[key, value] : templatePatch.asCompound()) {
        if (key.starts_with('!'))
          patch.erase(std::string_view(key).substr(1));
        else
          patch.erase("!" + key);
        patch.put(key, value);
      }
      auto tag = encodeItemStackNbt(itemStack(out.item(), out.count));
      tag.put("components", std::move(patch));
      out = decodeRecipeStack(tag).toOptional().value_or(ItemStack{});
    }
  }
  return isValidRecipeResult(out) ? std::move(out) : ItemStack{};
}

bool matchOptionalIngredient(const std::optional<RecipeIngredient> &ing,
                             const ItemStack &slot) {
  return ing ? ing->matches(slot) : slot.empty();
}

const std::string *findFireworkShape(const CraftingRecipe &rec,
                                     const ItemStack &stack) {
  for (const auto &[shapeName, ing] : rec.fireworkShapes) {
    if (ing.matches(stack))
      return &shapeName;
  }
  return nullptr;
}

bool parseIngredientNode(JsonVal node, RecipeIngredient &out,
                         std::string &err) {
  auto addToken = [&](std::string_view token) -> bool {
    if (token.empty()) {
      err = "empty ingredient token";
      return false;
    }
    if (token.front() == '#') {
      out.tagIds.push_back(normalizeId(token.substr(1)));
    } else {
      std::string id = normalizeId(token);
      const Item *item = itemByName(id);
      if (!item || item == &Items::AIR) {
        err = "invalid ingredient item: " + id;
        return false;
      }
      out.itemIds.push_back(std::move(id));
    }
    return true;
  };
  if (node.isString()) {
    return addToken(node.asStringView());
  }
  if (node.isArray()) {
    if (node.empty()) {
      err = "empty ingredient array";
      return false;
    }
    for (const JsonVal el : node.items()) {
      if (!el.isString() || !addToken(el.asStringView())) {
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

bool parseBoundedInteger(JsonVal node, int min, int max, int &out) {
  const auto val = node.tryInt32();
  if (!val || *val < min || *val > max)
    return false;
  out = *val;
  return true;
}

} // namespace

std::optional<nbt::Tag> recipeJsonToNbt(JsonVal node) {
  if (node.isString())
    return nbt_util::strTag(node.asString());
  if (node.isBool())
    return nbt::Tag::makeByte(node.asBool() ? 1 : 0);
  if (node.isInt()) {
    if (const auto value = node.tryInt32())
      return nbt_util::int32Tag(*value);
    if (const auto value = node.tryInt64())
      return nbt::Tag::makeLong(*value);
    return std::nullopt;
  }
  if (const auto value = node.tryDouble())
    return nbt::Tag::makeDouble(*value);
  if (node.isObject()) {
    auto compound = nbt_util::compoundTag();
    for (const auto [key, child] : node.entries()) {
      auto value = recipeJsonToNbt(child);
      if (!value)
        return std::nullopt;
      compound.put(std::string(key), std::move(*value));
    }
    return compound;
  }
  if (node.isArray()) {
    std::vector<nbt::Tag> values;
    values.reserve(node.size());
    for (const JsonVal child : node.items()) {
      auto value = recipeJsonToNbt(child);
      if (!value)
        return std::nullopt;
      values.push_back(std::move(*value));
    }
    const auto type = values.empty() ? std::uint8_t{0} : values.front().type();
    if (std::ranges::all_of(values, [type](const nbt::Tag &value) {
          return value.type() == type;
        })) {
      return nbt::Tag::makeList(type, std::move(values));
    }
    // NbtOps represents heterogeneous lists as compounds with wrapped values.
    for (auto &value : values) {
      if (!value.isCompound() || value.contains("")) {
        auto wrapped = nbt_util::compoundTag();
        wrapped.put("", std::move(value));
        value = std::move(wrapped);
      }
    }
    return nbt::Tag::makeList(10, std::move(values));
  }
  return std::nullopt;
}

namespace {

bool parseResultNode(JsonVal node, ItemStack &out, std::string &err,
                     nbt::Tag *resultPatch = nullptr) {
  if (node.isString()) {
    const std::string id = normalizeId(node.asStringView());
    out = itemStack(id, 1);
    if (out.empty()) {
      err = "unknown result item: " + id;
      return false;
    }
    return true;
  }
  if (!node.isObject()) {
    err = "expected object or string for result";
    return false;
  }
  const JsonVal idVal = node["id"];
  if (!idVal.isString()) {
    err = "result missing string id";
    return false;
  }
  int count = 1;
  if (const JsonVal countVal = node["count"]) {
    if (!parseBoundedInteger(countVal, 1, 99, count)) {
      err = "result count must be an integer in [1, 99]";
      return false;
    }
  }
  const std::string id = normalizeId(idVal.asStringView());
  if (!itemByName(id)) {
    err = "unknown result item: " + id;
    return false;
  }
  out = itemStack(id, count);
  if (const JsonVal components = node["components"]) {
    if (!components.isObject()) {
      err = "result components must be an object";
      return false;
    }
    auto patch = nbt_util::compoundTag();
    for (const auto [rawKey, value] : components.entries()) {
      const bool removed = rawKey.starts_with('!');
      const std::string key = normalizeId(removed ? rawKey.substr(1) : rawKey);
      auto tag = recipeJsonToNbt(value);
      if (key.empty() || !tag || (removed && !tag->isCompound()) ||
          patch.contains(key) || patch.contains("!" + key)) {
        err = "invalid result component: " + std::string(rawKey);
        return false;
      }
      patch.put(removed ? "!" + key : key, std::move(*tag));
    }
    auto stackTag = encodeItemStackNbt(out);
    stackTag.put("components", patch);
    auto decoded = decodeRecipeStack(stackTag);
    if (!decoded) {
      err = decoded.error().message;
      return false;
    }
    out = std::move(decoded).value();
    if (resultPatch && !patch.asCompound().empty())
      *resultPatch = std::move(patch);
  }
  if (out.empty())
    err = "result item must be non-empty: " + id;
  return !out.empty();
}

bool parseMaterialCount(JsonVal node, int &outMin, int &outMax) {
  if (node.isNumber()) {
    if (!parseBoundedInteger(node, 1, 8, outMin))
      return false;
    outMax = outMin;
    return true;
  }
  if (!node.isObject())
    return false;
  const JsonVal minVal = node["min"];
  const JsonVal maxVal = node["max"];
  return minVal && maxVal &&
         parseBoundedInteger(minVal, 1, 8, outMin) &&
         parseBoundedInteger(maxVal, 1, 8, outMax) && outMin <= outMax;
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
    comp.set<ComponentId::MaxDamage>(static_cast<int>(maxOut));
  if (newDamage > 0)
    comp.set<ComponentId::Damage>(static_cast<int>(newDamage));
  auto preserveCurse = [&](std::string_view enchId) {
    if (enchId != "minecraft:binding_curse" &&
        enchId != "minecraft:vanishing_curse") {
      return;
    }
    const int lvl =
        std::max(first.enchantmentLevel(enchId), second.enchantmentLevel(enchId));
    if (lvl > 0)
      comp.getOrEmplace<ComponentId::Enchantments>()[std::string(enchId)] = lvl;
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
  ItemStack out = copyWithOriginalComponents(rec.result, rec.resultPatch, *target);
  ItemComponentData comp =
      out.components ? *out.components : ItemComponentData{};
  std::optional<std::uint32_t> currentColor;
  if (target->components && itemHasComponent(*target, "minecraft:dyed_color")) {
    if (const auto *dc = target->components->get<ComponentId::DyedColor>())
      currentColor = *dc;
  }
  comp.set<ComponentId::DyedColor>(applyDyesRgb(currentColor, dyeColors));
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
  if (rec.resultPatch.contains("minecraft:pot_decorations") ||
      rec.resultPatch.contains("!minecraft:pot_decorations")) {
    return out;
  }
  const std::array<std::string, 4> sherds{
      std::string(back.id()),
      std::string(left.id()),
      std::string(right.id()),
      std::string(front.id()),
  };
  comp.setExtra(ComponentId::PotDecorations, stringListTag(sherds));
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
  return copyWithOriginalComponents(rec.result, rec.resultPatch, *source);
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
  ItemStack out = copyWithOriginalComponents(rec.result, rec.resultPatch,
                                             *source, materialCount - 1);
  if (out.empty() || !source->components)
    return std::nullopt;
  ItemComponentData comp =
      out.components ? *out.components : ItemComponentData{};
  const auto &original = *source->components;
  if (const auto *origWb = original.get<ComponentId::WrittenBookContent>()) {
    WrittenBookContent wb = *origWb;
    wb.generation = sourceGen + 1;
    comp.set<ComponentId::WrittenBookContent>(std::move(wb));
  } else if (const nbt::Tag *wbTag =
                 original.getExtra(ComponentId::WrittenBookContent);
             wbTag && wbTag->isCompound()) {
    WrittenBookContent wb;
    if (const nbt::Tag *titleTag = nbt_util::getField(*wbTag, "title")) {
      if (auto title = extractFilterableText(*titleTag))
        wb.title = std::move(*title);
    }
    if (auto author = nbt_util::getString(*wbTag, "author"))
      wb.author = std::string(*author);
    wb.generation = sourceGen + 1;
    if (const nbt::Tag *pages = nbt_util::getField(*wbTag, "pages");
        pages && pages->isList()) {
      for (const nbt::Tag &entry : pages->asList()) {
        if (auto page = extractFilterableText(entry))
          wb.pages.push_back(std::move(*page));
      }
    }
    wb.resolved = nbt_util::getBool(*wbTag, "resolved").value_or(false);
    comp.set<ComponentId::WrittenBookContent>(std::move(wb));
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
        if (const auto *fe = s.components->get<ComponentId::FireworkExplosion>()) {
          explosions.push_back(*fe);
        } else if (const nbt::Tag *feTag =
                       s.components->getExtra(ComponentId::FireworkExplosion)) {
          if (auto exp = extractLegacyFireworkExplosion(*feTag))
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
  if (rec.resultPatch.contains("minecraft:fireworks") ||
      rec.resultPatch.contains("!minecraft:fireworks")) {
    return out;
  }
  ItemComponentData comp =
      out.components ? *out.components : ItemComponentData{};
  FireworksData fw;
  fw.flightDuration = static_cast<std::uint8_t>(fuelCount);
  fw.explosions = std::move(explosions);
  comp.set<ComponentId::Fireworks>(std::move(fw));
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
  if (!isValidRecipeResult(out))
    return std::nullopt;
  ItemComponentData comp =
      out.components ? *out.components : ItemComponentData{};
  FireworkExplosionData exp;
  exp.shape = fireworkShapeIdFromName(shape);
  exp.colors = std::move(colors);
  exp.hasTrail = hasTrail;
  exp.hasTwinkle = hasTwinkle;
  comp.set<ComponentId::FireworkExplosion>(std::move(exp));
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
  ItemStack out = copyWithOriginalComponents(rec.result, rec.resultPatch, *target);
  ItemComponentData comp =
      out.components ? *out.components : ItemComponentData{};
  FireworkExplosionData exp;
  if (const auto *fe = comp.get<ComponentId::FireworkExplosion>()) {
    exp = *fe;
  } else if (const nbt::Tag *feTag =
                 comp.getExtra(ComponentId::FireworkExplosion)) {
    if (auto legacy = extractLegacyFireworkExplosion(*feTag))
      exp = std::move(*legacy);
  }
  exp.fadeColors = std::move(fadeColors);
  comp.set<ComponentId::FireworkExplosion>(std::move(exp));
  return withItemComponents(std::move(out), std::move(comp));
}

std::optional<ItemStack>
tryMatchMapExtending(const CraftingRecipe &rec, int gridWidth, int gridHeight,
                     int ingCount, std::span<const ItemStack> slots,
                     const World *world) {
  if (!world || gridWidth != 3 || gridHeight != 3 || ingCount != 9)
    return std::nullopt;
  const ItemStack &center = slots[4];
  if (!rec.imbueSource.matches(center))
    return std::nullopt;
  for (int i = 0; i < 9; ++i) {
    if (i != 4 && !rec.imbueMaterial.matches(slots[static_cast<std::size_t>(i)]))
      return std::nullopt;
  }

  const auto source = std::ranges::find_if(slots, [](const ItemStack &stack) {
    return itemHasComponent(stack, "minecraft:map_id");
  });
  if (source == slots.end() || !source->components)
    return std::nullopt;
  std::optional<int> mapId;
  if (const auto *mid = source->components->get<ComponentId::MapId>()) {
    mapId = *mid;
  } else if (const nbt::Tag *midTag = source->components->getExtra(ComponentId::MapId);
             midTag && midTag->isInteger()) {
    mapId = static_cast<int>(midTag->asNumber());
  }
  const auto *data = mapId ? world->getMapData(*mapId) : nullptr;
  // MapDecorationTypes.java marks mansion, monument and village through
  // trial chambers as exploration elements. IDs match the 26.1 map registry.
  if (!data || data->scale >= 4 ||
      std::ranges::any_of(data->decorations, [](const auto &decoration) {
        const auto type = decoration.type;
        return type == 8 || type == 9 || (type >= 27 && type <= 34);
      })) {
    return std::nullopt;
  }
  ItemStack out = copyWithOriginalComponents(rec.result, rec.resultPatch, *source);
  if (out.empty())
    return std::nullopt;
  ItemComponentData comp =
      out.components ? *out.components : ItemComponentData{};
  comp.setExtra(ComponentId::MapPostProcessing, nbt_util::int32Tag(1));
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
  ItemStack out = copyWithOriginalComponents(rec.result, rec.resultPatch, *target);
  ItemComponentData comp =
      out.components ? *out.components : ItemComponentData{};
  comp.setExtra(ComponentId::BaseColor,
                nbt_util::strTag(std::string(bannerColor->name)));
  comp.clear(ComponentId::BannerPatterns);
  if (itemIsComponentRemoved(*banner, "minecraft:banner_patterns")) {
    comp.markRemoved(ComponentId::BannerPatterns);
  } else if (banner->components) {
    if (const nbt::Tag *bp = banner->components->getExtra(ComponentId::BannerPatterns);
        bp && bp->isList()) {
      comp.setExtra(ComponentId::BannerPatterns, *bp);
    }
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
  craftingRevision_ = nextCraftingRevision();
  outError.clear();
  ++diagnostics_.filesScanned;
  std::string jsonErr;
  const JsonDoc doc = JsonDoc::parse(jsonText, &jsonErr);
  const JsonVal root = doc.root();
  if (!doc || !root.isObject()) {
    ++diagnostics_.parseErrors;
    outError = jsonErr.empty() ? "recipe root is not a JSON object" : jsonErr;
    diagnostics_.errors.push_back(std::string(recipeId) + ": " + outError);
    return false;
  }

  const JsonVal typeVal = root["type"];
  if (!typeVal.isString()) {
    ++diagnostics_.parseErrors;
    outError = "recipe missing string type";
    diagnostics_.errors.push_back(std::string(recipeId) + ": " + outError);
    return false;
  }
  const std::string type = normalizeId(typeVal.asStringView());
  ++diagnostics_.typeCounts[type];
  const std::string normId = normalizeId(recipeId);

  if (type == "minecraft:crafting_shaped") {
    const JsonVal patVal = root["pattern"];
    const JsonVal keyVal = root["key"];
    const JsonVal resVal = root["result"];
    if (!patVal.isArray() || !keyVal.isObject() || !resVal) {
      ++diagnostics_.parseErrors;
      outError = "invalid crafting_shaped fields";
      diagnostics_.errors.push_back(normId + ": " + outError);
      return false;
    }
    std::vector<std::string> lines;
    for (const JsonVal rowVal : patVal.items()) {
      if (!rowVal.isString()) {
        ++diagnostics_.parseErrors;
        outError = "non-string pattern row";
        diagnostics_.errors.push_back(normId + ": " + outError);
        return false;
      }
      lines.push_back(rowVal.asString());
    }
    std::vector<std::string> shrunk;
    if (!shrinkPattern(lines, shrunk, outError)) {
      ++diagnostics_.parseErrors;
      diagnostics_.errors.push_back(normId + ": " + outError);
      return false;
    }
    std::map<char, RecipeIngredient> keyMap;
    for (const auto [kStr, kVal] : keyVal.entries()) {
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
      if (std::ranges::none_of(shrunk, [&](const std::string &row) {
            return row.find(kStr[0]) != std::string::npos;
          })) {
        ++diagnostics_.parseErrors;
        outError = std::string("unused shaped key symbol: ") + kStr[0];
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
    if (!parseResultNode(resVal, rec.result, outError, &rec.resultPatch)) {
      ++diagnostics_.parseErrors;
      diagnostics_.errors.push_back(normId + ": " + outError);
      return false;
    }
    craftingRecipes_.push_back(std::move(rec));
    ++diagnostics_.loadedCount;
    return true;
  }

  if (type == "minecraft:crafting_shapeless") {
    const JsonVal ingVal = root["ingredients"];
    const JsonVal resVal = root["result"];
    if (!ingVal.isArray() || !resVal) {
      ++diagnostics_.parseErrors;
      outError = "invalid crafting_shapeless fields";
      diagnostics_.errors.push_back(normId + ": " + outError);
      return false;
    }
    if (ingVal.empty() || ingVal.size() > kMaxShapelessIngredients) {
      ++diagnostics_.parseErrors;
      outError = "shapeless recipe must have 1 to 9 ingredients";
      diagnostics_.errors.push_back(normId + ": " + outError);
      return false;
    }
    CraftingRecipe rec;
    rec.id = normId;
    rec.kind = RecipeKind::CraftingShapeless;
    for (const JsonVal el : ingVal.items()) {
      RecipeIngredient ing;
      if (!parseIngredientNode(el, ing, outError)) {
        ++diagnostics_.parseErrors;
        diagnostics_.errors.push_back(normId + ": " + outError);
        return false;
      }
      rec.shapelessIngredients.push_back(std::move(ing));
    }
    rec.ingredientCount = static_cast<int>(rec.shapelessIngredients.size());
    if (!parseResultNode(resVal, rec.result, outError, &rec.resultPatch)) {
      ++diagnostics_.parseErrors;
      diagnostics_.errors.push_back(normId + ": " + outError);
      return false;
    }
    craftingRecipes_.push_back(std::move(rec));
    ++diagnostics_.loadedCount;
    return true;
  }

  if (type == "minecraft:crafting_transmute") {
    const JsonVal inVal = root["input"];
    const JsonVal matVal = root["material"];
    const JsonVal resVal = root["result"];
    if (!inVal || !matVal || !resVal) {
      ++diagnostics_.parseErrors;
      outError = "invalid crafting_transmute fields";
      diagnostics_.errors.push_back(normId + ": " + outError);
      return false;
    }
    CraftingRecipe rec;
    rec.id = normId;
    rec.kind = RecipeKind::CraftingTransmute;
    if (!parseIngredientNode(inVal, rec.transmuteInput, outError) ||
        !parseIngredientNode(matVal, rec.transmuteMaterial, outError) ||
        !parseResultNode(resVal, rec.result, outError, &rec.resultPatch)) {
      ++diagnostics_.parseErrors;
      diagnostics_.errors.push_back(normId + ": " + outError);
      return false;
    }
    if (const JsonVal mcVal = root["material_count"]) {
      if (!parseMaterialCount(mcVal, rec.minMaterialCount,
                              rec.maxMaterialCount)) {
        ++diagnostics_.parseErrors;
        outError = "invalid material_count";
        diagnostics_.errors.push_back(normId + ": " + outError);
        return false;
      }
    }
    if (const JsonVal addVal = root["add_material_count_to_result"];
        addVal.isBool()) {
      rec.addMaterialCountToResult = addVal.asBool();
    }
    craftingRecipes_.push_back(std::move(rec));
    ++diagnostics_.loadedCount;
    return true;
  }

  if (type == "minecraft:crafting_imbue") {
    const JsonVal srcVal = root["source"];
    const JsonVal matVal = root["material"];
    const JsonVal resVal = root["result"];
    if (!srcVal || !matVal || !resVal) {
      ++diagnostics_.parseErrors;
      outError = "invalid crafting_imbue fields";
      diagnostics_.errors.push_back(normId + ": " + outError);
      return false;
    }
    CraftingRecipe rec;
    rec.id = normId;
    rec.kind = RecipeKind::CraftingImbue;
    if (!parseIngredientNode(srcVal, rec.imbueSource, outError) ||
        !parseIngredientNode(matVal, rec.imbueMaterial, outError) ||
        !parseResultNode(resVal, rec.result, outError, &rec.resultPatch)) {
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
    const JsonVal tgtVal = root["target"];
    const JsonVal dyeVal = root["dye"];
    const JsonVal resVal = root["result"];
    if (!tgtVal || !dyeVal || !resVal)
      return failParse("invalid crafting_dye fields");
    CraftingRecipe rec;
    rec.id = normId;
    rec.kind = RecipeKind::CraftingDye;
    if (!parseIngredientNode(tgtVal, rec.targetIngredient, outError) ||
        !parseIngredientNode(dyeVal, rec.dyeIngredient, outError) ||
        !parseResultNode(resVal, rec.result, outError, &rec.resultPatch)) {
      return failParse(outError);
    }
    craftingRecipes_.push_back(std::move(rec));
    ++diagnostics_.loadedCount;
    return true;
  }

  if (type == "minecraft:crafting_decorated_pot") {
    const JsonVal backVal = root["back"];
    const JsonVal leftVal = root["left"];
    const JsonVal rightVal = root["right"];
    const JsonVal frontVal = root["front"];
    const JsonVal resVal = root["result"];
    if (!backVal || !leftVal || !rightVal || !frontVal || !resVal) {
      return failParse("invalid crafting_decorated_pot fields");
    }
    CraftingRecipe rec;
    rec.id = normId;
    rec.kind = RecipeKind::CraftingDecoratedPot;
    if (!parseIngredientNode(backVal, rec.potBack, outError) ||
        !parseIngredientNode(leftVal, rec.potLeft, outError) ||
        !parseIngredientNode(rightVal, rec.potRight, outError) ||
        !parseIngredientNode(frontVal, rec.potFront, outError) ||
        !parseResultNode(resVal, rec.result, outError, &rec.resultPatch)) {
      return failParse(outError);
    }
    craftingRecipes_.push_back(std::move(rec));
    ++diagnostics_.loadedCount;
    return true;
  }

  if (type == "minecraft:crafting_special_bannerduplicate") {
    const JsonVal banVal = root["banner"];
    const JsonVal resVal = root["result"];
    if (!banVal || !resVal)
      return failParse("invalid bannerduplicate fields");
    CraftingRecipe rec;
    rec.id = normId;
    rec.kind = RecipeKind::CraftingSpecialBannerDuplicate;
    if (!parseIngredientNode(banVal, rec.bannerIngredient, outError) ||
        !parseResultNode(resVal, rec.result, outError, &rec.resultPatch)) {
      return failParse(outError);
    }
    craftingRecipes_.push_back(std::move(rec));
    ++diagnostics_.loadedCount;
    return true;
  }

  if (type == "minecraft:crafting_special_bookcloning") {
    const JsonVal srcVal = root["source"];
    const JsonVal matVal = root["material"];
    const JsonVal resVal = root["result"];
    if (!srcVal || !matVal || !resVal)
      return failParse("invalid bookcloning fields");
    CraftingRecipe rec;
    rec.id = normId;
    rec.kind = RecipeKind::CraftingSpecialBookCloning;
    if (!parseIngredientNode(srcVal, rec.imbueSource, outError) ||
        !parseIngredientNode(matVal, rec.imbueMaterial, outError) ||
        !parseResultNode(resVal, rec.result, outError, &rec.resultPatch)) {
      return failParse(outError);
    }
    if (const JsonVal genVal = root["allowed_generations"]) {
      if (!parseMaterialCount(genVal, rec.minAllowedGeneration,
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
    const JsonVal shellVal = root["shell"];
    const JsonVal fuelVal = root["fuel"];
    const JsonVal starVal = root["star"];
    const JsonVal resVal = root["result"];
    if (!shellVal || !fuelVal || !starVal || !resVal) {
      return failParse("invalid firework_rocket fields");
    }
    CraftingRecipe rec;
    rec.id = normId;
    rec.kind = RecipeKind::CraftingSpecialFireworkRocket;
    if (!parseIngredientNode(shellVal, rec.shellIngredient, outError) ||
        !parseIngredientNode(fuelVal, rec.fuelIngredient, outError) ||
        !parseIngredientNode(starVal, rec.starIngredient, outError) ||
        !parseResultNode(resVal, rec.result, outError, &rec.resultPatch)) {
      return failParse(outError);
    }
    craftingRecipes_.push_back(std::move(rec));
    ++diagnostics_.loadedCount;
    return true;
  }

  if (type == "minecraft:crafting_special_firework_star") {
    const JsonVal shapesVal = root["shapes"];
    const JsonVal trailVal = root["trail"];
    const JsonVal twinkleVal = root["twinkle"];
    const JsonVal fuelVal = root["fuel"];
    const JsonVal dyeVal = root["dye"];
    const JsonVal resVal = root["result"];
    if (!shapesVal.isObject() || !trailVal || !twinkleVal || !fuelVal ||
        !dyeVal || !resVal) {
      return failParse("invalid firework_star fields");
    }
    CraftingRecipe rec;
    rec.id = normId;
    rec.kind = RecipeKind::CraftingSpecialFireworkStar;
    for (const auto [shapeName, shapeVal] : shapesVal.entries()) {
      if (!isValidFireworkShape(shapeName))
        return failParse("unknown firework shape: " + std::string(shapeName));
      RecipeIngredient ing;
      if (!parseIngredientNode(shapeVal, ing, outError))
        return failParse(outError);
      rec.fireworkShapes.emplace(std::string(shapeName), std::move(ing));
    }
    if (!parseIngredientNode(trailVal, rec.trailIngredient, outError) ||
        !parseIngredientNode(twinkleVal, rec.twinkleIngredient, outError) ||
        !parseIngredientNode(fuelVal, rec.fuelIngredient, outError) ||
        !parseIngredientNode(dyeVal, rec.dyeIngredient, outError) ||
        !parseResultNode(resVal, rec.result, outError, &rec.resultPatch)) {
      return failParse(outError);
    }
    craftingRecipes_.push_back(std::move(rec));
    ++diagnostics_.loadedCount;
    return true;
  }

  if (type == "minecraft:crafting_special_firework_star_fade") {
    const JsonVal tgtVal = root["target"];
    const JsonVal dyeVal = root["dye"];
    const JsonVal resVal = root["result"];
    if (!tgtVal || !dyeVal || !resVal)
      return failParse("invalid firework_star_fade fields");
    CraftingRecipe rec;
    rec.id = normId;
    rec.kind = RecipeKind::CraftingSpecialFireworkStarFade;
    if (!parseIngredientNode(tgtVal, rec.targetIngredient, outError) ||
        !parseIngredientNode(dyeVal, rec.dyeIngredient, outError) ||
        !parseResultNode(resVal, rec.result, outError, &rec.resultPatch)) {
      return failParse(outError);
    }
    craftingRecipes_.push_back(std::move(rec));
    ++diagnostics_.loadedCount;
    return true;
  }

  if (type == "minecraft:crafting_special_mapextending") {
    const JsonVal mapVal = root["map"];
    const JsonVal matVal = root["material"];
    const JsonVal resVal = root["result"];
    if (!mapVal || !matVal || !resVal)
      return failParse("invalid mapextending fields");
    CraftingRecipe rec;
    rec.id = normId;
    rec.kind = RecipeKind::CraftingSpecialMapExtending;
    if (!parseIngredientNode(mapVal, rec.imbueSource, outError) ||
        !parseIngredientNode(matVal, rec.imbueMaterial, outError) ||
        !parseResultNode(resVal, rec.result, outError, &rec.resultPatch)) {
      return failParse(outError);
    }
    craftingRecipes_.push_back(std::move(rec));
    ++diagnostics_.loadedCount;
    return true;
  }

  if (type == "minecraft:crafting_special_shielddecoration") {
    const JsonVal banVal = root["banner"];
    const JsonVal tgtVal = root["target"];
    const JsonVal resVal = root["result"];
    if (!banVal || !tgtVal || !resVal)
      return failParse("invalid shielddecoration fields");
    CraftingRecipe rec;
    rec.id = normId;
    rec.kind = RecipeKind::CraftingSpecialShieldDecoration;
    if (!parseIngredientNode(banVal, rec.bannerIngredient, outError) ||
        !parseIngredientNode(tgtVal, rec.targetIngredient, outError) ||
        !parseResultNode(resVal, rec.result, outError, &rec.resultPatch)) {
      return failParse(outError);
    }
    craftingRecipes_.push_back(std::move(rec));
    ++diagnostics_.loadedCount;
    return true;
  }

  if (type == "minecraft:smelting" || type == "minecraft:blasting" ||
      type == "minecraft:smoking" || type == "minecraft:campfire_cooking") {
    const JsonVal ingVal = root["ingredient"];
    const JsonVal resVal = root["result"];
    if (!ingVal || !resVal)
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
    if (const JsonVal expVal = root["experience"]) {
      const auto experience = expVal.tryDouble();
      if (!experience || *experience < 0 ||
          *experience > std::numeric_limits<float>::max()) {
        return failParse("invalid experience");
      }
      rec.experience = static_cast<float>(*experience);
    }
    if (const JsonVal timeVal = root["cookingtime"]) {
      const auto cookingTime = timeVal.tryDouble();
      if (!cookingTime || *cookingTime < 0 ||
          *cookingTime > std::numeric_limits<int>::max()) {
        return failParse("invalid cookingtime");
      }
      rec.cookingTime = std::max(1, static_cast<int>(*cookingTime));
    }
    if (!parseIngredientNode(ingVal, rec.ingredient, outError) ||
        !parseResultNode(resVal, rec.result, outError)) {
      return failParse(outError);
    }
    cookingRecipes_.push_back(std::move(rec));
    ++diagnostics_.loadedCount;
    return true;
  }

  if (type == "minecraft:stonecutting") {
    const JsonVal ingVal = root["ingredient"];
    const JsonVal resVal = root["result"];
    if (!ingVal || !resVal)
      return failParse("invalid stonecutting fields");
    StonecutterRecipe rec;
    rec.id = normId;
    if (!parseIngredientNode(ingVal, rec.ingredient, outError) ||
        !parseResultNode(resVal, rec.result, outError)) {
      return failParse(outError);
    }
    stonecutterRecipes_.push_back(std::move(rec));
    ++diagnostics_.loadedCount;
    return true;
  }

  if (type == "minecraft:smithing_transform") {
    const JsonVal baseVal = root["base"];
    const JsonVal resVal = root["result"];
    if (!baseVal || !resVal)
      return failParse("invalid smithing_transform fields");
    SmithingRecipe rec;
    rec.id = normId;
    rec.kind = RecipeKind::SmithingTransform;
    if (!parseIngredientNode(baseVal, rec.baseIngredient, outError) ||
        !parseResultNode(resVal, rec.result, outError, &rec.resultPatch)) {
      return failParse(outError);
    }
    if (const JsonVal tmplVal = root["template"]) {
      RecipeIngredient ing;
      if (!parseIngredientNode(tmplVal, ing, outError))
        return failParse(outError);
      rec.templateIngredient = std::move(ing);
    }
    if (const JsonVal addVal = root["addition"]) {
      RecipeIngredient ing;
      if (!parseIngredientNode(addVal, ing, outError))
        return failParse(outError);
      rec.additionIngredient = std::move(ing);
    }
    smithingRecipes_.push_back(std::move(rec));
    ++diagnostics_.loadedCount;
    return true;
  }

  if (type == "minecraft:smithing_trim") {
    const JsonVal tmplVal = root["template"];
    const JsonVal baseVal = root["base"];
    const JsonVal addVal = root["addition"];
    const JsonVal patVal = root["pattern"];
    if (!tmplVal || !baseVal || !addVal || !patVal.isString()) {
      return failParse("invalid smithing_trim fields");
    }
    SmithingRecipe rec;
    rec.id = normId;
    rec.kind = RecipeKind::SmithingTrim;
    RecipeIngredient tmplIng;
    RecipeIngredient addIng;
    if (!parseIngredientNode(tmplVal, tmplIng, outError) ||
        !parseIngredientNode(baseVal, rec.baseIngredient, outError) ||
        !parseIngredientNode(addVal, addIng, outError)) {
      return failParse(outError);
    }
    rec.templateIngredient = std::move(tmplIng);
    rec.additionIngredient = std::move(addIng);
    rec.pattern = normalizeId(patVal.asStringView());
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
  craftingRevision_ = nextCraftingRevision();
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
                              std::span<const ItemStack> slots,
                              const World *world) const {
  return matchCraftingImpl(gridWidth, gridHeight, slots, world, false);
}

std::optional<CraftingRecipeMatch>
RecipeRegistry::matchCrafter(std::span<const ItemStack> slots,
                             const World &world) const {
  return matchCraftingImpl(3, 3, slots, &world, true);
}

std::optional<CraftingRecipeMatch>
RecipeRegistry::matchCraftingImpl(int gridWidth, int gridHeight,
                                 std::span<const ItemStack> slots,
                                 const World *world, bool forCrafter) const {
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

  // Only cache the selected recipe index (size means no ordinary match).
  // Reassemble from live stacks. The repair fallback below always checks the
  // original counts, including after a negative lookup.
  CrafterCache *cache = nullptr;
  std::array<ItemStack, 9> cropped{};
  std::span<const ItemStack> key;
  const auto end = craftingRecipes_.size();
  std::size_t first = 0, last = end;
  if (forCrafter && end != 0) {
    static thread_local CrafterCache local;
    if (subW == gridWidth) {
      key = activeSlots.subspan(minY * gridWidth, subW * subH);
    } else {
      for (int y = 0; y < subH; ++y)
        std::copy_n(activeSlots.begin() + (minY + y) * gridWidth + minX,
                    subW, cropped.begin() + y * subW);
      key = std::span<const ItemStack>(cropped).first(subW * subH);
    }
    if (auto *hit = local.lookup(craftingRevision_, subW, subH, key)) {
      first = hit->candidate;
      last = std::min(first + 1, end);
    } else {
      cache = &local;
    }
  }
  for (std::size_t index = first; index < last; ++index) {
    const CraftingRecipe &rec = craftingRecipes_[index];
    const auto match = [&](ItemStack result)
        -> std::optional<CraftingRecipeMatch> {
      if (!isValidRecipeResult(result))
        return std::nullopt;
      if (cache)
        cache->remember(subW, subH, key, index);
      return CraftingRecipeMatch{rec.id, std::move(result), false, rec.kind};
    };
    switch (rec.kind) {
    case RecipeKind::CraftingShaped: {
      if (ingCount != rec.ingredientCount)
        break;
      if (matchShapedGrid(rec, subW, subH, minX, minY, gridWidth, slots, false) ||
          matchShapedGrid(rec, subW, subH, minX, minY, gridWidth, slots, true)) {
        return match(rec.result);
      }
      break;
    }
    case RecipeKind::CraftingShapeless: {
      if (rec.shapelessIngredients.size() != nonEmpty.size() ||
          nonEmpty.size() > std::numeric_limits<std::uint16_t>::digits)
        break;
      if (matchShapelessRecursive(rec.shapelessIngredients, 0, nonEmpty, 0))
        return match(rec.result);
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
        if (rec.transmuteInput.matches(*s)) {
          if (matchedInput) {
            valid = false;
            break;
          }
          matchedInput = s;
        } else if (rec.transmuteMaterial.matches(*s)) {
          ++matMatches;
        } else {
          valid = false;
          break;
        }
      }
      if (valid && matchedInput && matMatches >= rec.minMaterialCount &&
          matMatches <= rec.maxMaterialCount) {
        ItemStack out = copyWithOriginalComponents(
            rec.result, rec.resultPatch, *matchedInput,
            rec.addMaterialCountToResult ? matMatches : 0);
        if (out.count != 1 || !out.isSameItemSameComponents(*matchedInput))
          return match(std::move(out));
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
            if (!isValidRecipeResult(out))
              return std::nullopt;
            constexpr auto potionContents = "minecraft:potion_contents";
            if (!itemHasComponent(center, potionContents))
              return match(withRemovedItemComponent(std::move(out), potionContents));

            ItemComponentData comp =
                out.components ? *out.components : ItemComponentData{};
            const ItemComponentData emptySource;
            const auto &source = center.components ? *center.components : emptySource;
            comp.clear(ComponentId::PotionContents);
            if (const auto *pc = source.get<ComponentId::PotionContents>()) {
              comp.set<ComponentId::PotionContents>(*pc);
            } else if (const nbt::Tag *pcTag =
                           source.getExtra(ComponentId::PotionContents)) {
              comp.setExtra(ComponentId::PotionContents, *pcTag);
            } else if (!itemPrototypeHasComponent(*out.item(), potionContents)) {
              comp.set<ComponentId::PotionContents>(PotionContentsData{});
            }
            return match(withItemComponents(std::move(out), std::move(comp)));
          }
        }
      }
      break;
    }
    case RecipeKind::CraftingDye:
      if (auto out = tryMatchCraftingDye(rec, nonEmpty))
        return match(std::move(*out));
      break;
    case RecipeKind::CraftingDecoratedPot:
      if (auto out = tryMatchDecoratedPot(rec, gridWidth, gridHeight, ingCount,
                                          activeSlots)) {
        return match(std::move(*out));
      }
      break;
    case RecipeKind::CraftingSpecialBannerDuplicate:
      if (auto out = tryMatchBannerDuplicate(rec, nonEmpty))
        return match(std::move(*out));
      break;
    case RecipeKind::CraftingSpecialBookCloning:
      if (auto out = tryMatchBookCloning(rec, nonEmpty))
        return match(std::move(*out));
      break;
    case RecipeKind::CraftingSpecialFireworkRocket:
      if (auto out = tryMatchFireworkRocket(rec, activeSlots, ingCount))
        return match(std::move(*out));
      break;
    case RecipeKind::CraftingSpecialFireworkStar:
      if (auto out = tryMatchFireworkStar(rec, activeSlots, ingCount))
        return match(std::move(*out));
      break;
    case RecipeKind::CraftingSpecialFireworkStarFade:
      if (auto out = tryMatchFireworkStarFade(rec, activeSlots, ingCount))
        return match(std::move(*out));
      break;
    case RecipeKind::CraftingSpecialMapExtending:
      // World map data can change both the match and the precedence of a
      // later recipe. Bypass positive and negative entries for such grids.
      if (cache && ingCount == 9 && rec.imbueSource.matches(slots[4]))
        cache = nullptr;
      if (auto out = tryMatchMapExtending(rec, gridWidth, gridHeight, ingCount,
                                         activeSlots, world)) {
        return match(std::move(*out));
      }
      break;
    case RecipeKind::CraftingSpecialShieldDecoration:
      if (auto out = tryMatchShieldDecoration(rec, nonEmpty))
        return match(std::move(*out));
      break;
    default:
      break;
    }
  }

  if (cache)
    cache->remember(subW, subH, key, end);
  if (hasRepairItemRecipe_) {
    if (auto repaired = tryRepairItem(nonEmpty);
        repaired && isValidRecipeResult(*repaired)) {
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
    if (rec.kind == kind && rec.ingredient.matches(input) &&
        isValidRecipeResult(rec.result))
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
    if (rec.ingredient.matches(input) && isValidRecipeResult(rec.result))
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
      ItemStack out =
          copyWithOriginalComponents(rec.result, rec.resultPatch, baseSlot);
      if (out.empty())
        return std::nullopt;
      return SmithingRecipeMatch{rec.id, rec.kind, std::move(out)};
    }
    if (rec.kind == RecipeKind::SmithingTrim) {
      const auto material = trimMaterialForStack(additionSlot);
      if (!material)
        continue;
      if (itemHasComponent(baseSlot, "minecraft:trim") && baseSlot.components) {
        if (const nbt::Tag *trim = baseSlot.components->getExtra(ComponentId::Trim);
            trim && trim->isCompound()) {
          const auto *curMat = nbt_util::getField(*trim, "material");
          const auto curPat = nbt_util::getString(*trim, "pattern");
          if (curMat && trimMaterialHolder(*curMat) == material && curPat &&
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
      nbt_util::putTag(trimTag, "material", *material);
      nbt_util::putTag(trimTag, "pattern", nbt_util::strTag(rec.pattern));
      comp.setExtra(ComponentId::Trim, std::move(trimTag));
      out = withItemComponents(std::move(out), std::move(comp));
      if (!isValidRecipeResult(out))
        return std::nullopt;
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
