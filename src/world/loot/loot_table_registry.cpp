#include "tuff/world/loot/loot_table_registry.hpp"
#include "tuff/commands/command_arguments.hpp"
#include "tuff/commands/string_reader.hpp"
#include "tuff/core/json.hpp"
#include "tuff/world/block/block.hpp"
#include "tuff/world/item/item.hpp"
#include "tuff/world/item/item_tags.hpp"
#include "tuff/world/item/recipe.hpp"
#include "tuff/world/level/world.hpp"
#include "tuff/world/level/engine_types.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <fstream>
#include <iterator>
#include <limits>
#include <optional>
#include <stdexcept>
#include <system_error>
#include <utility>
#include <zlib.h>

namespace tuff {

struct LootTableRegistry::PackSmelting {
  std::vector<CookingRecipe> recipes;
};

namespace {

std::optional<std::int64_t> parseJsonInt64(JsonVal value) noexcept {
  return value.tryInt64();
}

std::optional<std::int32_t> parseJsonInt32(JsonVal value) noexcept {
  return value.tryInt32();
}

template <auto Parse = parseJsonInt32, typename Field>
bool parseOptionalJsonInteger(JsonVal object, const char *name, Field &out,
                              std::string &error) {
  const JsonVal val = object[name];
  if (!val)
    return true;
  const auto integer = Parse(val);
  if (!integer) {
    error = std::string("'") + name + "' must be a signed " +
            (sizeof(*integer) == 8 ? "64" : "32") + "-bit integer";
    return false;
  }
  out = *integer;
  return true;
}

bool isValidIdentifier(std::string &id) {
  if (id.find(':') == std::string::npos)
    id.insert(0, "minecraft:");
  const auto colon = id.find(':');
  if (colon == 0 || colon == std::string::npos || colon + 1 == id.size() ||
      id.find(':', colon + 1) != std::string::npos) {
    return false;
  }
  for (std::size_t i = 0; i < id.size(); ++i) {
    const char c = id[i];
    if (i == colon)
      continue;
    if ((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_' ||
        c == '-' || c == '.' || (i > colon && c == '/')) {
      continue;
    }
    return false;
  }
  return true;
}

std::string normalizeId(std::string_view raw) {
  std::string out(raw);
  if (out.find(':') == std::string::npos)
    out.insert(0, "minecraft:");
  return out;
}

std::string readTextFile(const std::filesystem::path &path) {
  std::ifstream in(path, std::ios::binary);
  if (!in)
    throw std::runtime_error("cannot open loot table file: " + path.string());
  return std::string(std::istreambuf_iterator<char>(in), {});
}

// ---------------------------------------------------------------------------
// ZIP data-pack reader (mirrors block_tags.cpp for data/<ns>/loot_table/*.json)
// ---------------------------------------------------------------------------
enum class LootResourceKind : std::uint8_t {
  LootTable = 0,
  Predicate = 1,
  ItemModifier = 2,
  Recipe = 3,
  Instrument = 4,
  InstrumentTag = 5,
};

const TagLoader::ResolvedMap &vanillaInstrumentTags() {
  static const TagLoader::ResolvedMap tags = [] {
    TagLoader::ResolvedMap out{
        {"minecraft:regular_goat_horns",
         {"minecraft:ponder_goat_horn", "minecraft:sing_goat_horn",
          "minecraft:seek_goat_horn", "minecraft:feel_goat_horn"}},
        {"minecraft:screaming_goat_horns",
         {"minecraft:admire_goat_horn", "minecraft:call_goat_horn",
          "minecraft:yearn_goat_horn", "minecraft:dream_goat_horn"}}};
    auto all = out.at("minecraft:regular_goat_horns");
    const auto &screaming = out.at("minecraft:screaming_goat_horns");
    all.insert(all.end(), screaming.begin(), screaming.end());
    out.emplace("minecraft:goat_horns", std::move(all));
    return out;
  }();
  return tags;
}

const std::vector<std::string> *resolveInstrumentTag(
    const std::string &id, const TagLoader::Definitions &definitions,
    const std::set<std::string, std::less<>> &instruments,
    std::set<std::string, std::less<>> &active,
    TagLoader::ResolvedMap &resolved) {
  if (const auto found = resolved.find(id); found != resolved.end())
    return &found->second;
  const auto definition = definitions.find(id);
  if (definition == definitions.end() || !active.insert(id).second)
    return nullptr;

  std::vector<std::string> holders;
  std::set<std::string_view> seen;
  bool valid = true;
  for (const auto &entry : definition->second) {
    if (entry.tag) {
      if (const auto *nested = resolveInstrumentTag(
              entry.id, definitions, instruments, active, resolved)) {
        for (const auto &holder : *nested) {
          if (seen.insert(holder).second)
            holders.push_back(holder);
        }
      } else if (entry.required) {
        valid = false;
        break;
      }
    } else if (instruments.contains(entry.id)) {
      if (seen.insert(entry.id).second)
        holders.push_back(entry.id);
    } else if (entry.required) {
      valid = false;
      break;
    }
  }
  active.erase(id);
  if (!valid)
    return nullptr;
  return &resolved.emplace(id, std::move(holders)).first->second;
}

struct LootPackResource {
  LootResourceKind kind = LootResourceKind::LootTable;
  std::string id;
  std::string data;
  std::string origin;
};

std::uint16_t readU16(const std::vector<unsigned char> &data,
                      std::size_t offset) {
  if (offset > data.size() || data.size() - offset < 2)
    throw std::runtime_error("truncated ZIP");
  return static_cast<std::uint16_t>(data[offset] |
                                    (std::uint16_t(data[offset + 1]) << 8));
}

std::uint32_t readU32(const std::vector<unsigned char> &data,
                      std::size_t offset) {
  return std::uint32_t(readU16(data, offset)) |
         (std::uint32_t(readU16(data, offset + 2)) << 16);
}

std::optional<std::pair<LootResourceKind, std::string>>
resourceLootPackId(std::string_view path) {
  constexpr std::string_view prefix = "data/";
  constexpr std::string_view suffix = ".json";
  if (!path.starts_with(prefix) || !path.ends_with(suffix))
    return std::nullopt;
  static constexpr std::array<std::pair<std::string_view, LootResourceKind>, 6>
      kMarkers{{
          {"/loot_table/", LootResourceKind::LootTable},
          {"/predicate/", LootResourceKind::Predicate},
          {"/item_modifier/", LootResourceKind::ItemModifier},
          {"/recipe/", LootResourceKind::Recipe},
          {"/instrument/", LootResourceKind::Instrument},
          {"/tags/instrument/", LootResourceKind::InstrumentTag},
      }};
  for (const auto &[marker, kind] : kMarkers) {
    const auto split = path.find(marker, prefix.size());
    if (split == std::string_view::npos ||
        split + marker.size() + suffix.size() >= path.size()) {
      continue;
    }
    if (path.find('/', prefix.size()) != split)
      continue;
    std::string id(path.substr(prefix.size(), split - prefix.size()));
    id.push_back(':');
    id.append(path.substr(split + marker.size(),
                          path.size() - split - marker.size() - suffix.size()));
    if (!isValidIdentifier(id) || id.find("..") != std::string::npos)
      return std::nullopt;
    return std::make_pair(kind, std::move(id));
  }
  return std::nullopt;
}

std::vector<LootPackResource> readZipLootPack(const std::filesystem::path &path) {
  std::ifstream stream(path, std::ios::binary);
  if (!stream)
    throw std::runtime_error("cannot open pack " + path.string());
  std::vector<unsigned char> data{std::istreambuf_iterator<char>(stream), {}};
  if (stream.bad() || data.size() < 22)
    throw std::runtime_error("invalid ZIP pack: " + path.string());
  const std::size_t min = data.size() > 65557 ? data.size() - 65557 : 0;
  std::size_t eocd = data.size() - 22;
  while (readU32(data, eocd) != 0x06054b50 ||
         eocd + 22 + readU16(data, eocd + 20) != data.size()) {
    if (eocd == min)
      throw std::runtime_error("missing ZIP end record: " + path.string());
    --eocd;
  }
  const auto count = readU16(data, eocd + 10);
  if (readU16(data, eocd + 4) != 0 || readU16(data, eocd + 6) != 0 ||
      readU16(data, eocd + 8) != count || count == 0xffff ||
      readU32(data, eocd + 12) == 0xffffffff ||
      readU32(data, eocd + 16) == 0xffffffff) {
    throw std::runtime_error("ZIP64 or multi-disk pack is unsupported: " +
                             path.string());
  }
  const auto directorySize = readU32(data, eocd + 12);
  std::size_t cursor = readU32(data, eocd + 16);
  if (cursor > eocd || directorySize > eocd - cursor)
    throw std::runtime_error("invalid ZIP directory");
  const auto directoryEnd = cursor + directorySize;
  std::vector<LootPackResource> out;
  for (std::uint32_t i = 0; i < count; ++i) {
    if (cursor > directoryEnd || directoryEnd - cursor < 46 ||
        readU32(data, cursor) != 0x02014b50) {
      throw std::runtime_error("invalid ZIP directory entry");
    }
    const auto flags = readU16(data, cursor + 8);
    const auto method = readU16(data, cursor + 10);
    const auto expectedCrc = readU32(data, cursor + 16);
    const auto compressed = readU32(data, cursor + 20);
    const auto size = readU32(data, cursor + 24);
    const auto nameLen = readU16(data, cursor + 28);
    const auto extraLen = readU16(data, cursor + 30);
    const auto commentLen = readU16(data, cursor + 32);
    const auto local = readU32(data, cursor + 42);
    const std::size_t length = 46u + nameLen + extraLen + commentLen;
    if (length > directoryEnd - cursor)
      throw std::runtime_error("truncated ZIP directory entry");
    const std::string name(
        reinterpret_cast<const char *>(data.data() + cursor + 46), nameLen);
    cursor += length;
    const auto parsed = resourceLootPackId(name);
    if (!parsed)
      continue;
    if ((flags & 1) || (method != 0 && method != 8) ||
        compressed == 0xffffffff || size == 0xffffffff ||
        local == 0xffffffff) {
      throw std::runtime_error("unsupported ZIP loot resource " + name);
    }
    if (size > 16u * 1024u * 1024u)
      throw std::runtime_error("ZIP loot resource exceeds 16 MiB: " + name);
    if (local > data.size() || data.size() - local < 30 ||
        readU32(data, local) != 0x04034b50) {
      throw std::runtime_error("invalid ZIP local header: " + name);
    }
    const std::size_t start = std::size_t(local) + 30u +
                              readU16(data, local + 26) +
                              readU16(data, local + 28);
    if (start > data.size() || compressed > data.size() - start)
      throw std::runtime_error("truncated ZIP resource: " + name);
    std::string contents(size, '\0');
    if (method == 0) {
      if (compressed != size)
        throw std::runtime_error("invalid stored ZIP resource: " + name);
      std::copy_n(data.data() + start, size, contents.data());
    } else {
      z_stream z{};
      z.next_in = const_cast<Bytef *>(
          reinterpret_cast<const Bytef *>(data.data() + start));
      z.avail_in = compressed;
      unsigned char dummy = 0;
      z.next_out =
          size ? reinterpret_cast<Bytef *>(contents.data()) : &dummy;
      z.avail_out = size ? size : 1;
      if (inflateInit2(&z, -MAX_WBITS) != Z_OK)
        throw std::runtime_error("ZIP inflate initialization failed");
      const int status = inflate(&z, Z_FINISH);
      inflateEnd(&z);
      if (status != Z_STREAM_END || z.total_out != size ||
          z.total_in != compressed) {
        throw std::runtime_error("invalid ZIP deflate stream: " + name);
      }
    }
    const auto crc =
        crc32(0, reinterpret_cast<const Bytef *>(contents.data()),
              static_cast<uInt>(contents.size()));
    if (crc != expectedCrc)
      throw std::runtime_error("ZIP CRC mismatch: " + name);
    out.push_back({parsed->first, parsed->second, std::move(contents),
                   path.string() + ":" + name});
  }
  if (cursor != directoryEnd)
    throw std::runtime_error("invalid ZIP directory length");
  return out;
}

// ---------------------------------------------------------------------------
// JSON -> Loot IR Parser
// ---------------------------------------------------------------------------
LootConditionNode::Kind classifyConditionKind(std::string_view type) noexcept {
  if (type == "minecraft:survives_explosion")
    return LootConditionNode::Kind::SurvivesExplosion;
  if (type == "minecraft:block_state_property")
    return LootConditionNode::Kind::BlockStateProperty;
  if (type == "minecraft:match_tool")
    return LootConditionNode::Kind::MatchTool;
  if (type == "minecraft:entity_properties")
    return LootConditionNode::Kind::EntityProperties;
  if (type == "minecraft:any_of")
    return LootConditionNode::Kind::AnyOf;
  if (type == "minecraft:table_bonus")
    return LootConditionNode::Kind::TableBonus;
  if (type == "minecraft:killed_by_player")
    return LootConditionNode::Kind::KilledByPlayer;
  if (type == "minecraft:inverted")
    return LootConditionNode::Kind::Inverted;
  if (type == "minecraft:random_chance")
    return LootConditionNode::Kind::RandomChance;
  if (type == "minecraft:random_chance_with_enchanted_bonus")
    return LootConditionNode::Kind::RandomChanceWithEnchantedBonus;
  if (type == "minecraft:damage_source_properties")
    return LootConditionNode::Kind::DamageSourceProperties;
  if (type == "minecraft:location_check")
    return LootConditionNode::Kind::LocationCheck;
  if (type == "minecraft:all_of")
    return LootConditionNode::Kind::AllOf;
  if (type == "minecraft:environment_attribute_check")
    return LootConditionNode::Kind::EnvironmentAttributeCheck;
  if (type == "minecraft:weather_check")
    return LootConditionNode::Kind::WeatherCheck;
  if (type == "minecraft:time_check")
    return LootConditionNode::Kind::TimeCheck;
  if (type == "minecraft:value_check")
    return LootConditionNode::Kind::ValueCheck;
  if (type == "minecraft:entity_scores")
    return LootConditionNode::Kind::EntityScores;
  if (type == "minecraft:enchantment_active_check")
    return LootConditionNode::Kind::EnchantmentActiveCheck;
  return LootConditionNode::Kind::Unknown;
}

LootFunctionNode::Kind classifyFunctionKind(std::string_view type) noexcept {
  if (type == "minecraft:set_count")
    return LootFunctionNode::Kind::SetCount;
  if (type == "minecraft:set_potion")
    return LootFunctionNode::Kind::SetPotion;
  if (type == "minecraft:enchant_randomly")
    return LootFunctionNode::Kind::EnchantRandomly;
  if (type == "minecraft:set_enchantments")
    return LootFunctionNode::Kind::SetEnchantments;
  if (type == "minecraft:set_damage")
    return LootFunctionNode::Kind::SetDamage;
  if (type == "minecraft:explosion_decay")
    return LootFunctionNode::Kind::ExplosionDecay;
  if (type == "minecraft:enchanted_count_increase")
    return LootFunctionNode::Kind::EnchantedCountIncrease;
  if (type == "minecraft:copy_components")
    return LootFunctionNode::Kind::CopyComponents;
  if (type == "minecraft:enchant_with_levels")
    return LootFunctionNode::Kind::EnchantWithLevels;
  if (type == "minecraft:apply_bonus")
    return LootFunctionNode::Kind::ApplyBonus;
  if (type == "minecraft:furnace_smelt")
    return LootFunctionNode::Kind::FurnaceSmelt;
  if (type == "minecraft:copy_state")
    return LootFunctionNode::Kind::CopyState;
  if (type == "minecraft:limit_count")
    return LootFunctionNode::Kind::LimitCount;
  if (type == "minecraft:set_stew_effect")
    return LootFunctionNode::Kind::SetStewEffect;
  if (type == "minecraft:exploration_map")
    return LootFunctionNode::Kind::ExplorationMap;
  if (type == "minecraft:set_name")
    return LootFunctionNode::Kind::SetName;
  if (type == "minecraft:set_ominous_bottle_amplifier")
    return LootFunctionNode::Kind::SetOminousBottleAmplifier;
  if (type == "minecraft:set_instrument")
    return LootFunctionNode::Kind::SetInstrument;
  if (type == "minecraft:set_components")
    return LootFunctionNode::Kind::SetComponents;
  if (type == "minecraft:set_item")
    return LootFunctionNode::Kind::SetItem;
  if (type == "minecraft:copy_name")
    return LootFunctionNode::Kind::CopyName;
  if (type == "minecraft:set_lore")
    return LootFunctionNode::Kind::SetLore;
  if (type == "minecraft:set_attributes")
    return LootFunctionNode::Kind::SetAttributes;
  if (type == "minecraft:set_contents")
    return LootFunctionNode::Kind::SetContents;
  if (type == "minecraft:set_loot_table")
    return LootFunctionNode::Kind::SetLootTable;
  if (type == "minecraft:set_fireworks")
    return LootFunctionNode::Kind::SetFireworks;
  if (type == "minecraft:fill_player_head")
    return LootFunctionNode::Kind::FillPlayerHead;
  if (type == "minecraft:set_custom_data")
    return LootFunctionNode::Kind::SetCustomData;
  return LootFunctionNode::Kind::Unknown;
}

bool parseLevelBasedValueJson(JsonVal v, LevelBasedValueIR &out,
                              std::string &error);

bool parseNumberProviderJson(JsonVal v, NumberProvider &out,
                             std::string &error) {
  if (v.isNumber()) {
    const auto d = v.tryDouble();
    if (!d) {
      error = "number provider value must be finite";
      return false;
    }
    out = NumberProvider::constant(static_cast<float>(*d));
    return true;
  }
  if (!v.isObject()) {
    error = "number provider must be a number or object";
    return false;
  }
  std::string type;
  if (const JsonVal typeVal = v["type"]) {
    if (!typeVal.isString()) {
      error = "number provider type must be a string";
      return false;
    }
    type = normalizeId(typeVal.asStringView());
  } else {
    // NumberProviders.CODEC falls back to UniformGenerator when "type" is omitted.
    type = "minecraft:uniform";
  }

  if (type == "minecraft:constant") {
    const JsonVal valNode = v["value"];
    const auto d = valNode.tryDouble();
    if (!d) {
      error = "constant number provider missing numeric 'value'";
      return false;
    }
    out = NumberProvider::constant(static_cast<float>(*d));
    return true;
  }
  if (type == "minecraft:uniform") {
    const JsonVal minNode = v["min"];
    const JsonVal maxNode = v["max"];
    if (!minNode || !maxNode) {
      error = "uniform number provider missing 'min' or 'max'";
      return false;
    }
    NumberProvider minP;
    NumberProvider maxP;
    if (!parseNumberProviderJson(minNode, minP, error) ||
        !parseNumberProviderJson(maxNode, maxP, error)) {
      return false;
    }
    out = NumberProvider::uniform(std::move(minP), std::move(maxP));
    return true;
  }
  if (type == "minecraft:binomial") {
    const JsonVal nNode = v["n"];
    const JsonVal pNode = v["p"];
    if (!nNode || !pNode) {
      error = "binomial number provider missing 'n' or 'p'";
      return false;
    }
    NumberProvider nP;
    NumberProvider pP;
    if (!parseNumberProviderJson(nNode, nP, error) ||
        !parseNumberProviderJson(pNode, pP, error)) {
      return false;
    }
    out = NumberProvider::binomial(std::move(nP), std::move(pP));
    return true;
  }
  if (type == "minecraft:score") {
    const JsonVal scoreNode = v["score"];
    const JsonVal targetNode = v["target"];
    if (!scoreNode.isString() || !targetNode) {
      error = "score number provider missing 'score' or 'target'";
      return false;
    }
    const std::string objective = scoreNode.asString();
    float scale = 1.0f;
    if (const JsonVal scaleNode = v["scale"]; scaleNode.isNumber()) {
      const auto sd = scaleNode.tryDouble();
      if (!sd) {
        error = "score number provider 'scale' must be a finite number";
        return false;
      }
      scale = static_cast<float>(*sd);
    }
    auto parseEntityTargetStr = [](std::string_view name)
        -> std::optional<NumberProvider::ScoreTarget> {
      const auto target = decodeLootTarget(name);
      if (!target)
        return std::nullopt;
      switch (*target) {
      case LootContextTarget::This:
        return NumberProvider::ScoreTarget::This;
      case LootContextTarget::Attacker:
        return NumberProvider::ScoreTarget::Attacker;
      case LootContextTarget::DirectAttacker:
        return NumberProvider::ScoreTarget::DirectAttacker;
      case LootContextTarget::AttackingPlayer:
        return NumberProvider::ScoreTarget::AttackingPlayer;
      case LootContextTarget::TargetEntity:
        return NumberProvider::ScoreTarget::TargetEntity;
      case LootContextTarget::InteractingEntity:
        return NumberProvider::ScoreTarget::InteractingEntity;
      default:
        return std::nullopt;
      }
    };
    NumberProvider::ScoreTarget st = NumberProvider::ScoreTarget::This;
    std::string targetName;
    if (targetNode.isString()) {
      if (auto parsed = parseEntityTargetStr(targetNode.asStringView()))
        st = *parsed;
      else {
        error = "invalid score context target";
        return false;
      }
    } else if (targetNode.isObject()) {
      std::string tType = "minecraft:context";
      if (const JsonVal tt = targetNode["type"]; tt.isString())
        tType = normalizeId(tt.asStringView());
      if (tType == "minecraft:fixed") {
        const JsonVal nameNode = targetNode["name"];
        if (!nameNode.isString()) {
          error = "fixed scoreboard target missing 'name'";
          return false;
        }
        st = NumberProvider::ScoreTarget::Fixed;
        targetName = nameNode.asString();
      } else if (tType == "minecraft:context") {
        const JsonVal ctNode = targetNode["target"];
        if (!ctNode.isString()) {
          error = "context scoreboard target missing 'target'";
          return false;
        }
        if (auto parsed = parseEntityTargetStr(ctNode.asStringView()))
          st = *parsed;
        else {
          error = "invalid score context target";
          return false;
        }
      } else {
        error = "unsupported score target type: " + tType;
        return false;
      }
    } else {
      error = "score target must be string or object";
      return false;
    }
    out = NumberProvider::score(st, std::move(targetName), objective, scale);
    return true;
  }
  if (type == "minecraft:storage") {
    const JsonVal storageNode = v["storage"];
    const JsonVal pathNode = v["path"];
    if (!storageNode.isString() || !pathNode.isString()) {
      error = "storage number provider missing 'storage' or 'path'";
      return false;
    }
    out = NumberProvider::storage(normalizeId(storageNode.asStringView()),
                                  pathNode.asString());
    return true;
  }
  if (type == "minecraft:enchantment_level") {
    const JsonVal amountNode = v["amount"];
    if (!amountNode) {
      error = "enchantment_level number provider missing 'amount'";
      return false;
    }
    auto amount = std::make_shared<LevelBasedValueIR>();
    if (!parseLevelBasedValueJson(amountNode, *amount, error))
      return false;
    out = NumberProvider::enchantmentLevel(std::move(amount));
    return true;
  }
  if (type == "minecraft:sum") {
    const JsonVal summandsNode = v["summands"];
    if (!summandsNode.isArray()) {
      error = "sum number provider missing 'summands' array";
      return false;
    }
    std::vector<NumberProvider> summands;
    for (const JsonVal elem : summandsNode.items()) {
      NumberProvider child;
      if (!parseNumberProviderJson(elem, child, error))
        return false;
      summands.push_back(std::move(child));
    }
    out = NumberProvider::sum(std::move(summands));
    return true;
  }

  if (type == "minecraft:environment_attribute") {
    const JsonVal attrNode = v["attribute"];
    if (!attrNode.isString()) {
      error = "environment_attribute number provider missing string 'attribute'";
      return false;
    }
    out = NumberProvider::environmentAttribute(
        normalizeId(attrNode.asStringView()));
    return true;
  }

  out = NumberProvider::unsupported(std::move(type), v.serialize());
  return true;
}

bool parseIntRangeJson(JsonVal v, IntRange &out, std::string &error) {
  if (v.isNumber()) {
    const auto value = parseJsonInt32(v);
    if (!value) {
      error = "IntRange shorthand must be a signed 32-bit integer";
      return false;
    }
    out = IntRange::exact(*value);
    return true;
  }
  if (!v.isObject()) {
    error = "IntRange must be number or object";
    return false;
  }
  std::optional<NumberProvider> minP;
  std::optional<NumberProvider> maxP;
  if (const JsonVal minNode = v["min"]) {
    NumberProvider np;
    if (!parseNumberProviderJson(minNode, np, error))
      return false;
    minP = std::move(np);
  }
  if (const JsonVal maxNode = v["max"]) {
    NumberProvider np;
    if (!parseNumberProviderJson(maxNode, np, error))
      return false;
    maxP = std::move(np);
  }
  out = IntRange(std::move(minP), std::move(maxP));
  return true;
}

bool parseIntBoundsJson(JsonVal v, IntBoundsIR &out, std::string &error) {
  out = {};
  if (v.isNumber()) {
    const auto value = parseJsonInt32(v);
    if (!value) {
      error = "int bounds shorthand must be a signed 32-bit integer";
      return false;
    }
    out.min = *value;
    out.max = *value;
    return true;
  }
  if (!v.isObject()) {
    error = "int bounds must be number or object";
    return false;
  }
  return parseOptionalJsonInteger(v, "min", out.min, error) &&
         parseOptionalJsonInteger(v, "max", out.max, error);
}

bool parseDoubleBoundsJson(JsonVal v, DoubleBoundsIR &out, std::string &error) {
  out = {};
  if (v.isNumber()) {
    const auto val = v.tryDouble();
    if (!val) {
      error = "double bounds value must be finite";
      return false;
    }
    out.min = *val;
    out.max = *val;
    return true;
  }
  if (!v.isObject()) {
    error = "double bounds must be number or object";
    return false;
  }
  if (const JsonVal minNode = v["min"]) {
    const auto d = minNode.tryDouble();
    if (!d) {
      error = "double bounds 'min' must be numeric";
      return false;
    }
    out.min = *d;
  }
  if (const JsonVal maxNode = v["max"]) {
    const auto d = maxNode.tryDouble();
    if (!d) {
      error = "double bounds 'max' must be numeric";
      return false;
    }
    out.max = *d;
  }
  return true;
}

bool parseLevelBasedValueJson(JsonVal v, LevelBasedValueIR &out,
                              std::string &error) {
  if (v.isNumber()) {
    const auto d = v.tryDouble();
    if (!d) {
      error = "level_based_value constant must be finite";
      return false;
    }
    out.kind = LevelBasedValueIR::Kind::Constant;
    out.a = static_cast<float>(*d);
    return true;
  }
  if (!v.isObject()) {
    error = "level_based_value must be number or object";
    return false;
  }
  const JsonVal typeNode = v["type"];
  if (!typeNode.isString()) {
    error = "level_based_value missing string 'type'";
    return false;
  }
  const std::string type = normalizeId(typeNode.asStringView());
  if (type == "minecraft:constant") {
    const auto d = v["value"].tryDouble();
    if (!d) {
      error = "constant level_based_value missing 'value'";
      return false;
    }
    out.kind = LevelBasedValueIR::Kind::Constant;
    out.a = static_cast<float>(*d);
    return true;
  }
  if (type == "minecraft:linear") {
    const auto base = v["base"].tryDouble();
    const auto per = v["per_level_above_first"].tryDouble();
    if (!base || !per) {
      error = "linear level_based_value missing 'base' or 'per_level_above_first'";
      return false;
    }
    out.kind = LevelBasedValueIR::Kind::Linear;
    out.a = static_cast<float>(*base);
    out.b = static_cast<float>(*per);
    return true;
  }
  if (type == "minecraft:lookup") {
    const JsonVal valsNode = v["values"];
    const JsonVal fbNode = v["fallback"];
    if (!valsNode.isArray() || !fbNode) {
      error = "lookup level_based_value missing 'values' or 'fallback'";
      return false;
    }
    out.kind = LevelBasedValueIR::Kind::Lookup;
    for (const JsonVal elem : valsNode.items()) {
      const auto d = elem.tryDouble();
      if (!d) {
        error = "lookup level_based_value element must be numeric";
        return false;
      }
      out.lookupValues.push_back(static_cast<float>(*d));
    }
    auto fb = std::make_shared<LevelBasedValueIR>();
    if (!parseLevelBasedValueJson(fbNode, *fb, error))
      return false;
    out.first = std::move(fb);
    return true;
  }
  if (type == "minecraft:clamped") {
    const JsonVal valNode = v["value"];
    const auto minD = v["min"].tryDouble();
    const auto maxD = v["max"].tryDouble();
    if (!valNode || !minD || !maxD) {
      error = "clamped level_based_value missing fields";
      return false;
    }
    out.kind = LevelBasedValueIR::Kind::Clamped;
    out.a = static_cast<float>(*minD);
    out.b = static_cast<float>(*maxD);
    if (out.b <= out.a) {
      error = "clamped level_based_value 'max' must be greater than 'min'";
      return false;
    }
    auto child = std::make_shared<LevelBasedValueIR>();
    if (!parseLevelBasedValueJson(valNode, *child, error))
      return false;
    out.first = std::move(child);
    return true;
  }
  if (type == "minecraft:fraction") {
    const JsonVal numNode = v["numerator"];
    const JsonVal denNode = v["denominator"];
    if (!numNode || !denNode) {
      error = "fraction level_based_value missing numerator/denominator";
      return false;
    }
    out.kind = LevelBasedValueIR::Kind::Fraction;
    auto num = std::make_shared<LevelBasedValueIR>();
    auto den = std::make_shared<LevelBasedValueIR>();
    if (!parseLevelBasedValueJson(numNode, *num, error) ||
        !parseLevelBasedValueJson(denNode, *den, error)) {
      return false;
    }
    out.first = std::move(num);
    out.second = std::move(den);
    return true;
  }
  if (type == "minecraft:levels_squared") {
    const auto added = v["added"].tryDouble();
    if (!added) {
      error = "levels_squared level_based_value missing 'added'";
      return false;
    }
    out.kind = LevelBasedValueIR::Kind::LevelsSquared;
    out.a = static_cast<float>(*added);
    return true;
  }
  if (type == "minecraft:exponent") {
    const JsonVal baseNode = v["base"];
    const JsonVal powNode = v["power"];
    if (!baseNode || !powNode) {
      error = "exponent level_based_value missing base/power";
      return false;
    }
    out.kind = LevelBasedValueIR::Kind::Exponent;
    auto base = std::make_shared<LevelBasedValueIR>();
    auto powIr = std::make_shared<LevelBasedValueIR>();
    if (!parseLevelBasedValueJson(baseNode, *base, error) ||
        !parseLevelBasedValueJson(powNode, *powIr, error)) {
      return false;
    }
    out.first = std::move(base);
    out.second = std::move(powIr);
    return true;
  }
  error = "unsupported level_based_value type: " + type;
  return false;
}

std::optional<nbt::Tag> jsonToNbtTag(JsonVal v);

std::string jsonScalarToString(JsonVal v) {
  if (v.isString())
    return v.asString();
  if (v.isBool())
    return v.asBool() ? "true" : "false";
  if (v.isNumber())
    return v.serialize();
  return {};
}

std::string extractTextComponentPlain(JsonVal v) {
  if (v.isString())
    return v.asString();
  if (v.isObject()) {
    std::string out;
    if (const JsonVal textVal = v["text"]; textVal.isString()) {
      out += textVal.asStringView();
    } else if (const JsonVal trVal = v["translate"]; trVal.isString()) {
      out += trVal.asStringView();
    }
    if (const JsonVal extraVal = v["extra"]; extraVal.isArray()) {
      for (const JsonVal elem : extraVal.items()) {
        out += extractTextComponentPlain(elem);
      }
    }
    return out;
  }
  if (v.isArray()) {
    std::string out;
    for (const JsonVal elem : v.items()) {
      out += extractTextComponentPlain(elem);
    }
    return out;
  }
  return {};
}

EntityComponentValueIR parseEntityComponentValueJson(JsonVal v) {
  EntityComponentValueIR out;
  out.rawJson = v.serialize();
  if (v.isString()) {
    out.kind = EntityComponentValueIR::Kind::String;
    out.stringValue = v.asString();
    out.textComponentPlain = out.stringValue;
    out.nbtValue = nbt::Tag::makeString(out.stringValue);
    return out;
  }
  if (v.isBool()) {
    out.kind = EntityComponentValueIR::Kind::Bool;
    out.boolValue = v.asBool();
    out.nbtValue = nbt::Tag::makeByte(out.boolValue ? 1 : 0);
    return out;
  }
  if (v.isNumber()) {
    out.kind = EntityComponentValueIR::Kind::Number;
    out.numberValue = v.asDouble();
    if (const auto integer = parseJsonInt64(v)) {
      out.isInteger = true;
      out.integerValue = *integer;
    }
    out.nbtValue = jsonToNbtTag(v);
    return out;
  }
  if (v.isObject()) {
    out.kind = EntityComponentValueIR::Kind::JsonObject;
    out.textComponentPlain = extractTextComponentPlain(v);
    out.nbtValue = jsonToNbtTag(v);
    return out;
  }
  if (v.isArray()) {
    out.kind = EntityComponentValueIR::Kind::JsonArray;
    out.textComponentPlain = extractTextComponentPlain(v);
    out.nbtValue = jsonToNbtTag(v);
    return out;
  }
  out.kind = EntityComponentValueIR::Kind::Null;
  return out;
}

bool parseStatePropertiesJson(JsonVal obj,
                              std::vector<StatePropertyMatcher> &out,
                              std::string &error) {
  for (const auto [k, val] : obj.entries()) {
    StatePropertyMatcher m;
    m.name = std::string(k);
    if (val.isString() || val.isBool() || val.isNumber()) {
      m.exact = jsonScalarToString(val);
    } else if (val.isObject()) {
      if (const JsonVal minVal = val["min"])
        m.minValue = jsonScalarToString(minVal);
      if (const JsonVal maxVal = val["max"])
        m.maxValue = jsonScalarToString(maxVal);
    } else {
      error = "state property matcher must be scalar or range object";
      return false;
    }
    out.push_back(std::move(m));
  }
  return true;
}

bool parseHolderSetJson(JsonVal v, std::optional<std::string> &outTag,
                        std::vector<std::string> &outIds, std::string &error) {
  if (v.isString()) {
    const std::string_view raw = v.asStringView();
    if (!raw.empty() && raw.front() == '#')
      outTag = normalizeId(raw.substr(1));
    else
      outIds.push_back(normalizeId(raw));
    return true;
  }
  if (v.isArray()) {
    for (const JsonVal elem : v.items()) {
      if (!elem.isString()) {
        error = "holder list element must be string";
        return false;
      }
      outIds.push_back(normalizeId(elem.asStringView()));
    }
    return true;
  }
  error = "holder set must be string or array";
  return false;
}

bool parseEnchantmentPredicatesJson(JsonVal v,
                                    std::vector<EnchantmentPredicateIR> &out,
                                    std::string &error) {
  if (!v.isArray()) {
    error = "enchantments predicate must be array";
    return false;
  }
  for (const JsonVal elem : v.items()) {
    if (!elem.isObject()) {
      error = "enchantment predicate entry must be object";
      return false;
    }
    EnchantmentPredicateIR ep;
    if (const JsonVal enchNode = elem["enchantments"]) {
      if (!parseHolderSetJson(enchNode, ep.enchantmentTag, ep.enchantmentIds,
                              error)) {
        return false;
      }
    }
    if (const JsonVal lvlNode = elem["levels"]) {
      if (!parseIntBoundsJson(lvlNode, ep.levels, error))
        return false;
    }
    out.push_back(std::move(ep));
  }
  return true;
}

bool parseItemPredicateJson(JsonVal v, ItemPredicateIR &out,
                            std::string &error) {
  if (!v.isObject()) {
    error = "item predicate must be object";
    return false;
  }
  if (const JsonVal itemsNode = v["items"]) {
    if (!parseHolderSetJson(itemsNode, out.itemTag, out.itemIds, error))
      return false;
  }
  if (const JsonVal cntNode = v["count"]) {
    if (!parseIntBoundsJson(cntNode, out.count, error))
      return false;
  }
  if (const JsonVal predNode = v["predicates"]) {
    if (!predNode.isObject()) {
      error = "item predicate 'predicates' must be object";
      return false;
    }
    for (const auto [rawKey, val] : predNode.entries()) {
      const std::string key = normalizeId(rawKey);
      if (key == "minecraft:enchantments") {
        if (!parseEnchantmentPredicatesJson(val, out.enchantments, error))
          return false;
      } else if (key == "minecraft:stored_enchantments") {
        if (!parseEnchantmentPredicatesJson(val, out.storedEnchantments, error))
          return false;
      } else if (key == "minecraft:damage" && val.isObject()) {
        if (const JsonVal dmgNode = val["damage"]) {
          IntBoundsIR b;
          if (!parseIntBoundsJson(dmgNode, b, error))
            return false;
          out.damage = b;
        }
        if (const JsonVal durNode = val["durability"]) {
          IntBoundsIR b;
          if (!parseIntBoundsJson(durNode, b, error))
            return false;
          out.durability = b;
        }
      } else {
        out.hasUnsupportedMatcher = true;
      }
    }
  }
  if (const JsonVal compNode = v["components"]) {
    if (!compNode.isObject()) {
      error = "item predicate 'components' must be object";
      return false;
    }
    for (const auto [rawKey, val] : compNode.entries()) {
      const std::string key = normalizeId(rawKey);
      if (key == "minecraft:custom_name" && val.isString()) {
        out.exactCustomName = val.asString();
      } else if (key == "minecraft:potion_contents") {
        if (val.isString()) {
          out.exactPotionId = normalizeId(val.asStringView());
        } else if (val.isObject()) {
          if (const JsonVal potVal = val["potion"]; potVal.isString()) {
            out.exactPotionId = normalizeId(potVal.asStringView());
          } else {
            out.hasUnsupportedMatcher = true;
          }
        } else {
          out.hasUnsupportedMatcher = true;
        }
      } else {
        out.hasUnsupportedMatcher = true;
      }
    }
  }
  return true;
}

bool parseLocationPredicateJson(JsonVal v, LocationPredicateIR &out,
                                std::string &error) {
  if (!v.isObject()) {
    error = "location predicate must be object";
    return false;
  }
  for (const auto [k, val] : v.entries()) {
    if (k == "position") {
      if (!val.isObject()) {
        error = "location position must be object";
        return false;
      }
      if (const JsonVal xNode = val["x"]) {
        DoubleBoundsIR b;
        if (!parseDoubleBoundsJson(xNode, b, error))
          return false;
        out.posX = b;
      }
      if (const JsonVal yNode = val["y"]) {
        DoubleBoundsIR b;
        if (!parseDoubleBoundsJson(yNode, b, error))
          return false;
        out.posY = b;
      }
      if (const JsonVal zNode = val["z"]) {
        DoubleBoundsIR b;
        if (!parseDoubleBoundsJson(zNode, b, error))
          return false;
        out.posZ = b;
      }
    } else if (k == "biomes") {
      if (!parseHolderSetJson(val, out.biomeTag, out.biomes, error))
        return false;
    } else if (k == "dimension") {
      if (!val.isString()) {
        error = "location dimension must be string";
        return false;
      }
      out.dimension = normalizeId(val.asStringView());
    } else if (k == "can_see_sky") {
      if (!val.isBool()) {
        error = "location can_see_sky must be bool";
        return false;
      }
      out.canSeeSky = val.asBool();
    } else if (k == "smokey") {
      if (!val.isBool()) {
        error = "location smokey must be bool";
        return false;
      }
      out.smokey = val.asBool();
    } else if (k == "light") {
      if (!val.isObject()) {
        error = "location light must be object";
        return false;
      }
      if (const JsonVal lNode = val["light"]) {
        IntBoundsIR b;
        if (!parseIntBoundsJson(lNode, b, error))
          return false;
        out.light = b;
      }
    } else if (k == "block") {
      if (!val.isObject()) {
        error = "location block must be object";
        return false;
      }
      out.hasBlock = true;
      if (const JsonVal bNode = val["blocks"]) {
        if (!parseHolderSetJson(bNode, out.blockTag, out.blockIds, error))
          return false;
      }
      if (const JsonVal stNode = val["state"]) {
        if (!stNode.isObject()) {
          error = "location block state must be object";
          return false;
        }
        if (!parseStatePropertiesJson(stNode, out.blockState, error))
          return false;
      }
    } else if (k == "fluid") {
      if (!val.isObject()) {
        error = "location fluid must be object";
        return false;
      }
      out.hasFluid = true;
      if (const JsonVal fNode = val["fluids"]) {
        if (!parseHolderSetJson(fNode, out.fluidTag, out.fluidIds, error))
          return false;
      }
      if (const JsonVal stNode = val["state"]) {
        if (!stNode.isObject()) {
          error = "location fluid state must be object";
          return false;
        }
        if (!parseStatePropertiesJson(stNode, out.fluidState, error))
          return false;
      }
    } else {
      out.hasUnsupported = true;
    }
  }
  return true;
}

std::optional<LootEquipSlot> parseEquipSlotName(std::string_view name) noexcept {
  if (name == "mainhand")
    return LootEquipSlot::MainHand;
  if (name == "offhand")
    return LootEquipSlot::OffHand;
  if (name == "feet")
    return LootEquipSlot::Feet;
  if (name == "legs")
    return LootEquipSlot::Legs;
  if (name == "chest")
    return LootEquipSlot::Chest;
  if (name == "head")
    return LootEquipSlot::Head;
  if (name == "body")
    return LootEquipSlot::Body;
  if (name == "saddle")
    return LootEquipSlot::Saddle;
  return std::nullopt;
}

bool parseEntityPredicateJson(JsonVal v, EntityPredicateIR &out,
                              std::string &error) {
  if (!v.isObject()) {
    error = "entity predicate must be object";
    return false;
  }
  for (const auto [k, val] : v.entries()) {
    if (k == "type") {
      if (!parseHolderSetJson(val, out.entityTypeTag, out.entityTypes, error))
        return false;
    } else if (k == "flags") {
      if (!val.isObject()) {
        error = "entity flags must be object";
        return false;
      }
      for (const auto [fk, fv] : val.entries()) {
        if (!fv.isBool()) {
          error = "entity flag must be bool";
          return false;
        }
        const bool b = fv.asBool();
        if (fk == "is_on_fire")
          out.isOnFire = b;
        else if (fk == "is_sneaking")
          out.isSneaking = b;
        else if (fk == "is_sprinting")
          out.isSprinting = b;
        else if (fk == "is_swimming")
          out.isSwimming = b;
        else if (fk == "is_baby")
          out.isBaby = b;
        else if (fk == "is_on_ground")
          out.isOnGround = b;
        else if (fk == "is_flying")
          out.isFlying = b;
        else if (fk == "is_in_water")
          out.isInWater = b;
      }
    } else if (k == "equipment") {
      if (!val.isObject()) {
        error = "entity equipment must be object";
        return false;
      }
      for (const auto [slotName, itemVal] : val.entries()) {
        const auto slot = parseEquipSlotName(slotName);
        if (!slot.has_value()) {
          error = "unknown entity equipment slot: " + std::string(slotName);
          return false;
        }
        ItemPredicateIR itemPred;
        if (!parseItemPredicateJson(itemVal, itemPred, error))
          return false;
        out.equipment.emplace_back(*slot, std::move(itemPred));
      }
    } else if (k == "location") {
      LocationPredicateIR loc;
      if (!parseLocationPredicateJson(val, loc, error))
        return false;
      out.location = std::move(loc);
    } else if (k == "stepping_on") {
      LocationPredicateIR loc;
      if (!parseLocationPredicateJson(val, loc, error))
        return false;
      out.steppingOn = std::move(loc);
    } else if (k == "movement_affected_by") {
      LocationPredicateIR loc;
      if (!parseLocationPredicateJson(val, loc, error))
        return false;
      out.movementAffectedBy = std::move(loc);
    } else if (k == "periodic_tick") {
      const auto ticks = parseJsonInt32(val);
      if (!ticks) {
        error = "entity 'periodic_tick' must be a signed 32-bit integer";
        return false;
      }
      out.periodicTick = *ticks;
    } else if (k == "vehicle") {
      auto sub = std::make_shared<EntityPredicateIR>();
      if (!parseEntityPredicateJson(val, *sub, error))
        return false;
      out.vehicle = std::move(sub);
    } else if (k == "passenger") {
      auto sub = std::make_shared<EntityPredicateIR>();
      if (!parseEntityPredicateJson(val, *sub, error))
        return false;
      out.passenger = std::move(sub);
    } else if (k == "targeted_entity") {
      auto sub = std::make_shared<EntityPredicateIR>();
      if (!parseEntityPredicateJson(val, *sub, error))
        return false;
      out.targetedEntity = std::move(sub);
    } else if (k == "type_specific") {
      if (!val.isObject()) {
        error = "entity type_specific must be object";
        return false;
      }
      const JsonVal tNode = val["type"];
      if (!tNode.isString()) {
        error = "type_specific missing string 'type'";
        return false;
      }
      out.typeSpecificType = normalizeId(tNode.asStringView());
      if (out.typeSpecificType == "minecraft:slime") {
        if (const JsonVal szNode = val["size"]) {
          if (!parseIntBoundsJson(szNode, out.slimeSize, error))
            return false;
        }
      } else if (out.typeSpecificType == "minecraft:sheep") {
        if (const JsonVal shNode = val["sheared"]; shNode.isBool()) {
          out.sheepSheared = shNode.asBool();
        }
      } else if (out.typeSpecificType == "minecraft:raider") {
        if (const JsonVal capNode = val["is_captain"]; capNode.isBool()) {
          out.raiderIsCaptain = capNode.asBool();
        }
        if (const JsonVal raidNode = val["has_raid"]; raidNode.isBool()) {
          out.raiderHasRaid = raidNode.asBool();
        }
      } else if (out.typeSpecificType == "minecraft:fishing_hook") {
        if (const JsonVal owNode = val["in_open_water"]; owNode.isBool()) {
          out.fishingInOpenWater = owNode.asBool();
        }
      } else {
        out.hasUnsupported = true;
      }
    } else if (k == "components") {
      if (!val.isObject()) {
        error = "entity components must be object";
        return false;
      }
      for (const auto [ck, cv] : val.entries()) {
        auto component = parseEntityComponentValueJson(cv);
        if (!cv.isNull() && !component.nbtValue) {
          error = "entity component '" + std::string(ck) +
                  "' contains a non-finite number";
          return false;
        }
        out.exactComponents.emplace_back(normalizeId(ck), std::move(component));
      }
    } else {
      out.hasUnsupported = true;
    }
  }
  return true;
}

bool parseDamageSourcePredicateJson(JsonVal v, DamageSourcePredicateIR &out,
                                    std::string &error) {
  if (!v.isObject()) {
    error = "damage_source predicate must be object";
    return false;
  }
  if (const JsonVal tagsNode = v["tags"]) {
    if (!tagsNode.isArray()) {
      error = "damage_source tags must be array";
      return false;
    }
    for (const JsonVal elem : tagsNode.items()) {
      if (!elem.isObject()) {
        error = "damage_source tag entry must be object";
        return false;
      }
      const JsonVal idNode = elem["id"];
      const JsonVal expNode = elem["expected"];
      if (!idNode.isString() || !expNode.isBool()) {
        error = "damage_source tag missing 'id' or 'expected'";
        return false;
      }
      out.tags.emplace_back(normalizeId(idNode.asStringView()),
                            expNode.asBool());
    }
  }
  if (const JsonVal dirNode = v["direct_entity"]) {
    auto ep = std::make_shared<EntityPredicateIR>();
    if (!parseEntityPredicateJson(dirNode, *ep, error))
      return false;
    out.directEntity = std::move(ep);
  }
  if (const JsonVal srcNode = v["source_entity"]) {
    auto ep = std::make_shared<EntityPredicateIR>();
    if (!parseEntityPredicateJson(srcNode, *ep, error))
      return false;
    out.sourceEntity = std::move(ep);
  }
  if (const JsonVal isDirNode = v["is_direct"]) {
    if (!isDirNode.isBool()) {
      error = "damage_source is_direct must be bool";
      return false;
    }
    out.isDirect = isDirNode.asBool();
  }
  return true;
}

bool parseEntityTargetString(std::string_view name, LootEntityTarget &out) {
  const auto target = decodeLootTarget(name);
  if (!target || *target >= LootContextTarget::BlockEntity)
    return false;
  out = static_cast<LootEntityTarget>(*target);
  return true;
}

bool parseCopySource(JsonVal source, LootFunctionNode &out, bool allowTool) {
  if (!source.isString())
    return false;
  using CopySource = LootFunctionNode::CopySource;
  const auto target = decodeLootTarget(source.asStringView());
  if (target == LootContextTarget::BlockEntity) {
    out.copySource = CopySource::BlockEntity;
    return true;
  }
  if (allowTool && target == LootContextTarget::Tool) {
    out.copySource = CopySource::Tool;
    return true;
  }
  if (!target || *target >= LootContextTarget::BlockEntity)
    return false;
  out.copySource = CopySource::This;
  out.entityTarget = static_cast<LootEntityTarget>(*target);
  return true;
}

bool parseTextResolutionTarget(JsonVal entity, LootFunctionNode &out,
                               std::string &error) {
  if (!entity) {
    out.entityTarget = static_cast<LootEntityTarget>(LootContextTarget::None);
    return true;
  }
  if (entity.isString() &&
      parseEntityTargetString(entity.asStringView(), out.entityTarget))
    return true;
  error = "invalid text component resolution target";
  return false;
}

bool parseListOpSpec(JsonVal obj, LootFunctionNode::ListOpSpec &out,
                     std::string &error) {
  JsonVal src = obj;
  JsonVal modeVal = obj["mode"];
  if (modeVal.isObject()) {
    src = modeVal;
    modeVal = src["mode"];
  }
  if (!modeVal) {
    if (const JsonVal repVal = obj["replace"];
        repVal.isBool() && repVal.asBool()) {
      out.mode = LootFunctionNode::ListOpMode::ReplaceAll;
      return true;
    }
    out.mode = LootFunctionNode::ListOpMode::Append;
    return true;
  }
  if (!modeVal.isString()) {
    error = "list operation 'mode' must be string";
    return false;
  }
  const std::string_view m = modeVal.asStringView();
  if (m == "append")
    out.mode = LootFunctionNode::ListOpMode::Append;
  else if (m == "replace_all")
    out.mode = LootFunctionNode::ListOpMode::ReplaceAll;
  else if (m == "insert")
    out.mode = LootFunctionNode::ListOpMode::Insert;
  else if (m == "replace_section")
    out.mode = LootFunctionNode::ListOpMode::ReplaceSection;
  else {
    error = "unsupported list operation mode: " + std::string(m);
    return false;
  }
  return parseOptionalJsonInteger(src, "offset", out.offset, error) &&
         parseOptionalJsonInteger(src, "size", out.size, error);
}

std::uint8_t parseFireworkShapeId(std::string_view shape) {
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

bool parseFireworkExplosionJson(JsonVal v, FireworkExplosionData &out,
                                std::string &error) {
  if (!v.isObject()) {
    error = "firework explosion must be object";
    return false;
  }
  if (const JsonVal shapeVal = v["shape"]; shapeVal.isString())
    out.shape = parseFireworkShapeId(shapeVal.asStringView());
  if (const JsonVal colorsVal = v["colors"]; colorsVal.isArray()) {
    for (const JsonVal c : colorsVal.items()) {
      const auto color = parseJsonInt32(c);
      if (!color) {
        error = "firework 'colors' must contain signed 32-bit integers";
        return false;
      }
      out.colors.push_back(*color);
    }
  }
  if (const JsonVal fadeVal = v["fade_colors"]; fadeVal.isArray()) {
    for (const JsonVal c : fadeVal.items()) {
      const auto color = parseJsonInt32(c);
      if (!color) {
        error = "firework 'fade_colors' must contain signed 32-bit integers";
        return false;
      }
      out.fadeColors.push_back(*color);
    }
  }
  if (const JsonVal trailVal = v["has_trail"]; trailVal.isBool())
    out.hasTrail = trailVal.asBool();
  if (const JsonVal twinkleVal = v["has_twinkle"]; twinkleVal.isBool())
    out.hasTwinkle = twinkleVal.asBool();
  return true;
}

bool parseConditionJson(JsonVal v, LootConditionNode &out,
                        LootTableRegistry::Diagnostics &diag,
                        std::string &error) {
  if (!v.isObject()) {
    error = "condition must be an object";
    return false;
  }
  const JsonVal condNode = v["condition"];
  if (!condNode.isString()) {
    error = "condition missing string 'condition'";
    return false;
  }
  out.type = normalizeId(condNode.asStringView());
  out.kind = classifyConditionKind(out.type);
  out.rawJson = v.serialize();

  ++diag.conditionCounts[out.type];
  if (isConditionSupported(out.kind))
    ++diag.supportedConditionNodes;
  else
    ++diag.todoConditionNodes;

  switch (out.kind) {
  case LootConditionNode::Kind::SurvivesExplosion:
  case LootConditionNode::Kind::KilledByPlayer:
    break;
  case LootConditionNode::Kind::BlockStateProperty: {
    const JsonVal blkNode = v["block"];
    if (!blkNode.isString()) {
      error = "block_state_property missing string 'block'";
      return false;
    }
    out.blockName = normalizeId(blkNode.asStringView());
    out.resolvedBlock = findBlockByName(out.blockName);
    if (const JsonVal propsNode = v["properties"]) {
      if (!propsNode.isObject()) {
        error = "block_state_property 'properties' must be object";
        return false;
      }
      if (!parseStatePropertiesJson(propsNode, out.stateProperties, error))
        return false;
    }
    break;
  }
  case LootConditionNode::Kind::MatchTool: {
    if (const JsonVal predNode = v["predicate"]) {
      ItemPredicateIR ip;
      if (!parseItemPredicateJson(predNode, ip, error))
        return false;
      out.itemPredicate = std::move(ip);
    }
    break;
  }
  case LootConditionNode::Kind::EntityProperties: {
    const JsonVal entNode = v["entity"];
    if (!entNode.isString()) {
      error = "entity_properties missing string 'entity'";
      return false;
    }
    if (!parseEntityTargetString(entNode.asStringView(), out.entityTarget)) {
      error = "unsupported entity_properties target: " + entNode.asString();
      return false;
    }
    if (const JsonVal predNode = v["predicate"]) {
      auto ep = std::make_shared<EntityPredicateIR>();
      if (!parseEntityPredicateJson(predNode, *ep, error))
        return false;
      out.entityPredicate = std::move(ep);
    }
    break;
  }
  case LootConditionNode::Kind::AnyOf:
  case LootConditionNode::Kind::AllOf: {
    const JsonVal termsNode = v["terms"];
    if (!termsNode.isArray()) {
      error = "composite condition missing array 'terms'";
      return false;
    }
    for (const JsonVal child : termsNode.items()) {
      LootConditionNode sub;
      if (!parseConditionJson(child, sub, diag, error))
        return false;
      out.children.push_back(std::move(sub));
    }
    break;
  }
  case LootConditionNode::Kind::Inverted: {
    const JsonVal termNode = v["term"];
    if (!termNode) {
      error = "inverted condition missing 'term'";
      return false;
    }
    LootConditionNode sub;
    if (!parseConditionJson(termNode, sub, diag, error))
      return false;
    out.children.push_back(std::move(sub));
    break;
  }
  case LootConditionNode::Kind::TableBonus: {
    const JsonVal enchNode = v["enchantment"];
    const JsonVal chNode = v["chances"];
    if (!enchNode.isString() || !chNode.isArray()) {
      error = "table_bonus missing 'enchantment' or 'chances'";
      return false;
    }
    out.enchantment = normalizeId(enchNode.asStringView());
    for (const JsonVal cVal : chNode.items()) {
      const auto d = cVal.tryDouble();
      if (!d) {
        error = "table_bonus chance must be numeric";
        return false;
      }
      out.chances.push_back(static_cast<float>(*d));
    }
    break;
  }
  case LootConditionNode::Kind::RandomChance: {
    const JsonVal chNode = v["chance"];
    if (!chNode) {
      error = "random_chance missing 'chance'";
      return false;
    }
    if (!parseNumberProviderJson(chNode, out.chance, error))
      return false;
    break;
  }
  case LootConditionNode::Kind::RandomChanceWithEnchantedBonus: {
    const auto unD = v["unenchanted_chance"].tryDouble();
    const JsonVal enNode = v["enchanted_chance"];
    const JsonVal enchNode = v["enchantment"];
    if (!unD || !enNode || !enchNode.isString()) {
      error = "random_chance_with_enchanted_bonus missing required fields";
      return false;
    }
    out.unenchantedChance = static_cast<float>(*unD);
    if (!parseLevelBasedValueJson(enNode, out.enchantedChance, error))
      return false;
    out.enchantment = normalizeId(enchNode.asStringView());
    break;
  }
  case LootConditionNode::Kind::DamageSourceProperties: {
    if (const JsonVal predNode = v["predicate"]) {
      DamageSourcePredicateIR dp;
      if (!parseDamageSourcePredicateJson(predNode, dp, error))
        return false;
      out.damageSourcePredicate = std::move(dp);
    }
    break;
  }
  case LootConditionNode::Kind::LocationCheck: {
    if (!parseOptionalJsonInteger(v, "offsetX", out.offsetX, error) ||
        !parseOptionalJsonInteger(v, "offsetY", out.offsetY, error) ||
        !parseOptionalJsonInteger(v, "offsetZ", out.offsetZ, error))
      return false;
    if (const JsonVal predNode = v["predicate"]) {
      LocationPredicateIR lp;
      if (!parseLocationPredicateJson(predNode, lp, error))
        return false;
      out.locationPredicate = std::move(lp);
    }
    break;
  }
  case LootConditionNode::Kind::EnvironmentAttributeCheck: {
    const JsonVal attrNode = v["attribute"];
    const JsonVal valNode = v["value"];
    if (!attrNode.isString() || !valNode) {
      error = "environment_attribute_check missing 'attribute' or 'value'";
      return false;
    }
    out.attributeId = normalizeId(attrNode.asStringView());
    auto attribute = jsonToNbtTag(valNode);
    if (!attribute) {
      error = "environment attribute value contains a non-finite number";
      return false;
    }
    out.attributeValue = std::move(*attribute);
    break;
  }
  case LootConditionNode::Kind::WeatherCheck: {
    if (const JsonVal rNode = v["raining"]) {
      if (!rNode.isBool()) {
        error = "weather_check 'raining' must be bool";
        return false;
      }
      out.raining = rNode.asBool();
    }
    if (const JsonVal tNode = v["thundering"]) {
      if (!tNode.isBool()) {
        error = "weather_check 'thundering' must be bool";
        return false;
      }
      out.thundering = tNode.asBool();
    }
    break;
  }
  case LootConditionNode::Kind::TimeCheck: {
    const JsonVal clock = v["clock"];
    if (clock.isString())
      out.clockId = clock.asString();
    if (!clock.isString() || !isValidIdentifier(out.clockId)) {
      error = "time_check requires a valid 'clock' identifier";
      return false;
    }
    if (!parseOptionalJsonInteger<parseJsonInt64>(v, "period", out.timePeriod,
                                                 error))
      return false;
    const JsonVal valNode = v["value"];
    if (!valNode) {
      error = "time_check missing 'value'";
      return false;
    }
    if (!parseIntRangeJson(valNode, out.timeRange, error))
      return false;
    break;
  }
  case LootConditionNode::Kind::ValueCheck: {
    const JsonVal valNode = v["value"];
    const JsonVal rngNode = v["range"];
    if (!valNode || !rngNode) {
      error = "value_check missing 'value' or 'range'";
      return false;
    }
    if (!parseNumberProviderJson(valNode, out.checkValue, error))
      return false;
    if (!parseIntRangeJson(rngNode, out.valueRange, error))
      return false;
    break;
  }
  case LootConditionNode::Kind::EntityScores: {
    const JsonVal entNode = v["entity"];
    const JsonVal scNode = v["scores"];
    if (!entNode.isString() || !scNode.isObject()) {
      error = "entity_scores missing 'entity' or 'scores'";
      return false;
    }
    if (!parseEntityTargetString(entNode.asStringView(), out.entityTarget)) {
      error = "unsupported entity_scores target";
      return false;
    }
    for (const auto [objName, rngVal] : scNode.entries()) {
      IntRange r;
      if (!parseIntRangeJson(rngVal, r, error))
        return false;
      out.entityScores.emplace_back(std::string(objName), std::move(r));
    }
    break;
  }
  case LootConditionNode::Kind::EnchantmentActiveCheck: {
    const JsonVal actNode = v["active"];
    if (!actNode.isBool()) {
      error = "enchantment_active_check missing bool 'active'";
      return false;
    }
    out.enchantmentActive = actNode.asBool();
    break;
  }
  case LootConditionNode::Kind::Unknown:
    break;
  }
  return true;
}

bool parseConditionsArray(JsonVal obj, std::vector<LootConditionNode> &out,
                          LootTableRegistry::Diagnostics &diag,
                          std::string &error) {
  const JsonVal conds = obj["conditions"];
  if (!conds)
    return true;
  if (!conds.isArray()) {
    error = "'conditions' must be an array";
    return false;
  }
  for (const JsonVal elem : conds.items()) {
    LootConditionNode cond;
    if (!parseConditionJson(elem, cond, diag, error))
      return false;
    out.push_back(std::move(cond));
  }
  return true;
}

bool parseEnchantOptions(JsonVal obj, LootFunctionNode &out,
                         std::string &error) {
  if (const JsonVal optNode = obj["options"]) {
    out.hasEnchantOptions = true;
    if (!parseHolderSetJson(optNode, out.optionTag, out.optionIds, error))
      return false;
  }
  if (const JsonVal costNode = obj["include_additional_cost_component"]) {
    if (!costNode.isBool()) {
      error = "'include_additional_cost_component' must be boolean";
      return false;
    }
    out.includeAdditionalCostComponent = costNode.asBool();
  }
  return true;
}

std::optional<nbt::Tag> jsonToNbtTag(JsonVal v) {
  if (v.isBool())
    return nbt::Tag::makeByte(v.asBool() ? 1 : 0);
  if (v.isNumber()) {
    if (const auto integer = parseJsonInt64(v)) {
      if (std::in_range<std::int32_t>(*integer))
        return nbt::Tag::makeInt(static_cast<std::int32_t>(*integer));
      return nbt::Tag::makeLong(*integer);
    }
    if (const auto number = v.tryDouble())
      return nbt::Tag::makeDouble(*number);
    return std::nullopt;
  }
  if (v.isString())
    return nbt::Tag::makeString(v.asString());
  if (v.isArray()) {
    std::vector<nbt::Tag> items;
    items.reserve(v.size());
    for (const JsonVal elem : v.items()) {
      auto item = jsonToNbtTag(elem);
      if (!item)
        return std::nullopt;
      items.push_back(std::move(*item));
    }
    return loot_detail::makeNbtList(std::move(items));
  }
  if (v.isObject()) {
    nbt::Tag t = nbt::Tag::makeCompound();
    for (const auto [k, val] : v.entries()) {
      if (val.isNull())
        continue;
      auto field = jsonToNbtTag(val);
      if (!field)
        return std::nullopt;
      t.put(std::string(k), std::move(*field));
    }
    return t;
  }
  return nbt::Tag::makeCompound();
}

bool parseEntryJson(JsonVal v, LootEntry &out,
                    LootTableRegistry::Diagnostics &diag, std::string &error);

bool parseFunctionJson(JsonVal v, LootFunctionNode &out,
                       LootTableRegistry::Diagnostics &diag,
                       std::string &error) {
  if (!v.isObject()) {
    error = "function must be an object";
    return false;
  }
  const JsonVal fnNode = v["function"];
  if (!fnNode.isString()) {
    error = "function missing string 'function'";
    return false;
  }
  out.type = normalizeId(fnNode.asStringView());
  out.kind = classifyFunctionKind(out.type);
  out.rawJson = v.serialize();

  ++diag.functionCounts[out.type];
  if (isFunctionSupported(out.kind))
    ++diag.supportedFunctionNodes;
  else
    ++diag.todoFunctionNodes;

  if (!parseConditionsArray(v, out.conditions, diag, error))
    return false;

  switch (out.kind) {
  case LootFunctionNode::Kind::SetCount: {
    const JsonVal countNode = v["count"];
    if (!countNode) {
      error = "set_count missing 'count'";
      return false;
    }
    if (!parseNumberProviderJson(countNode, out.numberValue, error))
      return false;
    if (const JsonVal addNode = v["add"]) {
      if (!addNode.isBool()) {
        error = "set_count 'add' must be boolean";
        return false;
      }
      out.add = addNode.asBool();
    }
    break;
  }
  case LootFunctionNode::Kind::SetPotion: {
    const JsonVal idNode = v["id"];
    if (!idNode.isString()) {
      error = "set_potion missing string 'id'";
      return false;
    }
    out.id = normalizeId(idNode.asStringView());
    break;
  }
  case LootFunctionNode::Kind::EnchantRandomly: {
    if (!parseEnchantOptions(v, out, error))
      return false;
    if (const JsonVal compatNode = v["only_compatible"]) {
      if (!compatNode.isBool()) {
        error = "enchant_randomly 'only_compatible' must be boolean";
        return false;
      }
      out.onlyCompatible = compatNode.asBool();
    }
    break;
  }
  case LootFunctionNode::Kind::SetEnchantments: {
    if (const JsonVal enchNode = v["enchantments"]) {
      if (!enchNode.isObject()) {
        error = "set_enchantments 'enchantments' must be object";
        return false;
      }
      for (const auto [k, val] : enchNode.entries()) {
        NumberProvider np;
        if (!parseNumberProviderJson(val, np, error))
          return false;
        out.enchantments.emplace_back(normalizeId(k), std::move(np));
      }
    }
    if (const JsonVal addNode = v["add"]) {
      if (!addNode.isBool()) {
        error = "set_enchantments 'add' must be boolean";
        return false;
      }
      out.add = addNode.asBool();
    }
    break;
  }
  case LootFunctionNode::Kind::SetDamage: {
    const JsonVal dmgNode = v["damage"];
    if (!dmgNode) {
      error = "set_damage missing 'damage'";
      return false;
    }
    if (!parseNumberProviderJson(dmgNode, out.numberValue, error))
      return false;
    if (const JsonVal addNode = v["add"]) {
      if (!addNode.isBool()) {
        error = "set_damage 'add' must be boolean";
        return false;
      }
      out.add = addNode.asBool();
    }
    break;
  }
  case LootFunctionNode::Kind::ExplosionDecay:
    break;
  case LootFunctionNode::Kind::EnchantedCountIncrease: {
    const JsonVal enchNode = v["enchantment"];
    const JsonVal cntNode = v["count"];
    if (!enchNode.isString() || !cntNode) {
      error = "enchanted_count_increase missing 'enchantment' or 'count'";
      return false;
    }
    out.id = normalizeId(enchNode.asStringView());
    if (!parseNumberProviderJson(cntNode, out.numberValue, error))
      return false;
    if (!parseOptionalJsonInteger(v, "limit", out.limit, error))
      return false;
    break;
  }
  case LootFunctionNode::Kind::CopyComponents: {
    if (!parseCopySource(v["source"], out, true)) {
      error = "invalid copy_components source";
      return false;
    }

    auto readCompList = [&](const char *fieldName,
                            std::vector<std::string> &dst) -> bool {
      const JsonVal arrNode = v[fieldName];
      if (!arrNode)
        return true;
      if (!arrNode.isArray()) {
        error = std::string("copy_components '") + fieldName + "' must be array";
        return false;
      }
      for (const JsonVal elem : arrNode.items()) {
        if (!elem.isString()) {
          error = std::string("copy_components '") + fieldName +
                  "' element must be string";
          return false;
        }
        dst.push_back(normalizeId(elem.asStringView()));
      }
      return true;
    };
    if (!readCompList("include", out.includeComponents) ||
        !readCompList("exclude", out.excludeComponents)) {
      return false;
    }
    // An empty filter matches no component IDs. The default vector means all.
    if (v["include"] && out.includeComponents.empty())
      out.includeComponents.emplace_back();
    break;
  }
  case LootFunctionNode::Kind::EnchantWithLevels: {
    const JsonVal lvlNode = v["levels"];
    if (!lvlNode) {
      error = "enchant_with_levels missing 'levels'";
      return false;
    }
    if (!parseNumberProviderJson(lvlNode, out.numberValue, error))
      return false;
    if (!parseEnchantOptions(v, out, error))
      return false;
    break;
  }
  case LootFunctionNode::Kind::ApplyBonus: {
    const JsonVal enchNode = v["enchantment"];
    const JsonVal formNode = v["formula"];
    if (!enchNode.isString() || !formNode.isString()) {
      error = "apply_bonus missing 'enchantment' or 'formula'";
      return false;
    }
    out.id = normalizeId(enchNode.asStringView());
    const std::string formula = normalizeId(formNode.asStringView());
    if (formula == "minecraft:ore_drops") {
      out.bonusFormula = LootFunctionNode::BonusFormula::OreDrops;
    } else if (formula == "minecraft:uniform_bonus_count") {
      out.bonusFormula = LootFunctionNode::BonusFormula::UniformBonusCount;
      const JsonVal parameters = v["parameters"];
      if (!parameters.isObject()) {
        error = "uniform_bonus_count missing 'parameters'";
        return false;
      }
      if (!parameters.contains("bonusMultiplier")) {
        error = "uniform_bonus_count missing 'bonusMultiplier'";
        return false;
      }
      if (!parseOptionalJsonInteger(parameters, "bonusMultiplier",
                                    out.bonusMultiplier, error))
        return false;
    } else if (formula == "minecraft:binomial_with_bonus_count") {
      out.bonusFormula = LootFunctionNode::BonusFormula::BinomialWithBonusCount;
      const JsonVal pObj = v["parameters"];
      if (!pObj.isObject()) {
        error = "binomial_with_bonus_count missing 'parameters'";
        return false;
      }
      const auto extra = parseJsonInt32(pObj["extra"]);
      const auto prob = pObj["probability"].tryDouble();
      if (!extra || !prob) {
        error = "binomial_with_bonus_count requires an integer 'extra' and numeric 'probability'";
        return false;
      }
      out.bonusExtra = *extra;
      out.bonusProbability = static_cast<float>(*prob);
    } else {
      error = "unsupported apply_bonus formula: " + formula;
      return false;
    }
    break;
  }
  case LootFunctionNode::Kind::FurnaceSmelt: {
    if (const JsonVal uNode = v["use_input_count"]) {
      if (!uNode.isBool()) {
        error = "furnace_smelt 'use_input_count' must be boolean";
        return false;
      }
      out.useInputCount = uNode.asBool();
    }
    break;
  }
  case LootFunctionNode::Kind::CopyState: {
    const JsonVal blkNode = v["block"];
    const JsonVal propsNode = v["properties"];
    if (!blkNode.isString() || !propsNode.isArray()) {
      error = "copy_state missing 'block' or 'properties'";
      return false;
    }
    out.id = normalizeId(blkNode.asStringView());
    const Block *block = findBlockByName(out.id);
    if (!block) {
      error = "unknown copy_state block: " + out.id;
      return false;
    }
    for (const JsonVal p : propsNode.items()) {
      if (!p.isString()) {
        error = "copy_state property name must be string";
        return false;
      }
      if (const auto *property = block->stateDefinition().find(p.asStringView()))
        out.copyProperties.push_back(property->name());
    }
    break;
  }
  case LootFunctionNode::Kind::LimitCount: {
    const JsonVal limNode = v["limit"];
    if (!limNode) {
      error = "limit_count missing 'limit'";
      return false;
    }
    if (!parseIntRangeJson(limNode, out.limitRange, error))
      return false;
    break;
  }
  case LootFunctionNode::Kind::SetStewEffect: {
    if (const JsonVal effNode = v["effects"]; effNode.isArray()) {
      for (const JsonVal entryVal : effNode.items()) {
        if (!entryVal.isObject()) {
          error = "set_stew_effect entry must be object";
          return false;
        }
        const JsonVal typeNode = entryVal["type"];
        const JsonVal durNode = entryVal["duration"];
        if (!typeNode.isString() || !durNode) {
          error = "set_stew_effect entry missing 'type' or 'duration'";
          return false;
        }
        LootFunctionNode::StewEffectEntry se;
        se.effectId = normalizeId(typeNode.asStringView());
        if (!parseNumberProviderJson(durNode, se.duration, error))
          return false;
        out.stewEffects.push_back(std::move(se));
      }
    }
    break;
  }
  case LootFunctionNode::Kind::ExplorationMap: {
    if (const JsonVal destNode = v["destination"]; destNode.isString()) {
      const std::string_view dest = destNode.asStringView();
      if (dest.starts_with('#'))
        out.mapDestination = "#" + normalizeId(dest.substr(1));
      else
        out.mapDestination = normalizeId(dest);
    }
    if (const JsonVal decNode = v["decoration"]; decNode.isString()) {
      out.mapDecoration = normalizeId(decNode.asStringView());
    }
    if (!parseOptionalJsonInteger(v, "zoom", out.mapZoom, error) ||
        !parseOptionalJsonInteger(v, "search_radius", out.mapSearchRadius, error))
      return false;
    if (const JsonVal skipNode = v["skip_existing_chunks"]; skipNode.isBool()) {
      out.mapSkipExistingChunks = skipNode.asBool();
    }
    break;
  }
  case LootFunctionNode::Kind::SetName: {
    if (const JsonVal tNode = v["target"]; tNode.isString()) {
      out.nameTarget = (tNode.asStringView() == "item_name")
                           ? LootFunctionNode::NameTarget::ItemName
                           : LootFunctionNode::NameTarget::CustomName;
    }
    if (const JsonVal name = v["name"]) {
      if (!name.isString() && !name.isObject() && !name.isArray()) {
        error = "set_name 'name' must be a text component";
        return false;
      }
      const char *component =
          out.nameTarget == LootFunctionNode::NameTarget::ItemName
              ? "minecraft:item_name"
              : "minecraft:custom_name";
      auto value = jsonToNbtTag(name);
      if (!value) {
        error = "set_name 'name' contains a non-finite number";
        return false;
      }
      out.componentsToSet.emplace_back(component, std::move(*value));
    }
    if (!parseTextResolutionTarget(v["entity"], out, error))
      return false;
    break;
  }
  case LootFunctionNode::Kind::SetOminousBottleAmplifier: {
    const JsonVal ampNode = v["amplifier"];
    if (!ampNode) {
      error = "set_ominous_bottle_amplifier missing 'amplifier'";
      return false;
    }
    if (!parseNumberProviderJson(ampNode, out.numberValue, error))
      return false;
    break;
  }
  case LootFunctionNode::Kind::SetInstrument: {
    const JsonVal optNode = v["options"];
    if (!optNode) {
      error = "set_instrument missing 'options'";
      return false;
    }
    if (!parseHolderSetJson(optNode, out.optionTag, out.optionIds, error))
      return false;
    break;
  }
  case LootFunctionNode::Kind::SetComponents: {
    const JsonVal compNode = v["components"];
    if (!compNode.isObject()) {
      error = "set_components missing 'components' object";
      return false;
    }
    for (const auto [k, val] : compNode.entries()) {
      if (k.starts_with('!')) {
        out.componentsToRemove.push_back(normalizeId(k.substr(1)));
      } else {
        std::string id = normalizeId(k);
        if (id == "minecraft:damage" || id == "minecraft:max_damage" ||
            id == "minecraft:max_stack_size" || id == "minecraft:repair_cost") {
          if (!parseJsonInt32(val)) {
            error = "component '" + id + "' must be a signed 32-bit integer";
            return false;
          }
        }
        auto value = jsonToNbtTag(val);
        if (!value) {
          error = "component '" + id + "' contains a non-finite number";
          return false;
        }
        out.componentsToSet.emplace_back(std::move(id), std::move(*value));
      }
    }
    break;
  }
  case LootFunctionNode::Kind::SetItem: {
    const JsonVal itemNode = v["item"];
    if (!itemNode.isString()) {
      error = "set_item missing string 'item'";
      return false;
    }
    out.id = normalizeId(itemNode.asStringView());
    break;
  }
  case LootFunctionNode::Kind::CopyName: {
    if (!parseCopySource(v["source"], out, false)) {
      error = "invalid copy_name source";
      return false;
    }
    break;
  }
  case LootFunctionNode::Kind::SetLore: {
    const JsonVal loreNode = v["lore"];
    if (!loreNode.isArray()) {
      error = "set_lore missing array 'lore'";
      return false;
    }
    std::vector<nbt::Tag> lines;
    lines.reserve(loreNode.size());
    for (const JsonVal line : loreNode.items()) {
      if (!line.isString() && !line.isObject() && !line.isArray()) {
        error = "set_lore 'lore' entries must be text components";
        return false;
      }
      auto value = jsonToNbtTag(line);
      if (!value) {
        error = "set_lore 'lore' entry contains a non-finite number";
        return false;
      }
      lines.push_back(std::move(*value));
    }
    out.componentsToSet.emplace_back("minecraft:lore",
                                     loot_detail::makeNbtList(std::move(lines)));
    if (!parseListOpSpec(v, out.loreOp, error) ||
        !parseTextResolutionTarget(v["entity"], out, error))
      return false;
    break;
  }
  case LootFunctionNode::Kind::SetAttributes: {
    const JsonVal modsNode = v["modifiers"];
    if (!modsNode.isArray()) {
      error = "set_attributes missing array 'modifiers'";
      return false;
    }
    if (const JsonVal repNode = v["replace"]) {
      if (!repNode.isBool()) {
        error = "set_attributes 'replace' must be bool";
        return false;
      }
      out.replaceAttributes = repNode.asBool();
    }
    for (const JsonVal modVal : modsNode.items()) {
      if (!modVal.isObject()) {
        error = "set_attributes modifier must be object";
        return false;
      }
      const JsonVal idNode = modVal["id"];
      const JsonVal attrNode = modVal["attribute"];
      const JsonVal opNode = modVal["operation"];
      const JsonVal amtNode = modVal["amount"];
      if (!idNode.isString() || !attrNode.isString() || !opNode.isString() ||
          !amtNode) {
        error = "set_attributes modifier missing required field";
        return false;
      }
      LootFunctionNode::AttributeModSpec spec;
      spec.id = normalizeId(idNode.asStringView());
      spec.attribute = normalizeId(attrNode.asStringView());
      spec.operation = opNode.asString();
      if (!parseNumberProviderJson(amtNode, spec.amount, error))
        return false;
      if (const JsonVal slNode = modVal["slot"]) {
        if (slNode.isString()) {
          spec.slots.push_back(slNode.asString());
        } else if (slNode.isArray()) {
          for (const JsonVal s : slNode.items()) {
            if (s.isString())
              spec.slots.push_back(s.asString());
          }
        }
      }
      out.attributeModifiers.push_back(std::move(spec));
    }
    break;
  }
  case LootFunctionNode::Kind::SetContents: {
    const JsonVal compNode = v["component"];
    const JsonVal entNode = v["entries"];
    if (!compNode.isString() || !entNode.isArray()) {
      error = "set_contents missing 'component' or 'entries'";
      return false;
    }
    out.contentsComponent = normalizeId(compNode.asStringView());
    auto entries = std::make_shared<std::vector<LootEntry>>();
    for (const JsonVal eVal : entNode.items()) {
      LootEntry entry;
      if (!parseEntryJson(eVal, entry, diag, error))
        return false;
      entries->push_back(std::move(entry));
    }
    out.contentEntries = std::move(entries);
    break;
  }
  case LootFunctionNode::Kind::SetLootTable: {
    const JsonVal nameNode = v["name"];
    if (!nameNode.isString()) {
      error = "set_loot_table missing string 'name'";
      return false;
    }
    out.id = normalizeId(nameNode.asStringView());
    if (!parseOptionalJsonInteger<parseJsonInt64>(v, "seed", out.lootTableSeed,
                                                 error))
      return false;
    break;
  }
  case LootFunctionNode::Kind::SetFireworks: {
    if (!parseOptionalJsonInteger(v, "flight_duration", out.flightDuration, error))
      return false;
    if (const JsonVal expNode = v["explosions"]) {
      if (!expNode.isObject()) {
        error = "set_fireworks 'explosions' must be object";
        return false;
      }
      out.hasFireworkExplosions = true;
      if (!parseListOpSpec(expNode, out.fireworksOp, error))
        return false;
      if (const JsonVal valsNode = expNode["values"]; valsNode.isArray()) {
        for (const JsonVal exVal : valsNode.items()) {
          FireworkExplosionData ex;
          if (!parseFireworkExplosionJson(exVal, ex, error))
            return false;
          out.fireworkExplosions.push_back(std::move(ex));
        }
      }
    }
    break;
  }
  case LootFunctionNode::Kind::FillPlayerHead: {
    const JsonVal entNode = v["entity"];
    if (!entNode.isString()) {
      error = "fill_player_head missing string 'entity'";
      return false;
    }
    if (!parseEntityTargetString(entNode.asStringView(), out.entityTarget)) {
      error = "unsupported fill_player_head entity target";
      return false;
    }
    break;
  }
  case LootFunctionNode::Kind::SetCustomData: {
    const JsonVal tagNode = v["tag"];
    if (!tagNode) {
      error = "set_custom_data missing 'tag'";
      return false;
    }
    if (tagNode.isString()) {
      command::StringReader sr(tagNode.asStringView());
      command::CommandSyntaxError snbtErr;
      auto parsed = command::parseSnbtCompound(sr, &snbtErr);
      if (parsed)
        sr.skipWhitespace();
      if (!parsed || sr.canRead()) {
        error = "set_custom_data invalid SNBT 'tag'";
        return false;
      }
      out.customDataTag = std::move(*parsed);
    } else if (tagNode.isObject()) {
      auto tag = jsonToNbtTag(tagNode);
      if (!tag) {
        error = "set_custom_data 'tag' contains a non-finite number";
        return false;
      }
      out.customDataTag = std::move(*tag);
    } else {
      error = "set_custom_data 'tag' must be string or object";
      return false;
    }
    break;
  }
  case LootFunctionNode::Kind::Unknown:
    break;
  }
  return true;
}

bool parseFunctionsArray(JsonVal obj, std::vector<LootFunctionNode> &out,
                         LootTableRegistry::Diagnostics &diag,
                         std::string &error) {
  const JsonVal fns = obj["functions"];
  if (!fns)
    return true;
  if (!fns.isArray()) {
    error = "'functions' must be an array";
    return false;
  }
  for (const JsonVal elem : fns.items()) {
    LootFunctionNode fn;
    if (!parseFunctionJson(elem, fn, diag, error))
      return false;
    out.push_back(std::move(fn));
  }
  return true;
}

bool parseLootTableValue(JsonVal root, std::string_view id, LootTable &out,
                         LootTableRegistry::Diagnostics &diag,
                         std::string &error);

bool parseEntryJson(JsonVal v, LootEntry &out,
                    LootTableRegistry::Diagnostics &diag, std::string &error) {
  if (!v.isObject()) {
    error = "loot entry must be an object";
    return false;
  }
  const JsonVal typeNode = v["type"];
  if (!typeNode.isString()) {
    error = "loot entry missing string 'type'";
    return false;
  }
  const std::string type = normalizeId(typeNode.asStringView());

  if (!parseConditionsArray(v, out.conditions, diag, error))
    return false;
  if (!parseFunctionsArray(v, out.functions, diag, error))
    return false;

  if (!parseOptionalJsonInteger(v, "weight", out.weight, error) ||
      !parseOptionalJsonInteger(v, "quality", out.quality, error))
    return false;

  if (type == "minecraft:item") {
    out.type = LootEntry::Type::Item;
    const JsonVal nameNode = v["name"];
    if (!nameNode.isString()) {
      error = "item entry missing string 'name'";
      return false;
    }
    out.itemName = normalizeId(nameNode.asStringView());
    return true;
  }
  if (type == "minecraft:alternatives" || type == "minecraft:group" ||
      type == "minecraft:sequence") {
    if (type == "minecraft:group")
      out.type = LootEntry::Type::Group;
    else if (type == "minecraft:sequence")
      out.type = LootEntry::Type::Sequence;
    else
      out.type = LootEntry::Type::Alternatives;
    if (const JsonVal chNode = v["children"]) {
      if (!chNode.isArray()) {
        error = "composite entry 'children' must be an array";
        return false;
      }
      for (const JsonVal childVal : chNode.items()) {
        LootEntry child;
        if (!parseEntryJson(childVal, child, diag, error))
          return false;
        out.children.push_back(std::move(child));
      }
    }
    return true;
  }
  if (type == "minecraft:loot_table") {
    out.type = LootEntry::Type::LootTable;
    const JsonVal valNode = v["value"];
    if (!valNode) {
      error = "loot_table entry missing 'value'";
      return false;
    }
    if (valNode.isString()) {
      out.tableId = normalizeId(valNode.asStringView());
    } else if (valNode.isObject()) {
      auto inlineTbl = std::make_shared<LootTable>();
      if (!parseLootTableValue(valNode, "<inline>", *inlineTbl, diag, error))
        return false;
      out.inlineTable = std::move(inlineTbl);
    } else {
      error = "loot_table entry 'value' must be string or inline object";
      return false;
    }
    return true;
  }
  if (type == "minecraft:empty") {
    out.type = LootEntry::Type::Empty;
    return true;
  }
  if (type == "minecraft:tag") {
    out.type = LootEntry::Type::Tag;
    const JsonVal nameNode = v["name"];
    if (!nameNode.isString()) {
      error = "tag entry missing string 'name'";
      return false;
    }
    out.tagName = normalizeId(nameNode.asStringView());
    const JsonVal expNode = v["expand"];
    if (!expNode.isBool()) {
      error = "tag entry missing boolean 'expand'";
      return false;
    }
    out.expand = expNode.asBool();
    return true;
  }
  if (type == "minecraft:dynamic") {
    out.type = LootEntry::Type::Dynamic;
    const JsonVal nameNode = v["name"];
    if (!nameNode.isString()) {
      error = "dynamic entry missing string 'name'";
      return false;
    }
    out.dynamicName = normalizeId(nameNode.asStringView());
    return true;
  }

  error = "unsupported loot entry type: " + type;
  return false;
}

bool parsePoolJson(JsonVal v, LootPool &out,
                   LootTableRegistry::Diagnostics &diag, std::string &error) {
  if (!v.isObject()) {
    error = "loot pool must be an object";
    return false;
  }
  const JsonVal rollsNode = v["rolls"];
  if (!rollsNode) {
    error = "loot pool missing 'rolls'";
    return false;
  }
  if (!parseNumberProviderJson(rollsNode, out.rolls, error))
    return false;

  if (const JsonVal bonusNode = v["bonus_rolls"]) {
    if (!parseNumberProviderJson(bonusNode, out.bonusRolls, error))
      return false;
  } else {
    out.bonusRolls = NumberProvider::constant(0.0f);
  }

  if (!parseConditionsArray(v, out.conditions, diag, error))
    return false;
  if (!parseFunctionsArray(v, out.functions, diag, error))
    return false;

  const JsonVal entriesNode = v["entries"];
  if (!entriesNode.isArray()) {
    error = "loot pool missing array 'entries'";
    return false;
  }
  for (const JsonVal entryVal : entriesNode.items()) {
    LootEntry entry;
    if (!parseEntryJson(entryVal, entry, diag, error))
      return false;
    out.entries.push_back(std::move(entry));
  }
  return true;
}

bool parseLootTableValue(JsonVal root, std::string_view id, LootTable &out,
                         LootTableRegistry::Diagnostics &diag,
                         std::string &error) {
  if (!root.isObject()) {
    error = "loot table root must be an object";
    return false;
  }
  out.id = std::string(id);

  if (const JsonVal typeNode = root["type"]) {
    if (!typeNode.isString()) {
      error = "loot table 'type' must be string";
      return false;
    }
    out.paramSet = normalizeId(typeNode.asStringView());
  }
  if (const JsonVal seqNode = root["random_sequence"]) {
    if (!seqNode.isString()) {
      error = "loot table 'random_sequence' must be string";
      return false;
    }
    out.randomSequence = normalizeId(seqNode.asStringView());
  }
  if (!parseFunctionsArray(root, out.functions, diag, error))
    return false;

  if (const JsonVal poolsNode = root["pools"]) {
    if (!poolsNode.isArray()) {
      error = "loot table 'pools' must be an array";
      return false;
    }
    for (const JsonVal poolVal : poolsNode.items()) {
      LootPool pool;
      if (!parsePoolJson(poolVal, pool, diag, error))
        return false;
      out.pools.push_back(std::move(pool));
    }
  }
  return true;
}

bool parseLootTableJson(std::string_view jsonText, std::string_view id,
                        LootTable &out, LootTableRegistry::Diagnostics &diag,
                        std::string &error) {
  const JsonDoc doc = JsonDoc::parse(jsonText, &error, /*exactNumbers=*/true);
  if (!doc)
    return false;
  return parseLootTableValue(doc.root(), id, out, diag, error);
}

bool parsePredicateValueJson(std::string_view jsonText, LootConditionNode &out,
                             LootTableRegistry::Diagnostics &diag,
                             std::string &error) {
  const JsonDoc doc = JsonDoc::parse(jsonText, &error, /*exactNumbers=*/true);
  if (!doc)
    return false;
  const JsonVal root = doc.root();
  if (root.isArray()) {
    out = {};
    out.kind = LootConditionNode::Kind::AllOf;
    out.type = "minecraft:all_of";
    out.rawJson = std::string(jsonText);
    for (const JsonVal elem : root.items()) {
      LootConditionNode child;
      if (!parseConditionJson(elem, child, diag, error))
        return false;
      out.children.push_back(std::move(child));
    }
    return true;
  }
  return parseConditionJson(root, out, diag, error);
}

void resolveEntryRefs(LootEntry &entry);
void resolveTableRefs(LootTable &table);

void resolveFunctionRefs(LootFunctionNode &fn) {
  if (fn.contentEntries) {
    auto copy = *fn.contentEntries;
    for (LootEntry &e : copy)
      resolveEntryRefs(e);
    fn.contentEntries = std::make_shared<std::vector<LootEntry>>(std::move(copy));
  }
}

void resolveEntryRefs(LootEntry &entry) {
  for (LootFunctionNode &fn : entry.functions)
    resolveFunctionRefs(fn);
  switch (entry.type) {
  case LootEntry::Type::Item:
    entry.resolvedItem = itemByName(entry.itemName);
    break;
  case LootEntry::Type::Tag: {
    entry.resolvedTagItems.clear();
    const auto names = itemsInTag(entry.tagName);
    entry.resolvedTagItems.reserve(names.size());
    for (std::string_view name : names) {
      if (const Item *item = itemByName(name))
        entry.resolvedTagItems.push_back(item);
    }
    break;
  }
  case LootEntry::Type::Alternatives:
  case LootEntry::Type::Group:
  case LootEntry::Type::Sequence:
    for (LootEntry &child : entry.children)
      resolveEntryRefs(child);
    break;
  case LootEntry::Type::LootTable:
    if (entry.inlineTable) {
      auto copy = *entry.inlineTable;
      resolveTableRefs(copy);
      entry.inlineTable = std::make_shared<LootTable>(std::move(copy));
    }
    break;
  case LootEntry::Type::Empty:
  case LootEntry::Type::Dynamic:
    break;
  }
}

void resolveTableRefs(LootTable &table) {
  for (LootFunctionNode &fn : table.functions)
    resolveFunctionRefs(fn);
  for (LootPool &pool : table.pools) {
    for (LootFunctionNode &fn : pool.functions)
      resolveFunctionRefs(fn);
    for (LootEntry &entry : pool.entries)
      resolveEntryRefs(entry);
  }
}

bool parseItemModifierValueJson(std::string_view jsonText,
                                std::vector<LootFunctionNode> &out,
                                LootTableRegistry::Diagnostics &diag,
                                std::string &error) {
  const JsonDoc doc = JsonDoc::parse(jsonText, &error, /*exactNumbers=*/true);
  if (!doc)
    return false;
  const JsonVal root = doc.root();
  out.clear();
  if (root.isArray()) {
    for (const JsonVal elem : root.items()) {
      LootFunctionNode fn;
      if (!parseFunctionJson(elem, fn, diag, error))
        return false;
      resolveFunctionRefs(fn);
      out.push_back(std::move(fn));
    }
    return true;
  }
  LootFunctionNode fn;
  if (!parseFunctionJson(root, fn, diag, error))
    return false;
  resolveFunctionRefs(fn);
  out.push_back(std::move(fn));
  return true;
}

} // namespace

void LootTableRegistry::resolveFunctionReferences(LootFunctionNode &fn) {
  resolveFunctionRefs(fn);
}

void LootTableRegistry::resolveEntryReferences(LootEntry &entry) {
  resolveEntryRefs(entry);
}

void LootTableRegistry::resolveTableReferences(LootTable &table) {
  resolveTableRefs(table);
}

void LootTableRegistry::resolveAllReferences() {
  for (auto &[id, table] : tables_) {
    (void)id;
    resolveTableReferences(table);
  }
  for (auto &[id, fns] : itemModifiers_) {
    (void)id;
    for (LootFunctionNode &fn : fns)
      resolveFunctionReferences(fn);
  }
}

bool LootTableRegistry::loadSingleJson(std::string_view tableId,
                                       std::string_view jsonText,
                                       std::string &outError) {
  std::string normalized = normalizeId(tableId);
  if (!isValidIdentifier(normalized)) {
    outError = "invalid loot table identifier: " + std::string(tableId);
    ++diagnostics_.parseErrors;
    diagnostics_.errors.push_back(outError);
    return false;
  }
  LootTable table;
  if (!parseLootTableJson(jsonText, normalized, table, diagnostics_, outError)) {
    ++diagnostics_.parseErrors;
    diagnostics_.errors.push_back(normalized + ": " + outError);
    return false;
  }
  resolveTableReferences(table);
  tables_[normalized] = std::move(table);
  diagnostics_.tablesLoaded = tables_.size();
  return true;
}

bool LootTableRegistry::loadSinglePredicateJson(std::string_view predicateId,
                                                std::string_view jsonText,
                                                std::string &outError) {
  std::string normalized = normalizeId(predicateId);
  if (!isValidIdentifier(normalized)) {
    outError = "invalid predicate identifier: " + std::string(predicateId);
    ++diagnostics_.parseErrors;
    diagnostics_.errors.push_back(outError);
    return false;
  }
  LootConditionNode cond;
  if (!parsePredicateValueJson(jsonText, cond, diagnostics_, outError)) {
    ++diagnostics_.parseErrors;
    diagnostics_.errors.push_back(normalized + ": " + outError);
    return false;
  }
  predicates_[normalized] = std::move(cond);
  return true;
}

bool LootTableRegistry::loadSingleItemModifierJson(std::string_view modifierId,
                                                   std::string_view jsonText,
                                                   std::string &outError) {
  std::string normalized = normalizeId(modifierId);
  if (!isValidIdentifier(normalized)) {
    outError = "invalid item modifier identifier: " + std::string(modifierId);
    ++diagnostics_.parseErrors;
    diagnostics_.errors.push_back(outError);
    return false;
  }
  std::vector<LootFunctionNode> fns;
  if (!parseItemModifierValueJson(jsonText, fns, diagnostics_, outError)) {
    ++diagnostics_.parseErrors;
    diagnostics_.errors.push_back(normalized + ": " + outError);
    return false;
  }
  for (LootFunctionNode &fn : fns)
    resolveFunctionReferences(fn);
  itemModifiers_[normalized] = std::move(fns);
  return true;
}

bool LootTableRegistry::load(
    const std::filesystem::path &defaultLootDir,
    std::span<const std::filesystem::path> dataPacks) {
  tables_.clear();
  predicates_.clear();
  itemModifiers_.clear();
  packSmelting_.reset();
  overriddenRecipes_.clear();
  instrumentTags_.emplace();
  diagnostics_ = {};

  TagLoader::Definitions instrumentDefinitions;
  std::set<std::string, std::less<>> instruments;
  for (const auto &[id, holders] : vanillaInstrumentTags()) {
    if (id == "minecraft:goat_horns") {
      instrumentDefinitions[id] = {{"minecraft:regular_goat_horns", true},
                                   {"minecraft:screaming_goat_horns", true}};
      continue;
    }
    for (const auto &holder : holders) {
      instruments.insert(holder);
      instrumentDefinitions[id].push_back({holder});
    }
  }
  struct LootTableResource {
    std::filesystem::path file;
    std::string json;
    std::string origin;
  };
  std::map<std::string, LootTableResource> lootResources;
  std::map<std::string, std::string, std::less<>> packRecipes;
  auto loadPackResource = [&](LootResourceKind kind, const std::string &id,
                              const std::string &json, const std::string &origin) {
    std::string error;
    switch (kind) {
    case LootResourceKind::LootTable:
      lootResources[id] = {{}, json, origin};
      return;
    case LootResourceKind::Predicate: {
      LootConditionNode condition;
      if (parsePredicateValueJson(json, condition, diagnostics_, error)) {
        predicates_[id] = std::move(condition);
        return;
      }
      break;
    }
    case LootResourceKind::ItemModifier: {
      std::vector<LootFunctionNode> functions;
      if (parseItemModifierValueJson(json, functions, diagnostics_, error)) {
        itemModifiers_[id] = std::move(functions);
        return;
      }
      break;
    }
    case LootResourceKind::Recipe:
      packRecipes[id] = json;
      return;
    case LootResourceKind::Instrument:
      instruments.insert(id);
      return;
    case LootResourceKind::InstrumentTag: {
      bool replace = false;
      std::vector<TagLoader::Entry> entries;
      if (TagLoader::parseTagJson(json, replace, entries, error)) {
        auto &definition = instrumentDefinitions[id];
        if (replace)
          definition.clear();
        definition.insert(definition.end(), entries.begin(), entries.end());
        return;
      }
      break;
    }
    }
    ++diagnostics_.parseErrors;
    diagnostics_.errors.push_back(origin + ": " + error);
  };

  if (!defaultLootDir.empty()) {
    if (!std::filesystem::is_directory(defaultLootDir)) {
      ++diagnostics_.parseErrors;
      diagnostics_.errors.push_back("default loot directory not found: " +
                                    defaultLootDir.string());
      return false;
    }
    std::vector<std::filesystem::path> files;
    for (const auto &entry :
         std::filesystem::recursive_directory_iterator(defaultLootDir)) {
      if (!entry.is_regular_file() || entry.path().extension() != ".json")
        continue;
      if (entry.path().filename() == "manifest.json")
        continue;
      files.push_back(entry.path());
    }
    std::sort(files.begin(), files.end());

    for (const auto &path : files) {
      auto rel = std::filesystem::relative(path, defaultLootDir);
      rel.replace_extension();
      std::string id = "minecraft:" + rel.generic_string();
      if (!isValidIdentifier(id)) {
        ++diagnostics_.parseErrors;
        diagnostics_.errors.push_back("invalid loot table path: " +
                                      path.string());
        continue;
      }
      lootResources[id] = {path, {}, path.string()};
    }
  }

  for (const auto &pack : dataPacks) {
    try {
      if (std::filesystem::is_regular_file(pack)) {
        for (const auto &res : readZipLootPack(pack))
          loadPackResource(res.kind, res.id, res.data, res.origin);
        continue;
      }
      if (!std::filesystem::is_directory(pack)) {
        ++diagnostics_.parseErrors;
        diagnostics_.errors.push_back("data pack is not a file or directory: " +
                                      pack.string());
        continue;
      }
      const auto dataDir = pack / "data";
      if (!std::filesystem::exists(dataDir))
        continue;
      for (const auto &nsEntry : std::filesystem::directory_iterator(dataDir)) {
        if (!nsEntry.is_directory())
          continue;
        const std::string ns = nsEntry.path().filename().string();
        static constexpr std::array<std::pair<const char *, LootResourceKind>, 6>
            kDirs{{
                {"loot_table", LootResourceKind::LootTable},
                {"predicate", LootResourceKind::Predicate},
                {"item_modifier", LootResourceKind::ItemModifier},
                {"recipe", LootResourceKind::Recipe},
                {"instrument", LootResourceKind::Instrument},
                {"tags/instrument", LootResourceKind::InstrumentTag},
            }};
        for (const auto &[subDir, kind] : kDirs) {
          const auto base = nsEntry.path() / subDir;
          if (!std::filesystem::exists(base))
            continue;
          std::vector<std::filesystem::path> packFiles;
          for (const auto &fileEntry :
               std::filesystem::recursive_directory_iterator(base)) {
            if (fileEntry.is_regular_file() &&
                fileEntry.path().extension() == ".json") {
              packFiles.push_back(fileEntry.path());
            }
          }
          std::sort(packFiles.begin(), packFiles.end());
          for (const auto &filePath : packFiles) {
            auto rel = std::filesystem::relative(filePath, base);
            rel.replace_extension();
            std::string id = ns + ":" + rel.generic_string();
            if (!isValidIdentifier(id)) {
              ++diagnostics_.parseErrors;
              diagnostics_.errors.push_back("invalid pack loot resource path: " +
                                            filePath.string());
              continue;
            }
            if (kind == LootResourceKind::LootTable)
              lootResources[id] = {filePath, {}, filePath.string()};
            else
              loadPackResource(kind, id, readTextFile(filePath), filePath.string());
          }
        }
      }
    } catch (const std::exception &e) {
      ++diagnostics_.parseErrors;
      diagnostics_.errors.push_back("data pack " + pack.string() + ": " +
                                    e.what());
    }
  }

  std::set<std::string, std::less<>> activeInstrumentTags;
  for (const auto &[id, entries] : instrumentDefinitions) {
    if (!resolveInstrumentTag(id, instrumentDefinitions, instruments,
                             activeInstrumentTags, *instrumentTags_)) {
      ++diagnostics_.parseErrors;
      diagnostics_.errors.push_back(id + ": unresolved instrument tag");
    }
  }

  if (!packRecipes.empty()) {
    RecipeRegistry recipes;
    auto smelting = std::make_shared<PackSmelting>();
    for (const auto &[id, json] : packRecipes) {
      overriddenRecipes_.insert(id);
      const JsonDoc document =
          JsonDoc::parse(json, nullptr, /*exactNumbers=*/true);
      const JsonVal type = document.root()["type"];
      if (!type.isString() || normalizeId(type.asStringView()) != "minecraft:smelting")
        continue;
      std::string error;
      if (!recipes.loadSingleJson(id, json, error)) {
        ++diagnostics_.parseErrors;
        diagnostics_.errors.push_back(id + ": " + error);
        continue;
      }
      CookingRecipe recipe = recipes.cookingRecipes().back();
      const JsonVal result = document.root()["result"];
      if (result.isObject() && result["components"]) {
        const auto encoded = jsonToNbtTag(result);
        const auto stack = encoded ? decodeItemStackNbt(*encoded) : std::nullopt;
        if (!stack || stack->empty() || stack->count > stack->maxStackSize() ||
            (stack->maxDamage() > 0 && stack->maxStackSize() > 1)) {
          ++diagnostics_.parseErrors;
          diagnostics_.errors.push_back(id + ": invalid smelting result stack");
          continue;
        }
        recipe.result = *stack;
      }
      smelting->recipes.push_back(std::move(recipe));
    }
    packSmelting_ = std::move(smelting);
  }

  // ResourceManager selects the highest-priority table by ID before the
  // loot codec runs. A failed decode leaves that ID absent from the registry.
  const bool otherResourcesLoaded = diagnostics_.parseErrors == 0;
  for (auto &[id, resource] : lootResources) {
    std::string error;
    try {
      const std::string json = resource.file.empty() ? std::move(resource.json)
                                                     : readTextFile(resource.file);
      LootTable table;
      if (parseLootTableJson(json, id, table, diagnostics_, error)) {
        tables_.emplace(id, std::move(table));
        continue;
      }
    } catch (const std::exception &e) {
      error = e.what();
    }
    ++diagnostics_.parseErrors;
    diagnostics_.errors.push_back(id + " (" + resource.origin + "): " + error);
  }

  resolveAllReferences();
  diagnostics_.tablesLoaded = tables_.size();
  return otherResourcesLoaded;
}

const CookingRecipe *LootTableRegistry::matchLootSmelting(
    const ItemStack &stack, const World *world) const {
  if (stack.empty())
    return nullptr;
  const auto &vanilla = defaultRecipeRegistry();
  if (!world && !packSmelting_)
    return vanilla.matchCooking(RecipeKind::Smelting, stack);

  const CookingRecipe *match = nullptr;
  const auto identifierOrder = [](std::string_view id) {
    const auto colon = id.find(':');
    return std::pair{id.substr(colon + 1), id.substr(0, colon)};
  };
  auto consider = [&](const CookingRecipe &recipe) {
    if (recipe.kind != RecipeKind::Smelting ||
        (match && identifierOrder(match->id) <= identifierOrder(recipe.id)))
      return;
    const auto &ingredient = recipe.ingredient;
    const auto inTag = [&](const std::string &tag) {
      return (world ? world->hasItemTag(stack.id(), tag)
                    : itemHasTag(stack.id(), tag)).value_or(false);
    };
    if (std::ranges::find(ingredient.itemIds, stack.id()) != ingredient.itemIds.end() ||
        std::ranges::any_of(ingredient.tagIds, inTag))
      match = &recipe;
  };
  if (packSmelting_) {
    for (const auto &recipe : packSmelting_->recipes)
      consider(recipe);
  }
  for (const auto &recipe : vanilla.cookingRecipes()) {
    if (!overriddenRecipes_.contains(recipe.id))
      consider(recipe);
  }
  return match;
}

std::span<const std::string>
LootTableRegistry::instrumentTag(std::string_view id) const {
  const auto &tags = instrumentTags_ ? *instrumentTags_ : vanillaInstrumentTags();
  const auto found = tags.find(id);
  return found == tags.end() ? std::span<const std::string>{}
                             : std::span<const std::string>{found->second};
}

const LootTable *LootTableRegistry::find(std::string_view id) const {
  if (id.empty())
    return nullptr;
  const std::string key = normalizeId(id);
  const auto it = tables_.find(key);
  return it == tables_.end() ? nullptr : &it->second;
}

const LootConditionNode *
LootTableRegistry::findPredicate(std::string_view id) const {
  if (id.empty())
    return nullptr;
  const std::string key = normalizeId(id);
  const auto it = predicates_.find(key);
  return it == predicates_.end() ? nullptr : &it->second;
}

const std::vector<LootFunctionNode> *
LootTableRegistry::findItemModifier(std::string_view id) const {
  if (id.empty())
    return nullptr;
  const std::string key = normalizeId(id);
  const auto it = itemModifiers_.find(key);
  return it == itemModifiers_.end() ? nullptr : &it->second;
}

bool parseLootPredicateJson(std::string_view jsonText, LootConditionNode &out,
                            std::string &outError) {
  LootTableRegistry::Diagnostics diag;
  return parsePredicateValueJson(jsonText, out, diag, outError);
}

bool parseLootItemModifierJson(std::string_view jsonText,
                               std::vector<LootFunctionNode> &out,
                               std::string &outError) {
  LootTableRegistry::Diagnostics diag;
  return parseItemModifierValueJson(jsonText, out, diag, outError);
}

std::filesystem::path discoverDefaultLootDirectory() {
  std::error_code ec;
#ifdef TUFF_ASSET_DIR
  {
    const auto p = std::filesystem::path(TUFF_ASSET_DIR) / "loot26_1";
    if (std::filesystem::is_directory(p, ec))
      return p;
  }
#endif
  for (const auto &rel : {std::filesystem::path("assets/loot26_1"),
                          std::filesystem::path("../assets/loot26_1"),
                          std::filesystem::path("../../assets/loot26_1")}) {
    if (std::filesystem::is_directory(rel, ec))
      return rel;
  }
  return {};
}

const LootTableRegistry &defaultLootTableRegistry() {
  static const LootTableRegistry *instance = []() {
    auto *reg = new LootTableRegistry();
    const auto dir = discoverDefaultLootDirectory();
    if (!dir.empty()) {
      (void)reg->load(dir);
    }
    return reg;
  }();
  return *instance;
}

} // namespace tuff
