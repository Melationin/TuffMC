// Keep picojson's integer-preserving representation local to the loot decoder.
#define picojson loot_picojson
#ifndef PICOJSON_USE_INT64
#define PICOJSON_USE_INT64
#define TUFF_LOOT_LOCAL_PICOJSON_INT64
#endif
#include "picojson.h"
#undef picojson
#ifdef TUFF_LOOT_LOCAL_PICOJSON_INT64
#undef PICOJSON_USE_INT64
#undef TUFF_LOOT_LOCAL_PICOJSON_INT64
#endif

#include "tuff/world/loot/loot_table_registry.hpp"
#include "tuff/commands/command_arguments.hpp"
#include "tuff/commands/string_reader.hpp"
#include "tuff/world/block/block.hpp"
#include "tuff/world/item/item.hpp"
#include "tuff/world/item/item_tags.hpp"
#include "tuff/world/level/engine_types.hpp"

#include <algorithm>
#include <charconv>
#include <cmath>
#include <cstdint>
#include <fstream>
#include <iterator>
#include <limits>
#include <optional>
#include <stdexcept>
#include <system_error>
#include <zlib.h>

namespace tuff {
namespace {

namespace picojson = loot_picojson;

// picojson preserves plain int64 literals. Normalize integral decimal and
// exponent forms from their digits, before double rounding can change them.
std::optional<std::int64_t> parseIntegralDecimal(std::string_view token) {
  const auto exponentPos = token.find_first_of("eE");
  const auto significand = token.substr(0, exponentPos);
  const auto point = significand.find('.');
  if (exponentPos == token.npos && point == token.npos)
    return std::nullopt;

  std::string digits(significand);
  std::int64_t shift = 0;
  if (point != token.npos) {
    shift = -static_cast<std::int64_t>(significand.size() - point - 1);
    digits.erase(point, 1);
  }
  const auto firstNonzero = digits.find_first_not_of("-0");
  if (firstNonzero == digits.npos)
    return 0;
  const std::size_t signLength = digits.front() == '-' ? 1 : 0;
  digits.erase(signLength, firstNonzero - signLength);
  while (digits.back() == '0') {
    digits.pop_back();
    ++shift;
  }

  std::int64_t exponent = 0;
  if (exponentPos != token.npos) {
    auto exponentText = token.substr(exponentPos + 1);
    if (exponentText.starts_with('+'))
      exponentText.remove_prefix(1);
    const char *end = exponentText.data() + exponentText.size();
    const auto parsed = std::from_chars(exponentText.data(), end, exponent);
    if (parsed.ec != std::errc{} || parsed.ptr != end)
      return std::nullopt;
  }
  if ((shift > 0 && exponent > std::numeric_limits<std::int64_t>::max() - shift) ||
      (shift < 0 && exponent < std::numeric_limits<std::int64_t>::min() - shift))
    return std::nullopt;
  const auto zeros = exponent + shift;
  if (zeros < 0 || zeros > 18 ||
      digits.size() > 20 - static_cast<std::size_t>(zeros))
    return std::nullopt;
  digits.append(static_cast<std::size_t>(zeros), '0');

  std::int64_t value = 0;
  const char *end = digits.data() + digits.size();
  const auto parsed = std::from_chars(digits.data(), end, value);
  if (parsed.ec != std::errc{} || parsed.ptr != end)
    return std::nullopt;
  return value;
}

class LootJsonParseContext : public picojson::default_parse_context {
public:
  using Input = picojson::input<const char *>;

  LootJsonParseContext(picojson::value &out, const char *end)
      : picojson::default_parse_context(&out), end_(end) {}

  bool parse(Input &input) {
    input.skip_ws();
    const int first = input.getc();
    input.ungetc();
    const bool number = first == '-' || (first >= '0' && first <= '9');
    const char *start = number ? input.cur() - 1 : nullptr;
    if (!picojson::_parse(*this, input))
      return false;
    if (start && !out_->is<std::int64_t>()) {
      auto token = std::string_view(start, static_cast<std::size_t>(end_ - start));
      token = token.substr(0, token.find_first_not_of("0123456789.eE+-"));
      if (const auto integer = parseIntegralDecimal(token))
        *out_ = picojson::value(*integer);
    }
    return true;
  }

  bool parse_array_item(Input &input, std::size_t) {
    auto &array = out_->get<picojson::array>();
    return LootJsonParseContext(array.emplace_back(), end_).parse(input);
  }

