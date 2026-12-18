#include "world/item/item_wire_codec_tables.hpp"
#include "tuff/world/item/item_wire_codec.hpp"
#include "tuff/commands/command_arguments.hpp"
#include "tuff/world/item/potion.hpp"
#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <limits>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>

namespace tuff::net {
using namespace wire_tables;

namespace {

constexpr std::array<std::uint32_t, 256> makeCrc32cTable() noexcept {
  std::array<std::uint32_t, 256> t{};
  for (std::uint32_t i = 0; i < 256; ++i) {
    std::uint32_t c = i;
    for (int b = 0; b < 8; ++b)
      c = (c & 1u) ? (0x82F63B78u ^ (c >> 1u)) : (c >> 1u);
    t[i] = c;
  }
  return t;
}
constexpr auto kCrc32cTable = makeCrc32cTable();

class Crc32cHasher {
public:
  void putByte(std::uint8_t b) noexcept {
    crc_ = kCrc32cTable[(crc_ ^ b) & 0xFFu] ^ (crc_ >> 8u);
  }
  void putBytes(std::span<const std::uint8_t> data) noexcept {
    for (std::uint8_t b : data)
      putByte(b);
  }
  void putInt16Le(std::int16_t v) noexcept {
    const auto u = static_cast<std::uint16_t>(v);
    putByte(static_cast<std::uint8_t>(u & 0xFFu));
    putByte(static_cast<std::uint8_t>((u >> 8u) & 0xFFu));
  }
  void putInt32Le(std::int32_t v) noexcept {
    const auto u = static_cast<std::uint32_t>(v);
    putByte(static_cast<std::uint8_t>(u & 0xFFu));
    putByte(static_cast<std::uint8_t>((u >> 8u) & 0xFFu));
    putByte(static_cast<std::uint8_t>((u >> 16u) & 0xFFu));
    putByte(static_cast<std::uint8_t>((u >> 24u) & 0xFFu));
  }
  void putInt64Le(std::int64_t v) noexcept {
    const auto u = static_cast<std::uint64_t>(v);
    for (int i = 0; i < 8; ++i)
      putByte(static_cast<std::uint8_t>((u >> (i * 8)) & 0xFFu));
  }
  void putUnencodedUtf8AsUtf16Le(std::string_view utf8) {
    std::vector<std::uint16_t> units;
    units.reserve(utf8.size());
    std::size_t i = 0;
    while (i < utf8.size()) {
      const std::uint8_t b0 = static_cast<std::uint8_t>(utf8[i]);
      std::uint32_t cp = 0xFFFDu;
      if (b0 < 0x80u) {
        cp = b0;
        ++i;
      } else if ((b0 & 0xE0u) == 0xC0u && i + 1 < utf8.size()) {
        const std::uint8_t b1 = static_cast<std::uint8_t>(utf8[i + 1]);
        if ((b1 & 0xC0u) == 0x80u) {
          cp = ((b0 & 0x1Fu) << 6u) | (b1 & 0x3Fu);
          i += 2;
        } else {
          ++i;
        }
      } else if ((b0 & 0xF0u) == 0xE0u && i + 2 < utf8.size()) {
        const std::uint8_t b1 = static_cast<std::uint8_t>(utf8[i + 1]);
        const std::uint8_t b2 = static_cast<std::uint8_t>(utf8[i + 2]);
        if ((b1 & 0xC0u) == 0x80u && (b2 & 0xC0u) == 0x80u) {
          cp = ((b0 & 0x0Fu) << 12u) | ((b1 & 0x3Fu) << 6u) | (b2 & 0x3Fu);
          i += 3;
        } else {
          ++i;
        }
      } else if ((b0 & 0xF8u) == 0xF0u && i + 3 < utf8.size()) {
        const std::uint8_t b1 = static_cast<std::uint8_t>(utf8[i + 1]);
        const std::uint8_t b2 = static_cast<std::uint8_t>(utf8[i + 2]);
        const std::uint8_t b3 = static_cast<std::uint8_t>(utf8[i + 3]);
        if ((b1 & 0xC0u) == 0x80u && (b2 & 0xC0u) == 0x80u &&
            (b3 & 0xC0u) == 0x80u) {
          cp = ((b0 & 0x07u) << 18u) | ((b1 & 0x3Fu) << 12u) |
               ((b2 & 0x3Fu) << 6u) | (b3 & 0x3Fu);
          i += 4;
        } else {
          ++i;
        }
      } else {
        ++i;
      }
      if (cp <= 0xFFFFu) {
        units.push_back(static_cast<std::uint16_t>(cp));
      } else {
        cp -= 0x10000u;
        units.push_back(static_cast<std::uint16_t>(0xD800u + (cp >> 10u)));
        units.push_back(static_cast<std::uint16_t>(0xDC00u + (cp & 0x3FFu)));
      }
    }
    putInt32Le(static_cast<std::int32_t>(units.size()));
    for (std::uint16_t u : units)
      putInt16Le(static_cast<std::int16_t>(u));
  }
  std::int32_t finishI32() const noexcept {
    return static_cast<std::int32_t>(crc_ ^ 0xFFFFFFFFu);
  }

private:
  std::uint32_t crc_ = 0xFFFFFFFFu;
};


std::int32_t hashFireworkExplosion(const FireworkExplosionData &exp) {
  static constexpr std::array<std::string_view, 5> kShapeNames{{
      "small_ball",
      "large_ball",
      "star",
      "creeper",
      "burst",
  }};
  const std::string_view shapeName =
      exp.shape < kShapeNames.size() ? kShapeNames[exp.shape] : "small_ball";
  std::vector<std::pair<std::int32_t, std::int32_t>> entries;
  entries.emplace_back(hash_ops::stringVal("shape"),
                       hash_ops::stringVal(shapeName));
  if (!exp.colors.empty()) {
    std::vector<std::int32_t> vals;
    vals.reserve(exp.colors.size());
    for (std::int32_t c : exp.colors)
      vals.push_back(hash_ops::intVal(c));
    entries.emplace_back(hash_ops::stringVal("colors"), hash_ops::list(vals));
  }
  if (!exp.fadeColors.empty()) {
    std::vector<std::int32_t> vals;
    vals.reserve(exp.fadeColors.size());
    for (std::int32_t c : exp.fadeColors)
      vals.push_back(hash_ops::intVal(c));
    entries.emplace_back(hash_ops::stringVal("fade_colors"),
                         hash_ops::list(vals));
  }
  if (exp.hasTrail) {
    entries.emplace_back(hash_ops::stringVal("has_trail"),
                         hash_ops::boolean(true));
  }
  if (exp.hasTwinkle) {
    entries.emplace_back(hash_ops::stringVal("has_twinkle"),
                         hash_ops::boolean(true));
  }
  return hash_ops::map(std::move(entries));
}

std::int32_t hashMobEffectDetailsMapEntries(
    const MobEffectInstance &eff,
    std::vector<std::pair<std::int32_t, std::int32_t>> &entries) {
  if (eff.amplifier != 0) {
    entries.emplace_back(
        hash_ops::stringVal("amplifier"),
        hash_ops::byteVal(static_cast<std::int8_t>(std::clamp(eff.amplifier, 0, 255))));
  }
  if (eff.duration != 0) {
    entries.emplace_back(hash_ops::stringVal("duration"),
                         hash_ops::intVal(eff.duration));
  }
  if (eff.ambient) {
    entries.emplace_back(hash_ops::stringVal("ambient"),
                         hash_ops::boolean(true));
  }
  if (!eff.visible) {
    entries.emplace_back(hash_ops::stringVal("show_particles"),
                         hash_ops::boolean(false));
  }
  // MobEffectInstance.Details.MAP_CODEC: Optional.of(d.showIcon()) always encodes show_icon.
  entries.emplace_back(hash_ops::stringVal("show_icon"),
                       hash_ops::boolean(eff.showIcon));
  if (eff.hiddenEffect) {
    std::vector<std::pair<std::int32_t, std::int32_t>> sub;
    const std::int32_t hiddenHash =
        hashMobEffectDetailsMapEntries(*eff.hiddenEffect, sub);
    entries.emplace_back(hash_ops::stringVal("hidden_effect"), hiddenHash);
  }
  return hash_ops::map(std::move(entries));
}

std::int32_t hashMobEffectInstance(const MobEffectInstance &eff) {
  std::vector<std::pair<std::int32_t, std::int32_t>> entries;
  entries.emplace_back(hash_ops::stringVal("id"),
                       hash_ops::stringVal(mobEffectDef(eff.effect).name));
  return hashMobEffectDetailsMapEntries(eff, entries);
}

HashedPatchMap hashComponentPatch(const Registry &registry,
                                  const ItemComponentData &c, const Item *item);

std::int32_t hashItemStackTemplate(const Registry &registry,
                                   const ItemStack &sub) {
  std::vector<std::pair<std::int32_t, std::int32_t>> entries;
  const std::string itemName =
      sub.item() ? canonicalIdStr(sub.item()->name()) : "minecraft:air";
  entries.emplace_back(hash_ops::stringVal("id"),
                       hash_ops::stringVal(itemName));
  if (sub.count != 1) {
    entries.emplace_back(hash_ops::stringVal("count"),
                         hash_ops::intVal(sub.count));
  }
  if (sub.components) {
    const auto subPatch = hashComponentPatch(registry, *sub.components, sub.item());
    if (!subPatch.addedComponents.empty() ||
        !subPatch.removedComponents.empty()) {
      std::vector<std::pair<std::int32_t, std::int32_t>> compEntries;
      compEntries.reserve(subPatch.addedComponents.size() +
                          subPatch.removedComponents.size());
      for (const auto &[cid, h] : subPatch.addedComponents) {
        const std::string_view cname = dataComponentNameById(cid);
        if (!cname.empty())
          compEntries.emplace_back(hash_ops::stringVal(cname), h);
      }
      for (int cid : subPatch.removedComponents) {
        const std::string_view cname = dataComponentNameById(cid);
        if (!cname.empty()) {
          compEntries.emplace_back(
              hash_ops::stringVal("!" + std::string(cname)),
              hash_ops::map({}));
        }
      }
      if (!compEntries.empty()) {
        entries.emplace_back(hash_ops::stringVal("components"),
                             hash_ops::map(std::move(compEntries)));
      }
    }
  }
  return hash_ops::map(std::move(entries));
}

std::optional<std::int32_t> hashNbtTag(const nbt::Tag &tag, int depth = 0) {
  if (depth > nbt::kMaxDepth)
    return std::nullopt;
  switch (tag.type()) {
  case 0: // End
    return hash_ops::empty();
  case 1: // Byte
    return hash_ops::byteVal(static_cast<std::int8_t>(tag.asNumber()));
  case 2: // Short
    return hash_ops::shortVal(static_cast<std::int16_t>(tag.asNumber()));
  case 3: // Int
    return hash_ops::intVal(static_cast<std::int32_t>(tag.asNumber()));
  case 4: // Long
    return hash_ops::longVal(tag.asNumber());
  case 5: // Float
    return hash_ops::floatVal(static_cast<float>(tag.asReal()));
  case 6: // Double
    return hash_ops::doubleVal(tag.asReal());
  case 7: // ByteArray
    return hash_ops::byteArray(tag.asBytes());
  case 8: // String
    return hash_ops::stringVal(tag.asStringView());
  case 9: { // List
    std::vector<std::int32_t> elems;
    const auto &items = tag.asList();
    elems.reserve(items.size());
    for (const auto &el : items) {
      auto h = hashNbtTag(unwrapNbtListEntry(el), depth + 1);
      if (!h)
        return std::nullopt;
      elems.push_back(*h);
    }
    return hash_ops::list(elems);
  }
  case 10: { // Compound
    std::vector<std::pair<std::int32_t, std::int32_t>> entries;
    for (const auto &[k, v] : tag.asCompound()) {
      auto h = hashNbtTag(v, depth + 1);
      if (!h)
        return std::nullopt;
      entries.emplace_back(hash_ops::stringVal(k), *h);
    }
    return hash_ops::map(std::move(entries));
  }
  case 11: // IntArray
    return hash_ops::intArray(tag.asInts());
  case 12: // LongArray
    return hash_ops::longArray(tag.asLongs());
  default:
    return std::nullopt;
  }
}

using HashEntries = std::vector<std::pair<std::int32_t, std::int32_t>>;

void addHash(HashEntries &entries, std::string_view field, std::int32_t value) {
  entries.emplace_back(hash_ops::stringVal(field), value);
}

std::int32_t hashTextComponent(const nbt::Tag &tag, int depth = 0,
                               std::span<const std::int32_t> siblings = {});

std::int32_t hashTextList(const nbt::Tag &tag, int depth) {
  std::vector<std::int32_t> items;
  for (const auto &entry : tag.asList())
    items.push_back(hashTextComponent(unwrapNbtListEntry(entry), depth + 1));
  return hash_ops::list(items);
}

std::int32_t hashTextComponent(const nbt::Tag &tag, int depth,
                               std::span<const std::int32_t> siblings) {
  if (depth > nbt::kMaxDepth)
    return hash_ops::empty();
  if (tag.isString()) {
    const auto text = hash_ops::stringVal(tag.asStringView());
    if (siblings.empty())
      return text;
    return hash_ops::map({{hash_ops::stringVal("text"), text},
                          {hash_ops::stringVal("extra"), hash_ops::list(siblings)}});
  }
  if (tag.isList() && !tag.asList().empty()) {
    const auto &list = tag.asList();
    std::vector<std::int32_t> extra;
    extra.reserve(list.size() - 1 + siblings.size());
    for (std::size_t i = 1; i < list.size(); ++i)
      extra.push_back(hashTextComponent(unwrapNbtListEntry(list[i]), depth + 1));
    extra.insert(extra.end(), siblings.begin(), siblings.end());
    return hashTextComponent(unwrapNbtListEntry(list.front()), depth + 1, extra);
  }
  if (!tag.isCompound())
    return hashNbtTag(tag).value_or(hash_ops::empty());
  HashEntries fields;
  for (const auto &[key, value] : tag.asCompound()) {
    if (key == "type")
      continue; // The persistent component codec emits the inferred form.
    if (key == "bold" || key == "italic" || key == "underlined" ||
        key == "strikethrough" || key == "obfuscated") {
      addHash(fields, key, hash_ops::boolean(value.asNumber() != 0));
    } else if (key == "extra" && !siblings.empty()) {
      continue;
    } else if ((key == "extra" || key == "with") && value.isList()) {
      if (!value.asList().empty())
        addHash(fields, key, hashTextList(value, depth));
    } else if (key == "separator") {
      addHash(fields, key, hashTextComponent(value, depth + 1));
    } else if (const auto hash = hashNbtTag(value, depth + 1)) {
      addHash(fields, key, *hash);
    }
  }
  if (!siblings.empty()) {
    const auto *existing = tag.get("extra");
    std::vector<std::int32_t> extra;
    if (existing && existing->isList()) {
      for (const auto &entry : existing->asList())
        extra.push_back(hashTextComponent(unwrapNbtListEntry(entry), depth + 1));
    }
    extra.insert(extra.end(), siblings.begin(), siblings.end());
    addHash(fields, "extra", hash_ops::list(extra));
  }
  if (fields.size() == 1) {
    if (const auto text = nbt_util::getString(tag, "text"))
      return hash_ops::stringVal(*text);
  }
  return hash_ops::map(std::move(fields));
}

std::int32_t hashFilterable(std::int32_t raw,
                            std::optional<std::int32_t> filtered = std::nullopt) {
  HashEntries fields{{hash_ops::stringVal("raw"), raw}};
  if (filtered)
    addHash(fields, "filtered", *filtered);
  return hash_ops::map(std::move(fields));
}

std::optional<std::int32_t> hashTrimMaterial(const nbt::Tag &tag) {
  if (tag.isString())
    return hash_ops::stringVal(canonicalIdStr(tag.asStringView()));
  const auto asset = nbt_util::getString(tag, "asset_name");
  const auto *description = tag.get("description");
  if (!asset || !description)
    return std::nullopt;
  HashEntries fields;
  addHash(fields, "asset_name", hash_ops::stringVal(*asset));
  addHash(fields, "description", hashTextComponent(*description));
  if (const auto *overrides = tag.get("override_armor_assets");
      overrides && overrides->isCompound() && !overrides->asCompound().empty()) {
    HashEntries entries;
    for (const auto &[key, suffix] : overrides->asCompound())
      addHash(entries, canonicalIdStr(key), hash_ops::stringVal(suffix.asStringView()));
    addHash(fields, "override_armor_assets", hash_ops::map(std::move(entries)));
  }
  return hash_ops::map(std::move(fields));
}

std::optional<std::int32_t> hashTrimPattern(const nbt::Tag &tag) {
  if (tag.isString())
    return hash_ops::stringVal(canonicalIdStr(tag.asStringView()));
  const auto asset = nbt_util::getString(tag, "asset_id");
  const auto *description = tag.get("description");
  if (!asset || !description)
    return std::nullopt;
  return hash_ops::map({
      {hash_ops::stringVal("asset_id"), hash_ops::stringVal(canonicalIdStr(*asset))},
      {hash_ops::stringVal("description"), hashTextComponent(*description)},
      {hash_ops::stringVal("decal"), hash_ops::boolean(nbt_util::getBool(tag, "decal").value_or(false))},
  });
}

std::optional<std::int32_t> hashDirectInstrument(const nbt::Tag &tag) {
  const auto *sound = tag.get("sound_event");
  const auto duration = getFloatField(tag, "use_duration");
  const auto range = getFloatField(tag, "range");
  const auto *description = tag.get("description");
  if (!sound || !duration || !range || !description)
    return std::nullopt;
  std::int32_t soundHash;
  if (sound->isString()) {
    soundHash = hash_ops::stringVal(canonicalIdStr(sound->asStringView()));
  } else {
    const auto id = nbt_util::getString(*sound, "sound_id");
    if (!id)
      return std::nullopt;
    HashEntries soundFields;
    addHash(soundFields, "sound_id", hash_ops::stringVal(canonicalIdStr(*id)));
    if (const auto fixedRange = getFloatField(*sound, "range"))
      addHash(soundFields, "range", hash_ops::floatVal(*fixedRange));
    soundHash = hash_ops::map(std::move(soundFields));
  }
  return hash_ops::map({
      {hash_ops::stringVal("sound_event"), soundHash},
      {hash_ops::stringVal("use_duration"), hash_ops::floatVal(*duration)},
      {hash_ops::stringVal("range"), hash_ops::floatVal(*range)},
      {hash_ops::stringVal("description"), hashTextComponent(*description)},
  });
}

std::int32_t hashEmptyComponent(int id) {
  if (emptyComponentTagType(id) == 9)
    return hash_ops::list({});
  return hash_ops::map({});
}

std::optional<std::int32_t> hashExtraComponent(int id, const nbt::Tag &tag) {
  if (id == 61)
    return hashDirectInstrument(tag);
  if (isExplicitEmptyComponent(id, tag))
    return hashEmptyComponent(id);
  if (id == 62)
    return hashTrimMaterial(tag);
  // These fields use typed DynamicOps calls. NbtOps stores Codec.BOOL as
  // TAG_Byte, which hashes differently when converted as an arbitrary tag.
  if (id == 21)
    return hash_ops::boolean(tag.asNumber() != 0);
  if (id == 7 || id == 52)
    return hash_ops::floatVal(tagAsFloat(tag).value_or(0.0f));
  if (id == 45 || id == 63)
    return hash_ops::intVal(static_cast<std::int32_t>(tag.asNumber()));
  if (id == 22 || id == 34)
    return hash_ops::map({});
  if (id == 0 && tag.isString()) {
    const auto compound = parseCustomDataString(tag);
    return compound ? hashNbtTag(*compound) : std::nullopt;
  }
  if (id == 11 && tag.isList())
    return hashTextList(tag, 0);
  if (id == 47 && tag.isCompound()) {
    HashEntries markers;
    for (const auto &[name, marker] : tag.asCompound()) {
      const auto type = nbt_util::getString(marker, "type");
      const auto x = nbt_util::getReal(marker, "x");
      const auto z = nbt_util::getReal(marker, "z");
      const auto rotation = getFloatField(marker, "rotation");
      if (!type || !x || !z || !rotation)
        return std::nullopt;
      HashEntries fields;
      addHash(fields, "type", hash_ops::stringVal(canonicalIdStr(*type)));
      addHash(fields, "x", hash_ops::doubleVal(*x));
      addHash(fields, "z", hash_ops::doubleVal(*z));
      addHash(fields, "rotation", hash_ops::floatVal(*rotation));
      addHash(markers, name, hash_ops::map(std::move(fields)));
    }
    return hash_ops::map(std::move(markers));
  }
  if (id == 57 && tag.isCompound()) {
    HashEntries entries;
    for (const auto &[block, property] : tag.asCompound())
      addHash(entries, canonicalIdStr(block), hash_ops::stringVal(property.asStringView()));
    return hash_ops::map(std::move(entries));
  }
  if (id == 66 && tag.isList()) {
    std::vector<std::int32_t> recipes;
    for (const auto &recipe : tag.asList())
      recipes.push_back(hash_ops::stringVal(canonicalIdStr(recipe.asStringView())));
    return hash_ops::list(recipes);
  }
  if ((id == 10 || id == 35 || id == 64 || id == 71 || id == 80) && tag.isString())
    return hash_ops::stringVal(canonicalIdStr(tag.asStringView()));
  if ((id == 5 || id == 17 || id == 18 || id == 23 || id == 29 || id == 79) &&
      tag.isCompound()) {
    HashEntries fields;
    const auto addBool = [&](std::string_view key, bool fallback) {
      const bool value = nbt_util::getBool(tag, key).value_or(fallback);
      if (value != fallback)
        addHash(fields, key, hash_ops::boolean(value));
    };
    const auto addFloat = [&](std::string_view key, float fallback) {
      const float value = getFloatField(tag, key).value_or(fallback);
      if (value != fallback)
        addHash(fields, key, hash_ops::floatVal(value));
    };
    switch (id) {
    case 5:
      addBool("can_sprint", false);
      addBool("interact_vibrations", true);
      addFloat("speed_multiplier", 0.2f);
      break;
    case 17:
      for (std::string_view key : {"floats", "flags", "strings", "colors"}) {
        const auto *list = tag.get(key);
        if (!list || !list->isList() || list->asList().empty())
          continue;
        std::vector<std::int32_t> values;
        for (const auto &value : list->asList()) {
          if (key == "flags")
            values.push_back(hash_ops::boolean(value.asNumber() != 0));
          else if (key == "floats")
            values.push_back(hash_ops::floatVal(tagAsFloat(value).value_or(0.0f)));
          else if (key == "colors")
            values.push_back(hash_ops::intVal(static_cast<std::int32_t>(value.asNumber())));
          else
            values.push_back(hash_ops::stringVal(value.asStringView()));
        }
        addHash(fields, key, hash_ops::list(values));
      }
      break;
    case 18:
      addBool("hide_tooltip", false);
      if (const auto *hidden = tag.get("hidden_components"); hidden && hidden->isList()) {
        std::array<bool, kComponentWireTableSize> seen{};
        std::vector<std::int32_t> names;
        for (const auto &value : hidden->asList()) {
          const auto cid = dataComponentIdByName(value.asStringView());
          if (cid && !seen[*cid]) {
            seen[*cid] = true;
            names.push_back(hash_ops::stringVal(dataComponentNameById(*cid)));
          }
        }
        if (!names.empty())
          addHash(fields, "hidden_components", hash_ops::list(names));
      }
      break;
    case 23:
      if (const auto n = nbt_util::getInt(tag, "nutrition"))
        addHash(fields, "nutrition", hash_ops::intVal(static_cast<std::int32_t>(*n)));
      if (const auto saturation = getFloatField(tag, "saturation"))
        addHash(fields, "saturation", hash_ops::floatVal(*saturation));
      addBool("can_always_eat", false);
      break;
    case 29:
      if (const auto damage = nbt_util::getInt(tag, "item_damage_per_attack");
          damage && *damage != 1)
        addHash(fields, "item_damage_per_attack",
                hash_ops::intVal(static_cast<std::int32_t>(*damage)));
      addFloat("disable_blocking_for_seconds", 0.0f);
      break;
    case 79:
      if (const auto lootTable = nbt_util::getString(tag, "loot_table"))
        addHash(fields, "loot_table", hash_ops::stringVal(canonicalIdStr(*lootTable)));
      if (const auto seed = nbt_util::getInt(tag, "seed"); seed && *seed != 0)
        addHash(fields, "seed", hash_ops::longVal(*seed));
      break;
    }
    return hash_ops::map(std::move(fields));
  }
  // TODO: Model the remaining structured persistent codecs explicitly where
  // their typed encoding differs from the stored NBT (for example equippable).
  return hashNbtTag(tag);
}

} // namespace

std::uint32_t crc32c(std::span<const std::uint8_t> data) noexcept {
  Crc32cHasher h;
  h.putBytes(data);
  return static_cast<std::uint32_t>(h.finishI32());
}

namespace hash_ops {

std::int32_t empty() {
  Crc32cHasher h;
  h.putByte(1);
  return h.finishI32();
}

std::int32_t boolean(bool value) {
  Crc32cHasher h;
  h.putByte(13);
  h.putByte(value ? 1u : 0u);
  return h.finishI32();
}

std::int32_t byteVal(std::int8_t value) {
  Crc32cHasher h;
  h.putByte(6);
  h.putByte(static_cast<std::uint8_t>(value));
  return h.finishI32();
}

std::int32_t shortVal(std::int16_t value) {
  Crc32cHasher h;
  h.putByte(7);
  h.putInt16Le(value);
  return h.finishI32();
}

std::int32_t intVal(std::int32_t value) {
  Crc32cHasher h;
  h.putByte(8);
  h.putInt32Le(value);
  return h.finishI32();
}

std::int32_t longVal(std::int64_t value) {
  Crc32cHasher h;
  h.putByte(9);
  h.putInt64Le(value);
  return h.finishI32();
}

std::int32_t floatVal(float value) {
  std::int32_t bits = 0;
  std::memcpy(&bits, &value, sizeof(bits));
  Crc32cHasher h;
  h.putByte(10);
  h.putInt32Le(bits);
  return h.finishI32();
}

std::int32_t doubleVal(double value) {
  std::int64_t bits = 0;
  std::memcpy(&bits, &value, sizeof(bits));
  Crc32cHasher h;
  h.putByte(11);
  h.putInt64Le(bits);
  return h.finishI32();
}

std::int32_t stringVal(std::string_view utf8) {
  Crc32cHasher h;
  h.putByte(12);
  h.putUnencodedUtf8AsUtf16Le(utf8);
  return h.finishI32();
}

std::int32_t list(std::span<const std::int32_t> elementHashes) {
  Crc32cHasher h;
  h.putByte(4);
  for (std::int32_t el : elementHashes)
    h.putInt32Le(el);
  h.putByte(5);
  return h.finishI32();
}

std::int32_t map(std::vector<std::pair<std::int32_t, std::int32_t>> entries) {
  std::sort(entries.begin(), entries.end(), [](const auto &a, const auto &b) {
    const auto ak = static_cast<std::uint32_t>(a.first);
    const auto bk = static_cast<std::uint32_t>(b.first);
    if (ak != bk)
      return ak < bk;
    return static_cast<std::uint32_t>(a.second) <
           static_cast<std::uint32_t>(b.second);
  });
  Crc32cHasher h;
  h.putByte(2);
  for (const auto &[k, v] : entries) {
    h.putInt32Le(k);
    h.putInt32Le(v);
  }
  h.putByte(3);
  return h.finishI32();
}

std::int32_t byteArray(std::span<const std::int8_t> values) {
  Crc32cHasher h;
  h.putByte(14);
  for (std::int8_t v : values)
    h.putByte(static_cast<std::uint8_t>(v));
  h.putByte(15);
  return h.finishI32();
}

std::int32_t intArray(std::span<const std::int32_t> values) {
  Crc32cHasher h;
  h.putByte(16);
  for (std::int32_t v : values)
    h.putInt32Le(v);
  h.putByte(17);
  return h.finishI32();
}

std::int32_t longArray(std::span<const std::int64_t> values) {
  Crc32cHasher h;
  h.putByte(18);
  for (std::int64_t v : values)
    h.putInt64Le(v);
  h.putByte(19);
  return h.finishI32();
}

} // namespace hash_ops

std::optional<int> dataComponentIdByName(std::string_view name) {
  if (const auto cid = componentIdByName(name))
    return static_cast<int>(*cid);
  return std::nullopt;
}

std::string_view dataComponentNameById(int id) {
  if (!isValidComponentId(id))
    return {};
  return componentNameById(static_cast<ComponentId>(id));
}

void writeHashedStack(Writer &out, const HashedStack &stack) {
  out.bool_(stack.present);
  if (!stack.present)
    return;
  out.varInt(stack.itemId);
  out.varInt(stack.count);
  out.varInt(static_cast<int>(stack.components.addedComponents.size()));
  for (const auto &[cid, hash] : stack.components.addedComponents) {
    out.varInt(cid);
    out.i32(hash);
  }
  out.varInt(static_cast<int>(stack.components.removedComponents.size()));
  for (int cid : stack.components.removedComponents)
    out.varInt(cid);
}

HashedStack readHashedStack(Reader &in) {
  HashedStack out;
  out.present = in.bool_();
  if (!out.present)
    return out;
  out.itemId = in.varInt();
  out.count = in.varInt();
  const int added = in.varInt();
  if (added < 0 || added > 256)
    throw ProtocolError("invalid hashed stack components");
  for (int i = 0; i < added; ++i) {
    const int cid = in.varInt();
    const std::int32_t hash = in.i32();
    out.components.addedComponents[cid] = hash;
  }
  const int removed = in.varInt();
  if (removed < 0 || removed > 256)
    throw ProtocolError("invalid hashed stack removals");
  out.components.removedComponents.reserve(static_cast<std::size_t>(removed));
  for (int i = 0; i < removed; ++i)
    out.components.removedComponents.push_back(in.varInt());
  std::sort(out.components.removedComponents.begin(),
            out.components.removedComponents.end());
  out.components.removedComponents.erase(
      std::unique(out.components.removedComponents.begin(),
                  out.components.removedComponents.end()),
      out.components.removedComponents.end());
  return out;
}

namespace {

HashedPatchMap hashComponentPatch(const Registry &registry,
                                  const ItemComponentData &c, const Item *item) {
  HashedPatchMap out;
  if (const auto *v = c.get<ComponentId::MaxStackSize>())
    out.addedComponents[1] = hash_ops::intVal(*v);
  if (const auto *v = c.get<ComponentId::MaxDamage>())
    out.addedComponents[2] = hash_ops::intVal(*v);
  if (const auto *v = c.get<ComponentId::Damage>();
      v && (*v > 0 || !item || item->maxDamage() <= 0))
    out.addedComponents[3] = hash_ops::intVal(*v);
  if (c.isUnbreakable())
    out.addedComponents[4] = hash_ops::map({});
  if (const auto *tag = c.customNameTag())
    out.addedComponents[6] = hashTextComponent(*tag);
  if (const auto *tag = c.itemNameTag())
    out.addedComponents[9] = hashTextComponent(*tag);
  auto addEnchants = [&](const EnchantmentMap *src, int cid) {
    if (!src)
      return;
    if (src->empty()) {
      if (!item || !hasEmptyWirePrototype(*item, cid))
        out.addedComponents[cid] = hashEmptyComponent(cid);
      return;
    }
    std::vector<std::pair<std::int32_t, std::int32_t>> entries;
    for (const auto &[enchKey, lvl] : *src) {
      if (lvl <= 0)
        continue;
      const int eid = registry.enchantmentId(enchKey);
      if (eid < 0)
        continue;
      const std::string canon = canonicalIdStr(registry.enchantmentName(eid));
      entries.emplace_back(hash_ops::stringVal(canon), hash_ops::intVal(lvl));
    }
    if (!entries.empty())
      out.addedComponents[cid] = hash_ops::map(std::move(entries));
  };
  addEnchants(c.get<ComponentId::Enchantments>(), 13);
  if (const auto *v = c.get<ComponentId::RepairCost>())
    out.addedComponents[19] = hash_ops::intVal(*v);
  if (const auto *cd = c.get<ComponentId::UseCooldown>()) {
    std::vector<std::pair<std::int32_t, std::int32_t>> entries;
    entries.emplace_back(hash_ops::stringVal("seconds"),
                         hash_ops::floatVal(cd->seconds));
    if (cd->cooldownGroup && !cd->cooldownGroup->empty()) {
      entries.emplace_back(
          hash_ops::stringVal("cooldown_group"),
          hash_ops::stringVal(canonicalIdStr(*cd->cooldownGroup)));
    }
    out.addedComponents[26] = hash_ops::map(std::move(entries));
  }
  addEnchants(c.get<ComponentId::StoredEnchantments>(), 42);
  if (const auto *v = c.get<ComponentId::DyedColor>())
    out.addedComponents[44] =
        hash_ops::intVal(static_cast<std::int32_t>(*v));
  if (const auto *v = c.get<ComponentId::MapId>())
    out.addedComponents[46] = hash_ops::intVal(*v);
  auto addStackList = [&](const ItemStackList *items, int cid) {
    if (!items)
      return;
    if (items->empty()) {
      if (!item || !hasEmptyWirePrototype(*item, cid))
        out.addedComponents[cid] = hashEmptyComponent(cid);
      return;
    }
    std::vector<std::int32_t> elemHashes;
    for (const auto &sub : *items) {
      if (!sub.empty())
        elemHashes.push_back(hashItemStackTemplate(registry, sub));
    }
    if (!elemHashes.empty())
      out.addedComponents[cid] = hash_ops::list(elemHashes);
  };
  addStackList(c.get<ComponentId::ChargedProjectiles>(), 49);
  addStackList(c.get<ComponentId::BundleContents>(), 50);
  if (const auto *pc = c.get<ComponentId::PotionContents>()) {
    if (pc->empty()) {
      if (!item || !hasEmptyWirePrototype(*item, 51))
        out.addedComponents[51] = hashEmptyComponent(51);
    } else {
      const PotionDef *def =
          !pc->potionId.empty() ? potionByName(pc->potionId) : nullptr;
      if (def || pc->customColor || !pc->customEffects.empty() ||
          pc->customName) {
        std::vector<std::pair<std::int32_t, std::int32_t>> entries;
        if (def) {
          entries.emplace_back(hash_ops::stringVal("potion"),
                               hash_ops::stringVal(canonicalIdStr(def->name)));
        }
        if (pc->customColor) {
          entries.emplace_back(hash_ops::stringVal("custom_color"),
                               hash_ops::intVal(*pc->customColor));
        }
        if (!pc->customEffects.empty()) {
          std::vector<std::int32_t> effHashes;
          effHashes.reserve(pc->customEffects.size());
          for (const auto &effect : pc->customEffects)
            effHashes.push_back(hashMobEffectInstance(effect));
          entries.emplace_back(hash_ops::stringVal("custom_effects"),
                               hash_ops::list(effHashes));
        }
        if (pc->customName) {
          entries.emplace_back(hash_ops::stringVal("custom_name"),
                               hash_ops::stringVal(*pc->customName));
        }
        out.addedComponents[51] = hash_ops::map(std::move(entries));
      }
    }
  }
  if (const auto *wb = c.get<ComponentId::WritableBookContent>()) {
    const std::size_t writablePageCount = std::min<std::size_t>(
        100, std::max(wb->pages.size(), wb->filteredPages.size()));
    if (writablePageCount == 0) {
      if (!item || !hasEmptyWirePrototype(*item, 54))
        out.addedComponents[54] = hashEmptyComponent(54);
    } else {
      std::vector<std::pair<std::int32_t, std::int32_t>> entries;
      std::vector<std::int32_t> pageHashes;
      pageHashes.reserve(writablePageCount);
      for (std::size_t i = 0; i < writablePageCount; ++i) {
        const std::string_view raw = i < wb->pages.size()
                                         ? std::string_view(wb->pages[i])
                                         : std::string_view{};
        const auto *filtered = optionalPageAt(wb->filteredPages, i);
        pageHashes.push_back(hashFilterable(
            hash_ops::stringVal(raw),
            filtered ? std::optional{hash_ops::stringVal(*filtered)} : std::nullopt));
      }
      entries.emplace_back(hash_ops::stringVal("pages"),
                           hash_ops::list(pageHashes));
      out.addedComponents[54] = hash_ops::map(std::move(entries));
    }
  }
  if (const auto *wbPtr = c.get<ComponentId::WrittenBookContent>()) {
    const auto &wb = *wbPtr;
    std::vector<std::pair<std::int32_t, std::int32_t>> entries;
    entries.emplace_back(
        hash_ops::stringVal("title"),
        hashFilterable(hash_ops::stringVal(wb.title),
                       wb.filteredTitle
                           ? std::optional{hash_ops::stringVal(*wb.filteredTitle)}
                           : std::nullopt));
    entries.emplace_back(hash_ops::stringVal("author"),
                         hash_ops::stringVal(wb.author));
    if (wb.generation != 0) {
      entries.emplace_back(hash_ops::stringVal("generation"),
                           hash_ops::intVal(wb.generation));
    }
    const auto pageCount = std::max(
        {wb.pages.size(), wb.rawPageTags.size(), wb.filteredPageTags.size()});
    if (pageCount > 0) {
      std::vector<std::int32_t> pageHashes;
      pageHashes.reserve(pageCount);
      for (std::size_t i = 0; i < pageCount; ++i) {
        const auto *raw = optionalPageAt(wb.rawPageTags, i);
        const auto *filtered = optionalPageAt(wb.filteredPageTags, i);
        const std::string_view plain = i < wb.pages.size()
                                           ? std::string_view(wb.pages[i])
                                           : std::string_view{};
        pageHashes.push_back(hashFilterable(
            raw ? hashTextComponent(*raw) : hash_ops::stringVal(plain),
            filtered ? std::optional{hashTextComponent(*filtered)} : std::nullopt));
      }
      entries.emplace_back(hash_ops::stringVal("pages"),
                           hash_ops::list(pageHashes));
    }
    if (wb.resolved) {
      entries.emplace_back(hash_ops::stringVal("resolved"),
                           hash_ops::boolean(true));
    }
    out.addedComponents[55] = hash_ops::map(std::move(entries));
  }
  if (const nbt::Tag *trim = c.getExtra(ComponentId::Trim);
      trim && trim->isCompound()) {
    const auto *material = trim->get("material");
    const auto *pattern = trim->get("pattern");
    if (material && pattern &&
        (!material->isString() || registry.trimMaterialId(material->asStringView()) >= 0) &&
        (!pattern->isString() || registry.trimPatternId(pattern->asStringView()) >= 0)) {
      const auto materialHash = hashTrimMaterial(*material);
      const auto patternHash = hashTrimPattern(*pattern);
      if (materialHash && patternHash) {
        out.addedComponents[56] = hash_ops::map({
            {hash_ops::stringVal("material"), *materialHash},
            {hash_ops::stringVal("pattern"), *patternHash},
        });
      }
    }
  }
  if (const auto *instId = c.get<ComponentId::Instrument>();
      instId && !instId->empty() && registry.instrumentId(*instId) >= 0) {
    out.addedComponents[61] =
        hash_ops::stringVal(canonicalIdStr(*instId));
  }
  if (const auto *lt = c.get<ComponentId::LodestoneTracker>()) {
    std::vector<std::pair<std::int32_t, std::int32_t>> entries;
    if (lt->target) {
      const auto &t = *lt->target;
      const std::array<std::int32_t, 3> coords{t.pos.x, t.pos.y, t.pos.z};
      entries.emplace_back(
          hash_ops::stringVal("target"),
          hash_ops::map({
              {hash_ops::stringVal("dimension"),
               hash_ops::stringVal(canonicalIdStr(t.dimension))},
              {hash_ops::stringVal("pos"), hash_ops::intArray(coords)},
          }));
    }
    if (!lt->tracked) {
      entries.emplace_back(hash_ops::stringVal("tracked"),
                           hash_ops::boolean(false));
    }
    out.addedComponents[67] = hash_ops::map(std::move(entries));
  }
  if (const auto *exp = c.get<ComponentId::FireworkExplosion>())
    out.addedComponents[68] = hashFireworkExplosion(*exp);
  if (const auto *fw = c.get<ComponentId::Fireworks>()) {
    std::vector<std::pair<std::int32_t, std::int32_t>> entries;
    if (fw->flightDuration != 0) {
      entries.emplace_back(
          hash_ops::stringVal("flight_duration"),
          hash_ops::byteVal(static_cast<std::int8_t>(fw->flightDuration)));
    }
    if (!fw->explosions.empty()) {
      std::vector<std::int32_t> exps;
      const std::size_t limit =
          std::min<std::size_t>(fw->explosions.size(), 256);
      exps.reserve(limit);
      for (std::size_t i = 0; i < limit; ++i)
        exps.push_back(hashFireworkExplosion(fw->explosions[i]));
      entries.emplace_back(hash_ops::stringVal("explosions"),
                           hash_ops::list(exps));
    }
    out.addedComponents[69] = hash_ops::map(std::move(entries));
  }
  if (const nbt::Tag *bp = c.getExtra(ComponentId::BannerPatterns);
      bp && bp->isList()) {
    std::vector<std::int32_t> layers;
    for (const auto &layer : bp->asList()) {
      const auto *pattern = nbt_util::getField(layer, "pattern");
      const auto color = nbt_util::getString(layer, "color");
      if (!pattern || !color)
        continue;
      std::int32_t patternHash;
      if (pattern->isString()) {
        patternHash = hash_ops::stringVal(canonicalIdStr(pattern->asStringView()));
      } else {
        const auto asset = nbt_util::getString(*pattern, "asset_id");
        const auto translation = nbt_util::getString(*pattern, "translation_key");
        if (!asset || !translation)
          continue;
        patternHash = hash_ops::map({
            {hash_ops::stringVal("asset_id"), hash_ops::stringVal(canonicalIdStr(*asset))},
            {hash_ops::stringVal("translation_key"), hash_ops::stringVal(*translation)},
        });
      }
      layers.push_back(hash_ops::map({
          {hash_ops::stringVal("pattern"), patternHash},
          {hash_ops::stringVal("color"), hash_ops::stringVal(*color)},
      }));
    }
    out.addedComponents[72] = hash_ops::list(layers);
  }
  if (const auto *items = c.get<ComponentId::Container>()) {
    if (items->empty()) {
      if (!item || !hasEmptyWirePrototype(*item, 75))
        out.addedComponents[75] = hashEmptyComponent(75);
    } else {
      std::vector<std::int32_t> slotHashes;
      const std::size_t limit =
          std::min<std::size_t>(items->size(), 256);
      for (std::size_t i = 0; i < limit; ++i) {
        if ((*items)[i].empty())
          continue;
        slotHashes.push_back(hash_ops::map({
            {hash_ops::stringVal("slot"),
             hash_ops::intVal(static_cast<std::int32_t>(i))},
            {hash_ops::stringVal("item"),
             hashItemStackTemplate(registry, (*items)[i])},
        }));
      }
      out.addedComponents[75] = hash_ops::list(slotHashes);
    }
  }
  if (const auto *bs = c.get<ComponentId::BlockState>()) {
    if (bs->empty()) {
      out.addedComponents[76] = hashEmptyComponent(76);
    } else {
      std::vector<std::pair<std::int32_t, std::int32_t>> entries;
      entries.reserve(bs->size());
      for (const auto &[k, v] : *bs)
        entries.emplace_back(hash_ops::stringVal(k), hash_ops::stringVal(v));
      out.addedComponents[76] = hash_ops::map(std::move(entries));
    }
  }
  c.forEachExtra([&](std::string_view name, const nbt::Tag &tag) {
    const auto cid = dataComponentIdByName(name);
    if (!cid || *cid == 56 || !isItemComponentPersistent(name) ||
        out.addedComponents.contains(*cid))
      return;
    if (item && (matchesWirePrototype(*item, *cid, tag) ||
                 (isExplicitEmptyComponent(*cid, tag) &&
                  hasEmptyWirePrototype(*item, *cid))))
      return;
    if (const auto h = hashExtraComponent(*cid, tag))
      out.addedComponents[*cid] = *h;
  });
  for (int id : wireRemovalIds(c, nullptr))
    out.addedComponents.erase(id);
  out.removedComponents = wireRemovalIds(c, item);
  return out;
}

} // namespace

HashedPatchMap hashItemComponents(const Registry &registry,
                                  const ItemComponentData &c) {
  return hashComponentPatch(registry, c, nullptr);
}

HashedStack hashItemStack(const Registry &registry, const ItemStack &item) {
  if (item.empty())
    return HashedStack{};
  HashedStack out;
  out.present = true;
  out.itemId = registry.itemId(item.item());
  out.count = item.count;
  if (item.components)
    out.components = hashComponentPatch(registry, *item.components, item.item());
  return out;
}

bool hashedStackMatches(const Registry &registry, const HashedStack &hashed,
                        const ItemStack &authoritative) {
  if (!hashed.present)
    return authoritative.empty();
  if (authoritative.empty() || hashed.count != authoritative.count)
    return false;
  if (hashed.itemId != registry.itemId(authoritative.item()))
    return false;
  return hashed.components ==
         (authoritative.components
              ? hashComponentPatch(registry, *authoritative.components,
                                   authoritative.item())
              : HashedPatchMap{});
}

void skipHashedStack(Reader &in) { (void)readHashedStack(in); }

} // namespace tuff::net
