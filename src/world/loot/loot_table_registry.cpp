#include "redstone/world/loot/loot_table_registry.hpp"

#include "picojson.h"
#include "redstone/world/item/item.hpp"
#include "redstone/world/item/item_tags.hpp"
#include "redstone/world/level/engine_types.hpp"

#include <algorithm>
#include <fstream>
#include <iterator>
#include <stdexcept>
#include <zlib.h>

namespace redstone {
namespace {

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
struct LootPackResource {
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

std::optional<std::string> resourceLootTableId(std::string_view path) {
  constexpr std::string_view prefix = "data/";
  constexpr std::string_view marker = "/loot_table/";
  constexpr std::string_view suffix = ".json";
  if (!path.starts_with(prefix) || !path.ends_with(suffix))
    return std::nullopt;
  const auto split = path.find(marker, prefix.size());
  if (split == std::string_view::npos ||
      split + marker.size() + suffix.size() >= path.size()) {
    return std::nullopt;
  }
  std::string id(path.substr(prefix.size(), split - prefix.size()));
  id.push_back(':');
  id.append(path.substr(split + marker.size(),
                        path.size() - split - marker.size() - suffix.size()));
  if (!isValidIdentifier(id) || id.find("..") != std::string::npos)
    return std::nullopt;
  return id;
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
    const auto id = resourceLootTableId(name);
    if (!id)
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
    out.push_back({*id, std::move(contents), path.string() + ":" + name});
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
  return LootFunctionNode::Kind::Unknown;
}

bool parseNumberProviderJson(const picojson::value &v, NumberProvider &out,
                             std::string &error) {
  if (v.is<double>()) {
    out = NumberProvider::constant(static_cast<float>(v.get<double>()));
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
        static_cast<float>(valIt->second.get<double>()));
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

  // TODO(LT-2/LT-5): support score/storage/sum/enchantment_level/environment_attribute providers.
  out = NumberProvider::unsupported(std::move(type), v.serialize());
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
  if (isConditionSupportedInLt1(out.kind))
    ++diag.supportedConditionNodes;
  else
    ++diag.todoConditionNodes;

  if (auto termsIt = obj.find("terms"); termsIt != obj.end()) {
    if (!termsIt->second.is<picojson::array>()) {
      error = "condition 'terms' must be an array";
      return false;
    }
    for (const auto &child : termsIt->second.get<picojson::array>()) {
      LootConditionNode sub;
      if (!parseConditionJson(child, sub, diag, error))
        return false;
      out.children.push_back(std::move(sub));
    }
  }
  if (auto termIt = obj.find("term"); termIt != obj.end()) {
    LootConditionNode sub;
    if (!parseConditionJson(termIt->second, sub, diag, error))
      return false;
    out.children.push_back(std::move(sub));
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
  if (isFunctionSupportedInLt1(out.kind))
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
    if (auto optIt = obj.find("options"); optIt != obj.end()) {
      if (optIt->second.is<std::string>()) {
        const std::string &raw = optIt->second.get<std::string>();
        if (!raw.empty() && raw.front() == '#') {
          out.optionTag = normalizeId(raw.substr(1));
        } else {
          out.optionIds.push_back(normalizeId(raw));
        }
      } else if (optIt->second.is<picojson::array>()) {
        for (const auto &elem : optIt->second.get<picojson::array>()) {
          if (!elem.is<std::string>()) {
            error = "enchant_randomly options array element must be string";
            return false;
          }
          out.optionIds.push_back(normalizeId(elem.get<std::string>()));
        }
      } else {
        error = "enchant_randomly 'options' must be string or array";
        return false;
      }
    }
    if (auto compatIt = obj.find("only_compatible"); compatIt != obj.end()) {
      if (!compatIt->second.is<bool>()) {
        error = "enchant_randomly 'only_compatible' must be boolean";
        return false;
      }
      out.onlyCompatible = compatIt->second.get<bool>();
    }
    if (auto costIt = obj.find("include_additional_cost_component");
        costIt != obj.end()) {
      if (!costIt->second.is<bool>()) {
        error =
            "enchant_randomly 'include_additional_cost_component' must be boolean";
        return false;
      }
      out.includeAdditionalCostComponent = costIt->second.get<bool>();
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
  default:
    // TODO(LT-2/LT-5): parse structured fields for deferred functions as each is wired.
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

  if (auto wIt = obj.find("weight"); wIt != obj.end()) {
    if (!wIt->second.is<double>()) {
      error = "loot entry 'weight' must be numeric";
      return false;
    }
    out.weight = static_cast<int>(wIt->second.get<double>());
  }
  if (auto qIt = obj.find("quality"); qIt != obj.end()) {
    if (!qIt->second.is<double>()) {
      error = "loot entry 'quality' must be numeric";
      return false;
    }
    out.quality = static_cast<int>(qIt->second.get<double>());
  }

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
  if (type == "minecraft:alternatives") {
    out.type = LootEntry::Type::Alternatives;
    auto chIt = obj.find("children");
    if (chIt != obj.end()) {
      if (!chIt->second.is<picojson::array>()) {
        error = "alternatives entry 'children' must be an array";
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

bool parseLootTableJson(std::string_view jsonText, std::string_view id,
                        LootTable &out, LootTableRegistry::Diagnostics &diag,
                        std::string &error) {
  picojson::value root;
  error.clear();
  auto end = picojson::parse(root, jsonText.begin(), jsonText.end(), &error);
  if (!error.empty())
    return false;
  while (end != jsonText.end() &&
         (*end == ' ' || *end == '\t' || *end == '\n' || *end == '\r')) {
    ++end;
  }
  if (end != jsonText.end()) {
    error = "trailing JSON content";
    return false;
  }
  return parseLootTableValue(root, id, out, diag, error);
}

} // namespace

void LootTableRegistry::resolveEntryReferences(LootEntry &entry) {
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
    for (LootEntry &child : entry.children)
      resolveEntryReferences(child);
    break;
  case LootEntry::Type::LootTable:
    if (entry.inlineTable) {
      auto copy = *entry.inlineTable;
      resolveTableReferences(copy);
      entry.inlineTable = std::make_shared<LootTable>(std::move(copy));
    }
    break;
  case LootEntry::Type::Empty:
  case LootEntry::Type::Dynamic:
    break;
  }
}

void LootTableRegistry::resolveTableReferences(LootTable &table) {
  for (LootPool &pool : table.pools) {
    for (LootEntry &entry : pool.entries)
      resolveEntryReferences(entry);
  }
}

void LootTableRegistry::resolveAllReferences() {
  for (auto &[id, table] : tables_) {
    (void)id;
    resolveTableReferences(table);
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

bool LootTableRegistry::load(
    const std::filesystem::path &defaultLootDir,
    std::span<const std::filesystem::path> dataPacks) {
  tables_.clear();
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
          LootTable table;
          std::string err;
          if (!parseLootTableJson(res.data, res.id, table, diagnostics_, err)) {
            ++diagnostics_.parseErrors;
            diagnostics_.errors.push_back(res.origin + ": " + err);
            continue;
          }
          tables_[res.id] = std::move(table);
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
        const auto base = nsEntry.path() / "loot_table";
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
          std::string id =
              nsEntry.path().filename().string() + ":" + rel.generic_string();
          if (!isValidIdentifier(id)) {
            ++diagnostics_.parseErrors;
            diagnostics_.errors.push_back("invalid pack loot table path: " +
                                          filePath.string());
            continue;
          }
          const std::string jsonText = readTextFile(filePath);
          LootTable table;
          std::string err;
          if (!parseLootTableJson(jsonText, id, table, diagnostics_, err)) {
            ++diagnostics_.parseErrors;
            diagnostics_.errors.push_back(filePath.string() + ": " + err);
            continue;
          }
          tables_[id] = std::move(table);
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

std::filesystem::path discoverDefaultLootDirectory() {
  std::error_code ec;
#ifdef REDSTONE_ASSET_DIR
  {
    const auto p = std::filesystem::path(REDSTONE_ASSET_DIR) / "loot26_1";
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

} // namespace redstone