  bool parse_object_item(Input &input, const std::string &key) {
    auto &object = out_->get<picojson::object>();
    return LootJsonParseContext(object[key], end_).parse(input);
  }

private:
  const char *end_;
};

double jsonNumberAsDouble(const picojson::value &value) {
  // picojson's get<double>() converts the stored integer in place.
  return value.is<std::int64_t>() ? static_cast<double>(value.get<std::int64_t>())
                                  : value.get<double>();
}

std::optional<std::int64_t> parseJsonInt64(const picojson::value &value) {
  // Only exact, in-range literals are stored as int64_t by the parser.
  if (!value.is<std::int64_t>())
    return std::nullopt;
  return value.get<std::int64_t>();
}

std::optional<std::int32_t> parseJsonInt32(const picojson::value &value) {
  const auto integer = parseJsonInt64(value);
  if (!integer || *integer < std::numeric_limits<std::int32_t>::min() ||
      *integer > std::numeric_limits<std::int32_t>::max())
    return std::nullopt;
  return static_cast<std::int32_t>(*integer);
}

template <auto Parse = parseJsonInt32, typename Field>
bool parseOptionalJsonInteger(const picojson::object &object, const char *name,
                              Field &out, std::string &error) {
  const auto it = object.find(name);
  if (it == object.end())
    return true;
  const auto integer = Parse(it->second);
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
};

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
  static constexpr std::array<std::pair<std::string_view, LootResourceKind>, 3>
      kMarkers{{
          {"/loot_table/", LootResourceKind::LootTable},
          {"/predicate/", LootResourceKind::Predicate},
          {"/item_modifier/", LootResourceKind::ItemModifier},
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

bool parseLevelBasedValueJson(const picojson::value &v, LevelBasedValueIR &out,
                              std::string &error);

bool parseNumberProviderJson(const picojson::value &v, NumberProvider &out,
                             std::string &error) {
  if (v.is<double>()) {
    out = NumberProvider::constant(static_cast<float>(jsonNumberAsDouble(v)));
    return true;
  }
  if (!v.is<picojson::object>()) {
    error = "number provider must be a number or object";
    return false;
  }
  const auto &obj = v.get<picojson::object>();
  std::string type;
  if (auto it = obj.find("type"); it != obj.end()) {
    if (!it->second.is<std::string>()) {
      error = "number provider type must be a string";
      return false;
    }
    type = normalizeId(it->second.get<std::string>());
  } else {
    // NumberProviders.CODEC falls back to UniformGenerator when "type" is omitted.
    type = "minecraft:uniform";
  }

  if (type == "minecraft:constant") {
    auto valIt = obj.find("value");
    if (valIt == obj.end() || !valIt->second.is<double>()) {
      error = "constant number provider missing numeric 'value'";
      return false;
    }
    out = NumberProvider::constant(
        static_cast<float>(jsonNumberAsDouble(valIt->second)));
    return true;
  }
  if (type == "minecraft:uniform") {
    auto minIt = obj.find("min");
    auto maxIt = obj.find("max");
    if (minIt == obj.end() || maxIt == obj.end()) {
      error = "uniform number provider missing 'min' or 'max'";
      return false;
    }
    NumberProvider minP;
    NumberProvider maxP;
    if (!parseNumberProviderJson(minIt->second, minP, error) ||
        !parseNumberProviderJson(maxIt->second, maxP, error)) {
      return false;
    }
    out = NumberProvider::uniform(std::move(minP), std::move(maxP));
    return true;
  }
  if (type == "minecraft:binomial") {
    auto nIt = obj.find("n");
    auto pIt = obj.find("p");
    if (nIt == obj.end() || pIt == obj.end()) {
      error = "binomial number provider missing 'n' or 'p'";
      return false;
    }
    NumberProvider nP;
    NumberProvider pP;
    if (!parseNumberProviderJson(nIt->second, nP, error) ||
        !parseNumberProviderJson(pIt->second, pP, error)) {
      return false;
    }
    out = NumberProvider::binomial(std::move(nP), std::move(pP));
    return true;
  }
  if (type == "minecraft:score") {
    auto scoreIt = obj.find("score");
    auto targetIt = obj.find("target");
    if (scoreIt == obj.end() || !scoreIt->second.is<std::string>() ||
        targetIt == obj.end()) {
      error = "score number provider missing 'score' or 'target'";
      return false;
    }
    const std::string objective = scoreIt->second.get<std::string>();
    float scale = 1.0f;
    if (auto scaleIt = obj.find("scale");
        scaleIt != obj.end() && scaleIt->second.is<double>()) {
      scale = static_cast<float>(jsonNumberAsDouble(scaleIt->second));
    }
    auto parseEntityTargetStr = [](std::string_view s)
        -> std::optional<NumberProvider::ScoreTarget> {
      if (s == "this")
        return NumberProvider::ScoreTarget::This;
      if (s == "attacker")
        return NumberProvider::ScoreTarget::Attacker;
      if (s == "direct_attacker")
        return NumberProvider::ScoreTarget::DirectAttacker;
      if (s == "attacking_player")
        return NumberProvider::ScoreTarget::AttackingPlayer;
      return std::nullopt;
    };
    NumberProvider::ScoreTarget st = NumberProvider::ScoreTarget::This;
    std::string targetName;
    if (targetIt->second.is<std::string>()) {
      if (auto parsed = parseEntityTargetStr(targetIt->second.get<std::string>()))
        st = *parsed;
      else {
        error = "invalid score context target";
        return false;
      }
    } else if (targetIt->second.is<picojson::object>()) {
      const auto &tObj = targetIt->second.get<picojson::object>();
      std::string tType = "minecraft:context";
      if (auto tt = tObj.find("type"); tt != tObj.end() && tt->second.is<std::string>())
        tType = normalizeId(tt->second.get<std::string>());
      if (tType == "minecraft:fixed") {
        auto nIt = tObj.find("name");
        if (nIt == tObj.end() || !nIt->second.is<std::string>()) {
          error = "fixed scoreboard target missing 'name'";
          return false;
        }
        st = NumberProvider::ScoreTarget::Fixed;
        targetName = nIt->second.get<std::string>();
      } else if (tType == "minecraft:context") {
        auto ctIt = tObj.find("target");
        if (ctIt == tObj.end() || !ctIt->second.is<std::string>()) {
          error = "context scoreboard target missing 'target'";
          return false;
        }
        if (auto parsed = parseEntityTargetStr(ctIt->second.get<std::string>()))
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
    auto storageIt = obj.find("storage");
    auto pathIt = obj.find("path");
    if (storageIt == obj.end() || !storageIt->second.is<std::string>() ||
        pathIt == obj.end() || !pathIt->second.is<std::string>()) {
      error = "storage number provider missing 'storage' or 'path'";
      return false;
    }
    out = NumberProvider::storage(normalizeId(storageIt->second.get<std::string>()),
                                  pathIt->second.get<std::string>());
    return true;
  }
  if (type == "minecraft:enchantment_level") {
    auto amountIt = obj.find("amount");
    if (amountIt == obj.end()) {
      error = "enchantment_level number provider missing 'amount'";
      return false;
    }
    auto amount = std::make_shared<LevelBasedValueIR>();
    if (!parseLevelBasedValueJson(amountIt->second, *amount, error))
      return false;
    out = NumberProvider::enchantmentLevel(std::move(amount));
    return true;
  }
  if (type == "minecraft:sum") {
    auto summandsIt = obj.find("summands");
    if (summandsIt == obj.end() || !summandsIt->second.is<picojson::array>()) {
      error = "sum number provider missing 'summands' array";
      return false;
    }
    std::vector<NumberProvider> summands;
    for (const auto &elem : summandsIt->second.get<picojson::array>()) {
      NumberProvider child;
      if (!parseNumberProviderJson(elem, child, error))
        return false;
      summands.push_back(std::move(child));
    }
    out = NumberProvider::sum(std::move(summands));
    return true;
  }

  if (type == "minecraft:environment_attribute") {
    auto attrIt = obj.find("attribute");
    if (attrIt == obj.end() || !attrIt->second.is<std::string>()) {
      error = "environment_attribute number provider missing string 'attribute'";
      return false;
    }
    out = NumberProvider::environmentAttribute(
        normalizeId(attrIt->second.get<std::string>()));
    return true;
  }

  out = NumberProvider::unsupported(std::move(type), v.serialize());
  return true;
}

bool parseIntRangeJson(const picojson::value &v, IntRange &out,
                       std::string &error) {
  if (v.is<double>()) {
    const auto value = parseJsonInt32(v);
    if (!value) {
      error = "IntRange shorthand must be a signed 32-bit integer";
      return false;
    }
    out = IntRange::exact(*value);
    return true;
  }
  if (!v.is<picojson::object>()) {
    error = "IntRange must be number or object";
    return false;
  }
  const auto &obj = v.get<picojson::object>();
  std::optional<NumberProvider> minP;
  std::optional<NumberProvider> maxP;
  if (auto it = obj.find("min"); it != obj.end()) {
    NumberProvider np;
    if (!parseNumberProviderJson(it->second, np, error))
      return false;
    minP = std::move(np);
  }
  if (auto it = obj.find("max"); it != obj.end()) {
    NumberProvider np;
    if (!parseNumberProviderJson(it->second, np, error))
      return false;
    maxP = std::move(np);
  }
  out = IntRange(std::move(minP), std::move(maxP));
  return true;
}

bool parseIntBoundsJson(const picojson::value &v, IntBoundsIR &out,
                        std::string &error) {
  out = {};
  if (v.is<double>()) {
    const auto value = parseJsonInt32(v);
    if (!value) {
      error = "int bounds shorthand must be a signed 32-bit integer";
      return false;
    }
    out.min = *value;
    out.max = *value;
    return true;
  }
  if (!v.is<picojson::object>()) {
    error = "int bounds must be number or object";
    return false;
  }
  const auto &obj = v.get<picojson::object>();
  return parseOptionalJsonInteger(obj, "min", out.min, error) &&
         parseOptionalJsonInteger(obj, "max", out.max, error);
}

bool parseDoubleBoundsJson(const picojson::value &v, DoubleBoundsIR &out,
                           std::string &error) {
  out = {};
  if (v.is<double>()) {
    const double val = jsonNumberAsDouble(v);
    out.min = val;
    out.max = val;
    return true;
  }
  if (!v.is<picojson::object>()) {
    error = "double bounds must be number or object";
    return false;
  }
  const auto &obj = v.get<picojson::object>();
  if (auto it = obj.find("min"); it != obj.end()) {
    if (!it->second.is<double>()) {
      error = "double bounds 'min' must be numeric";
      return false;
    }
    out.min = jsonNumberAsDouble(it->second);
  }
  if (auto it = obj.find("max"); it != obj.end()) {
    if (!it->second.is<double>()) {
      error = "double bounds 'max' must be numeric";
      return false;
    }
    out.max = jsonNumberAsDouble(it->second);
  }
  return true;
}

bool parseLevelBasedValueJson(const picojson::value &v, LevelBasedValueIR &out,
                              std::string &error) {
  if (v.is<double>()) {
    out.kind = LevelBasedValueIR::Kind::Constant;
    out.a = static_cast<float>(jsonNumberAsDouble(v));
    return true;
  }
  if (!v.is<picojson::object>()) {
    error = "level_based_value must be number or object";
    return false;
  }
  const auto &obj = v.get<picojson::object>();
  auto typeIt = obj.find("type");
  if (typeIt == obj.end() || !typeIt->second.is<std::string>()) {
    error = "level_based_value missing string 'type'";
    return false;
  }
  const std::string type = normalizeId(typeIt->second.get<std::string>());
  if (type == "minecraft:constant") {
    auto valIt = obj.find("value");
    if (valIt == obj.end() || !valIt->second.is<double>()) {
      error = "constant level_based_value missing 'value'";
      return false;
    }
    out.kind = LevelBasedValueIR::Kind::Constant;
    out.a = static_cast<float>(jsonNumberAsDouble(valIt->second));
    return true;
  }
  if (type == "minecraft:linear") {
    auto baseIt = obj.find("base");
    auto perIt = obj.find("per_level_above_first");
    if (baseIt == obj.end() || !baseIt->second.is<double>() ||
        perIt == obj.end() || !perIt->second.is<double>()) {
      error = "linear level_based_value missing 'base' or 'per_level_above_first'";
      return false;
    }
    out.kind = LevelBasedValueIR::Kind::Linear;
    out.a = static_cast<float>(jsonNumberAsDouble(baseIt->second));
    out.b = static_cast<float>(jsonNumberAsDouble(perIt->second));
    return true;
  }
  if (type == "minecraft:lookup") {
    auto valsIt = obj.find("values");
    auto fbIt = obj.find("fallback");
    if (valsIt == obj.end() || !valsIt->second.is<picojson::array>() ||
        fbIt == obj.end()) {
      error = "lookup level_based_value missing 'values' or 'fallback'";
      return false;
    }
    out.kind = LevelBasedValueIR::Kind::Lookup;
    for (const auto &elem : valsIt->second.get<picojson::array>()) {
      if (!elem.is<double>()) {
        error = "lookup level_based_value element must be numeric";
        return false;
      }
      out.lookupValues.push_back(static_cast<float>(jsonNumberAsDouble(elem)));
    }
    auto fb = std::make_shared<LevelBasedValueIR>();
    if (!parseLevelBasedValueJson(fbIt->second, *fb, error))
      return false;
    out.first = std::move(fb);
    return true;
  }
  if (type == "minecraft:clamped") {
    auto valIt = obj.find("value");
    auto minIt = obj.find("min");
    auto maxIt = obj.find("max");
    if (valIt == obj.end() || minIt == obj.end() || !minIt->second.is<double>() ||
        maxIt == obj.end() || !maxIt->second.is<double>()) {
      error = "clamped level_based_value missing fields";
      return false;
    }
    out.kind = LevelBasedValueIR::Kind::Clamped;
    out.a = static_cast<float>(jsonNumberAsDouble(minIt->second));
    out.b = static_cast<float>(jsonNumberAsDouble(maxIt->second));
    if (out.b <= out.a) {
      error = "clamped level_based_value 'max' must be greater than 'min'";
      return false;
    }
    auto child = std::make_shared<LevelBasedValueIR>();
    if (!parseLevelBasedValueJson(valIt->second, *child, error))
      return false;
    out.first = std::move(child);
    return true;
  }
  if (type == "minecraft:fraction") {
    auto numIt = obj.find("numerator");
    auto denIt = obj.find("denominator");
    if (numIt == obj.end() || denIt == obj.end()) {
      error = "fraction level_based_value missing numerator/denominator";
      return false;
    }
    out.kind = LevelBasedValueIR::Kind::Fraction;
    auto num = std::make_shared<LevelBasedValueIR>();
    auto den = std::make_shared<LevelBasedValueIR>();
    if (!parseLevelBasedValueJson(numIt->second, *num, error) ||
        !parseLevelBasedValueJson(denIt->second, *den, error)) {
      return false;
    }
    out.first = std::move(num);
    out.second = std::move(den);
    return true;
  }
  if (type == "minecraft:levels_squared") {
    auto addIt = obj.find("added");
    if (addIt == obj.end() || !addIt->second.is<double>()) {
      error = "levels_squared level_based_value missing 'added'";
      return false;
    }
    out.kind = LevelBasedValueIR::Kind::LevelsSquared;
    out.a = static_cast<float>(jsonNumberAsDouble(addIt->second));
    return true;
  }
  if (type == "minecraft:exponent") {
    auto baseIt = obj.find("base");
    auto powIt = obj.find("power");
    if (baseIt == obj.end() || powIt == obj.end()) {
      error = "exponent level_based_value missing base/power";
      return false;
    }
    out.kind = LevelBasedValueIR::Kind::Exponent;
    auto base = std::make_shared<LevelBasedValueIR>();
    auto powNode = std::make_shared<LevelBasedValueIR>();
    if (!parseLevelBasedValueJson(baseIt->second, *base, error) ||
        !parseLevelBasedValueJson(powIt->second, *powNode, error)) {
      return false;
    }
    out.first = std::move(base);
    out.second = std::move(powNode);
    return true;
  }
  error = "unsupported level_based_value type: " + type;
  return false;
}

nbt::Tag jsonToNbtTag(const picojson::value &v);

std::string jsonScalarToString(const picojson::value &v) {
  if (v.is<std::string>())
    return v.get<std::string>();
  if (v.is<bool>())
    return v.get<bool>() ? "true" : "false";
  if (v.is<double>())
    return v.serialize();
  return {};
}

std::string extractTextComponentPlain(const picojson::value &v) {
  if (v.is<std::string>())
    return v.get<std::string>();
  if (v.is<picojson::object>()) {
    const auto &obj = v.get<picojson::object>();
    std::string out;
    if (auto it = obj.find("text"); it != obj.end() && it->second.is<std::string>()) {
      out += it->second.get<std::string>();
    } else if (auto trIt = obj.find("translate");
               trIt != obj.end() && trIt->second.is<std::string>()) {
      out += trIt->second.get<std::string>();
    }
    if (auto exIt = obj.find("extra");
        exIt != obj.end() && exIt->second.is<picojson::array>()) {
      for (const auto &elem : exIt->second.get<picojson::array>()) {
        out += extractTextComponentPlain(elem);
      }
    }
    return out;
  }
  if (v.is<picojson::array>()) {
    std::string out;
    for (const auto &elem : v.get<picojson::array>()) {
      out += extractTextComponentPlain(elem);
    }
    return out;
  }
  return {};
}

EntityComponentValueIR parseEntityComponentValueJson(const picojson::value &v) {
  EntityComponentValueIR out;
  out.rawJson = v.serialize();
  if (v.is<std::string>()) {
    out.kind = EntityComponentValueIR::Kind::String;
    out.stringValue = v.get<std::string>();
    out.textComponentPlain = out.stringValue;
    out.nbtValue = nbt::Tag::makeString(out.stringValue);
    return out;
  }
  if (v.is<bool>()) {
    out.kind = EntityComponentValueIR::Kind::Bool;
    out.boolValue = v.get<bool>();
    out.nbtValue = nbt::Tag::makeByte(out.boolValue ? 1 : 0);
    return out;
  }
  if (v.is<double>()) {
    out.kind = EntityComponentValueIR::Kind::Number;
    out.numberValue = jsonNumberAsDouble(v);
    if (const auto integer = parseJsonInt64(v)) {
      out.isInteger = true;
      out.integerValue = *integer;
    }
    out.nbtValue = jsonToNbtTag(v);
    return out;
  }
  if (v.is<picojson::object>()) {
    out.kind = EntityComponentValueIR::Kind::JsonObject;
    out.textComponentPlain = extractTextComponentPlain(v);
    out.nbtValue = jsonToNbtTag(v);
    return out;
  }
  if (v.is<picojson::array>()) {
    out.kind = EntityComponentValueIR::Kind::JsonArray;
    out.textComponentPlain = extractTextComponentPlain(v);
    out.nbtValue = jsonToNbtTag(v);
    return out;
  }
  out.kind = EntityComponentValueIR::Kind::Null;
  return out;
}

bool parseStatePropertiesJson(const picojson::object &obj,
                              std::vector<StatePropertyMatcher> &out,
                              std::string &error) {
  for (const auto &[k, val] : obj) {
    StatePropertyMatcher m;
    m.name = k;
    if (val.is<std::string>() || val.is<bool>() || val.is<double>()) {
      m.exact = jsonScalarToString(val);
    } else if (val.is<picojson::object>()) {
      const auto &rangeObj = val.get<picojson::object>();
      if (auto minIt = rangeObj.find("min"); minIt != rangeObj.end())
        m.minValue = jsonScalarToString(minIt->second);
      if (auto maxIt = rangeObj.find("max"); maxIt != rangeObj.end())
        m.maxValue = jsonScalarToString(maxIt->second);
    } else {
      error = "state property matcher must be scalar or range object";
      return false;
    }
    out.push_back(std::move(m));
  }
  return true;
}

bool parseHolderSetJson(const picojson::value &v,
                        std::optional<std::string> &outTag,
                        std::vector<std::string> &outIds,
                        std::string &error) {
  if (v.is<std::string>()) {
    const std::string &raw = v.get<std::string>();
    if (!raw.empty() && raw.front() == '#')
      outTag = normalizeId(raw.substr(1));
    else
      outIds.push_back(normalizeId(raw));
    return true;
  }
  if (v.is<picojson::array>()) {
    for (const auto &elem : v.get<picojson::array>()) {
      if (!elem.is<std::string>()) {
        error = "holder list element must be string";
        return false;
      }
      outIds.push_back(normalizeId(elem.get<std::string>()));
    }
    return true;
  }
  error = "holder set must be string or array";
  return false;
}

bool parseEnchantmentPredicatesJson(const picojson::value &v,
                                    std::vector<EnchantmentPredicateIR> &out,
                                    std::string &error) {
  if (!v.is<picojson::array>()) {
    error = "enchantments predicate must be array";
    return false;
  }
  for (const auto &elem : v.get<picojson::array>()) {
    if (!elem.is<picojson::object>()) {
      error = "enchantment predicate entry must be object";
      return false;
    }
    const auto &obj = elem.get<picojson::object>();
    EnchantmentPredicateIR ep;
    if (auto enchIt = obj.find("enchantments"); enchIt != obj.end()) {
      if (!parseHolderSetJson(enchIt->second, ep.enchantmentTag,
                              ep.enchantmentIds, error)) {
        return false;
      }
    }
    if (auto lvlIt = obj.find("levels"); lvlIt != obj.end()) {
      if (!parseIntBoundsJson(lvlIt->second, ep.levels, error))
        return false;
    }
    out.push_back(std::move(ep));
  }
  return true;
}

bool parseItemPredicateJson(const picojson::value &v, ItemPredicateIR &out,
                            std::string &error) {
  if (!v.is<picojson::object>()) {
    error = "item predicate must be object";
    return false;
  }
  const auto &obj = v.get<picojson::object>();
  if (auto itemsIt = obj.find("items"); itemsIt != obj.end()) {
    if (!parseHolderSetJson(itemsIt->second, out.itemTag, out.itemIds, error))
      return false;
  }
  if (auto cntIt = obj.find("count"); cntIt != obj.end()) {
    if (!parseIntBoundsJson(cntIt->second, out.count, error))
      return false;
  }
  if (auto predIt = obj.find("predicates"); predIt != obj.end()) {
    if (!predIt->second.is<picojson::object>()) {
      error = "item predicate 'predicates' must be object";
      return false;
    }
    for (const auto &[rawKey, val] : predIt->second.get<picojson::object>()) {
      const std::string key = normalizeId(rawKey);
      if (key == "minecraft:enchantments") {
        if (!parseEnchantmentPredicatesJson(val, out.enchantments, error))
          return false;
      } else if (key == "minecraft:stored_enchantments") {
        if (!parseEnchantmentPredicatesJson(val, out.storedEnchantments, error))
          return false;
      } else if (key == "minecraft:damage" && val.is<picojson::object>()) {
        const auto &dObj = val.get<picojson::object>();
        if (auto dIt = dObj.find("damage"); dIt != dObj.end()) {
          IntBoundsIR b;
          if (!parseIntBoundsJson(dIt->second, b, error))
            return false;
          out.damage = b;
        }
        if (auto durIt = dObj.find("durability"); durIt != dObj.end()) {
          IntBoundsIR b;
          if (!parseIntBoundsJson(durIt->second, b, error))
            return false;
          out.durability = b;
        }
      } else {
        out.hasUnsupportedMatcher = true;
      }
    }
  }
  if (auto compIt = obj.find("components"); compIt != obj.end()) {
    if (!compIt->second.is<picojson::object>()) {
      error = "item predicate 'components' must be object";
      return false;
    }
    for (const auto &[rawKey, val] : compIt->second.get<picojson::object>()) {
      const std::string key = normalizeId(rawKey);
      if (key == "minecraft:custom_name" && val.is<std::string>()) {
        out.exactCustomName = val.get<std::string>();
      } else if (key == "minecraft:potion_contents") {
        if (val.is<std::string>()) {
          out.exactPotionId = normalizeId(val.get<std::string>());
        } else if (val.is<picojson::object>()) {
          if (auto pIt = val.get<picojson::object>().find("potion");
              pIt != val.get<picojson::object>().end() &&
              pIt->second.is<std::string>()) {
            out.exactPotionId = normalizeId(pIt->second.get<std::string>());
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

bool parseLocationPredicateJson(const picojson::value &v,
                                LocationPredicateIR &out, std::string &error) {
  if (!v.is<picojson::object>()) {
    error = "location predicate must be object";
    return false;
  }
  const auto &obj = v.get<picojson::object>();
  for (const auto &[k, val] : obj) {
    if (k == "position") {
      if (!val.is<picojson::object>()) {
        error = "location position must be object";
        return false;
      }
      const auto &pObj = val.get<picojson::object>();
      if (auto it = pObj.find("x"); it != pObj.end()) {
        DoubleBoundsIR b;
        if (!parseDoubleBoundsJson(it->second, b, error))
          return false;
        out.posX = b;
      }
      if (auto it = pObj.find("y"); it != pObj.end()) {
        DoubleBoundsIR b;
        if (!parseDoubleBoundsJson(it->second, b, error))
          return false;
        out.posY = b;
      }
      if (auto it = pObj.find("z"); it != pObj.end()) {
        DoubleBoundsIR b;
        if (!parseDoubleBoundsJson(it->second, b, error))
          return false;
        out.posZ = b;
      }
    } else if (k == "biomes") {
      if (!parseHolderSetJson(val, out.biomeTag, out.biomes, error))
        return false;
    } else if (k == "dimension") {
      if (!val.is<std::string>()) {
        error = "location dimension must be string";
        return false;
      }
      out.dimension = normalizeId(val.get<std::string>());
    } else if (k == "can_see_sky") {
      if (!val.is<bool>()) {
        error = "location can_see_sky must be bool";
        return false;
      }
      out.canSeeSky = val.get<bool>();
    } else if (k == "smokey") {
      if (!val.is<bool>()) {
        error = "location smokey must be bool";
        return false;
      }
      out.smokey = val.get<bool>();
    } else if (k == "light") {
      if (!val.is<picojson::object>()) {
        error = "location light must be object";
        return false;
      }
      const auto &lObj = val.get<picojson::object>();
      if (auto lIt = lObj.find("light"); lIt != lObj.end()) {
        IntBoundsIR b;
        if (!parseIntBoundsJson(lIt->second, b, error))
          return false;
        out.light = b;
      }
    } else if (k == "block") {
      if (!val.is<picojson::object>()) {
        error = "location block must be object";
        return false;
      }
      out.hasBlock = true;
      const auto &bObj = val.get<picojson::object>();
      if (auto it = bObj.find("blocks"); it != bObj.end()) {
        if (!parseHolderSetJson(it->second, out.blockTag, out.blockIds, error))
          return false;
      }
      if (auto it = bObj.find("state"); it != bObj.end()) {
        if (!it->second.is<picojson::object>()) {
          error = "location block state must be object";
          return false;
        }
        if (!parseStatePropertiesJson(it->second.get<picojson::object>(),
                                      out.blockState, error)) {
          return false;
        }
      }
    } else if (k == "fluid") {
      if (!val.is<picojson::object>()) {
        error = "location fluid must be object";
        return false;
      }
      out.hasFluid = true;
      const auto &fObj = val.get<picojson::object>();
      if (auto it = fObj.find("fluids"); it != fObj.end()) {
        if (!parseHolderSetJson(it->second, out.fluidTag, out.fluidIds, error))
          return false;
      }
      if (auto it = fObj.find("state"); it != fObj.end()) {
        if (!it->second.is<picojson::object>()) {
          error = "location fluid state must be object";
          return false;
        }
        if (!parseStatePropertiesJson(it->second.get<picojson::object>(),
                                      out.fluidState, error)) {
          return false;
        }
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

bool parseEntityPredicateJson(const picojson::value &v, EntityPredicateIR &out,
                              std::string &error) {
  if (!v.is<picojson::object>()) {
    error = "entity predicate must be object";
    return false;
  }
  const auto &obj = v.get<picojson::object>();
  for (const auto &[k, val] : obj) {
    if (k == "type") {
      if (!parseHolderSetJson(val, out.entityTypeTag, out.entityTypes, error))
        return false;
    } else if (k == "flags") {
      if (!val.is<picojson::object>()) {
        error = "entity flags must be object";
        return false;
      }
      for (const auto &[fk, fv] : val.get<picojson::object>()) {
        if (!fv.is<bool>()) {
          error = "entity flag must be bool";
          return false;
        }
        const bool b = fv.get<bool>();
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
      if (!val.is<picojson::object>()) {
        error = "entity equipment must be object";
        return false;
      }
      for (const auto &[slotName, itemVal] : val.get<picojson::object>()) {
        const auto slot = parseEquipSlotName(slotName);
        if (!slot.has_value()) {
          error = "unknown entity equipment slot: " + slotName;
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
      if (!val.is<picojson::object>()) {
        error = "entity type_specific must be object";
        return false;
      }
      const auto &tsObj = val.get<picojson::object>();
      auto tIt = tsObj.find("type");
      if (tIt == tsObj.end() || !tIt->second.is<std::string>()) {
        error = "type_specific missing string 'type'";
        return false;
      }
      out.typeSpecificType = normalizeId(tIt->second.get<std::string>());
      if (out.typeSpecificType == "minecraft:slime") {
        if (auto szIt = tsObj.find("size"); szIt != tsObj.end()) {
          if (!parseIntBoundsJson(szIt->second, out.slimeSize, error))
            return false;
        }
      } else if (out.typeSpecificType == "minecraft:sheep") {
        if (auto shIt = tsObj.find("sheared");
            shIt != tsObj.end() && shIt->second.is<bool>()) {
          out.sheepSheared = shIt->second.get<bool>();
        }
      } else if (out.typeSpecificType == "minecraft:raider") {
        if (auto capIt = tsObj.find("is_captain");
            capIt != tsObj.end() && capIt->second.is<bool>()) {
          out.raiderIsCaptain = capIt->second.get<bool>();
        }
        if (auto raidIt = tsObj.find("has_raid");
            raidIt != tsObj.end() && raidIt->second.is<bool>()) {
          out.raiderHasRaid = raidIt->second.get<bool>();
        }
      } else if (out.typeSpecificType == "minecraft:fishing_hook") {
        if (auto owIt = tsObj.find("in_open_water");
            owIt != tsObj.end() && owIt->second.is<bool>()) {
          out.fishingInOpenWater = owIt->second.get<bool>();
        }
      } else {
        out.hasUnsupported = true;
      }
    } else if (k == "components") {
      if (!val.is<picojson::object>()) {
        error = "entity components must be object";
        return false;
      }
      for (const auto &[ck, cv] : val.get<picojson::object>()) {
        out.exactComponents.emplace_back(normalizeId(ck),
                                         parseEntityComponentValueJson(cv));
      }
    } else {
      out.hasUnsupported = true;
    }
  }
  return true;
}

bool parseDamageSourcePredicateJson(const picojson::value &v,
                                    DamageSourcePredicateIR &out,
                                    std::string &error) {
  if (!v.is<picojson::object>()) {
    error = "damage_source predicate must be object";
    return false;
  }
  const auto &obj = v.get<picojson::object>();
  if (auto tagsIt = obj.find("tags"); tagsIt != obj.end()) {
    if (!tagsIt->second.is<picojson::array>()) {
      error = "damage_source tags must be array";
      return false;
    }
    for (const auto &elem : tagsIt->second.get<picojson::array>()) {
      if (!elem.is<picojson::object>()) {
        error = "damage_source tag entry must be object";
        return false;
      }
      const auto &tObj = elem.get<picojson::object>();
      auto idIt = tObj.find("id");
      auto expIt = tObj.find("expected");
      if (idIt == tObj.end() || !idIt->second.is<std::string>() ||
          expIt == tObj.end() || !expIt->second.is<bool>()) {
        error = "damage_source tag missing 'id' or 'expected'";
        return false;
      }
      out.tags.emplace_back(normalizeId(idIt->second.get<std::string>()),
                            expIt->second.get<bool>());
    }
  }
  if (auto dirIt = obj.find("direct_entity"); dirIt != obj.end()) {
    auto ep = std::make_shared<EntityPredicateIR>();
    if (!parseEntityPredicateJson(dirIt->second, *ep, error))
      return false;
    out.directEntity = std::move(ep);
  }
  if (auto srcIt = obj.find("source_entity"); srcIt != obj.end()) {
    auto ep = std::make_shared<EntityPredicateIR>();
    if (!parseEntityPredicateJson(srcIt->second, *ep, error))
      return false;
    out.sourceEntity = std::move(ep);
  }
  if (auto isDirIt = obj.find("is_direct"); isDirIt != obj.end()) {
    if (!isDirIt->second.is<bool>()) {
      error = "damage_source is_direct must be bool";
      return false;
    }
    out.isDirect = isDirIt->second.get<bool>();
  }
  return true;
}

bool parseEntityTargetString(std::string_view target, LootEntityTarget &out) {
  if (target == "this")
    out = LootEntityTarget::This;
  else if (target == "attacker")
    out = LootEntityTarget::Attacker;
  else if (target == "direct_attacker")
    out = LootEntityTarget::DirectAttacker;
  else if (target == "attacking_player")
    out = LootEntityTarget::AttackingPlayer;
  else
    return false;
  return true;
}

LootFunctionNode::CopySource parseCopySourceString(std::string_view src) {
  if (src == "block_entity")
    return LootFunctionNode::CopySource::BlockEntity;
  if (src == "this")
    return LootFunctionNode::CopySource::This;
  if (src == "attacking_entity")
    return LootFunctionNode::CopySource::AttackingEntity;
  if (src == "direct_attacking_entity")
    return LootFunctionNode::CopySource::DirectAttackingEntity;
  if (src == "last_damage_player")
    return LootFunctionNode::CopySource::LastDamagePlayer;
  if (src == "tool")
    return LootFunctionNode::CopySource::Tool;
  return LootFunctionNode::CopySource::Unsupported;
}

nbt::Tag jsonToNbtTag(const picojson::value &v);

bool parseListOpSpec(const picojson::object &obj, LootFunctionNode::ListOpSpec &out,
                     std::string &error) {
  const picojson::object *src = &obj;
  auto modeIt = obj.find("mode");
  if (modeIt != obj.end() && modeIt->second.is<picojson::object>()) {
    src = &modeIt->second.get<picojson::object>();
    modeIt = src->find("mode");
  }
  if (modeIt == src->end()) {
    if (auto repIt = obj.find("replace");
        repIt != obj.end() && repIt->second.is<bool>() && repIt->second.get<bool>()) {
      out.mode = LootFunctionNode::ListOpMode::ReplaceAll;
      return true;
    }
    out.mode = LootFunctionNode::ListOpMode::Append;
    return true;
  }
  if (!modeIt->second.is<std::string>()) {
    error = "list operation 'mode' must be string";
    return false;
  }
  const std::string &m = modeIt->second.get<std::string>();
  if (m == "append")
    out.mode = LootFunctionNode::ListOpMode::Append;
  else if (m == "replace_all")
    out.mode = LootFunctionNode::ListOpMode::ReplaceAll;
  else if (m == "insert")
    out.mode = LootFunctionNode::ListOpMode::Insert;
  else if (m == "replace_section")
    out.mode = LootFunctionNode::ListOpMode::ReplaceSection;
  else {
    error = "unsupported list operation mode: " + m;
    return false;
  }
  return parseOptionalJsonInteger(*src, "offset", out.offset, error) &&
         parseOptionalJsonInteger(*src, "size", out.size, error);
}

std::string extractTextComponentString(const picojson::value &v) {
  if (v.is<std::string>())
    return v.get<std::string>();
  if (v.is<picojson::object>()) {
    const auto &obj = v.get<picojson::object>();
    if (auto txt = obj.find("text"); txt != obj.end() && txt->second.is<std::string>())
      return txt->second.get<std::string>();
    if (auto tr = obj.find("translate"); tr != obj.end() && tr->second.is<std::string>())
      return tr->second.get<std::string>();
  }
  return v.serialize();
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

bool parseFireworkExplosionJson(const picojson::value &v,
                                FireworkExplosionData &out,
                                std::string &error) {
  if (!v.is<picojson::object>()) {
    error = "firework explosion must be object";
    return false;
  }
  const auto &obj = v.get<picojson::object>();
  if (auto it = obj.find("shape"); it != obj.end() && it->second.is<std::string>())
    out.shape = parseFireworkShapeId(it->second.get<std::string>());
  if (auto it = obj.find("colors"); it != obj.end() && it->second.is<picojson::array>()) {
    for (const auto &c : it->second.get<picojson::array>()) {
      const auto color = parseJsonInt32(c);
      if (!color) {
        error = "firework 'colors' must contain signed 32-bit integers";
        return false;
      }
      out.colors.push_back(*color);
    }
  }
  if (auto it = obj.find("fade_colors"); it != obj.end() && it->second.is<picojson::array>()) {
    for (const auto &c : it->second.get<picojson::array>()) {
      const auto color = parseJsonInt32(c);
      if (!color) {
        error = "firework 'fade_colors' must contain signed 32-bit integers";
        return false;
      }
      out.fadeColors.push_back(*color);
    }
  }
  if (auto it = obj.find("has_trail"); it != obj.end() && it->second.is<bool>())
    out.hasTrail = it->second.get<bool>();
  if (auto it = obj.find("has_twinkle"); it != obj.end() && it->second.is<bool>())
    out.hasTwinkle = it->second.get<bool>();
  return true;
}

bool parseConditionJson(const picojson::value &v, LootConditionNode &out,
                        LootTableRegistry::Diagnostics &diag,
                        std::string &error) {
  if (!v.is<picojson::object>()) {
    error = "condition must be an object";
    return false;
  }
  const auto &obj = v.get<picojson::object>();
  auto condIt = obj.find("condition");
  if (condIt == obj.end() || !condIt->second.is<std::string>()) {
    error = "condition missing string 'condition'";
    return false;
  }
  out.type = normalizeId(condIt->second.get<std::string>());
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
    auto blkIt = obj.find("block");
    if (blkIt == obj.end() || !blkIt->second.is<std::string>()) {
      error = "block_state_property missing string 'block'";
      return false;
    }
    out.blockName = normalizeId(blkIt->second.get<std::string>());
    out.resolvedBlock = findBlockByName(out.blockName);
    if (auto propsIt = obj.find("properties"); propsIt != obj.end()) {
      if (!propsIt->second.is<picojson::object>()) {
        error = "block_state_property 'properties' must be object";
        return false;
      }
      if (!parseStatePropertiesJson(propsIt->second.get<picojson::object>(),
                                    out.stateProperties, error)) {
        return false;
      }
    }
    break;
  }
  case LootConditionNode::Kind::MatchTool: {
    if (auto predIt = obj.find("predicate"); predIt != obj.end()) {
      ItemPredicateIR ip;
      if (!parseItemPredicateJson(predIt->second, ip, error))
        return false;
      out.itemPredicate = std::move(ip);
    }
    break;
  }
  case LootConditionNode::Kind::EntityProperties: {
    auto entIt = obj.find("entity");
    if (entIt == obj.end() || !entIt->second.is<std::string>()) {
      error = "entity_properties missing string 'entity'";
      return false;
    }
    const std::string &target = entIt->second.get<std::string>();
    if (target == "this")
      out.entityTarget = LootEntityTarget::This;
    else if (target == "attacker")
      out.entityTarget = LootEntityTarget::Attacker;
    else if (target == "direct_attacker")
      out.entityTarget = LootEntityTarget::DirectAttacker;
    else if (target == "attacking_player")
      out.entityTarget = LootEntityTarget::AttackingPlayer;
    else {
      error = "unsupported entity_properties target: " + target;
      return false;
    }
    if (auto predIt = obj.find("predicate"); predIt != obj.end()) {
      auto ep = std::make_shared<EntityPredicateIR>();
      if (!parseEntityPredicateJson(predIt->second, *ep, error))
        return false;
      out.entityPredicate = std::move(ep);
    }
    break;
  }
  case LootConditionNode::Kind::AnyOf:
  case LootConditionNode::Kind::AllOf: {
    auto termsIt = obj.find("terms");
    if (termsIt == obj.end() || !termsIt->second.is<picojson::array>()) {
      error = "composite condition missing array 'terms'";
      return false;
    }
    for (const auto &child : termsIt->second.get<picojson::array>()) {
      LootConditionNode sub;
      if (!parseConditionJson(child, sub, diag, error))
        return false;
      out.children.push_back(std::move(sub));
    }
    break;
  }
  case LootConditionNode::Kind::Inverted: {
    auto termIt = obj.find("term");
    if (termIt == obj.end()) {
      error = "inverted condition missing 'term'";
      return false;
    }
    LootConditionNode sub;
    if (!parseConditionJson(termIt->second, sub, diag, error))
      return false;
    out.children.push_back(std::move(sub));
    break;
  }
  case LootConditionNode::Kind::TableBonus: {
    auto enchIt = obj.find("enchantment");
    auto chIt = obj.find("chances");
    if (enchIt == obj.end() || !enchIt->second.is<std::string>() ||
        chIt == obj.end() || !chIt->second.is<picojson::array>()) {
      error = "table_bonus missing 'enchantment' or 'chances'";
      return false;
    }
    out.enchantment = normalizeId(enchIt->second.get<std::string>());
    for (const auto &cVal : chIt->second.get<picojson::array>()) {
      if (!cVal.is<double>()) {
        error = "table_bonus chance must be numeric";
        return false;
      }
      out.chances.push_back(static_cast<float>(jsonNumberAsDouble(cVal)));
    }
    break;
  }
  case LootConditionNode::Kind::RandomChance: {
    auto chIt = obj.find("chance");
    if (chIt == obj.end()) {
      error = "random_chance missing 'chance'";
      return false;
    }
    if (!parseNumberProviderJson(chIt->second, out.chance, error))
      return false;
    break;
  }
  case LootConditionNode::Kind::RandomChanceWithEnchantedBonus: {
    auto unIt = obj.find("unenchanted_chance");
    auto enIt = obj.find("enchanted_chance");
    auto enchIt = obj.find("enchantment");
    if (unIt == obj.end() || !unIt->second.is<double>() ||
        enIt == obj.end() || enchIt == obj.end() ||
        !enchIt->second.is<std::string>()) {
      error = "random_chance_with_enchanted_bonus missing required fields";
      return false;
    }
    out.unenchantedChance = static_cast<float>(jsonNumberAsDouble(unIt->second));
    if (!parseLevelBasedValueJson(enIt->second, out.enchantedChance, error))
      return false;
    out.enchantment = normalizeId(enchIt->second.get<std::string>());
    break;
  }
  case LootConditionNode::Kind::DamageSourceProperties: {
    if (auto predIt = obj.find("predicate"); predIt != obj.end()) {
      DamageSourcePredicateIR dp;
      if (!parseDamageSourcePredicateJson(predIt->second, dp, error))
        return false;
      out.damageSourcePredicate = std::move(dp);
    }
    break;
  }
  case LootConditionNode::Kind::LocationCheck: {
    if (!parseOptionalJsonInteger(obj, "offsetX", out.offsetX, error) ||
        !parseOptionalJsonInteger(obj, "offsetY", out.offsetY, error) ||
        !parseOptionalJsonInteger(obj, "offsetZ", out.offsetZ, error))
      return false;
    if (auto predIt = obj.find("predicate"); predIt != obj.end()) {
      LocationPredicateIR lp;
      if (!parseLocationPredicateJson(predIt->second, lp, error))
        return false;
      out.locationPredicate = std::move(lp);
    }
    break;
  }
  case LootConditionNode::Kind::EnvironmentAttributeCheck: {
    auto attrIt = obj.find("attribute");
    auto valIt = obj.find("value");
    if (attrIt == obj.end() || !attrIt->second.is<std::string>() ||
        valIt == obj.end()) {
      error = "environment_attribute_check missing 'attribute' or 'value'";
      return false;
    }
    out.attributeId = normalizeId(attrIt->second.get<std::string>());
    out.attributeValue = jsonToNbtTag(valIt->second);
    break;
  }
  case LootConditionNode::Kind::WeatherCheck: {
    if (auto rIt = obj.find("raining"); rIt != obj.end()) {
      if (!rIt->second.is<bool>()) {
        error = "weather_check 'raining' must be bool";
        return false;
      }
      out.raining = rIt->second.get<bool>();
    }
    if (auto tIt = obj.find("thundering"); tIt != obj.end()) {
      if (!tIt->second.is<bool>()) {
        error = "weather_check 'thundering' must be bool";
        return false;
      }
      out.thundering = tIt->second.get<bool>();
    }
    break;
  }
  case LootConditionNode::Kind::TimeCheck: {
    if (auto cIt = obj.find("clock"); cIt != obj.end() && cIt->second.is<std::string>())
      out.clockId = normalizeId(cIt->second.get<std::string>());
    if (!parseOptionalJsonInteger<parseJsonInt64>(obj, "period", out.timePeriod,
                                                 error))
      return false;
    auto valIt = obj.find("value");
    if (valIt == obj.end()) {
      error = "time_check missing 'value'";
      return false;
    }
    if (!parseIntRangeJson(valIt->second, out.timeRange, error))
      return false;
    break;
  }
  case LootConditionNode::Kind::ValueCheck: {
    auto valIt = obj.find("value");
    auto rngIt = obj.find("range");
    if (valIt == obj.end() || rngIt == obj.end()) {
      error = "value_check missing 'value' or 'range'";
      return false;
    }
    if (!parseNumberProviderJson(valIt->second, out.checkValue, error))
      return false;
    if (!parseIntRangeJson(rngIt->second, out.valueRange, error))
      return false;
    break;
  }
  case LootConditionNode::Kind::EntityScores: {
    auto entIt = obj.find("entity");
    auto scIt = obj.find("scores");
    if (entIt == obj.end() || !entIt->second.is<std::string>() ||
        scIt == obj.end() || !scIt->second.is<picojson::object>()) {
      error = "entity_scores missing 'entity' or 'scores'";
      return false;
    }
    if (!parseEntityTargetString(entIt->second.get<std::string>(), out.entityTarget)) {
      error = "unsupported entity_scores target";
      return false;
    }
    for (const auto &[objName, rngVal] : scIt->second.get<picojson::object>()) {
      IntRange r;
      if (!parseIntRangeJson(rngVal, r, error))
        return false;
      out.entityScores.emplace_back(objName, std::move(r));
    }
    break;
  }
  case LootConditionNode::Kind::EnchantmentActiveCheck: {
    auto actIt = obj.find("active");
    if (actIt == obj.end() || !actIt->second.is<bool>()) {
      error = "enchantment_active_check missing bool 'active'";
      return false;
    }
    out.enchantmentActive = actIt->second.get<bool>();
    break;
  }
  case LootConditionNode::Kind::Unknown:
    break;
  }
  return true;
}

bool parseConditionsArray(const picojson::object &obj,
                          std::vector<LootConditionNode> &out,
                          LootTableRegistry::Diagnostics &diag,
                          std::string &error) {
  auto it = obj.find("conditions");
  if (it == obj.end())
    return true;
  if (!it->second.is<picojson::array>()) {
    error = "'conditions' must be an array";
    return false;
  }
  for (const auto &elem : it->second.get<picojson::array>()) {
    LootConditionNode cond;
    if (!parseConditionJson(elem, cond, diag, error))
      return false;
    out.push_back(std::move(cond));
  }
  return true;
}

bool parseEnchantOptions(const picojson::object &obj, LootFunctionNode &out,
                         std::string &error) {
  if (auto optIt = obj.find("options"); optIt != obj.end()) {
    if (!parseHolderSetJson(optIt->second, out.optionTag, out.optionIds, error))
      return false;
  }
  if (auto costIt = obj.find("include_additional_cost_component");
      costIt != obj.end()) {
    if (!costIt->second.is<bool>()) {
      error = "'include_additional_cost_component' must be boolean";
      return false;
    }
    out.includeAdditionalCostComponent = costIt->second.get<bool>();
  }
  return true;
}

nbt::Tag jsonToNbtTag(const picojson::value &v) {
  if (v.is<bool>())
    return nbt::Tag::makeByte(v.get<bool>() ? 1 : 0);
  if (v.is<double>()) {
    if (const auto integer = parseJsonInt32(v))
      return nbt::Tag::makeInt(*integer);
    return nbt::Tag::makeDouble(jsonNumberAsDouble(v));
  }
  if (v.is<std::string>())
    return nbt::Tag::makeString(v.get<std::string>());
  if (v.is<picojson::array>()) {
    std::vector<nbt::Tag> items;
    const auto &arr = v.get<picojson::array>();
    items.reserve(arr.size());
    for (const auto &elem : arr)
      items.push_back(jsonToNbtTag(elem));
    const std::uint8_t elemType = items.empty() ? 0 : items.front().type();
    return nbt::Tag::makeList(elemType, std::move(items));
  }
  if (v.is<picojson::object>()) {
    nbt::Tag t = nbt::Tag::makeCompound();
    for (const auto &[k, val] : v.get<picojson::object>()) {
      if (val.is<picojson::null>())
        continue;
      t.put(k, jsonToNbtTag(val));
    }
    return t;
  }
  return nbt::Tag::makeCompound();
}

bool parseEntryJson(const picojson::value &v, LootEntry &out,
                    LootTableRegistry::Diagnostics &diag, std::string &error);

bool parseFunctionJson(const picojson::value &v, LootFunctionNode &out,
                       LootTableRegistry::Diagnostics &diag,
                       std::string &error) {
  if (!v.is<picojson::object>()) {
    error = "function must be an object";
    return false;
  }
  const auto &obj = v.get<picojson::object>();
  auto fnIt = obj.find("function");
  if (fnIt == obj.end() || !fnIt->second.is<std::string>()) {
    error = "function missing string 'function'";
    return false;
  }
  out.type = normalizeId(fnIt->second.get<std::string>());
  out.kind = classifyFunctionKind(out.type);
  out.rawJson = v.serialize();

  ++diag.functionCounts[out.type];
  if (isFunctionSupported(out.kind))
    ++diag.supportedFunctionNodes;
  else
    ++diag.todoFunctionNodes;

  if (!parseConditionsArray(obj, out.conditions, diag, error))
    return false;

  switch (out.kind) {
  case LootFunctionNode::Kind::SetCount: {
    auto countIt = obj.find("count");
    if (countIt == obj.end()) {
      error = "set_count missing 'count'";
      return false;
    }
    if (!parseNumberProviderJson(countIt->second, out.numberValue, error))
      return false;
    if (auto addIt = obj.find("add"); addIt != obj.end()) {
      if (!addIt->second.is<bool>()) {
        error = "set_count 'add' must be boolean";
        return false;
      }
      out.add = addIt->second.get<bool>();
    }
    break;
  }
  case LootFunctionNode::Kind::SetPotion: {
    auto idIt = obj.find("id");
    if (idIt == obj.end() || !idIt->second.is<std::string>()) {
      error = "set_potion missing string 'id'";
      return false;
    }
    out.id = normalizeId(idIt->second.get<std::string>());
    break;
  }
  case LootFunctionNode::Kind::EnchantRandomly: {
    if (!parseEnchantOptions(obj, out, error))
      return false;
    if (auto compatIt = obj.find("only_compatible"); compatIt != obj.end()) {
      if (!compatIt->second.is<bool>()) {
        error = "enchant_randomly 'only_compatible' must be boolean";
        return false;
      }
      out.onlyCompatible = compatIt->second.get<bool>();
    }
    break;
  }
  case LootFunctionNode::Kind::SetEnchantments: {
    if (auto enchIt = obj.find("enchantments"); enchIt != obj.end()) {
      if (!enchIt->second.is<picojson::object>()) {
        error = "set_enchantments 'enchantments' must be object";
        return false;
      }
      for (const auto &[k, val] : enchIt->second.get<picojson::object>()) {
        NumberProvider np;
        if (!parseNumberProviderJson(val, np, error))
          return false;
        out.enchantments.emplace_back(normalizeId(k), std::move(np));
      }
    }
    if (auto addIt = obj.find("add"); addIt != obj.end()) {
      if (!addIt->second.is<bool>()) {
        error = "set_enchantments 'add' must be boolean";
        return false;
      }
      out.add = addIt->second.get<bool>();
    }
    break;
  }
  case LootFunctionNode::Kind::SetDamage: {
    auto dmgIt = obj.find("damage");
    if (dmgIt == obj.end()) {
      error = "set_damage missing 'damage'";
      return false;
    }
    if (!parseNumberProviderJson(dmgIt->second, out.numberValue, error))
      return false;
    if (auto addIt = obj.find("add"); addIt != obj.end()) {
      if (!addIt->second.is<bool>()) {
        error = "set_damage 'add' must be boolean";
        return false;
      }
      out.add = addIt->second.get<bool>();
    }
    break;
  }
  case LootFunctionNode::Kind::ExplosionDecay:
    break;
  case LootFunctionNode::Kind::EnchantedCountIncrease: {
    auto enchIt = obj.find("enchantment");
    auto cntIt = obj.find("count");
    if (enchIt == obj.end() || !enchIt->second.is<std::string>() ||
        cntIt == obj.end()) {
      error = "enchanted_count_increase missing 'enchantment' or 'count'";
      return false;
    }
    out.id = normalizeId(enchIt->second.get<std::string>());
    if (!parseNumberProviderJson(cntIt->second, out.numberValue, error))
      return false;
    if (!parseOptionalJsonInteger(obj, "limit", out.limit, error))
      return false;
    break;
  }
  case LootFunctionNode::Kind::CopyComponents: {
    auto srcIt = obj.find("source");
    if (srcIt == obj.end() || !srcIt->second.is<std::string>()) {
      error = "copy_components missing string 'source'";
      return false;
    }
    const std::string &src = srcIt->second.get<std::string>();
    if (src == "block_entity")
      out.copySource = LootFunctionNode::CopySource::BlockEntity;
    else if (src == "this")
      out.copySource = LootFunctionNode::CopySource::This;
    else if (src == "attacking_entity")
      out.copySource = LootFunctionNode::CopySource::AttackingEntity;
    else if (src == "direct_attacking_entity")
      out.copySource = LootFunctionNode::CopySource::DirectAttackingEntity;
    else if (src == "attacking_player")
      out.copySource = LootFunctionNode::CopySource::LastDamagePlayer;
    else if (src == "tool")
      out.copySource = LootFunctionNode::CopySource::Tool;
    else
      out.copySource = LootFunctionNode::CopySource::Unsupported;

    auto readCompList = [&](const char *fieldName,
                            std::vector<std::string> &dst) -> bool {
      auto it = obj.find(fieldName);
      if (it == obj.end())
        return true;
      if (!it->second.is<picojson::array>()) {
        error = std::string("copy_components '") + fieldName + "' must be array";
        return false;
      }
      for (const auto &elem : it->second.get<picojson::array>()) {
        if (!elem.is<std::string>()) {
          error = std::string("copy_components '") + fieldName +
                  "' element must be string";
          return false;
        }
        dst.push_back(normalizeId(elem.get<std::string>()));
      }
      return true;
    };
    if (!readCompList("include", out.includeComponents) ||
        !readCompList("exclude", out.excludeComponents)) {
      return false;
    }
    break;
  }
  case LootFunctionNode::Kind::EnchantWithLevels: {
    auto lvlIt = obj.find("levels");
    if (lvlIt == obj.end()) {
      error = "enchant_with_levels missing 'levels'";
      return false;
    }
    if (!parseNumberProviderJson(lvlIt->second, out.numberValue, error))
      return false;
    if (!parseEnchantOptions(obj, out, error))
      return false;
    break;
  }
  case LootFunctionNode::Kind::ApplyBonus: {
    auto enchIt = obj.find("enchantment");
    auto formIt = obj.find("formula");
    if (enchIt == obj.end() || !enchIt->second.is<std::string>() ||
        formIt == obj.end() || !formIt->second.is<std::string>()) {
      error = "apply_bonus missing 'enchantment' or 'formula'";
      return false;
    }
    out.id = normalizeId(enchIt->second.get<std::string>());
    const std::string formula = normalizeId(formIt->second.get<std::string>());
    if (formula == "minecraft:ore_drops") {
      out.bonusFormula = LootFunctionNode::BonusFormula::OreDrops;
    } else if (formula == "minecraft:uniform_bonus_count") {
      out.bonusFormula = LootFunctionNode::BonusFormula::UniformBonusCount;
      auto paramIt = obj.find("parameters");
      if (paramIt == obj.end() || !paramIt->second.is<picojson::object>()) {
        error = "uniform_bonus_count missing 'parameters'";
        return false;
      }
      const auto &parameters = paramIt->second.get<picojson::object>();
      if (!parameters.contains("bonusMultiplier")) {
        error = "uniform_bonus_count missing 'bonusMultiplier'";
        return false;
      }
      if (!parseOptionalJsonInteger(parameters, "bonusMultiplier",
                                    out.bonusMultiplier, error))
        return false;
    } else if (formula == "minecraft:binomial_with_bonus_count") {
      out.bonusFormula = LootFunctionNode::BonusFormula::BinomialWithBonusCount;
      auto paramIt = obj.find("parameters");
      if (paramIt == obj.end() || !paramIt->second.is<picojson::object>()) {
        error = "binomial_with_bonus_count missing 'parameters'";
        return false;
      }
      const auto &pObj = paramIt->second.get<picojson::object>();
      auto extIt = pObj.find("extra");
      auto probIt = pObj.find("probability");
      const auto extra = extIt == pObj.end()
                             ? std::nullopt : parseJsonInt32(extIt->second);
      if (!extra || probIt == pObj.end() || !probIt->second.is<double>()) {
        error = "binomial_with_bonus_count requires an integer 'extra' and numeric 'probability'";
        return false;
      }
      out.bonusExtra = *extra;
      out.bonusProbability = static_cast<float>(jsonNumberAsDouble(probIt->second));
    } else {
      error = "unsupported apply_bonus formula: " + formula;
      return false;
    }
    break;
  }
  case LootFunctionNode::Kind::FurnaceSmelt: {
    if (auto uIt = obj.find("use_input_count"); uIt != obj.end()) {
      if (!uIt->second.is<bool>()) {
        error = "furnace_smelt 'use_input_count' must be boolean";
        return false;
      }
      out.useInputCount = uIt->second.get<bool>();
    }
    break;
  }
  case LootFunctionNode::Kind::CopyState: {
    auto blkIt = obj.find("block");
    auto propsIt = obj.find("properties");
    if (blkIt == obj.end() || !blkIt->second.is<std::string>() ||
        propsIt == obj.end() || !propsIt->second.is<picojson::array>()) {
      error = "copy_state missing 'block' or 'properties'";
      return false;
    }
    out.id = normalizeId(blkIt->second.get<std::string>());
    for (const auto &p : propsIt->second.get<picojson::array>()) {
      if (!p.is<std::string>()) {
        error = "copy_state property name must be string";
        return false;
      }
      out.copyProperties.push_back(p.get<std::string>());
    }
    break;
  }
  case LootFunctionNode::Kind::LimitCount: {
    auto limIt = obj.find("limit");
    if (limIt == obj.end()) {
      error = "limit_count missing 'limit'";
      return false;
    }
    if (!parseIntRangeJson(limIt->second, out.limitRange, error))
      return false;
    break;
  }
  case LootFunctionNode::Kind::SetStewEffect: {
    if (auto effIt = obj.find("effects");
        effIt != obj.end() && effIt->second.is<picojson::array>()) {
      for (const auto &entryVal : effIt->second.get<picojson::array>()) {
        if (!entryVal.is<picojson::object>()) {
          error = "set_stew_effect entry must be object";
          return false;
        }
        const auto &eObj = entryVal.get<picojson::object>();
        auto typeIt = eObj.find("type");
        auto durIt = eObj.find("duration");
        if (typeIt == eObj.end() || !typeIt->second.is<std::string>() ||
            durIt == eObj.end()) {
          error = "set_stew_effect entry missing 'type' or 'duration'";
          return false;
        }
        LootFunctionNode::StewEffectEntry se;
        se.effectId = normalizeId(typeIt->second.get<std::string>());
        if (!parseNumberProviderJson(durIt->second, se.duration, error))
          return false;
        out.stewEffects.push_back(std::move(se));
      }
    }
    break;
  }
  case LootFunctionNode::Kind::ExplorationMap: {
    if (auto it = obj.find("destination");
        it != obj.end() && it->second.is<std::string>()) {
      std::string dest = it->second.get<std::string>();
      if (dest.starts_with('#'))
        out.mapDestination = "#" + normalizeId(dest.substr(1));
      else
        out.mapDestination = normalizeId(dest);
    }
    if (auto it = obj.find("decoration");
        it != obj.end() && it->second.is<std::string>()) {
      out.mapDecoration = normalizeId(it->second.get<std::string>());
    }
    if (!parseOptionalJsonInteger(obj, "zoom", out.mapZoom, error) ||
        !parseOptionalJsonInteger(obj, "search_radius", out.mapSearchRadius, error))
      return false;
    if (auto it = obj.find("skip_existing_chunks");
        it != obj.end() && it->second.is<bool>()) {
      out.mapSkipExistingChunks = it->second.get<bool>();
    }
    break;
  }
  case LootFunctionNode::Kind::SetName: {
    if (auto tIt = obj.find("target");
        tIt != obj.end() && tIt->second.is<std::string>()) {
      out.nameTarget = (tIt->second.get<std::string>() == "item_name")
                           ? LootFunctionNode::NameTarget::ItemName
                           : LootFunctionNode::NameTarget::CustomName;
    }
    if (auto nIt = obj.find("name"); nIt != obj.end()) {
      if (nIt->second.is<std::string>()) {
        out.setNameText = nIt->second.get<std::string>();
      } else if (nIt->second.is<picojson::object>()) {
        const auto &nObj = nIt->second.get<picojson::object>();
        if (auto txt = nObj.find("text");
            txt != nObj.end() && txt->second.is<std::string>()) {
          out.setNameText = txt->second.get<std::string>();
        } else if (auto tr = nObj.find("translate");
                   tr != nObj.end() && tr->second.is<std::string>()) {
          out.setNameText = tr->second.get<std::string>();
        } else {
          out.setNameText = nIt->second.serialize();
        }
      }
    }
    break;
  }
  case LootFunctionNode::Kind::SetOminousBottleAmplifier: {
    auto ampIt = obj.find("amplifier");
    if (ampIt == obj.end()) {
      error = "set_ominous_bottle_amplifier missing 'amplifier'";
      return false;
    }
    if (!parseNumberProviderJson(ampIt->second, out.numberValue, error))
      return false;
    break;
  }
  case LootFunctionNode::Kind::SetInstrument: {
    auto optIt = obj.find("options");
    if (optIt == obj.end()) {
      error = "set_instrument missing 'options'";
      return false;
    }
    if (!parseHolderSetJson(optIt->second, out.optionTag, out.optionIds, error))
      return false;
    break;
  }
  case LootFunctionNode::Kind::SetComponents: {
    auto compIt = obj.find("components");
    if (compIt == obj.end() || !compIt->second.is<picojson::object>()) {
      error = "set_components missing 'components' object";
      return false;
    }
    for (const auto &[k, val] : compIt->second.get<picojson::object>()) {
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
        out.componentsToSet.emplace_back(std::move(id), jsonToNbtTag(val));
      }
    }
    break;
  }
  case LootFunctionNode::Kind::SetItem: {
    auto itemIt = obj.find("item");
    if (itemIt == obj.end() || !itemIt->second.is<std::string>()) {
      error = "set_item missing string 'item'";
      return false;
    }
    out.id = normalizeId(itemIt->second.get<std::string>());
    break;
  }
  case LootFunctionNode::Kind::CopyName: {
    auto srcIt = obj.find("source");
    if (srcIt == obj.end() || !srcIt->second.is<std::string>()) {
      error = "copy_name missing string 'source'";
      return false;
    }
    out.copySource = parseCopySourceString(srcIt->second.get<std::string>());
    break;
  }
  case LootFunctionNode::Kind::SetLore: {
    auto loreIt = obj.find("lore");
    if (loreIt == obj.end() || !loreIt->second.is<picojson::array>()) {
      error = "set_lore missing array 'lore'";
      return false;
    }
    for (const auto &line : loreIt->second.get<picojson::array>())
      out.loreLines.push_back(extractTextComponentString(line));
    if (!parseListOpSpec(obj, out.loreOp, error))
      return false;
    break;
  }
  case LootFunctionNode::Kind::SetAttributes: {
    auto modsIt = obj.find("modifiers");
    if (modsIt == obj.end() || !modsIt->second.is<picojson::array>()) {
      error = "set_attributes missing array 'modifiers'";
      return false;
    }
    if (auto repIt = obj.find("replace"); repIt != obj.end()) {
      if (!repIt->second.is<bool>()) {
        error = "set_attributes 'replace' must be bool";
        return false;
      }
      out.replaceAttributes = repIt->second.get<bool>();
    }
    for (const auto &modVal : modsIt->second.get<picojson::array>()) {
      if (!modVal.is<picojson::object>()) {
        error = "set_attributes modifier must be object";
        return false;
      }
      const auto &mObj = modVal.get<picojson::object>();
      auto idIt = mObj.find("id");
      auto attrIt = mObj.find("attribute");
      auto opIt = mObj.find("operation");
      auto amtIt = mObj.find("amount");
      if (idIt == mObj.end() || !idIt->second.is<std::string>() ||
          attrIt == mObj.end() || !attrIt->second.is<std::string>() ||
          opIt == mObj.end() || !opIt->second.is<std::string>() ||
          amtIt == mObj.end()) {
        error = "set_attributes modifier missing required field";
        return false;
      }
      LootFunctionNode::AttributeModSpec spec;
      spec.id = normalizeId(idIt->second.get<std::string>());
      spec.attribute = normalizeId(attrIt->second.get<std::string>());
      spec.operation = opIt->second.get<std::string>();
      if (!parseNumberProviderJson(amtIt->second, spec.amount, error))
        return false;
      if (auto slIt = mObj.find("slot"); slIt != mObj.end()) {
        if (slIt->second.is<std::string>()) {
          spec.slots.push_back(slIt->second.get<std::string>());
        } else if (slIt->second.is<picojson::array>()) {
          for (const auto &s : slIt->second.get<picojson::array>()) {
            if (s.is<std::string>())
              spec.slots.push_back(s.get<std::string>());
          }
        }
      }
      out.attributeModifiers.push_back(std::move(spec));
    }
    break;
  }
  case LootFunctionNode::Kind::SetContents: {
    auto compIt = obj.find("component");
    auto entIt = obj.find("entries");
    if (compIt == obj.end() || !compIt->second.is<std::string>() ||
        entIt == obj.end() || !entIt->second.is<picojson::array>()) {
      error = "set_contents missing 'component' or 'entries'";
      return false;
    }
    out.contentsComponent = normalizeId(compIt->second.get<std::string>());
    auto entries = std::make_shared<std::vector<LootEntry>>();
    for (const auto &eVal : entIt->second.get<picojson::array>()) {
      LootEntry entry;
      if (!parseEntryJson(eVal, entry, diag, error))
        return false;
      entries->push_back(std::move(entry));
    }
    out.contentEntries = std::move(entries);
    break;
  }
  case LootFunctionNode::Kind::SetLootTable: {
    auto nameIt = obj.find("name");
    if (nameIt == obj.end() || !nameIt->second.is<std::string>()) {
      error = "set_loot_table missing string 'name'";
      return false;
    }
    out.id = normalizeId(nameIt->second.get<std::string>());
    if (!parseOptionalJsonInteger<parseJsonInt64>(obj, "seed", out.lootTableSeed,
                                                 error))
      return false;
    break;
  }
  case LootFunctionNode::Kind::SetFireworks: {
    if (!parseOptionalJsonInteger(obj, "flight_duration", out.flightDuration, error))
      return false;
    if (auto expIt = obj.find("explosions"); expIt != obj.end()) {
      if (!expIt->second.is<picojson::object>()) {
        error = "set_fireworks 'explosions' must be object";
        return false;
      }
      const auto &eObj = expIt->second.get<picojson::object>();
      out.hasFireworkExplosions = true;
      if (!parseListOpSpec(eObj, out.fireworksOp, error))
        return false;
      if (auto valsIt = eObj.find("values");
          valsIt != eObj.end() && valsIt->second.is<picojson::array>()) {
        for (const auto &exVal : valsIt->second.get<picojson::array>()) {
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
    auto entIt = obj.find("entity");
    if (entIt == obj.end() || !entIt->second.is<std::string>()) {
      error = "fill_player_head missing string 'entity'";
      return false;
    }
    if (!parseEntityTargetString(entIt->second.get<std::string>(), out.entityTarget)) {
      error = "unsupported fill_player_head entity target";
      return false;
    }
    break;
  }
  case LootFunctionNode::Kind::SetCustomData: {
    auto tagIt = obj.find("tag");
    if (tagIt == obj.end()) {
      error = "set_custom_data missing 'tag'";
      return false;
    }
    if (tagIt->second.is<std::string>()) {
      command::StringReader sr(tagIt->second.get<std::string>());
      command::CommandSyntaxError snbtErr;
      auto parsed = command::parseSnbtCompound(sr, &snbtErr);
      if (!parsed || sr.canRead()) {
        error = "set_custom_data invalid SNBT 'tag'";
        return false;
      }
      out.customDataTag = std::move(*parsed);
    } else if (tagIt->second.is<picojson::object>()) {
      out.customDataTag = jsonToNbtTag(tagIt->second);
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

bool parseFunctionsArray(const picojson::object &obj,
                         std::vector<LootFunctionNode> &out,
                         LootTableRegistry::Diagnostics &diag,
                         std::string &error) {
  auto it = obj.find("functions");
  if (it == obj.end())
    return true;
  if (!it->second.is<picojson::array>()) {
    error = "'functions' must be an array";
    return false;
  }
  for (const auto &elem : it->second.get<picojson::array>()) {
    LootFunctionNode fn;
    if (!parseFunctionJson(elem, fn, diag, error))
      return false;
    out.push_back(std::move(fn));
  }
  return true;
}

bool parseLootTableValue(const picojson::value &root, std::string_view id,
                         LootTable &out, LootTableRegistry::Diagnostics &diag,
                         std::string &error);

bool parseEntryJson(const picojson::value &v, LootEntry &out,
                    LootTableRegistry::Diagnostics &diag, std::string &error) {
  if (!v.is<picojson::object>()) {
    error = "loot entry must be an object";
    return false;
  }
  const auto &obj = v.get<picojson::object>();
  auto typeIt = obj.find("type");
  if (typeIt == obj.end() || !typeIt->second.is<std::string>()) {
    error = "loot entry missing string 'type'";
    return false;
  }
  const std::string type = normalizeId(typeIt->second.get<std::string>());

  if (!parseConditionsArray(obj, out.conditions, diag, error))
    return false;
  if (!parseFunctionsArray(obj, out.functions, diag, error))
    return false;

  if (!parseOptionalJsonInteger(obj, "weight", out.weight, error) ||
      !parseOptionalJsonInteger(obj, "quality", out.quality, error))
    return false;

  if (type == "minecraft:item") {
    out.type = LootEntry::Type::Item;
    auto nameIt = obj.find("name");
    if (nameIt == obj.end() || !nameIt->second.is<std::string>()) {
      error = "item entry missing string 'name'";
      return false;
    }
    out.itemName = normalizeId(nameIt->second.get<std::string>());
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
    auto chIt = obj.find("children");
    if (chIt != obj.end()) {
      if (!chIt->second.is<picojson::array>()) {
        error = "composite entry 'children' must be an array";
        return false;
      }
      for (const auto &childVal : chIt->second.get<picojson::array>()) {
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
    auto valIt = obj.find("value");
    if (valIt == obj.end()) {
      error = "loot_table entry missing 'value'";
      return false;
    }
    if (valIt->second.is<std::string>()) {
      out.tableId = normalizeId(valIt->second.get<std::string>());
    } else if (valIt->second.is<picojson::object>()) {
      auto inlineTbl = std::make_shared<LootTable>();
      if (!parseLootTableValue(valIt->second, "<inline>", *inlineTbl, diag,
                               error)) {
        return false;
      }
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
    auto nameIt = obj.find("name");
    if (nameIt == obj.end() || !nameIt->second.is<std::string>()) {
      error = "tag entry missing string 'name'";
      return false;
    }
    out.tagName = normalizeId(nameIt->second.get<std::string>());
    auto expIt = obj.find("expand");
    if (expIt == obj.end() || !expIt->second.is<bool>()) {
      error = "tag entry missing boolean 'expand'";
      return false;
    }
    out.expand = expIt->second.get<bool>();
    return true;
  }
  if (type == "minecraft:dynamic") {
    out.type = LootEntry::Type::Dynamic;
    auto nameIt = obj.find("name");
    if (nameIt == obj.end() || !nameIt->second.is<std::string>()) {
      error = "dynamic entry missing string 'name'";
      return false;
    }
    out.dynamicName = normalizeId(nameIt->second.get<std::string>());
    return true;
  }

  error = "unsupported loot entry type: " + type;
  return false;
}

bool parsePoolJson(const picojson::value &v, LootPool &out,
                   LootTableRegistry::Diagnostics &diag, std::string &error) {
  if (!v.is<picojson::object>()) {
    error = "loot pool must be an object";
    return false;
  }
  const auto &obj = v.get<picojson::object>();
  auto rollsIt = obj.find("rolls");
  if (rollsIt == obj.end()) {
    error = "loot pool missing 'rolls'";
    return false;
  }
  if (!parseNumberProviderJson(rollsIt->second, out.rolls, error))
    return false;

  if (auto bonusIt = obj.find("bonus_rolls"); bonusIt != obj.end()) {
    if (!parseNumberProviderJson(bonusIt->second, out.bonusRolls, error))
      return false;
  } else {
    out.bonusRolls = NumberProvider::constant(0.0f);
  }

  if (!parseConditionsArray(obj, out.conditions, diag, error))
    return false;
  if (!parseFunctionsArray(obj, out.functions, diag, error))
    return false;

  auto entriesIt = obj.find("entries");
  if (entriesIt == obj.end() || !entriesIt->second.is<picojson::array>()) {
    error = "loot pool missing array 'entries'";
    return false;
  }
  for (const auto &entryVal : entriesIt->second.get<picojson::array>()) {
    LootEntry entry;
    if (!parseEntryJson(entryVal, entry, diag, error))
      return false;
    out.entries.push_back(std::move(entry));
  }
  return true;
}

bool parseLootTableValue(const picojson::value &root, std::string_view id,
                         LootTable &out, LootTableRegistry::Diagnostics &diag,
                         std::string &error) {
  if (!root.is<picojson::object>()) {
    error = "loot table root must be an object";
    return false;
  }
  const auto &obj = root.get<picojson::object>();
  out.id = std::string(id);

  if (auto typeIt = obj.find("type"); typeIt != obj.end()) {
    if (!typeIt->second.is<std::string>()) {
      error = "loot table 'type' must be string";
      return false;
    }
    out.paramSet = normalizeId(typeIt->second.get<std::string>());
  }
  if (auto seqIt = obj.find("random_sequence"); seqIt != obj.end()) {
    if (!seqIt->second.is<std::string>()) {
      error = "loot table 'random_sequence' must be string";
      return false;
    }
    out.randomSequence = normalizeId(seqIt->second.get<std::string>());
  }
  if (!parseFunctionsArray(obj, out.functions, diag, error))
    return false;

  if (auto poolsIt = obj.find("pools"); poolsIt != obj.end()) {
    if (!poolsIt->second.is<picojson::array>()) {
      error = "loot table 'pools' must be an array";
      return false;
    }
    for (const auto &poolVal : poolsIt->second.get<picojson::array>()) {
      LootPool pool;
      if (!parsePoolJson(poolVal, pool, diag, error))
        return false;
      out.pools.push_back(std::move(pool));
    }
  }
  return true;
}

bool parseJsonRootStrict(std::string_view jsonText, picojson::value &root,
                         std::string &error) {
  error.clear();
  const char *end = jsonText.data() + jsonText.size();
  LootJsonParseContext::Input input(jsonText.data(), end);
  try {
    if (!LootJsonParseContext(root, end).parse(input)) {
      error = "JSON syntax error at line " + std::to_string(input.line());
      return false;
    }
  } catch (const std::overflow_error &) {
    error = "JSON number must be finite";
    return false;
  }
  input.skip_ws();
  if (input.getc() != -1) {
    error = "trailing JSON content";
    return false;
  }
  return true;
}

bool parseLootTableJson(std::string_view jsonText, std::string_view id,
                        LootTable &out, LootTableRegistry::Diagnostics &diag,
                        std::string &error) {
  picojson::value root;
  if (!parseJsonRootStrict(jsonText, root, error))
    return false;
  return parseLootTableValue(root, id, out, diag, error);
}

bool parsePredicateValueJson(std::string_view jsonText, LootConditionNode &out,
                             LootTableRegistry::Diagnostics &diag,
                             std::string &error) {
  picojson::value root;
  if (!parseJsonRootStrict(jsonText, root, error))
    return false;
  if (root.is<picojson::array>()) {
    out = {};
    out.kind = LootConditionNode::Kind::AllOf;
    out.type = "minecraft:all_of";
    out.rawJson = std::string(jsonText);
    for (const auto &elem : root.get<picojson::array>()) {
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
  picojson::value root;
  if (!parseJsonRootStrict(jsonText, root, error))
    return false;
  out.clear();
  if (root.is<picojson::array>()) {
    for (const auto &elem : root.get<picojson::array>()) {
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
  diagnostics_ = {};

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
      try {
        const std::string jsonText = readTextFile(path);
        LootTable table;
        std::string err;
        if (!parseLootTableJson(jsonText, id, table, diagnostics_, err)) {
          ++diagnostics_.parseErrors;
          diagnostics_.errors.push_back(id + " (" + path.string() + "): " +
                                        err);
          continue;
        }
        tables_[id] = std::move(table);
      } catch (const std::exception &e) {
        ++diagnostics_.parseErrors;
        diagnostics_.errors.push_back(id + ": " + e.what());
      }
    }
  }

  for (const auto &pack : dataPacks) {
    try {
      if (std::filesystem::is_regular_file(pack)) {
        for (const auto &res : readZipLootPack(pack)) {
          std::string err;
          if (res.kind == LootResourceKind::LootTable) {
            LootTable table;
            if (!parseLootTableJson(res.data, res.id, table, diagnostics_, err)) {
              ++diagnostics_.parseErrors;
              diagnostics_.errors.push_back(res.origin + ": " + err);
              continue;
            }
            tables_[res.id] = std::move(table);
          } else if (res.kind == LootResourceKind::Predicate) {
            LootConditionNode cond;
            if (!parsePredicateValueJson(res.data, cond, diagnostics_, err)) {
              ++diagnostics_.parseErrors;
              diagnostics_.errors.push_back(res.origin + ": " + err);
              continue;
            }
            predicates_[res.id] = std::move(cond);
          } else {
            std::vector<LootFunctionNode> fns;
            if (!parseItemModifierValueJson(res.data, fns, diagnostics_, err)) {
              ++diagnostics_.parseErrors;
              diagnostics_.errors.push_back(res.origin + ": " + err);
              continue;
            }
            itemModifiers_[res.id] = std::move(fns);
          }
        }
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
        static constexpr std::array<std::pair<const char *, LootResourceKind>, 3>
            kDirs{{
                {"loot_table", LootResourceKind::LootTable},
                {"predicate", LootResourceKind::Predicate},
                {"item_modifier", LootResourceKind::ItemModifier},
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
            const std::string jsonText = readTextFile(filePath);
            std::string err;
            if (kind == LootResourceKind::LootTable) {
              LootTable table;
              if (!parseLootTableJson(jsonText, id, table, diagnostics_, err)) {
                ++diagnostics_.parseErrors;
                diagnostics_.errors.push_back(filePath.string() + ": " + err);
                continue;
              }
              tables_[id] = std::move(table);
            } else if (kind == LootResourceKind::Predicate) {
              LootConditionNode cond;
              if (!parsePredicateValueJson(jsonText, cond, diagnostics_, err)) {
                ++diagnostics_.parseErrors;
                diagnostics_.errors.push_back(filePath.string() + ": " + err);
                continue;
              }
              predicates_[id] = std::move(cond);
            } else {
              std::vector<LootFunctionNode> fns;
              if (!parseItemModifierValueJson(jsonText, fns, diagnostics_, err)) {
                ++diagnostics_.parseErrors;
                diagnostics_.errors.push_back(filePath.string() + ": " + err);
                continue;
              }
              itemModifiers_[id] = std::move(fns);
            }
          }
        }
      }
    } catch (const std::exception &e) {
      ++diagnostics_.parseErrors;
      diagnostics_.errors.push_back("data pack " + pack.string() + ": " +
                                    e.what());
    }
  }

  resolveAllReferences();
  diagnostics_.tablesLoaded = tables_.size();
  return diagnostics_.parseErrors == 0;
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
