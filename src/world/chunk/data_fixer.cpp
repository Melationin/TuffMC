#include "tuff/world/chunk/data_fixer.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <cerrno>
#include <cmath>
#include <cstdlib>
#include <limits>
#include <string>
#include <string_view>
#include <unordered_set>
#include <utility>
#include <vector>

namespace tuff {
namespace {

std::string_view trimAscii(std::string_view s) noexcept {
  while (!s.empty() &&
         (s.front() == ' ' || s.front() == '\t' || s.front() == '\r' ||
          s.front() == '\n')) {
    s.remove_prefix(1);
  }
  while (!s.empty() &&
         (s.back() == ' ' || s.back() == '\t' || s.back() == '\r' ||
          s.back() == '\n')) {
    s.remove_suffix(1);
  }
  return s;
}

std::string toLowerAscii(std::string_view s) {
  std::string out(s);
  for (char &ch : out)
    ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
  return out;
}

std::string ensureNamespaced(std::string_view id) {
  if (id.empty())
    return {};
  if (id.find(':') != std::string_view::npos)
    return std::string(id);
  std::string out;
  out.reserve(10 + id.size());
  out.append("minecraft:");
  out.append(id);
  return out;
}

std::string escapeJsonString(std::string_view s) {
  std::string out;
  out.reserve(s.size() + 2);
  out.push_back('"');
  for (unsigned char c : s) {
    switch (c) {
    case '"':
      out.append("\\\"");
      break;
    case '\\':
      out.append("\\\\");
      break;
    case '\b':
      out.append("\\b");
      break;
    case '\f':
      out.append("\\f");
      break;
    case '\n':
      out.append("\\n");
      break;
    case '\r':
      out.append("\\r");
      break;
    case '\t':
      out.append("\\t");
      break;
    default:
      if (c < 0x20) {
        static constexpr char kHex[] = "0123456789abcdef";
        out.append("\\u00");
        out.push_back(kHex[(c >> 4) & 0xF]);
        out.push_back(kHex[c & 0xF]);
      } else {
        out.push_back(static_cast<char>(c));
      }
      break;
    }
  }
  out.push_back('"');
  return out;
}

void appendUtf8CodePoint(std::uint32_t cp, std::string &out) {
  if (cp <= 0x7F) {
    out.push_back(static_cast<char>(cp));
  } else if (cp <= 0x7FF) {
    out.push_back(static_cast<char>(0xC0 | ((cp >> 6) & 0x1F)));
    out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
  } else if (cp <= 0xFFFF) {
    out.push_back(static_cast<char>(0xE0 | ((cp >> 12) & 0x0F)));
    out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
    out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
  } else if (cp <= 0x10FFFF) {
    out.push_back(static_cast<char>(0xF0 | ((cp >> 18) & 0x07)));
    out.push_back(static_cast<char>(0x80 | ((cp >> 12) & 0x3F)));
    out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
    out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
  }
}

class JsonParser {
public:
  explicit JsonParser(std::string_view src) : src_(src) {}

  bool parse(nbt::Tag &out) {
    skipWs();
    if (!parseValue(out))
      return false;
    skipWs();
    return pos_ == src_.size();
  }

private:
  std::string_view src_;
  std::size_t pos_ = 0;

  void skipWs() noexcept {
    while (pos_ < src_.size() &&
           (src_[pos_] == ' ' || src_[pos_] == '\t' || src_[pos_] == '\r' ||
            src_[pos_] == '\n')) {
      ++pos_;
    }
  }

  bool consume(char c) noexcept {
    if (pos_ < src_.size() && src_[pos_] == c) {
      ++pos_;
      return true;
    }
    return false;
  }

  bool parseHex4(std::uint32_t &out) noexcept {
    if (pos_ + 4 > src_.size())
      return false;
    std::uint32_t val = 0;
    for (int i = 0; i < 4; ++i) {
      const char ch = src_[pos_++];
      val <<= 4;
      if (ch >= '0' && ch <= '9')
        val |= static_cast<std::uint32_t>(ch - '0');
      else if (ch >= 'a' && ch <= 'f')
        val |= static_cast<std::uint32_t>(ch - 'a' + 10);
      else if (ch >= 'A' && ch <= 'F')
        val |= static_cast<std::uint32_t>(ch - 'A' + 10);
      else
        return false;
    }
    out = val;
    return true;
  }

  bool parseString(std::string &out) {
    if (!consume('"'))
      return false;
    out.clear();
    while (pos_ < src_.size()) {
      const char ch = src_[pos_++];
      if (ch == '"')
        return true;
      if (ch == '\\') {
        if (pos_ >= src_.size())
          return false;
        const char esc = src_[pos_++];
        switch (esc) {
        case '"':
        case '\\':
        case '/':
          out.push_back(esc);
          break;
        case 'b':
          out.push_back('\b');
          break;
        case 'f':
          out.push_back('\f');
          break;
        case 'n':
          out.push_back('\n');
          break;
        case 'r':
          out.push_back('\r');
          break;
        case 't':
          out.push_back('\t');
          break;
        case 'u': {
          std::uint32_t cp = 0;
          if (!parseHex4(cp))
            return false;
          if (cp >= 0xD800 && cp <= 0xDBFF && pos_ + 2 <= src_.size() &&
              src_[pos_] == '\\' && src_[pos_ + 1] == 'u') {
            const std::size_t saved = pos_;
            pos_ += 2;
            std::uint32_t low = 0;
            if (parseHex4(low) && low >= 0xDC00 && low <= 0xDFFF) {
              cp = 0x10000 + (((cp - 0xD800) << 10) | (low - 0xDC00));
            } else {
              pos_ = saved;
            }
          }
          appendUtf8CodePoint(cp, out);
          break;
        }
        default:
          return false;
        }
      } else {
        out.push_back(ch);
      }
    }
    return false;
  }

  bool parseNumber(nbt::Tag &out) {
    const std::size_t start = pos_;
    if (pos_ < src_.size() && src_[pos_] == '-')
      ++pos_;
    if (pos_ >= src_.size() ||
        !std::isdigit(static_cast<unsigned char>(src_[pos_]))) {
      return false;
    }
    if (src_[pos_] == '0') {
      ++pos_;
    } else {
      while (pos_ < src_.size() &&
             std::isdigit(static_cast<unsigned char>(src_[pos_]))) {
        ++pos_;
      }
    }
    bool isFloat = false;
    if (pos_ < src_.size() && src_[pos_] == '.') {
      isFloat = true;
      ++pos_;
      if (pos_ >= src_.size() ||
          !std::isdigit(static_cast<unsigned char>(src_[pos_]))) {
        return false;
      }
      while (pos_ < src_.size() &&
             std::isdigit(static_cast<unsigned char>(src_[pos_]))) {
        ++pos_;
      }
    }
    if (pos_ < src_.size() && (src_[pos_] == 'e' || src_[pos_] == 'E')) {
      isFloat = true;
      ++pos_;
      if (pos_ < src_.size() && (src_[pos_] == '+' || src_[pos_] == '-'))
        ++pos_;
      if (pos_ >= src_.size() ||
          !std::isdigit(static_cast<unsigned char>(src_[pos_]))) {
        return false;
      }
      while (pos_ < src_.size() &&
             std::isdigit(static_cast<unsigned char>(src_[pos_]))) {
        ++pos_;
      }
    }
    const std::string token(src_.substr(start, pos_ - start));
    char *endPtr = nullptr;
    errno = 0;
    if (!isFloat) {
      const long long val = std::strtoll(token.c_str(), &endPtr, 10);
      if (errno == 0 && endPtr == token.c_str() + token.size()) {
        if (val >= std::numeric_limits<std::int32_t>::min() &&
            val <= std::numeric_limits<std::int32_t>::max()) {
          out = nbt::Tag::makeInt(static_cast<std::int32_t>(val));
        } else {
          out = nbt::Tag::makeLong(static_cast<std::int64_t>(val));
        }
        return true;
      }
    }
    errno = 0;
    const double dval = std::strtod(token.c_str(), &endPtr);
    if (errno != 0 || endPtr != token.c_str() + token.size())
      return false;
    out = nbt::Tag::makeDouble(dval);
    return true;
  }

  bool parseArray(nbt::Tag &out) {
    if (!consume('['))
      return false;
    std::vector<nbt::Tag> items;
    skipWs();
    if (consume(']')) {
      out = nbt::Tag::makeList(0);
      return true;
    }
    while (true) {
      skipWs();
      nbt::Tag item;
      if (!parseValue(item))
        return false;
      items.push_back(std::move(item));
      skipWs();
      if (consume(']'))
        break;
      if (!consume(','))
        return false;
    }
    std::uint8_t elemType = items.front().type();
    bool homogeneous = true;
    for (const auto &it : items) {
      if (it.type() != elemType) {
        homogeneous = false;
        break;
      }
    }
    if (!homogeneous) {
      // Normalize mixed text-component arrays to list of compounds.
      std::vector<nbt::Tag> normalized;
      normalized.reserve(items.size());
      for (auto &it : items) {
        if (it.isCompound()) {
          normalized.push_back(std::move(it));
        } else if (it.isString()) {
          nbt::Tag comp = nbt::Tag::makeCompound();
          comp.put("text", std::move(it));
          normalized.push_back(std::move(comp));
        } else {
          nbt::Tag comp = nbt::Tag::makeCompound();
          comp.put("value", std::move(it));
          normalized.push_back(std::move(comp));
        }
      }
      out = nbt::Tag::makeList(10, std::move(normalized));
      return true;
    }
    out = nbt::Tag::makeList(elemType, std::move(items));
    return true;
  }

  bool parseObject(nbt::Tag &out) {
    if (!consume('{'))
      return false;
    nbt::Tag comp = nbt::Tag::makeCompound();
    skipWs();
    if (consume('}')) {
      out = std::move(comp);
      return true;
    }
    while (true) {
      skipWs();
      std::string key;
      if (!parseString(key))
        return false;
      skipWs();
      if (!consume(':'))
        return false;
      skipWs();
      nbt::Tag val;
      if (!parseValue(val))
        return false;
      if (!val.isEnd())
        comp.put(key, std::move(val));
      skipWs();
      if (consume('}'))
        break;
      if (!consume(','))
        return false;
    }
    out = std::move(comp);
    return true;
  }

  bool parseValue(nbt::Tag &out) {
    if (pos_ >= src_.size())
      return false;
    const char c = src_[pos_];
    if (c == '{')
      return parseObject(out);
    if (c == '[')
      return parseArray(out);
    if (c == '"') {
      std::string s;
      if (!parseString(s))
        return false;
      out = nbt::Tag::makeString(std::move(s));
      return true;
    }
    if (src_.substr(pos_).starts_with("true")) {
      pos_ += 4;
      out = nbt::Tag::makeByte(1);
      return true;
    }
    if (src_.substr(pos_).starts_with("false")) {
      pos_ += 5;
      out = nbt::Tag::makeByte(0);
      return true;
    }
    if (src_.substr(pos_).starts_with("null")) {
      pos_ += 4;
      out = nbt::Tag::makeEnd();
      return true;
    }
    return parseNumber(out);
  }
};

std::string toLegacyTextJson(std::string_view input) {
  const std::string_view trimmed = trimAscii(input);
  if (trimmed.empty() || trimmed == "null")
    return {};
  if ((trimmed.front() == '{' && trimmed.back() == '}') ||
      (trimmed.front() == '[' && trimmed.back() == ']') ||
      (trimmed.front() == '"' && trimmed.back() == '"')) {
    nbt::Tag parsed;
    JsonParser parser(trimmed);
    if (parser.parse(parsed)) {
      if (parsed.isString())
        return std::string("{\"text\":") +
               escapeJsonString(parsed.asStringView()) + "}";
      if (!parsed.isEnd())
        return std::string(trimmed);
    }
  }
  return std::string("{\"text\":") + escapeJsonString(input) + "}";
}

std::optional<nbt::Tag> parseComponentTagFromString(std::string_view input) {
  const std::string_view trimmed = trimAscii(input);
  if (trimmed.empty() || trimmed == "null")
    return std::nullopt;
  if ((trimmed.front() == '{' && trimmed.back() == '}') ||
      (trimmed.front() == '[' && trimmed.back() == ']') ||
      (trimmed.front() == '"' && trimmed.back() == '"')) {
    nbt::Tag parsed;
    JsonParser parser(trimmed);
    if (parser.parse(parsed)) {
      if (parsed.isEnd())
        return std::nullopt;
      if (parsed.isCompound())
        return parsed;
      if (parsed.isString()) {
        if (parsed.asStringView().empty())
          return std::nullopt;
        nbt::Tag comp = nbt::Tag::makeCompound();
        comp.put("text", nbt::Tag::makeString(parsed.asStringView()));
        return comp;
      }
      if (parsed.isList()) {
        auto &list = parsed.asList();
        if (list.empty())
          return std::nullopt;
        nbt::Tag comp = nbt::Tag::makeCompound();
        comp.put("text", nbt::Tag::makeString(""));
        std::vector<nbt::Tag> extra;
        extra.reserve(list.size());
        for (auto &el : list) {
          if (el.isCompound()) {
            extra.push_back(std::move(el));
          } else if (el.isString()) {
            nbt::Tag sub = nbt::Tag::makeCompound();
            sub.put("text", std::move(el));
            extra.push_back(std::move(sub));
          }
        }
        if (extra.empty())
          return std::nullopt;
        comp.put("extra", nbt::Tag::makeList(10, std::move(extra)));
        return comp;
      }
    }
  }
  nbt::Tag comp = nbt::Tag::makeCompound();
  comp.put("text", nbt::Tag::makeString(input));
  return comp;
}

void upgradeCustomNameField(nbt::Tag &compound, std::string_view key,
                            bool flattenToComponentCompound) {
  if (!compound.isCompound())
    return;
  const nbt::Tag *existing = compound.get(key);
  if (!existing)
    return;
  if (existing->isCompound())
    return;
  if (!existing->isString())
    return;
  const std::string raw = existing->asString();
  if (flattenToComponentCompound) {
    auto parsed = parseComponentTagFromString(raw);
    if (!parsed) {
      compound.erase(key);
    } else {
      compound.put(std::string(key), std::move(*parsed));
    }
  } else {
    const std::string json = toLegacyTextJson(raw);
    if (json.empty()) {
      compound.erase(key);
    } else {
      compound.put(std::string(key), nbt::Tag::makeString(json));
    }
  }
}

std::string escapeBackslashAndQuote(std::string_view s) {
  std::string out;
  out.reserve(s.size() + 2);
  for (char c : s) {
    if (c == '\\' || c == '"')
      out.push_back('\\');
    out.push_back(c);
  }
  return out;
}

nbt::Tag buildLockPredicateCompound(std::string_view keyName) {
  nbt::Tag components = nbt::Tag::makeCompound();
  components.put("minecraft:custom_name",
                 nbt::Tag::makeString("\"" + escapeBackslashAndQuote(keyName) +
                                      "\""));
  nbt::Tag lock = nbt::Tag::makeCompound();
  lock.put("components", std::move(components));
  return lock;
}

std::optional<std::array<std::int32_t, 4>>
parseUuidStringToIntArray(std::string_view text) {
  std::uint64_t high = 0;
  std::uint64_t low = 0;
  int nibbles = 0;
  for (char ch : text) {
    if (ch == '-')
      continue;
    std::uint64_t v = 0;
    if (ch >= '0' && ch <= '9')
      v = static_cast<std::uint64_t>(ch - '0');
    else if (ch >= 'a' && ch <= 'f')
      v = static_cast<std::uint64_t>(ch - 'a' + 10);
    else if (ch >= 'A' && ch <= 'F')
      v = static_cast<std::uint64_t>(ch - 'A' + 10);
    else
      return std::nullopt;
    if (nibbles < 16)
      high = (high << 4) | v;
    else if (nibbles < 32)
      low = (low << 4) | v;
    else
      return std::nullopt;
    ++nibbles;
  }
  if (nibbles != 32)
    return std::nullopt;
  return std::array<std::int32_t, 4>{
      static_cast<std::int32_t>(static_cast<std::uint32_t>(high >> 32)),
      static_cast<std::int32_t>(static_cast<std::uint32_t>(high & 0xFFFFFFFFU)),
      static_cast<std::int32_t>(static_cast<std::uint32_t>(low >> 32)),
      static_cast<std::int32_t>(static_cast<std::uint32_t>(low & 0xFFFFFFFFU))};
}

void upgradeUuidMostLeastPair(nbt::Tag &tag, std::string_view mostKey,
                              std::string_view leastKey,
                              std::string_view outKey) {
  if (!tag.isCompound())
    return;
  const nbt::Tag *mostTag = tag.get(mostKey);
  const nbt::Tag *leastTag = tag.get(leastKey);
  if (!mostTag || !leastTag || !mostTag->isInteger() || !leastTag->isInteger())
    return;
  const std::uint64_t most = static_cast<std::uint64_t>(mostTag->asNumber());
  const std::uint64_t least = static_cast<std::uint64_t>(leastTag->asNumber());
  tag.erase(mostKey);
  tag.erase(leastKey);
  if (most != 0 || least != 0 || !tag.contains(outKey)) {
    std::vector<std::int32_t> ints{
        static_cast<std::int32_t>(static_cast<std::uint32_t>(most >> 32)),
        static_cast<std::int32_t>(
            static_cast<std::uint32_t>(most & 0xFFFFFFFFULL)),
        static_cast<std::int32_t>(static_cast<std::uint32_t>(least >> 32)),
        static_cast<std::int32_t>(
            static_cast<std::uint32_t>(least & 0xFFFFFFFFULL))};
    tag.put(std::string(outKey), nbt::Tag::makeIntArray(std::move(ints)));
  }
}

void upgradeStringUuidKey(nbt::Tag &tag, std::string_view srcKey,
                          std::string_view dstKey) {
  if (!tag.isCompound())
    return;
  const nbt::Tag *src = tag.get(srcKey);
  if (!src || !src->isString())
    return;
  if (const auto parsed = parseUuidStringToIntArray(src->asStringView())) {
    if (srcKey != dstKey)
      tag.erase(srcKey);
    tag.put(std::string(dstKey),
            nbt::Tag::makeIntArray(
                std::vector<std::int32_t>(parsed->begin(), parsed->end())));
  }
}

std::string legacyEffectIdToName(std::int32_t id) {
  switch (id) {
  case 1:
    return "minecraft:speed";
  case 2:
    return "minecraft:slowness";
  case 3:
    return "minecraft:haste";
  case 4:
    return "minecraft:mining_fatigue";
  case 5:
    return "minecraft:strength";
  case 6:
    return "minecraft:instant_health";
  case 7:
    return "minecraft:instant_damage";
  case 8:
    return "minecraft:jump_boost";
  case 9:
    return "minecraft:nausea";
  case 10:
    return "minecraft:regeneration";
  case 11:
    return "minecraft:resistance";
  case 12:
    return "minecraft:fire_resistance";
  case 13:
    return "minecraft:water_breathing";
  case 14:
    return "minecraft:invisibility";
  case 15:
    return "minecraft:blindness";
  case 16:
    return "minecraft:night_vision";
  case 17:
    return "minecraft:hunger";
  case 18:
    return "minecraft:weakness";
  case 19:
    return "minecraft:poison";
  case 20:
    return "minecraft:wither";
  case 21:
    return "minecraft:health_boost";
  case 22:
    return "minecraft:absorption";
  case 23:
    return "minecraft:saturation";
  case 24:
    return "minecraft:glowing";
  case 25:
    return "minecraft:levitation";
  case 26:
    return "minecraft:luck";
  case 27:
    return "minecraft:unluck";
  case 28:
    return "minecraft:slow_falling";
  case 29:
    return "minecraft:conduit_power";
  case 30:
    return "minecraft:dolphins_grace";
  case 31:
    return "minecraft:bad_omen";
  case 32:
    return "minecraft:hero_of_the_village";
  case 33:
    return "minecraft:darkness";
  default:
    return "minecraft:speed";
  }
}

void normalizeEffectCompound(nbt::Tag &eff) {
  if (!eff.isCompound())
    return;
  if (const nbt::Tag *legacyId = eff.get("Id")) {
    if (legacyId->isInteger()) {
      eff.put("id", nbt::Tag::makeString(legacyEffectIdToName(
                        static_cast<std::int32_t>(legacyId->asNumber()))));
    } else if (legacyId->isString()) {
      eff.put("id",
              nbt::Tag::makeString(ensureNamespaced(legacyId->asStringView())));
    }
    eff.erase("Id");
  } else if (const nbt::Tag *idTag = eff.get("id"); idTag && idTag->isString()) {
    eff.put("id", nbt::Tag::makeString(ensureNamespaced(idTag->asStringView())));
  }
  auto renameInt = [&](std::string_view from, std::string_view to,
                       bool asByte) {
    if (const nbt::Tag *v = eff.get(from)) {
      if (v->isInteger()) {
        const std::int64_t num = v->asNumber();
        eff.erase(from);
        if (!eff.contains(to)) {
          eff.put(std::string(to),
                  asByte ? nbt::Tag::makeByte(static_cast<std::int8_t>(num))
                         : nbt::Tag::makeInt(static_cast<std::int32_t>(num)));
        }
      }
    }
  };
  renameInt("Amplifier", "amplifier", true);
  renameInt("Duration", "duration", false);
  renameInt("Ambient", "ambient", true);
  renameInt("ShowParticles", "show_particles", true);
  renameInt("ShowIcon", "show_icon", true);
  if (eff.contains("HiddenEffect")) {
    nbt::Tag hidden = *eff.get("HiddenEffect");
    eff.erase("HiddenEffect");
    normalizeEffectCompound(hidden);
    eff.put("hidden_effect", std::move(hidden));
  }
}

void normalizeEffectList(nbt::Tag &listTag) {
  if (!listTag.isList())
    return;
  for (auto &el : listTag.asList())
    normalizeEffectCompound(el);
}

std::string legacyEnchantIdToName(std::int32_t id) {
  switch (id) {
  case 0:
    return "minecraft:protection";
  case 1:
    return "minecraft:fire_protection";
  case 2:
    return "minecraft:feather_falling";
  case 3:
    return "minecraft:blast_protection";
  case 4:
    return "minecraft:projectile_protection";
  case 5:
    return "minecraft:respiration";
  case 6:
    return "minecraft:aqua_affinity";
  case 7:
    return "minecraft:thorns";
  case 8:
    return "minecraft:depth_strider";
  case 9:
    return "minecraft:frost_walker";
  case 10:
    return "minecraft:binding_curse";
  case 16:
    return "minecraft:sharpness";
  case 17:
    return "minecraft:smite";
  case 18:
    return "minecraft:bane_of_arthropods";
  case 19:
    return "minecraft:knockback";
  case 20:
    return "minecraft:fire_aspect";
  case 21:
    return "minecraft:looting";
  case 22:
    return "minecraft:sweeping_edge";
  case 32:
    return "minecraft:efficiency";
  case 33:
    return "minecraft:silk_touch";
  case 34:
    return "minecraft:unbreaking";
  case 35:
    return "minecraft:fortune";
  case 48:
    return "minecraft:power";
  case 49:
    return "minecraft:punch";
  case 50:
    return "minecraft:flame";
  case 51:
    return "minecraft:infinity";
  case 61:
    return "minecraft:luck_of_the_sea";
  case 62:
    return "minecraft:lure";
  case 65:
    return "minecraft:loyalty";
  case 66:
    return "minecraft:impaling";
  case 67:
    return "minecraft:riptide";
  case 68:
    return "minecraft:channeling";
  case 70:
    return "minecraft:mending";
  case 71:
    return "minecraft:vanishing_curse";
  default:
    return "minecraft:unbreaking";
  }
}

nbt::Tag convertLegacyEnchantListToMap(const nbt::Tag &listTag) {
  nbt::Tag levels = nbt::Tag::makeCompound();
  if (!listTag.isList())
    return levels;
  for (const auto &entry : listTag.asList()) {
    if (!entry.isCompound())
      continue;
    std::string enchId;
    if (const nbt::Tag *idTag = entry.get("id")) {
      if (idTag->isString())
        enchId = ensureNamespaced(idTag->asStringView());
      else if (idTag->isInteger())
        enchId = legacyEnchantIdToName(static_cast<std::int32_t>(idTag->asNumber()));
    }
    const nbt::Tag *lvlTag = entry.get("lvl");
    if (!enchId.empty() && lvlTag && lvlTag->isInteger()) {
      levels.put(enchId,
                 nbt::Tag::makeInt(static_cast<std::int32_t>(lvlTag->asNumber())));
    }
  }
  return levels;
}

std::string legacyPotionDamageToName(std::int32_t dmg) {
  // Mirrors net.minecraft.util.datafix.fixes.ItemPotionFix (1.8 damage -> 1.9 Potion tag).
  switch (dmg & 0x7F) {
  case 0:
    return "minecraft:water";
  case 16:
    return "minecraft:awkward";
  case 32:
    return "minecraft:thick";
  case 64:
    return "minecraft:mundane";
  default:
    break;
  }
  const int effectBits = dmg & 0x0F;
  const bool extended = (dmg & 0x40) != 0;
  const bool strong = (dmg & 0x20) != 0;
  std::string base;
  switch (effectBits) {
  case 1:
    base = "regeneration";
    break;
  case 2:
    base = "swiftness";
    break;
  case 3:
    base = "fire_resistance";
    break;
  case 4:
    base = "poison";
    break;
  case 5:
    base = "healing";
    break;
  case 6:
    base = "night_vision";
    break;
  case 8:
    base = "weakness";
    break;
  case 9:
    base = "strength";
    break;
  case 10:
    base = "slowness";
    break;
  case 11:
    base = "leaping";
    break;
  case 12:
    base = "harming";
    break;
  case 13:
    base = "water_breathing";
    break;
  case 14:
    base = "invisibility";
    break;
  default:
    return "minecraft:water";
  }
  if (strong)
    return "minecraft:strong_" + base;
  if (extended)
    return "minecraft:long_" + base;
  return "minecraft:" + base;
}

std::string normalizeBlockEntityId(std::string_view id) {
  if (id == "Chest")
    return "minecraft:chest";
  if (id == "Furnace")
    return "minecraft:furnace";
  if (id == "Trap")
    return "minecraft:dispenser";
  if (id == "Dropper")
    return "minecraft:dropper";
  if (id == "Hopper")
    return "minecraft:hopper";
  if (id == "Cauldron")
    return "minecraft:brewing_stand";
  if (id == "Beacon")
    return "minecraft:beacon";
  if (id == "Sign")
    return "minecraft:oak_sign";
  if (id == "MobSpawner")
    return "minecraft:mob_spawner";
  if (id == "Music")
    return "minecraft:noteblock";
  if (id == "Piston")
    return "minecraft:piston";
  if (id == "EnchantTable")
    return "minecraft:enchanting_table";
  if (id == "EndPortal")
    return "minecraft:end_portal";
  if (id == "Control")
    return "minecraft:command_block";
  if (id == "Skull")
    return "minecraft:skull";
  if (id == "Banner")
    return "minecraft:banner";
  if (id == "Structure")
    return "minecraft:structure_block";
  return ensureNamespaced(toLowerAscii(id));
}

std::string legacyBlockIdToName(std::uint16_t id, std::uint8_t data) {
  switch (id) {
  case 0:
    return "minecraft:air";
  case 1:
    switch (data) {
    case 1:
      return "minecraft:granite";
    case 2:
      return "minecraft:polished_granite";
    case 3:
      return "minecraft:diorite";
    case 4:
      return "minecraft:polished_diorite";
    case 5:
      return "minecraft:andesite";
    case 6:
      return "minecraft:polished_andesite";
    default:
      return "minecraft:stone";
    }
  case 2:
    return "minecraft:grass_block";
  case 3:
    return data == 1 ? "minecraft:coarse_dirt"
                     : (data == 2 ? "minecraft:podzol" : "minecraft:dirt");
  case 4:
    return "minecraft:cobblestone";
  case 5:
    return "minecraft:oak_planks";
  case 7:
    return "minecraft:bedrock";
  case 8:
  case 9:
    return "minecraft:water";
  case 10:
  case 11:
    return "minecraft:lava";
  case 12:
    return data == 1 ? "minecraft:red_sand" : "minecraft:sand";
  case 13:
    return "minecraft:gravel";
  case 14:
    return "minecraft:gold_ore";
  case 15:
    return "minecraft:iron_ore";
  case 16:
    return "minecraft:coal_ore";
  case 17:
    return "minecraft:oak_log";
  case 18:
    return "minecraft:oak_leaves";
  case 20:
    return "minecraft:glass";
  case 24:
    return "minecraft:sandstone";
  case 35:
    return "minecraft:white_wool";
  case 43:
  case 44:
    return "minecraft:smooth_stone_slab";
  case 45:
    return "minecraft:bricks";
  case 46:
    return "minecraft:tnt";
  case 48:
    return "minecraft:mossy_cobblestone";
  case 49:
    return "minecraft:obsidian";
  case 54:
    return "minecraft:chest";
  case 55:
    return "minecraft:redstone_wire";
  case 56:
    return "minecraft:diamond_ore";
  case 57:
    return "minecraft:diamond_block";
  case 58:
    return "minecraft:crafting_table";
  case 61:
  case 62:
    return "minecraft:furnace";
  case 69:
    return "minecraft:lever";
  case 73:
  case 74:
    return "minecraft:redstone_ore";
  case 75:
  case 76:
    return "minecraft:redstone_torch";
  case 79:
    return "minecraft:ice";
  case 80:
    return "minecraft:snow_block";
  case 82:
    return "minecraft:clay";
  case 87:
    return "minecraft:netherrack";
  case 88:
    return "minecraft:soul_sand";
  case 89:
    return "minecraft:glowstone";
  case 98:
    return "minecraft:stone_bricks";
  case 112:
    return "minecraft:nether_bricks";
  case 121:
    return "minecraft:end_stone";
  case 133:
    return "minecraft:emerald_block";
  case 152:
    return "minecraft:redstone_block";
  case 154:
    return "minecraft:hopper";
  case 155:
    return "minecraft:quartz_block";
  default:
    return "minecraft:stone";
  }
}

std::string legacyBiomeIdToName(std::int32_t id) {
  switch (id) {
  case 0:
    return "minecraft:ocean";
  case 1:
    return "minecraft:plains";
  case 2:
    return "minecraft:desert";
  case 3:
    return "minecraft:windswept_hills";
  case 4:
    return "minecraft:forest";
  case 5:
    return "minecraft:taiga";
  case 6:
    return "minecraft:swamp";
  case 7:
    return "minecraft:river";
  case 8:
    return "minecraft:nether_wastes";
  case 9:
    return "minecraft:the_end";
  case 10:
    return "minecraft:frozen_ocean";
  case 11:
    return "minecraft:frozen_river";
  case 12:
    return "minecraft:snowy_plains";
  case 14:
    return "minecraft:mushroom_fields";
  case 16:
    return "minecraft:beach";
  case 17:
    return "minecraft:desert";
  case 18:
    return "minecraft:forest";
  case 21:
    return "minecraft:jungle";
  case 23:
    return "minecraft:sparse_jungle";
  case 24:
    return "minecraft:deep_ocean";
  case 27:
    return "minecraft:birch_forest";
  case 29:
    return "minecraft:dark_forest";
  case 30:
    return "minecraft:snowy_taiga";
  case 32:
    return "minecraft:old_growth_pine_taiga";
  case 35:
    return "minecraft:savanna";
  case 37:
    return "minecraft:badlands";
  case 129:
    return "minecraft:sunflower_plains";
  case 132:
    return "minecraft:flower_forest";
  case 140:
    return "minecraft:ice_spikes";
  case 168:
    return "minecraft:bamboo_jungle";
  case 170:
    return "minecraft:soul_sand_valley";
  case 171:
    return "minecraft:crimson_forest";
  case 172:
    return "minecraft:warped_forest";
  case 173:
    return "minecraft:basalt_deltas";
  default:
    return "minecraft:plains";
  }
}

int minBitsForPalette(std::size_t paletteSize, int minBits) noexcept {
  if (paletteSize <= 1)
    return 0;
  int bits = 1;
  while ((std::size_t{1} << bits) < paletteSize)
    ++bits;
  return std::max(bits, minBits);
}

std::vector<std::int32_t> unpackSpanning(const std::vector<std::int64_t> &longs,
                                         std::size_t count, int bits) {
  std::vector<std::int32_t> out(count, 0);
  if (bits <= 0 || longs.empty())
    return out;
  const std::uint64_t mask =
      bits >= 64 ? ~std::uint64_t{0} : ((std::uint64_t{1} << bits) - 1U);
  for (std::size_t i = 0; i < count; ++i) {
    const std::size_t bitIndex = i * static_cast<std::size_t>(bits);
    const std::size_t wordIndex = bitIndex / 64;
    const std::size_t endBitIndex = bitIndex + static_cast<std::size_t>(bits);
    const std::size_t endWordIndex = (endBitIndex - 1) / 64;
    const unsigned int startOffset = static_cast<unsigned int>(bitIndex % 64);
    if (wordIndex >= longs.size())
      break;
    std::uint64_t value =
        static_cast<std::uint64_t>(longs[wordIndex]) >> startOffset;
    if (endWordIndex != wordIndex && endWordIndex < longs.size()) {
      value |= static_cast<std::uint64_t>(longs[endWordIndex])
               << (64U - startOffset);
    }
    out[i] = static_cast<std::int32_t>(value & mask);
  }
  return out;
}

std::vector<std::int64_t> packNonSpanning(const std::vector<std::int32_t> &vals,
                                          int bits) {
  if (bits <= 0 || vals.empty())
    return {};
  const std::size_t perLong = static_cast<std::size_t>(64 / bits);
  const std::size_t numLongs = (vals.size() + perLong - 1) / perLong;
  std::vector<std::int64_t> out(numLongs, 0);
  const std::uint64_t mask = (std::uint64_t{1} << bits) - 1U;
  for (std::size_t i = 0; i < vals.size(); ++i) {
    const std::size_t wordIndex = i / perLong;
    const unsigned int bitOffset =
        static_cast<unsigned int>((i % perLong) * static_cast<std::size_t>(bits));
    const std::uint64_t bitsVal =
        static_cast<std::uint64_t>(vals[i]) & mask;
    out[wordIndex] = static_cast<std::int64_t>(
        static_cast<std::uint64_t>(out[wordIndex]) | (bitsVal << bitOffset));
  }
  return out;
}

nbt::Tag &chunkContainer(nbt::Tag &root) {
  if (nbt::Tag *lvl = root.get("Level"); lvl && lvl->isCompound())
    return *lvl;
  return root;
}

std::string normalizeLegacyStatus(std::string_view raw) {
  std::string s = toLowerAscii(raw);
  if (s.rfind("minecraft:", 0) == 0)
    s.erase(0, 10);
  if (s.empty())
    return "minecraft:empty";
  if (s == "postprocessed" || s == "fullchunk" || s == "full")
    return "minecraft:full";
  if (s == "mobs_spawned" || s == "spawn" || s == "heightmaps")
    return "minecraft:spawn";
  if (s == "lighted" || s == "light")
    return "minecraft:light";
  if (s == "decorated" || s == "features")
    return "minecraft:features";
  if (s == "carved" || s == "liquid_carved" || s == "liquid_carvers" ||
      s == "carvers") {
    return "minecraft:carvers";
  }
  if (s == "base" || s == "surface")
    return "minecraft:surface";
  if (s == "biomes" || s == "noise" || s == "structure_starts" ||
      s == "structure_references" || s == "initialize_light" || s == "empty") {
    return "minecraft:" + s;
  }
  return "minecraft:" + s;
}

void upgradeItemList(nbt::Tag &listTag, const FixContext &ctx) {
  if (!listTag.isList() || !ctx.fixer)
    return;
  for (auto &el : listTag.asList()) {
    if (el.isCompound()) {
      ctx.fixer->upgradeWithVersion(FixDomain::ItemStack, el, ctx.sourceVersion,
                                    ctx.targetVersion, false);
    }
  }
}

void upgradeItemFieldIfPresent(nbt::Tag &compound, std::string_view key,
                               const FixContext &ctx) {
  if (!ctx.fixer)
    return;
  if (nbt::Tag *item = compound.get(key); item && item->isCompound()) {
    ctx.fixer->upgradeWithVersion(FixDomain::ItemStack, *item,
                                  ctx.sourceVersion, ctx.targetVersion, false);
  }
}

void upgradeItemListFieldIfPresent(nbt::Tag &compound, std::string_view key,
                                   const FixContext &ctx) {
  if (nbt::Tag *list = compound.get(key); list && list->isList())
    upgradeItemList(*list, ctx);
}

// ---------- ItemStack Fixes ----------

void fixItemPotionDamageV102(nbt::Tag &item, const FixContext &) {
  if (!item.isCompound())
    return;
  if (const nbt::Tag *idTag = item.get("id"); idTag && idTag->isString())
    item.put("id", nbt::Tag::makeString(ensureNamespaced(idTag->asStringView())));
  const nbt::Tag *idTag = item.get("id");
  if (!idTag || !idTag->isString() || idTag->asStringView() != "minecraft:potion")
    return;
  const nbt::Tag *dmgTag = item.get("Damage");
  if (!dmgTag || !dmgTag->isInteger())
    return;
  const std::int32_t dmg = static_cast<std::int32_t>(dmgTag->asNumber());
  item.erase("Damage");
  if ((dmg & 0x4000) != 0)
    item.put("id", nbt::Tag::makeString("minecraft:splash_potion"));
  nbt::Tag tagComp = item.get("tag") && item.get("tag")->isCompound()
                         ? *item.get("tag")
                         : nbt::Tag::makeCompound();
  if (!tagComp.contains("Potion"))
    tagComp.put("Potion", nbt::Tag::makeString(legacyPotionDamageToName(dmg)));
  item.put("tag", std::move(tagComp));
}

void fixItemCustomNameJsonV1458(nbt::Tag &item, const FixContext &) {
  if (!item.isCompound())
    return;
  nbt::Tag *tag = item.get("tag");
  if (!tag || !tag->isCompound())
    return;
  nbt::Tag *display = tag->get("display");
  if (!display || !display->isCompound())
    return;
  upgradeCustomNameField(*display, "Name", false);
}

void fixItemComponentizationV3818(nbt::Tag &item, const FixContext &ctx) {
  if (!item.isCompound())
    return;
  if (const nbt::Tag *idTag = item.get("id"); idTag && idTag->isString())
    item.put("id", nbt::Tag::makeString(ensureNamespaced(idTag->asStringView())));

  // Legacy pre-1.20.5 Count byte -> 1.20.5+ count int32
  if (const nbt::Tag *legacyCount = item.get("Count");
      legacyCount && legacyCount->isInteger()) {
    const std::int32_t countVal =
        static_cast<std::int32_t>(legacyCount->asNumber());
    item.erase("Count");
    if (!item.contains("count"))
      item.put("count", nbt::Tag::makeInt(countVal));
  }

  // Extract top-level pre-1.13 Damage if still present outside `tag`
  std::optional<std::int32_t> topLevelDamage;
  if (const nbt::Tag *dmg = item.get("Damage"); dmg && dmg->isInteger()) {
    topLevelDamage = static_cast<std::int32_t>(dmg->asNumber());
    item.erase("Damage");
  }

  nbt::Tag components =
      item.get("components") && item.get("components")->isCompound()
          ? *item.get("components")
          : nbt::Tag::makeCompound();

  if (topLevelDamage && *topLevelDamage != 0 &&
      !components.contains("minecraft:damage")) {
    components.put("minecraft:damage", nbt::Tag::makeInt(*topLevelDamage));
  }

  if (nbt::Tag *tagPtr = item.get("tag"); tagPtr && tagPtr->isCompound()) {
    nbt::Tag tag = std::move(*tagPtr);
    item.erase("tag");

    if (const nbt::Tag *dmg = tag.get("Damage"); dmg && dmg->isInteger()) {
      components.put("minecraft:damage",
                     nbt::Tag::makeInt(static_cast<std::int32_t>(dmg->asNumber())));
      tag.erase("Damage");
    }
    if (const nbt::Tag *rc = tag.get("RepairCost"); rc && rc->isInteger()) {
      components.put("minecraft:repair_cost",
                     nbt::Tag::makeInt(static_cast<std::int32_t>(rc->asNumber())));
      tag.erase("RepairCost");
    }
    if (const nbt::Tag *unb = tag.get("Unbreakable")) {
      if (unb->isInteger() && unb->asNumber() != 0)
        components.put("minecraft:unbreakable", nbt::Tag::makeCompound());
      tag.erase("Unbreakable");
    }
    if (const nbt::Tag *ench = tag.get("Enchantments")) {
      if (ench->isList() && !ench->asList().empty()) {
        components.put("minecraft:enchantments",
                       convertLegacyEnchantListToMap(*ench));
      }
      tag.erase("Enchantments");
    }
    if (const nbt::Tag *ench = tag.get("ench")) {
      if (ench->isList() && !ench->asList().empty() &&
          !components.contains("minecraft:enchantments")) {
        components.put("minecraft:enchantments",
                       convertLegacyEnchantListToMap(*ench));
      }
      tag.erase("ench");
    }
    if (const nbt::Tag *se = tag.get("StoredEnchantments")) {
      if (se->isList() && !se->asList().empty()) {
        components.put("minecraft:stored_enchantments",
                       convertLegacyEnchantListToMap(*se));
      }
      tag.erase("StoredEnchantments");
    }

    if (nbt::Tag *displayPtr = tag.get("display");
        displayPtr && displayPtr->isCompound()) {
      nbt::Tag display = std::move(*displayPtr);
      tag.erase("display");
      if (const nbt::Tag *name = display.get("Name");
          name && (name->isString() || name->isCompound())) {
        components.put("minecraft:custom_name", *name);
        display.erase("Name");
      }
      if (const nbt::Tag *locName = display.get("LocName");
          locName && (locName->isString() || locName->isCompound())) {
        components.put("minecraft:item_name", *locName);
        display.erase("LocName");
      }
      if (const nbt::Tag *color = display.get("color");
          color && color->isInteger()) {
        components.put(
            "minecraft:dyed_color",
            nbt::Tag::makeInt(static_cast<std::int32_t>(color->asNumber())));
        display.erase("color");
      }
      if (const nbt::Tag *lore = display.get("Lore"); lore && lore->isList()) {
        components.put("minecraft:lore", *lore);
        display.erase("Lore");
      }
      if (!display.asCompound().empty())
        tag.put("display", std::move(display));
    }

    // Potion fields inside `tag`
    const nbt::Tag *pot = tag.get("Potion");
    const nbt::Tag *customColor = tag.get("CustomPotionColor");
    const nbt::Tag *customEffs = tag.get("CustomPotionEffects");
    const nbt::Tag *customEffsLower = tag.get("custom_potion_effects");
    const nbt::Tag *customName = tag.get("CustomPotionName");
    if (pot || customColor || customEffs || customEffsLower || customName) {
      nbt::Tag potionContents = nbt::Tag::makeCompound();
      if (pot && pot->isString()) {
        potionContents.put("potion",
                           nbt::Tag::makeString(ensureNamespaced(pot->asStringView())));
      }
      if (customColor && customColor->isInteger()) {
        potionContents.put(
            "custom_color",
            nbt::Tag::makeInt(static_cast<std::int32_t>(customColor->asNumber())));
      }
      const nbt::Tag *effSrc = customEffs ? customEffs : customEffsLower;
      if (effSrc && effSrc->isList()) {
        nbt::Tag effCopy = *effSrc;
        normalizeEffectList(effCopy);
        potionContents.put("custom_effects", std::move(effCopy));
      }
      if (customName && customName->isString())
        potionContents.put("custom_name", *customName);
      tag.erase("Potion");
      tag.erase("CustomPotionColor");
      tag.erase("CustomPotionEffects");
      tag.erase("custom_potion_effects");
      tag.erase("CustomPotionName");
      if (!potionContents.asCompound().empty())
        components.put("minecraft:potion_contents", std::move(potionContents));
    }

    if (const nbt::Tag *trim = tag.get("Trim"); trim && trim->isCompound()) {
      components.put("minecraft:trim", *trim);
      tag.erase("Trim");
    }
    if (nbt::Tag *proj = tag.get("ChargedProjectiles");
        proj && proj->isList()) {
      nbt::Tag projCopy = std::move(*proj);
      tag.erase("ChargedProjectiles");
      upgradeItemList(projCopy, ctx);
      components.put("minecraft:charged_projectiles", std::move(projCopy));
    }
    if (nbt::Tag *items = tag.get("Items"); items && items->isList()) {
      const nbt::Tag *itemIdTag = item.get("id");
      const std::string_view itemId =
          itemIdTag && itemIdTag->isString() ? itemIdTag->asStringView()
                                             : std::string_view{};
      if (itemId == "minecraft:bundle") {
        nbt::Tag bundleItems = std::move(*items);
        tag.erase("Items");
        upgradeItemList(bundleItems, ctx);
        components.put("minecraft:bundle_contents", std::move(bundleItems));
      }
    }
    if (nbt::Tag *beTag = tag.get("BlockEntityTag");
        beTag && beTag->isCompound()) {
      nbt::Tag beCopy = std::move(*beTag);
      tag.erase("BlockEntityTag");
      if (ctx.fixer) {
        ctx.fixer->upgradeWithVersion(FixDomain::BlockEntity, beCopy,
                                      ctx.sourceVersion, ctx.targetVersion,
                                      false);
      }
      components.put("minecraft:block_entity_data", std::move(beCopy));
    }
    if (nbt::Tag *entTag = tag.get("EntityTag");
        entTag && entTag->isCompound()) {
      nbt::Tag entCopy = std::move(*entTag);
      tag.erase("EntityTag");
      if (ctx.fixer) {
        ctx.fixer->upgradeWithVersion(FixDomain::Entity, entCopy,
                                      ctx.sourceVersion, ctx.targetVersion,
                                      false);
      }
      components.put("minecraft:entity_data", std::move(entCopy));
    }
    if (const nbt::Tag *bsTag = tag.get("BlockStateTag");
        bsTag && bsTag->isCompound()) {
      components.put("minecraft:block_state", *bsTag);
      tag.erase("BlockStateTag");
    }
    if (const nbt::Tag *mapTag = tag.get("map");
        mapTag && mapTag->isInteger()) {
      components.put(
          "minecraft:map_id",
          nbt::Tag::makeInt(static_cast<std::int32_t>(mapTag->asNumber())));
      tag.erase("map");
    }
    tag.erase("HideFlags");

    if (!tag.asCompound().empty() && !components.contains("minecraft:custom_data"))
      components.put("minecraft:custom_data", std::move(tag));
  }

  // Ensure nested component item lists are also upgraded if present.
  upgradeItemListFieldIfPresent(components, "minecraft:bundle_contents", ctx);
  upgradeItemListFieldIfPresent(components, "minecraft:charged_projectiles", ctx);
  if (nbt::Tag *cont = components.get("minecraft:container");
      cont && cont->isList()) {
    for (auto &slot : cont->asList())
      upgradeItemFieldIfPresent(slot, "item", ctx);
  }

  if (!components.asCompound().empty())
    item.put("components", std::move(components));
}

void fixItemLockAndTextV4290(nbt::Tag &item, const FixContext &) {
  if (!item.isCompound())
    return;
  nbt::Tag *comps = item.get("components");
  if (!comps || !comps->isCompound())
    return;
  if (const nbt::Tag *lockTag = comps->get("minecraft:lock");
      lockTag && lockTag->isString()) {
    const std::string key = lockTag->asString();
    comps->erase("minecraft:lock");
    if (!key.empty())
      comps->put("minecraft:lock", buildLockPredicateCompound(key));
  }
  upgradeCustomNameField(*comps, "minecraft:custom_name", true);
  upgradeCustomNameField(*comps, "minecraft:item_name", true);
}

// ---------- BlockEntity Fixes ----------

void fixBlockEntityCustomNameJsonV1458(nbt::Tag &be, const FixContext &) {
  if (!be.isCompound())
    return;
  if (const nbt::Tag *idTag = be.get("id"); idTag && idTag->isString())
    be.put("id", nbt::Tag::makeString(normalizeBlockEntityId(idTag->asStringView())));
  upgradeCustomNameField(be, "CustomName", false);
}

void fixBlockEntityUuidV2514(nbt::Tag &be, const FixContext &) {
  if (!be.isCompound())
    return;
  upgradeUuidMostLeastPair(be, "UUIDMost", "UUIDLeast", "UUID");
  upgradeStringUuidKey(be, "OwnerUUID", "OwnerUUID");
  if (nbt::Tag *target = be.get("Target"); target && target->isCompound()) {
    if (target->contains("L") && target->contains("M")) {
      upgradeUuidMostLeastPair(*target, "M", "L", "UUID");
      if (const nbt::Tag *arr = target->get("UUID"))
        be.put("Target", *arr);
    }
  }
}

void fixBlockEntityItemsV3818(nbt::Tag &be, const FixContext &ctx) {
  upgradeItemListFieldIfPresent(be, "Items", ctx);
  upgradeItemListFieldIfPresent(be, "Inventory", ctx);
  upgradeItemFieldIfPresent(be, "Book", ctx);
  upgradeItemFieldIfPresent(be, "RecordItem", ctx);
  upgradeItemFieldIfPresent(be, "item", ctx);
  upgradeItemFieldIfPresent(be, "Item", ctx);
  if (nbt::Tag *bees = be.get("Bees"); bees && bees->isList() && ctx.fixer) {
    nbt::Tag outBees = std::move(*bees);
    be.erase("Bees");
    for (auto &bee : outBees.asList()) {
      if (!bee.isCompound())
        continue;
      if (nbt::Tag *ed = bee.get("EntityData"); ed && ed->isCompound()) {
        nbt::Tag moved = std::move(*ed);
        bee.erase("EntityData");
        ctx.fixer->upgradeWithVersion(FixDomain::Entity, moved,
                                      ctx.sourceVersion, ctx.targetVersion,
                                      false);
        bee.put("entity_data", std::move(moved));
      } else if (nbt::Tag *ed2 = bee.get("entity_data");
                 ed2 && ed2->isCompound()) {
        ctx.fixer->upgradeWithVersion(FixDomain::Entity, *ed2,
                                      ctx.sourceVersion, ctx.targetVersion,
                                      false);
      }
    }
    be.put("bees", std::move(outBees));
  }
}

void fixBlockEntityLockV4068(nbt::Tag &be, const FixContext &) {
  if (!be.isCompound())
    return;
  if (const nbt::Tag *legacyLock = be.get("Lock");
      legacyLock && legacyLock->isString()) {
    const std::string key = legacyLock->asString();
    be.erase("Lock");
    if (!key.empty())
      be.put("lock", buildLockPredicateCompound(key));
  }
}

void fixBlockEntityCustomNameComponentV4290(nbt::Tag &be, const FixContext &ctx) {
  if (!be.isCompound())
    return;
  if (const nbt::Tag *idTag = be.get("id"); idTag && idTag->isString())
    be.put("id", nbt::Tag::makeString(normalizeBlockEntityId(idTag->asStringView())));
  fixBlockEntityUuidV2514(be, ctx);
  upgradeCustomNameField(be, "CustomName", true);
}

// ---------- Entity Fixes ----------

void fixEntityCustomNameJsonV1458(nbt::Tag &ent, const FixContext &) {
  if (!ent.isCompound())
    return;
  if (const nbt::Tag *idTag = ent.get("id"); idTag && idTag->isString())
    ent.put("id", nbt::Tag::makeString(ensureNamespaced(idTag->asStringView())));
  const nbt::Tag *idTag = ent.get("id");
  if (idTag && idTag->isString() &&
      idTag->asStringView() == "minecraft:commandblock_minecart") {
    return;
  }
  upgradeCustomNameField(ent, "CustomName", false);
}

void fixEntityUuidV2514(nbt::Tag &ent, const FixContext &) {
  if (!ent.isCompound())
    return;
  upgradeUuidMostLeastPair(ent, "UUIDMost", "UUIDLeast", "UUID");
  upgradeStringUuidKey(ent, "UUID", "UUID");
  upgradeUuidMostLeastPair(ent, "OwnerUUIDMost", "OwnerUUIDLeast", "Owner");
  upgradeStringUuidKey(ent, "OwnerUUID", "Owner");
  upgradeUuidMostLeastPair(ent, "ThrowerMost", "ThrowerLeast", "Thrower");
  upgradeUuidMostLeastPair(ent, "TargetMost", "TargetLeast", "Target");
  if (nbt::Tag *leash = ent.get("Leash"); leash && leash->isCompound())
    upgradeUuidMostLeastPair(*leash, "UUIDMost", "UUIDLeast", "UUID");
}

void fixEntityActiveEffectsV3567(nbt::Tag &ent, const FixContext &) {
  if (!ent.isCompound())
    return;
  if (nbt::Tag *effs = ent.get("ActiveEffects"); effs && effs->isList()) {
    nbt::Tag moved = std::move(*effs);
    ent.erase("ActiveEffects");
    normalizeEffectList(moved);
    ent.put("active_effects", std::move(moved));
  } else if (nbt::Tag *active = ent.get("active_effects");
             active && active->isList()) {
    normalizeEffectList(*active);
  }
}

void fixEntityPotionAndItemsV3818(nbt::Tag &ent, const FixContext &ctx) {
  if (!ent.isCompound())
    return;
  const nbt::Tag *idTag = ent.get("id");
  const std::string_view id =
      idTag && idTag->isString() ? ensureNamespaced(idTag->asStringView())
                                 : std::string_view{};
  if (idTag && idTag->isString())
    ent.put("id", nbt::Tag::makeString(ensureNamespaced(idTag->asStringView())));

  // AreaEffectCloudPotionFix (v3818_6)
  if (id == "minecraft:area_effect_cloud" || ent.contains("Potion") ||
      ent.contains("effects") || ent.contains("CustomPotionEffects")) {
    const nbt::Tag *color = ent.get("Color");
    const nbt::Tag *effects = ent.get("effects");
    const nbt::Tag *customEffects = ent.get("CustomPotionEffects");
    const nbt::Tag *potion = ent.get("Potion");
    if (id == "minecraft:area_effect_cloud" &&
        (color || effects || customEffects || potion)) {
      nbt::Tag potionContents =
          ent.get("potion_contents") && ent.get("potion_contents")->isCompound()
              ? *ent.get("potion_contents")
              : nbt::Tag::makeCompound();
      if (color && color->isInteger()) {
        potionContents.put(
            "custom_color",
            nbt::Tag::makeInt(static_cast<std::int32_t>(color->asNumber())));
      }
      if (const nbt::Tag *effSrc = effects ? effects : customEffects;
          effSrc && effSrc->isList()) {
        nbt::Tag effCopy = *effSrc;
        normalizeEffectList(effCopy);
        potionContents.put("custom_effects", std::move(effCopy));
      }
      if (potion && potion->isString()) {
        potionContents.put(
            "potion",
            nbt::Tag::makeString(ensureNamespaced(potion->asStringView())));
      }
      ent.erase("Color");
      ent.erase("effects");
      ent.erase("CustomPotionEffects");
      ent.erase("Potion");
      if (!potionContents.asCompound().empty())
        ent.put("potion_contents", std::move(potionContents));
    }
  }

  // Legacy Arrow potion fields -> item.components["minecraft:potion_contents"]
  if (id == "minecraft:arrow" &&
      (ent.contains("Potion") || ent.contains("custom_potion_effects") ||
       ent.contains("CustomPotionEffects") || ent.contains("Color"))) {
    nbt::Tag itemTag = ent.get("item") && ent.get("item")->isCompound()
                           ? *ent.get("item")
                           : nbt::Tag::makeCompound();
    if (!itemTag.contains("id"))
      itemTag.put("id", nbt::Tag::makeString("minecraft:tipped_arrow"));
    if (!itemTag.contains("count"))
      itemTag.put("count", nbt::Tag::makeInt(1));
    nbt::Tag comps = itemTag.get("components") && itemTag.get("components")->isCompound()
                         ? *itemTag.get("components")
                         : nbt::Tag::makeCompound();
    nbt::Tag pc = nbt::Tag::makeCompound();
    if (const nbt::Tag *p = ent.get("Potion"); p && p->isString())
      pc.put("potion", nbt::Tag::makeString(ensureNamespaced(p->asStringView())));
    if (const nbt::Tag *c = ent.get("Color"); c && c->isInteger())
      pc.put("custom_color", nbt::Tag::makeInt(static_cast<std::int32_t>(c->asNumber())));
    const nbt::Tag *ce = ent.get("custom_potion_effects");
    if (!ce)
      ce = ent.get("CustomPotionEffects");
    if (ce && ce->isList()) {
      nbt::Tag effCopy = *ce;
      normalizeEffectList(effCopy);
      pc.put("custom_effects", std::move(effCopy));
    }
    ent.erase("Potion");
    ent.erase("Color");
    ent.erase("custom_potion_effects");
    ent.erase("CustomPotionEffects");
    if (!pc.asCompound().empty())
      comps.put("minecraft:potion_contents", std::move(pc));
    if (!comps.asCompound().empty())
      itemTag.put("components", std::move(comps));
    ent.put("item", std::move(itemTag));
  }

  upgradeItemFieldIfPresent(ent, "Item", ctx);
  upgradeItemFieldIfPresent(ent, "item", ctx);
  upgradeItemFieldIfPresent(ent, "SaddleItem", ctx);
  upgradeItemFieldIfPresent(ent, "DecorItem", ctx);
  upgradeItemListFieldIfPresent(ent, "Inventory", ctx);
  upgradeItemListFieldIfPresent(ent, "Items", ctx);
  upgradeItemListFieldIfPresent(ent, "HandItems", ctx);
  upgradeItemListFieldIfPresent(ent, "ArmorItems", ctx);
  upgradeItemListFieldIfPresent(ent, "EnderItems", ctx);
  if (nbt::Tag *eq = ent.get("equipment"); eq && eq->isCompound()) {
    for (std::string_view slot :
         {"mainhand", "offhand", "head", "chest", "legs", "feet", "body",
          "saddle"}) {
      upgradeItemFieldIfPresent(*eq, slot, ctx);
    }
  }
  if (nbt::Tag *passengers = ent.get("Passengers");
      passengers && passengers->isList() && ctx.fixer) {
    for (auto &p : passengers->asList()) {
      if (p.isCompound()) {
        ctx.fixer->upgradeWithVersion(FixDomain::Entity, p, ctx.sourceVersion,
                                      ctx.targetVersion, false);
      }
    }
  }
}

void fixEntityEquipmentCustomNameAndPotionSplitV4306(nbt::Tag &ent,
                                                      const FixContext &ctx) {
  if (!ent.isCompound())
    return;
  fixEntityUuidV2514(ent, ctx);
  const nbt::Tag *idTag = ent.get("id");
  const std::string idStr =
      idTag && idTag->isString() ? ensureNamespaced(idTag->asStringView())
                                 : std::string{};
  if (!idStr.empty())
    ent.put("id", nbt::Tag::makeString(idStr));
  if (idStr != "minecraft:commandblock_minecart")
    upgradeCustomNameField(ent, "CustomName", true);

  // Merge HandItems / ArmorItems into 1.21.5+ equipment compound if equipment missing.
  if (!ent.contains("equipment") &&
      (ent.contains("HandItems") || ent.contains("ArmorItems"))) {
    nbt::Tag eq = nbt::Tag::makeCompound();
    auto putIfNonEmpty = [&](std::string_view slotName, const nbt::Tag &item) {
      if (item.isCompound() && item.contains("id"))
        eq.put(std::string(slotName), item);
    };
    if (const nbt::Tag *hands = ent.get("HandItems"); hands && hands->isList()) {
      const auto &list = hands->asList();
      if (list.size() > 0)
        putIfNonEmpty("mainhand", list[0]);
      if (list.size() > 1)
        putIfNonEmpty("offhand", list[1]);
      ent.erase("HandItems");
    }
    if (const nbt::Tag *armor = ent.get("ArmorItems"); armor && armor->isList()) {
      static constexpr std::array<std::string_view, 4> kArmorSlots = {
          "feet", "legs", "chest", "head"};
      const auto &list = armor->asList();
      for (std::size_t i = 0; i < std::min(list.size(), kArmorSlots.size()); ++i)
        putIfNonEmpty(kArmorSlots[i], list[i]);
      ent.erase("ArmorItems");
    }
    if (!eq.asCompound().empty())
      ent.put("equipment", std::move(eq));
  }

  // ThrownPotionSplitFix (v4306)
  if (idStr == "minecraft:potion") {
    std::string itemId;
    if (const nbt::Tag *it = ent.get("Item"); it && it->isCompound()) {
      if (const nbt::Tag *iid = it->get("id"); iid && iid->isString())
        itemId = ensureNamespaced(iid->asStringView());
    }
    if (itemId == "minecraft:lingering_potion")
      ent.put("id", nbt::Tag::makeString("minecraft:lingering_potion"));
    else
      ent.put("id", nbt::Tag::makeString("minecraft:splash_potion"));
  }
}

// ---------- Chunk Fixes ----------

void convertLegacyNumericSectionBlocksV1451(nbt::Tag &section) {
  if (!section.isCompound())
    return;
  if (section.contains("Palette") || section.contains("block_states"))
    return;
  const nbt::Tag *blocksTag = section.get("Blocks");
  if (!blocksTag || !blocksTag->isByteArray() ||
      blocksTag->asBytes().size() != 4096) {
    return;
  }
  const auto &blocks = blocksTag->asBytes();
  const auto *dataTag = section.get("Data");
  const auto *addTag = section.get("Add");

  std::vector<nbt::Tag> palette;
  std::vector<std::int32_t> indices(4096, 0);
  auto findOrAdd = [&](const std::string &name) -> std::int32_t {
    for (std::size_t i = 0; i < palette.size(); ++i) {
      if (palette[i].get("Name")->asStringView() == name)
        return static_cast<std::int32_t>(i);
    }
    nbt::Tag entry = nbt::Tag::makeCompound();
    entry.put("Name", nbt::Tag::makeString(name));
    palette.push_back(std::move(entry));
    return static_cast<std::int32_t>(palette.size() - 1);
  };

  for (int i = 0; i < 4096; ++i) {
    // Pre-1.13 Anvil uses YZX indexing identical to 1.13+ palette indexing!
    std::uint16_t bid = static_cast<std::uint8_t>(blocks[static_cast<std::size_t>(i)]);
    if (addTag && addTag->isByteArray() &&
        addTag->asBytes().size() == 2048) {
      const std::uint8_t b =
          static_cast<std::uint8_t>(addTag->asBytes()[static_cast<std::size_t>(i / 2)]);
      const std::uint16_t nib = (i & 1) == 0 ? (b & 0x0F) : ((b >> 4) & 0x0F);
      bid |= static_cast<std::uint16_t>(nib << 8);
    }
    std::uint8_t meta = 0;
    if (dataTag && dataTag->isByteArray() &&
        dataTag->asBytes().size() == 2048) {
      const std::uint8_t b =
          static_cast<std::uint8_t>(dataTag->asBytes()[static_cast<std::size_t>(i / 2)]);
      meta = (i & 1) == 0 ? (b & 0x0F) : ((b >> 4) & 0x0F);
    }
    indices[static_cast<std::size_t>(i)] =
        findOrAdd(legacyBlockIdToName(bid, meta));
  }

  const int bits = minBitsForPalette(palette.size(), 4);
  section.put("Palette", nbt::Tag::makeList(10, std::move(palette)));
  if (bits > 0)
    section.put("BlockStates", nbt::Tag::makeLongArray(packNonSpanning(indices, bits)));
  section.erase("Blocks");
  section.erase("Data");
  section.erase("Add");
}

void fixChunkFlatteningPrepV1451(nbt::Tag &root, const FixContext &) {
  nbt::Tag &c = chunkContainer(root);
  if (nbt::Tag *secs = c.get("Sections"); secs && secs->isList()) {
    for (auto &sec : secs->asList())
      convertLegacyNumericSectionBlocksV1451(sec);
  }
}

void fixChunkHeightmapRenamingV1484(nbt::Tag &root, const FixContext &ctx) {
  nbt::Tag &c = chunkContainer(root);
  if (const nbt::Tag *legacyHm = c.get("HeightMap");
      legacyHm && legacyHm->isIntArray() && legacyHm->asInts().size() == 256 &&
      !c.contains("Heightmaps")) {
    std::vector<std::int32_t> vals(legacyHm->asInts().begin(),
                                   legacyHm->asInts().end());
    nbt::Tag hm = nbt::Tag::makeCompound();
    hm.put("WORLD_SURFACE", nbt::Tag::makeLongArray(packNonSpanning(vals, 9)));
    c.put("Heightmaps", std::move(hm));
    c.erase("HeightMap");
    (void)ctx;
  }
  nbt::Tag *hm = c.get("Heightmaps");
  if (!hm || !hm->isCompound())
    return;
  auto renameHm = [&](std::string_view from, std::string_view to) {
    if (const nbt::Tag *val = hm->get(from)) {
      if (!hm->contains(to))
        hm->put(std::string(to), *val);
      hm->erase(from);
    }
  };
  renameHm("LIQUID", "WORLD_SURFACE_WG");
  renameHm("SOLID", "OCEAN_FLOOR_WG");
  renameHm("LIGHT", "LIGHT_BLOCKING");
  renameHm("RAIN", "MOTION_BLOCKING");
}

void fixChunkStatusPre118V1911(nbt::Tag &root, const FixContext &) {
  nbt::Tag &c = chunkContainer(root);
  if (const nbt::Tag *st = c.get("Status"); st && st->isString())
    c.put("Status", nbt::Tag::makeString(normalizeLegacyStatus(st->asStringView())));
}

void fixChunkBitStoragePaddingV2529(nbt::Tag &root, const FixContext &) {
  nbt::Tag &c = chunkContainer(root);
  auto repackSections = [&](std::string_view listKey) {
    nbt::Tag *secs = c.get(listKey);
    if (!secs || !secs->isList())
      return;
    for (auto &sec : secs->asList()) {
      if (!sec.isCompound())
        continue;
      if (const nbt::Tag *pal = sec.get("Palette");
          pal && pal->isList() && sec.contains("BlockStates")) {
        const auto *bs = sec.get("BlockStates");
        const int bits = minBitsForPalette(pal->asList().size(), 4);
        if (bs && bs->isLongArray() && bits > 0) {
          const std::size_t expectedSpan = (4096 * static_cast<std::size_t>(bits) + 63) / 64;
          const std::size_t perLong = static_cast<std::size_t>(64 / bits);
          const std::size_t expectedPad = (4096 + perLong - 1) / perLong;
          if (bs->asLongs().size() == expectedSpan &&
              expectedSpan != expectedPad) {
            auto unpacked = unpackSpanning(bs->asLongs(), 4096, bits);
            sec.put("BlockStates",
                    nbt::Tag::makeLongArray(packNonSpanning(unpacked, bits)));
          }
        }
      }
      if (nbt::Tag *states = sec.get("block_states");
          states && states->isCompound()) {
        const nbt::Tag *pal = states->get("palette");
        const nbt::Tag *data = states->get("data");
        if (pal && pal->isList() && data && data->isLongArray()) {
          const int bits = minBitsForPalette(pal->asList().size(), 4);
          if (bits > 0) {
            const std::size_t expectedSpan =
                (4096 * static_cast<std::size_t>(bits) + 63) / 64;
            const std::size_t perLong = static_cast<std::size_t>(64 / bits);
            const std::size_t expectedPad = (4096 + perLong - 1) / perLong;
            if (data->asLongs().size() == expectedSpan &&
                expectedSpan != expectedPad) {
              auto unpacked = unpackSpanning(data->asLongs(), 4096, bits);
              states->put("data",
                          nbt::Tag::makeLongArray(packNonSpanning(unpacked, bits)));
            }
          }
        }
      }
    }
  };
  repackSections("Sections");
  repackSections("sections");

  if (nbt::Tag *hm = c.get("Heightmaps"); hm && hm->isCompound()) {
    std::vector<std::string> keys;
    keys.reserve(hm->asCompound().size());
    for (const auto &[k, v] : hm->asCompound()) {
      if (v.isLongArray() && v.asLongs().size() == 36)
        keys.push_back(k);
    }
    for (const std::string &k : keys) {
      auto unpacked = unpackSpanning(hm->get(k)->asLongs(), 256, 9);
      hm->put(k, nbt::Tag::makeLongArray(packNonSpanning(unpacked, 9)));
    }
  }
}

nbt::Tag buildSectionBiomesFromLegacy(const std::vector<std::int32_t> *biomes,
                                      int sectionY) {
  std::vector<std::string> palette;
  std::vector<std::int32_t> indices(64, 0);
  auto addBiome = [&](const std::string &name) -> std::int32_t {
    for (std::size_t i = 0; i < palette.size(); ++i) {
      if (palette[i] == name)
        return static_cast<std::int32_t>(i);
    }
    palette.push_back(name);
    return static_cast<std::int32_t>(palette.size() - 1);
  };

  if (biomes && biomes->size() == 1024 && sectionY >= 0 && sectionY < 16) {
    // 1.15-1.17 3D biome array: 4x4x64 stored at y*16 + z*4 + x across Y=0..15.
    const std::size_t base = static_cast<std::size_t>(sectionY) * 64;
    for (std::size_t i = 0; i < 64; ++i)
      indices[i] = addBiome(legacyBiomeIdToName((*biomes)[base + i]));
  } else if (biomes && biomes->size() == 1536 && sectionY >= -4 &&
             sectionY < 20) {
    const std::size_t base = static_cast<std::size_t>(sectionY + 4) * 64;
    for (std::size_t i = 0; i < 64; ++i)
      indices[i] = addBiome(legacyBiomeIdToName((*biomes)[base + i]));
  } else if (biomes && biomes->size() == 256) {
    for (int qy = 0; qy < 4; ++qy) {
      for (int qz = 0; qz < 4; ++qz) {
        for (int qx = 0; qx < 4; ++qx) {
          const int bx = qx * 4;
          const int bz = qz * 4;
          const std::int32_t id =
              (*biomes)[static_cast<std::size_t>(bz * 16 + bx)];
          indices[static_cast<std::size_t>((qy * 4 + qz) * 4 + qx)] =
              addBiome(legacyBiomeIdToName(id));
        }
      }
    }
  } else {
    palette.emplace_back("minecraft:plains");
  }

  nbt::Tag biomesTag = nbt::Tag::makeCompound();
  std::vector<nbt::Tag> palList;
  palList.reserve(palette.size());
  for (const auto &p : palette)
    palList.push_back(nbt::Tag::makeString(p));
  biomesTag.put("palette", nbt::Tag::makeList(8, std::move(palList)));
  if (palette.size() > 1) {
    const int bits = minBitsForPalette(palette.size(), 1);
    biomesTag.put("data", nbt::Tag::makeLongArray(packNonSpanning(indices, bits)));
  }
  return biomesTag;
}

void normalizeSectionV2842(nbt::Tag &sec,
                           const std::vector<std::int32_t> *legacyBiomes) {
  if (!sec.isCompound())
    return;
  if (!sec.contains("block_states") &&
      (sec.contains("Palette") || sec.contains("BlockStates"))) {
    nbt::Tag states = nbt::Tag::makeCompound();
    if (nbt::Tag *pal = sec.get("Palette"); pal && pal->isList()) {
      nbt::Tag movedPal = std::move(*pal);
      sec.erase("Palette");
      for (auto &entry : movedPal.asList()) {
        if (entry.isCompound()) {
          if (const nbt::Tag *name = entry.get("Name"); name && name->isString())
            entry.put("Name", nbt::Tag::makeString(ensureNamespaced(name->asStringView())));
        }
      }
      const bool singlePalette = movedPal.asList().size() <= 1;
      states.put("palette", std::move(movedPal));
      if (nbt::Tag *bs = sec.get("BlockStates")) {
        if (!singlePalette && bs->isLongArray() && !bs->asLongs().empty())
          states.put("data", std::move(*bs));
        sec.erase("BlockStates");
      }
    }
    if (states.contains("palette"))
      sec.put("block_states", std::move(states));
  } else if (nbt::Tag *states = sec.get("block_states");
             states && states->isCompound()) {
    if (nbt::Tag *pal = states->get("palette"); pal && pal->isList()) {
      for (auto &entry : pal->asList()) {
        if (entry.isCompound()) {
          if (const nbt::Tag *name = entry.get("Name"); name && name->isString())
            entry.put("Name", nbt::Tag::makeString(ensureNamespaced(name->asStringView())));
        }
      }
      if (pal->asList().size() <= 1)
        states->erase("data");
    }
  }

  if (nbt::Tag *biomes = sec.get("biomes"); biomes && biomes->isCompound()) {
    if (nbt::Tag *pal = biomes->get("palette"); pal && pal->isList()) {
      for (auto &entry : pal->asList()) {
        if (entry.isString())
          entry = nbt::Tag::makeString(ensureNamespaced(entry.asStringView()));
      }
      if (pal->asList().size() <= 1)
        biomes->erase("data");
    }
  } else if (sec.contains("block_states")) {
    const int secY =
        sec.get("Y") && sec.get("Y")->isInteger()
            ? static_cast<int>(sec.get("Y")->asNumber())
            : 0;
    sec.put("biomes", buildSectionBiomesFromLegacy(legacyBiomes, secY));
  }
}

std::string stripNamespaceLower(std::string_view raw) {
  std::string s = toLowerAscii(raw);
  if (s.rfind("minecraft:", 0) == 0)
    s.erase(0, 10);
  return s;
}

bool isStatusAtOrAfterSurface(std::string_view status) noexcept {
  return status == "surface" || status == "carvers" ||
         status == "liquid_carvers" || status == "features" ||
         status == "initialize_light" || status == "light" ||
         status == "spawn" || status == "heightmaps" || status == "full";
}

bool isStatusAtOrAfterNoise(std::string_view status) noexcept {
  return status == "noise" || isStatusAtOrAfterSurface(status);
}

bool isBlockBeforeFeatureStatus(std::string_view name) noexcept {
  static const std::unordered_set<std::string_view> kBlocks = {
      "minecraft:air",
      "minecraft:basalt",
      "minecraft:bedrock",
      "minecraft:blackstone",
      "minecraft:calcite",
      "minecraft:cave_air",
      "minecraft:coarse_dirt",
      "minecraft:crimson_nylium",
      "minecraft:dirt",
      "minecraft:end_stone",
      "minecraft:grass_block",
      "minecraft:gravel",
      "minecraft:ice",
      "minecraft:lava",
      "minecraft:mycelium",
      "minecraft:nether_wart_block",
      "minecraft:netherrack",
      "minecraft:orange_terracotta",
      "minecraft:packed_ice",
      "minecraft:podzol",
      "minecraft:powder_snow",
      "minecraft:red_sand",
      "minecraft:red_sandstone",
      "minecraft:sand",
      "minecraft:sandstone",
      "minecraft:snow_block",
      "minecraft:soul_sand",
      "minecraft:soul_soil",
      "minecraft:stone",
      "minecraft:terracotta",
      "minecraft:warped_nylium",
      "minecraft:warped_wart_block",
      "minecraft:water",
      "minecraft:white_terracotta",
  };
  return kBlocks.find(name) != kBlocks.end();
}

// Mirrors Java 26.1 ChunkProtoTickListFix.PoorMansPalettedContainer.get(x, 0, z)
// for a normalized `block_states` compound in section Y == 0.
std::string_view readSectionY0BlockName(const nbt::Tag &section, int x, int z) {
  const nbt::Tag *states = section.get("block_states");
  if (!states || !states->isCompound())
    return {};
  const nbt::Tag *pal = states->get("palette");
  if (!pal || !pal->isList())
    return {};
  const auto &entries = pal->asList();
  if (entries.empty())
    return {};
  auto nameAt = [&](std::size_t idx) -> std::string_view {
    if (idx >= entries.size() || !entries[idx].isCompound())
      return {};
    const nbt::Tag *n = entries[idx].get("Name");
    return (n && n->isString()) ? n->asStringView() : std::string_view{};
  };
  if (entries.size() == 1)
    return nameAt(0);
  const nbt::Tag *data = states->get("data");
  if (!data || !data->isLongArray())
    return {};
  const auto &longs = data->asLongs();
  const int bits = minBitsForPalette(entries.size(), 4);
  const int valuesPerLong = 64 / bits;
  if (valuesPerLong <= 0)
    return {};
  const std::size_t index = static_cast<std::size_t>(z * 16 + x);
  const std::size_t cellIndex = index / static_cast<std::size_t>(valuesPerLong);
  if (cellIndex >= longs.size())
    return {};
  const int bitIndex =
      static_cast<int>(index - cellIndex * static_cast<std::size_t>(valuesPerLong)) *
      bits;
  const std::uint64_t mask = (std::uint64_t{1} << bits) - 1ULL;
  const std::size_t palIdx = static_cast<std::size_t>(
      (static_cast<std::uint64_t>(longs[cellIndex]) >> bitIndex) & mask);
  return nameAt(palIdx);
}

void addSectionPaddingEntriesV2832(nbt::Tag &chunkTag, std::string_view key) {
  nbt::Tag *listTag = chunkTag.get(key);
  if (!listTag || !listTag->isList())
    return;
  auto &existing = listTag->asList();
  if (existing.size() == 24)
    return;
  std::vector<nbt::Tag> padded;
  padded.reserve(existing.size() + 8);
  for (int i = 0; i < 4; ++i)
    padded.push_back(nbt::Tag::makeList(2));
  for (auto &el : existing)
    padded.push_back(std::move(el));
  for (int i = 0; i < 4; ++i)
    padded.push_back(nbt::Tag::makeList(2));
  chunkTag.put(std::string(key), nbt::Tag::makeList(9, std::move(padded)));
}

void shiftUpgradeDataIndicesV2832(nbt::Tag &chunkTag) {
  nbt::Tag *ud = chunkTag.get("UpgradeData");
  if (!ud || !ud->isCompound())
    return;
  nbt::Tag *indices = ud->get("Indices");
  if (!indices || !indices->isCompound())
    return;
  nbt::Tag shifted = nbt::Tag::makeCompound();
  for (auto &[k, v] : indices->asCompound()) {
    char *endPtr = nullptr;
    errno = 0;
    const long parsed = std::strtol(k.c_str(), &endPtr, 10);
    if (errno == 0 && endPtr != k.c_str() && *endPtr == '\0') {
      shifted.put(std::to_string(parsed + 4L), std::move(v));
    }
  }
  ud->put("Indices", std::move(shifted));
}

// Java 26.1 DataFixers.java:1057-1059 + ChunkHeightAndBiomeFix.java:175-398:
// Runs ONLY for pre-2832 chunks (sourceVersion < 2832). Expands Overworld
// height from Y=0..255 to Y=-64..319, shifts heightmaps by +64, prepends/appends
// 4 empty section lists to PostProcessing/ToBeTicked/LiquidsToBeTicked, converts
// legacy Palette/BlockStates + Biomes, creates blending_data & below_zero_retrogen
// when Y=0 has bedrock, resets Status to empty for retrogen, and clears isLightOn.
void fixChunkHeightAndBiomeV2832(nbt::Tag &root, const FixContext &ctx) {
  if (!root.isCompound())
    return;
  nbt::Tag &c = chunkContainer(root);
  if (!c.isCompound())
    return;

  std::string_view dimensionId = ctx.dataId;
  std::string_view generatorId;
  auto readContextFrom = [&](const nbt::Tag &holder) {
    const nbt::Tag *ctxTag = holder.get("__context");
    if (!ctxTag || !ctxTag->isCompound())
      return;
    if (dimensionId.empty()) {
      if (const nbt::Tag *dimTag = ctxTag->get("dimension");
          dimTag && dimTag->isString()) {
        dimensionId = dimTag->asStringView();
      }
    }
    if (generatorId.empty()) {
      if (const nbt::Tag *genTag = ctxTag->get("generator");
          genTag && genTag->isString()) {
        generatorId = genTag->asStringView();
      }
    }
  };
  readContextFrom(root);
  if (&c != &root)
    readContextFrom(c);

  const bool isOverworld = dimensionId.empty() ||
                           dimensionId == "minecraft:overworld" ||
                           dimensionId == "overworld";
  const bool needsBlendingAndUpgrade =
      generatorId.empty()
          ? isOverworld
          : (generatorId == "minecraft:noise" || generatorId == "noise");

  bool hadPreExistingNegativeYPos = false;
  if (const nbt::Tag *yp = c.get("yPos"); yp && yp->isInteger()) {
    hadPreExistingNegativeYPos = yp->asNumber() < 0;
  }

  std::optional<std::vector<std::int32_t>> legacyBiomes;
  if (const nbt::Tag *b = c.get("Biomes"); b && b->isIntArray()) {
    legacyBiomes.emplace(b->asInts().begin(), b->asInts().end());
    c.erase("Biomes");
  }

  const bool wasIncreasedHeight =
      hadPreExistingNegativeYPos ||
      (legacyBiomes.has_value() && legacyBiomes->size() == 1536);

  std::unordered_set<std::string> blocksInChunk;
  bool hasSectionY0 = false;
  bool sectionY0HasBedrock = false;
  std::array<std::uint64_t, 4> sectionY0MissingBedrock{0ULL, 0ULL, 0ULL, 0ULL};
  int sectionY0MissingCount = 0;
  auto processSections = [&](std::string_view key) {
    nbt::Tag *secs = c.get(key);
    if (!secs || !secs->isList())
      return;
    for (auto &sec : secs->asList()) {
      if (!sec.isCompound())
        continue;
      normalizeSectionV2842(sec, legacyBiomes ? &(*legacyBiomes) : nullptr);
      if (const nbt::Tag *bs = sec.get("block_states"); bs && bs->isCompound()) {
        if (const nbt::Tag *pal = bs->get("palette"); pal && pal->isList()) {
          for (const auto &entry : pal->asList()) {
            if (entry.isCompound()) {
              if (const nbt::Tag *n = entry.get("Name"); n && n->isString())
                blocksInChunk.insert(ensureNamespaced(n->asStringView()));
            }
          }
        }
      }
      if (const nbt::Tag *secY = sec.get("Y");
          secY && secY->isInteger() && secY->asNumber() == 0) {
        hasSectionY0 = true;
        sectionY0HasBedrock = false;
        sectionY0MissingBedrock = {0ULL, 0ULL, 0ULL, 0ULL};
        sectionY0MissingCount = 0;
        for (int z = 0; z < 16; ++z) {
          for (int x = 0; x < 16; ++x) {
            const std::string_view blockName =
                readSectionY0BlockName(sec, x, z);
            if (blockName == "minecraft:bedrock") {
              sectionY0HasBedrock = true;
            } else if (blockName == "minecraft:air") {
              const std::size_t bit = static_cast<std::size_t>(z * 16 + x);
              sectionY0MissingBedrock[bit / 64] |=
                  (std::uint64_t{1} << (bit % 64));
              ++sectionY0MissingCount;
            }
          }
        }
      }
    }
  };
  processSections("Sections");
  processSections("sections");

  if (!c.contains("Status")) {
    const nbt::Tag *tp = c.get("TerrainPopulated");
    const bool populated =
        !tp || (tp->isInteger() && tp->asNumber() != 0);
    if (populated && (c.contains("Sections") || c.contains("sections")))
      c.put("Status", nbt::Tag::makeString("full"));
  }

  if (!c.contains("yPos"))
    c.put("yPos", nbt::Tag::makeInt(isOverworld ? -4 : 0));

  if (isOverworld) {
    // ChunkHeightAndBiomeFix.predictChunkStatusBeforeSurface (lines 188-207)
    if (const nbt::Tag *st = c.get("Status"); st && st->isString()) {
      const std::string status = stripNamespaceLower(st->asStringView());
      if (!isStatusAtOrAfterSurface(status)) {
        blocksInChunk.erase("minecraft:air");
        const bool hasNonAirBlocks = !blocksInChunk.empty();
        bool hasFeatureBlocks = false;
        for (const std::string &blk : blocksInChunk) {
          if (!isBlockBeforeFeatureStatus(blk)) {
            hasFeatureBlocks = true;
            break;
          }
        }
        if (hasFeatureBlocks) {
          c.put("Status", nbt::Tag::makeString("liquid_carvers"));
        } else if (status == "noise" || hasNonAirBlocks) {
          c.put("Status", nbt::Tag::makeString("noise"));
        } else if (status == "biomes") {
          c.put("Status", nbt::Tag::makeString("structure_references"));
        }
      }
    }
  }

  if (!isOverworld || wasIncreasedHeight)
    return;

  // Normalize any legacy heightmap key names (e.g. LIQUID/RAIN) before applying
  // the DV 2832 +64 heightmap shift (ChunkHeightAndBiomeFix.java:370-398).
  fixChunkHeightmapRenamingV1484(root, ctx);
  if (nbt::Tag *hm = c.get("Heightmaps"); hm && hm->isCompound()) {
    static constexpr std::array<std::string_view, 7> kHeightmapTypes = {
        "WORLD_SURFACE_WG",
        "WORLD_SURFACE",
        "WORLD_SURFACE_IGNORE_SNOW",
        "OCEAN_FLOOR_WG",
        "OCEAN_FLOOR",
        "MOTION_BLOCKING",
        "MOTION_BLOCKING_NO_LEAVES",
    };
    for (std::string_view hmKey : kHeightmapTypes) {
      nbt::Tag *entry = hm->get(hmKey);
      if (!entry || !entry->isLongArray())
        continue;
      for (std::int64_t &rawWord : entry->asLongs()) {
        const std::uint64_t value = static_cast<std::uint64_t>(rawWord);
        std::uint64_t newValue = 0;
        for (int bitIndex = 0; bitIndex + 9 <= 64; bitIndex += 9) {
          const std::uint64_t oldHeight = (value >> bitIndex) & 511ULL;
          const std::uint64_t newHeight =
              oldHeight == 0ULL
                  ? 0ULL
                  : std::min<std::uint64_t>(oldHeight + 64ULL, 511ULL);
          newValue |= (newHeight << bitIndex);
        }
        rawWord = static_cast<std::int64_t>(newValue);
      }
    }
  }

  // Prepend 4 empty section lists (minSectionY = -4) and append 4 empty lists
  // (ChunkHeightAndBiomeFix.java:264-266, 354-368).
  addSectionPaddingEntriesV2832(c, "LiquidsToBeTicked");
  addSectionPaddingEntriesV2832(c, "PostProcessing");
  addSectionPaddingEntriesV2832(c, "ToBeTicked");
  shiftUpgradeDataIndicesV2832(c);

  if (!needsBlendingAndUpgrade)
    return;

  // ChunkHeightAndBiomeFix.java:272-320 + BlendingDataFix.java:35-68:
  // blending_data (with min_section/max_section so runtime decodeBlendingDataTag
  // retains it), below_zero_retrogen, Status reset, and isLightOn clearing.
  const nbt::Tag *statusTag = c.get("Status");
  if (!statusTag || !statusTag->isString())
    return;
  const std::string lastStatus = stripNamespaceLower(statusTag->asStringView());
  if (lastStatus.empty() || lastStatus == "empty")
    return;

  auto isStatusSkippedByBlending = [](std::string_view s) {
    return s == "empty" || s == "structure_starts" ||
           s == "structure_references" || s == "biomes";
  };

  bool willCreateRetrogen = false;
  std::string retrogenTargetStatus;
  if (hasSectionY0) {
    const bool hasAnyBedrock = (lastStatus == "noise") || sectionY0HasBedrock;
    if (hasAnyBedrock && sectionY0MissingCount != 256) {
      willCreateRetrogen = true;
      retrogenTargetStatus =
          (lastStatus == "full") ? "heightmaps" : lastStatus;
    }
  }

  nbt::Tag blending = nbt::Tag::makeCompound();
  blending.put("old_noise",
               nbt::Tag::makeByte(isStatusAtOrAfterNoise(lastStatus) ? 1 : 0));
  if (willCreateRetrogen) {
    if (!isStatusSkippedByBlending(retrogenTargetStatus)) {
      blending.put("min_section", nbt::Tag::makeInt(0));
      blending.put("max_section", nbt::Tag::makeInt(16));
    }
  } else if (!isStatusSkippedByBlending(lastStatus)) {
    blending.put("min_section", nbt::Tag::makeInt(-4));
    blending.put("max_section", nbt::Tag::makeInt(20));
  }
  c.put("blending_data", std::move(blending));

  if (hasSectionY0) {
    if (willCreateRetrogen) {
      std::size_t longCount = 4;
      while (longCount > 0 && sectionY0MissingBedrock[longCount - 1] == 0ULL)
        --longCount;
      std::vector<std::int64_t> missingLongs;
      missingLongs.reserve(longCount);
      for (std::size_t i = 0; i < longCount; ++i)
        missingLongs.push_back(
            static_cast<std::int64_t>(sectionY0MissingBedrock[i]));

      nbt::Tag bzr = nbt::Tag::makeCompound();
      bzr.put("target_status", nbt::Tag::makeString(retrogenTargetStatus));
      bzr.put("missing_bedrock",
              nbt::Tag::makeLongArray(std::move(missingLongs)));
      c.put("below_zero_retrogen", std::move(bzr));
      c.put("Status", nbt::Tag::makeString("empty"));
    }
    c.put("isLightOn", nbt::Tag::makeByte(0));
  }
}

void fixChunkBlendingDataV4295(nbt::Tag &root, const FixContext &ctx) {
  // Matches Java 26.1 BlendingDataFix (BlendingDataFix.java:35-68,
  // DataFixers.java:1474): normalize blending_data to min_section/max_section
  // (-4..20 for 384-tall Overworld chunks, 0..16 for below_zero_retrogen chunks)
  // while preserving legacy old_noise when present and skipping flat Overworld.
  if (!root.isCompound())
    return;
  std::string_view dimensionId = ctx.dataId;
  std::string_view generatorId;
  if (const nbt::Tag *ctxTag = root.get("__context");
      ctxTag && ctxTag->isCompound()) {
    if (dimensionId.empty()) {
      if (const nbt::Tag *dimTag = ctxTag->get("dimension");
          dimTag && dimTag->isString()) {
        dimensionId = dimTag->asStringView();
      }
    }
    if (const nbt::Tag *genTag = ctxTag->get("generator");
        genTag && genTag->isString()) {
      generatorId = genTag->asStringView();
    }
  }
  if (generatorId == "minecraft:flat" || generatorId == "flat")
    return;

  std::optional<std::int8_t> preservedOldNoise;
  const bool hadBlendingData = root.contains("blending_data");
  if (const nbt::Tag *existing = root.get("blending_data");
      existing && existing->isCompound()) {
    if (const nbt::Tag *on = existing->get("old_noise");
        on && on->isInteger()) {
      preservedOldNoise = static_cast<std::int8_t>(on->asNumber() != 0 ? 1 : 0);
    }
  }

  const bool isExplicitOverworld =
      dimensionId == "minecraft:overworld" || dimensionId == "overworld";
  const bool isOverworld =
      isExplicitOverworld || (dimensionId.empty() && hadBlendingData);
  if (!isOverworld) {
    if (!dimensionId.empty())
      root.erase("blending_data");
    return;
  }

  const nbt::Tag *statusTag = root.get("Status");
  if (!statusTag || !statusTag->isString()) {
    root.erase("blending_data");
    return;
  }

  auto isStatusSkippedByBlending = [](std::string_view s) {
    return s == "empty" || s == "structure_starts" ||
           s == "structure_references" || s == "biomes";
  };

  const std::string status = stripNamespaceLower(statusTag->asStringView());
  auto writeBlending = [&](std::int32_t minSection, std::int32_t maxSection) {
    nbt::Tag bd = nbt::Tag::makeCompound();
    bd.put("min_section", nbt::Tag::makeInt(minSection));
    bd.put("max_section", nbt::Tag::makeInt(maxSection));
    if (preservedOldNoise.has_value())
      bd.put("old_noise", nbt::Tag::makeByte(*preservedOldNoise));
    root.put("blending_data", std::move(bd));
  };

  if (!isStatusSkippedByBlending(status)) {
    writeBlending(-4, 20);
    return;
  }
  if (const nbt::Tag *bzr = root.get("below_zero_retrogen");
      bzr && bzr->isCompound()) {
    const nbt::Tag *targetTag = bzr->get("target_status");
    const std::string targetStatus =
        (targetTag && targetTag->isString())
            ? stripNamespaceLower(targetTag->asStringView())
            : std::string("empty");
    if (!isStatusSkippedByBlending(targetStatus)) {
      writeBlending(0, 16);
      return;
    }
  }
  root.erase("blending_data");
}

void fixChunkUnwrapAndFlattenV2842(nbt::Tag &root, const FixContext &ctx) {
  if (!root.isCompound())
    return;
  if (nbt::Tag *lvlPtr = root.get("Level"); lvlPtr && lvlPtr->isCompound()) {
    nbt::Tag level = std::move(*lvlPtr);
    root.erase("Level");
    for (auto &[k, v] : level.asCompound()) {
      if (!root.contains(k))
        root.put(k, std::move(v));
    }
  }

  auto moveKey = [&](std::string_view from, std::string_view to) {
    if (nbt::Tag *src = root.get(from)) {
      if (!root.contains(to))
        root.put(std::string(to), std::move(*src));
      root.erase(from);
    }
  };

  moveKey("Sections", "sections");
  moveKey("TileEntities", "block_entities");
  moveKey("Entities", "entities");
  moveKey("TileTicks", "block_ticks");
  moveKey("LiquidTicks", "fluid_ticks");
  moveKey("Structures", "structures");

  if (!root.contains("isLightOn")) {
    if (const nbt::Tag *lp = root.get("LightPopulated"); lp && lp->isInteger()) {
      root.put("isLightOn", nbt::Tag::makeByte(lp->asNumber() != 0 ? 1 : 0));
    }
  }
  root.erase("LightPopulated");

  std::string_view dimensionId = ctx.dataId;
  if (dimensionId.empty()) {
    if (const nbt::Tag *ctxTag = root.get("__context");
        ctxTag && ctxTag->isCompound()) {
      if (const nbt::Tag *dimTag = ctxTag->get("dimension");
          dimTag && dimTag->isString()) {
        dimensionId = dimTag->asStringView();
      }
    }
  }
  const bool isOverworld = dimensionId.empty() ||
                           dimensionId == "minecraft:overworld" ||
                           dimensionId == "overworld";

  // Java 26.1 ChunkProtoTickListFix (v2841) computes yPos from lowest section Y.
  if (!root.contains("yPos")) {
    int lowestSectionY = 0;
    bool hasNegativeSection = false;
    if (const nbt::Tag *secs = root.get("sections"); secs && secs->isList()) {
      for (const auto &sec : secs->asList()) {
        if (!sec.isCompound())
          continue;
        if (const nbt::Tag *sy = sec.get("Y"); sy && sy->isInteger()) {
          const int y = static_cast<int>(sy->asNumber());
          if (y < lowestSectionY) {
            lowestSectionY = y;
            hasNegativeSection = true;
          }
        }
      }
    }
    root.put("yPos",
             nbt::Tag::makeInt(hasNegativeSection ? lowestSectionY
                                                  : (isOverworld ? -4 : 0)));
  }

  if (nbt::Tag *st = root.get("Status"); st && st->isString()) {
    root.put("Status", nbt::Tag::makeString(normalizeLegacyStatus(st->asStringView())));
  } else if (!root.contains("Status")) {
    const nbt::Tag *tp = root.get("TerrainPopulated");
    const bool populated =
        !tp || (tp->isInteger() && tp->asNumber() != 0);
    if (populated && root.contains("sections"))
      root.put("Status", nbt::Tag::makeString("minecraft:full"));
  }
  root.erase("TerrainPopulated");

  std::optional<std::vector<std::int32_t>> legacyBiomes;
  if (const nbt::Tag *b = root.get("Biomes"); b && b->isIntArray()) {
    legacyBiomes.emplace(b->asInts().begin(), b->asInts().end());
    root.erase("Biomes");
  }

  if (nbt::Tag *secs = root.get("sections"); secs && secs->isList()) {
    for (auto &sec : secs->asList()) {
      normalizeSectionV2842(sec,
                            legacyBiomes ? &(*legacyBiomes) : nullptr);
    }
  }

  if (nbt::Tag *structs = root.get("structures");
      structs && structs->isCompound()) {
    if (nbt::Tag *starts = structs->get("Starts");
        starts && starts->isCompound() && !structs->contains("starts")) {
      nbt::Tag moved = std::move(*starts);
      structs->erase("Starts");
      structs->put("starts", std::move(moved));
    }
  }
}

void fixRemapChunkStatusV3450(nbt::Tag &root, const FixContext &) {
  if (!root.isCompound())
    return;
  auto remap = [](nbt::Tag &holder, std::string_view key) {
    if (const nbt::Tag *st = holder.get(key); st && st->isString()) {
      const std::string ns = ensureNamespaced(st->asStringView());
      if (ns == "minecraft:liquid_carvers") {
        holder.put(std::string(key), nbt::Tag::makeString("minecraft:carvers"));
      } else if (ns == "minecraft:heightmaps") {
        holder.put(std::string(key), nbt::Tag::makeString("minecraft:spawn"));
      } else {
        holder.put(std::string(key), nbt::Tag::makeString(ns));
      }
    }
  };
  remap(root, "Status");
  if (nbt::Tag *bzr = root.get("below_zero_retrogen"); bzr && bzr->isCompound())
    remap(*bzr, "target_status");
}

// Java 26.1 ChunkDeleteLightFix.java:15-22 (registered at v3451 and v4537).
void fixChunkDeleteLight(nbt::Tag &root, const FixContext &) {
  if (!root.isCompound())
    return;
  root.erase("isLightOn");
  if (nbt::Tag *secs = root.get("sections"); secs && secs->isList()) {
    for (auto &sec : secs->asList()) {
      if (sec.isCompound()) {
        sec.erase("BlockLight");
        sec.erase("SkyLight");
      }
    }
  }
}

void fixChunkStatusNamespaceV3463(nbt::Tag &root, const FixContext &) {
  if (const nbt::Tag *st = root.get("Status"); st && st->isString())
    root.put("Status", nbt::Tag::makeString(normalizeLegacyStatus(st->asStringView())));
  if (nbt::Tag *bzr = root.get("below_zero_retrogen"); bzr && bzr->isCompound()) {
    if (const nbt::Tag *ts = bzr->get("target_status"); ts && ts->isString()) {
      bzr->put("target_status",
               nbt::Tag::makeString(normalizeLegacyStatus(ts->asStringView())));
    }
  }
}

void fixChunkNestedAndTicksV4786(nbt::Tag &root, const FixContext &ctx) {
  fixChunkHeightmapRenamingV1484(root, ctx);
  if (nbt::Tag *src = root.get("TileTicks")) {
    if (!root.contains("block_ticks"))
      root.put("block_ticks", std::move(*src));
    root.erase("TileTicks");
  }
  if (nbt::Tag *src = root.get("LiquidTicks")) {
    if (!root.contains("fluid_ticks"))
      root.put("fluid_ticks", std::move(*src));
    root.erase("LiquidTicks");
  }
  auto normalizeTickList = [&](std::string_view key) {
    if (nbt::Tag *ticks = root.get(key); ticks && ticks->isList()) {
      for (auto &tk : ticks->asList()) {
        if (!tk.isCompound())
          continue;
        if (const nbt::Tag *id = tk.get("i"); id && id->isString())
          tk.put("i", nbt::Tag::makeString(ensureNamespaced(id->asStringView())));
      }
    }
  };
  normalizeTickList("block_ticks");
  normalizeTickList("fluid_ticks");

  if (ctx.fixer) {
    if (nbt::Tag *bes = root.get("block_entities"); bes && bes->isList()) {
      for (auto &be : bes->asList()) {
        if (be.isCompound()) {
          ctx.fixer->upgradeWithVersion(FixDomain::BlockEntity, be,
                                        ctx.sourceVersion, ctx.targetVersion,
                                        false);
        }
      }
    }
    if (nbt::Tag *ents = root.get("entities"); ents && ents->isList()) {
      for (auto &ent : ents->asList()) {
        if (ent.isCompound()) {
          ctx.fixer->upgradeWithVersion(FixDomain::Entity, ent,
                                        ctx.sourceVersion, ctx.targetVersion,
                                        false);
        }
      }
    }
  }
}

// ---------- LevelDat Fixes ----------

void fixLevelDatUuidV2514(nbt::Tag &root, const FixContext &ctx) {
  if (!root.isCompound())
    return;
  nbt::Tag *data = root.get("Data");
  if (!data || !data->isCompound())
    return;
  if (nbt::Tag *player = data->get("Player"); player && player->isCompound() && ctx.fixer) {
    ctx.fixer->upgradeWithVersion(FixDomain::Entity, *player, ctx.sourceVersion,
                                  ctx.targetVersion, false);
  }
}

void fixLevelDatDifficultyAndSpawnV4771(nbt::Tag &root, const FixContext &ctx) {
  if (!root.isCompound())
    return;
  nbt::Tag *data = root.get("Data");
  if (!data || !data->isCompound())
    return;

  if (!data->contains("difficulty_settings") && data->contains("Difficulty")) {
    if (const nbt::Tag *diff = data->get("Difficulty"); diff && diff->isInteger()) {
      std::string_view name = "normal";
      switch (diff->asNumber()) {
      case 0:
        name = "peaceful";
        break;
      case 1:
        name = "easy";
        break;
      case 2:
        name = "normal";
        break;
      case 3:
        name = "hard";
        break;
      default:
        break;
      }
      nbt::Tag ds = nbt::Tag::makeCompound();
      ds.put("difficulty", nbt::Tag::makeString(name));
      std::int8_t locked = 0;
      if (const nbt::Tag *lk = data->get("DifficultyLocked");
          lk && lk->isInteger()) {
        locked = lk->asNumber() != 0 ? 1 : 0;
      }
      ds.put("locked", nbt::Tag::makeByte(locked));
      data->put("difficulty_settings", std::move(ds));
      data->erase("Difficulty");
      data->erase("DifficultyLocked");
    }
  }

  if (!data->contains("spawn") && data->contains("SpawnX") &&
      data->contains("SpawnY") && data->contains("SpawnZ")) {
    const nbt::Tag *sx = data->get("SpawnX");
    const nbt::Tag *sy = data->get("SpawnY");
    const nbt::Tag *sz = data->get("SpawnZ");
    if (sx && sy && sz && sx->isInteger() && sy->isInteger() && sz->isInteger()) {
      nbt::Tag spawn = nbt::Tag::makeCompound();
      spawn.put("pos", nbt::Tag::makeIntArray({
                           static_cast<std::int32_t>(sx->asNumber()),
                           static_cast<std::int32_t>(sy->asNumber()),
                           static_cast<std::int32_t>(sz->asNumber()),
                       }));
      std::string dim = "minecraft:overworld";
      if (const nbt::Tag *sd = data->get("SpawnDimension"); sd && sd->isString())
        dim = ensureNamespaced(sd->asStringView());
      spawn.put("dimension", nbt::Tag::makeString(dim));
      float yaw = 0.0f;
      if (const nbt::Tag *sa = data->get("SpawnAngle"); sa && sa->isNumeric())
        yaw = static_cast<float>(sa->asReal());
      spawn.put("yaw", nbt::Tag::makeFloat(yaw));
      spawn.put("pitch", nbt::Tag::makeFloat(0.0f));
      data->put("spawn", std::move(spawn));
      data->erase("SpawnX");
      data->erase("SpawnY");
      data->erase("SpawnZ");
      data->erase("SpawnDimension");
      data->erase("SpawnAngle");
    }
  }

  if (nbt::Tag *wgs = data->get("WorldGenSettings"); wgs && wgs->isCompound())
    wgs->put("DataVersion", nbt::Tag::makeInt(ctx.targetVersion));
  if (nbt::Tag *wgs2 = data->get("world_gen_settings");
      wgs2 && wgs2->isCompound()) {
    wgs2->put("DataVersion", nbt::Tag::makeInt(ctx.targetVersion));
  }
  if (nbt::Tag *ver = data->get("Version"); ver && ver->isCompound()) {
    ver->put("Id", nbt::Tag::makeInt(ctx.targetVersion));
    ver->put("Name", nbt::Tag::makeString("26.1"));
    ver->put("Snapshot", nbt::Tag::makeByte(0));
  }
}

// ---------- SavedData Fixes ----------

void renameCompoundKeyIfAbsent(nbt::Tag &compound, std::string_view from,
                               std::string to) {
  if (!compound.isCompound())
    return;
  if (nbt::Tag *src = compound.get(from)) {
    if (!compound.contains(to))
      compound.put(std::move(to), *src);
    compound.erase(from);
  }
}

std::string_view stripMinecraftNamespace(std::string_view id) noexcept {
  if (id.starts_with("minecraft:"))
    id.remove_prefix(10);
  return id;
}

void fixSavedDataSchemaV4786(nbt::Tag &root, const FixContext &ctx) {
  if (!root.isCompound())
    return;
  nbt::Tag *data = root.get("data");
  if (!data || !data->isCompound())
    return;

  const std::string_view id = stripMinecraftNamespace(ctx.dataId);
  if (id == "world_border") {
    renameCompoundKeyIfAbsent(*data, "BorderCenterX", "center_x");
    renameCompoundKeyIfAbsent(*data, "BorderCenterZ", "center_z");
    renameCompoundKeyIfAbsent(*data, "BorderDamagePerBlock", "damage_per_block");
    renameCompoundKeyIfAbsent(*data, "BorderSafeZone", "safe_zone");
    renameCompoundKeyIfAbsent(*data, "BorderWarningBlocks", "warning_blocks");
    renameCompoundKeyIfAbsent(*data, "BorderWarningTime", "warning_time");
    renameCompoundKeyIfAbsent(*data, "BorderSize", "size");
    renameCompoundKeyIfAbsent(*data, "BorderSizeLerpTime", "lerp_time");
    renameCompoundKeyIfAbsent(*data, "BorderSizeLerpTarget", "lerp_target");
  } else if (id == "raids") {
    renameCompoundKeyIfAbsent(*data, "NextAvailableID", "next_id");
    renameCompoundKeyIfAbsent(*data, "Tick", "tick");
    renameCompoundKeyIfAbsent(*data, "Raids", "raids");
    if (nbt::Tag *raidsList = data->get("raids");
        raidsList && raidsList->isList()) {
      for (nbt::Tag &entry : raidsList->asList()) {
        if (!entry.isCompound())
          continue;
        renameCompoundKeyIfAbsent(entry, "Started", "started");
        renameCompoundKeyIfAbsent(entry, "Active", "active");
        renameCompoundKeyIfAbsent(entry, "TicksActive", "ticks_active");
        renameCompoundKeyIfAbsent(entry, "BadOmenLevel", "raid_omen_level");
        renameCompoundKeyIfAbsent(entry, "GroupsSpawned", "groups_spawned");
        renameCompoundKeyIfAbsent(entry, "PreRaidTicks", "cooldown_ticks");
        renameCompoundKeyIfAbsent(entry, "PostRaidTicks", "post_raid_ticks");
        renameCompoundKeyIfAbsent(entry, "TotalHealth", "total_health");
        renameCompoundKeyIfAbsent(entry, "NumGroups", "group_count");
        renameCompoundKeyIfAbsent(entry, "Status", "status");
        renameCompoundKeyIfAbsent(entry, "Id", "id");
        renameCompoundKeyIfAbsent(entry, "HeroesOfTheVillage",
                                  "heroes_of_the_village");
        if (!entry.contains("center") && entry.contains("CX") &&
            entry.contains("CY") && entry.contains("CZ")) {
          const nbt::Tag *cx = entry.get("CX");
          const nbt::Tag *cy = entry.get("CY");
          const nbt::Tag *cz = entry.get("CZ");
          if (cx && cy && cz && cx->isInteger() && cy->isInteger() &&
              cz->isInteger()) {
            entry.put("center", nbt::Tag::makeIntArray({
                                    static_cast<std::int32_t>(cx->asNumber()),
                                    static_cast<std::int32_t>(cy->asNumber()),
                                    static_cast<std::int32_t>(cz->asNumber()),
                                }));
            entry.erase("CX");
            entry.erase("CY");
            entry.erase("CZ");
          }
        }
      }
    }
  } else if (id == "ender_dragon_fight") {
    renameCompoundKeyIfAbsent(*data, "NeedsStateScanning",
                              "needs_state_scanning");
    renameCompoundKeyIfAbsent(*data, "DragonKilled", "dragon_killed");
    renameCompoundKeyIfAbsent(*data, "PreviouslyKilled", "previously_killed");
    renameCompoundKeyIfAbsent(*data, "Dragon", "dragon_uuid");
    renameCompoundKeyIfAbsent(*data, "ExitPortalLocation",
                              "exit_portal_location");
    renameCompoundKeyIfAbsent(*data, "Gateways", "gateways");
  } else if (id == "random_sequences") {
    if (!data->contains("sequences")) {
      // Preserve legacy pre-3565 entries stored directly under `data`
      // (RandomSequenceSettingsFix.java:15-19) rather than wiping them.
      nbt::Tag seqs = nbt::Tag::makeCompound();
      std::vector<std::string> movedKeys;
      for (auto &[k, v] : data->asCompound()) {
        if (k == "salt" || k == "include_world_seed" ||
            k == "include_sequence_id" || k == "sequences") {
          continue;
        }
        movedKeys.push_back(k);
        seqs.put(k, std::move(v));
      }
      for (const std::string &k : movedKeys)
        data->erase(k);
      data->put("sequences", std::move(seqs));
    }
    if (!data->contains("salt"))
      data->put("salt", nbt::Tag::makeInt(0));
  } else if (id == "scheduled_events") {
    if (nbt::Tag *events = data->get("events"); events && events->isList()) {
      for (nbt::Tag &ev : events->asList()) {
        if (!ev.isCompound())
          continue;
        renameCompoundKeyIfAbsent(ev, "Name", "id");
        renameCompoundKeyIfAbsent(ev, "TriggerTime", "trigger_time");
        renameCompoundKeyIfAbsent(ev, "Callback", "callback");
        if (nbt::Tag *cb = ev.get("callback"); cb && cb->isCompound()) {
          renameCompoundKeyIfAbsent(*cb, "Type", "type");
          renameCompoundKeyIfAbsent(*cb, "Name", "id");
          if (const nbt::Tag *ct = cb->get("type"); ct && ct->isString()) {
            const std::string_view tv = ct->asStringView();
            if (tv == "function")
              cb->put("type", nbt::Tag::makeString("minecraft:function"));
            else if (tv == "function_tag")
              cb->put("type", nbt::Tag::makeString("minecraft:function_tag"));
          }
        }
      }
    }
  }
}

void fixRandomSequenceSettingsV3565(nbt::Tag &root, const FixContext &ctx) {
  // Matches Java 26.1 RandomSequenceSettingsFix (RandomSequenceSettingsFix.java:15-19,
  // DataFixers.java:1314): wrap legacy `data` sequence map under `data.sequences`.
  if (!root.isCompound())
    return;
  if (stripNamespaceLower(ctx.dataId) != "random_sequences")
    return;
  nbt::Tag *data = root.get("data");
  if (!data || !data->isCompound())
    return;
  if (data->contains("sequences"))
    return;
  nbt::Tag oldData = std::move(*data);
  nbt::Tag wrapped = nbt::Tag::makeCompound();
  wrapped.put("sequences", std::move(oldData));
  *data = std::move(wrapped);
}

void writeTargetVersion(FixDomain domain, nbt::Tag &root,
                        std::int32_t targetVersion, bool writeOnSubObject) {
  if (!root.isCompound())
    return;
  if (domain == FixDomain::LevelDat) {
    if (nbt::Tag *data = root.get("Data"); data && data->isCompound())
      data->put("DataVersion", nbt::Tag::makeInt(targetVersion));
    return;
  }
  if (domain == FixDomain::Chunk || domain == FixDomain::SavedData) {
    root.put("DataVersion", nbt::Tag::makeInt(targetVersion));
    return;
  }
  if (writeOnSubObject || root.contains("DataVersion"))
    root.put("DataVersion", nbt::Tag::makeInt(targetVersion));
}

} // namespace

void DataFixer::registerFix(FixStep step) {
  auto pos = std::find_if(steps_.begin(), steps_.end(), [&](const FixStep &s) {
    return s.version > step.version;
  });
  steps_.insert(pos, std::move(step));
}

DataFixer DataFixer::createDefault() {
  DataFixer df;

  // Chunk domain
  df.registerFix({1451, FixDomain::Chunk, "ChunkFlatteningNumericBlocks",
                  fixChunkFlatteningPrepV1451});
  df.registerFix({1484, FixDomain::Chunk, "HeightmapRenamingFix",
                  fixChunkHeightmapRenamingV1484});
  df.registerFix({1911, FixDomain::Chunk, "ChunkStatusFix",
                  fixChunkStatusPre118V1911});
  df.registerFix({2529, FixDomain::Chunk, "BitStoragePaddingFix",
                  fixChunkBitStoragePaddingV2529});
  df.registerFix({2832, FixDomain::Chunk, "ChunkHeightAndBiomeFix",
                  fixChunkHeightAndBiomeV2832});
  df.registerFix({2842, FixDomain::Chunk, "ChunkUnwrapLevelAndBiomeFix",
                  fixChunkUnwrapAndFlattenV2842});
  df.registerFix({3450, FixDomain::Chunk, "RemapChunkStatusFixV3450",
                  fixRemapChunkStatusV3450});
  df.registerFix({3451, FixDomain::Chunk, "ChunkDeleteLightFixV3451",
                  fixChunkDeleteLight});
  df.registerFix({3463, FixDomain::Chunk, "RemapChunkStatusFix",
                  fixChunkStatusNamespaceV3463});
  df.registerFix({4295, FixDomain::Chunk, "BlendingDataFix",
                  fixChunkBlendingDataV4295});
  df.registerFix({4537, FixDomain::Chunk, "ChunkDeleteLightFixV4537",
                  fixChunkDeleteLight});
  df.registerFix({4786, FixDomain::Chunk, "ChunkNestedEntitiesBlockEntitiesTicks",
                  fixChunkNestedAndTicksV4786});

  // LevelDat domain
  df.registerFix({2514, FixDomain::LevelDat, "LevelPlayerUuidUpgrade",
                  fixLevelDatUuidV2514});
  df.registerFix({4771, FixDomain::LevelDat, "LevelDatDifficultyAndSpawnFix",
                  fixLevelDatDifficultyAndSpawnV4771});

  // Entity domain
  df.registerFix({1458, FixDomain::Entity, "EntityCustomNameToComponentFix",
                  fixEntityCustomNameJsonV1458});
  df.registerFix({2514, FixDomain::Entity, "EntityUUIDFix",
                  fixEntityUuidV2514});
  df.registerFix({3567, FixDomain::Entity, "MobEffectInstanceFieldsRenameFix",
                  fixEntityActiveEffectsV3567});
  df.registerFix({3818, FixDomain::Entity, "EntityPotionAndItemsFix",
                  fixEntityPotionAndItemsV3818});
  df.registerFix({4306, FixDomain::Entity, "EntityTextEquipmentPotionSplitFix",
                  fixEntityEquipmentCustomNameAndPotionSplitV4306});

  // BlockEntity domain
  df.registerFix({1458, FixDomain::BlockEntity,
                  "BlockEntityCustomNameToComponentFix",
                  fixBlockEntityCustomNameJsonV1458});
  df.registerFix({2514, FixDomain::BlockEntity, "BlockEntityUUIDFix",
                  fixBlockEntityUuidV2514});
  df.registerFix({3818, FixDomain::BlockEntity, "BlockEntityItemsUpgrade",
                  fixBlockEntityItemsV3818});
  df.registerFix({4068, FixDomain::BlockEntity,
                  "ContainerBlockEntityLockPredicateFix",
                  fixBlockEntityLockV4068});
  df.registerFix({4290, FixDomain::BlockEntity,
                  "UnflattenBlockEntityTextComponentFix",
                  fixBlockEntityCustomNameComponentV4290});

  // ItemStack domain
  df.registerFix({102, FixDomain::ItemStack, "ItemPotionFix",
                  fixItemPotionDamageV102});
  df.registerFix({1458, FixDomain::ItemStack, "ItemCustomNameToComponentFix",
                  fixItemCustomNameJsonV1458});
  df.registerFix({3818, FixDomain::ItemStack, "ItemStackComponentizationFix",
                  fixItemComponentizationV3818});
  df.registerFix({4290, FixDomain::ItemStack, "ItemLockAndUnflattenTextFix",
                  fixItemLockAndTextV4290});

  // SavedData domain
  df.registerFix({3565, FixDomain::SavedData, "RandomSequenceSettingsFix",
                  fixRandomSequenceSettingsV3565});
  df.registerFix({4786, FixDomain::SavedData, "SavedDataSchemaAndVersionFix",
                  fixSavedDataSchemaV4786});

  return df;
}

const DataFixer &DataFixer::defaultFixer() {
  static const DataFixer instance = createDefault();
  return instance;
}

std::optional<std::int32_t> DataFixer::extractDataVersion(const nbt::Tag &root,
                                                          FixDomain domain) {
  if (!root.isCompound())
    return std::nullopt;
  auto readNumericVersion = [](const nbt::Tag *dv) -> std::optional<std::int32_t> {
    if (!dv)
      return std::nullopt;
    std::int64_t val = 0;
    if (dv->isInteger()) {
      val = dv->asNumber();
    } else if (dv->isFloat() || dv->isDouble()) {
      const double real = dv->asReal();
      if (!std::isfinite(real) || real < 0.0 ||
          real > static_cast<double>(std::numeric_limits<std::int32_t>::max())) {
        return std::nullopt;
      }
      val = static_cast<std::int64_t>(std::floor(real));
    } else {
      return std::nullopt;
    }
    if (val < 0 || val > std::numeric_limits<std::int32_t>::max())
      return std::nullopt;
    return static_cast<std::int32_t>(val);
  };

  if (domain == FixDomain::LevelDat) {
    const nbt::Tag *data = root.get("Data");
    if (!data || !data->isCompound())
      return std::nullopt;
    if (const nbt::Tag *dv = data->get("DataVersion"))
      return readNumericVersion(dv);
    if (data->contains("Time") || data->contains("LevelName"))
      return 0;
    return std::nullopt;
  }

  if (const nbt::Tag *dv = root.get("DataVersion"))
    return readNumericVersion(dv);
  if (domain == FixDomain::Chunk && root.get("Level") != nullptr &&
      root.get("Level")->isCompound()) {
    return 0;
  }
  return std::nullopt;
}

bool DataFixer::upgrade(FixDomain domain, nbt::Tag &root,
                        std::int32_t targetVersion) const {
  const auto detected = extractDataVersion(root, domain);
  if (!detected)
    return false;
  if (*detected >= targetVersion)
    return false;
  return upgradeWithVersion(domain, root, *detected, targetVersion, true);
}

bool DataFixer::upgradeWithVersion(FixDomain domain, nbt::Tag &root,
                                   std::int32_t sourceVersion,
                                   std::int32_t targetVersion,
                                   bool writeDataVersion) const {
  if (!root.isCompound() || sourceVersion < 0 || sourceVersion >= targetVersion)
    return false;
  const FixContext ctx{sourceVersion, targetVersion, this};
  for (const auto &step : steps_) {
    if (step.domain != domain)
      continue;
    if (step.version > sourceVersion && step.version <= targetVersion &&
        step.apply) {
      step.apply(root, ctx);
    }
  }
  writeTargetVersion(domain, root, targetVersion, writeDataVersion);
  return true;
}

bool DataFixer::upgradeChunkNbt(nbt::Tag &root, std::string_view dimensionId) {
  if (dimensionId.empty())
    return defaultFixer().upgrade(FixDomain::Chunk, root, kCurrentDataVersion);
  const auto detected = extractDataVersion(root, FixDomain::Chunk);
  if (!detected || *detected >= kCurrentDataVersion)
    return false;
  const DataFixer &df = defaultFixer();
  const FixContext ctx{*detected, kCurrentDataVersion, &df, dimensionId};
  for (const auto &step : df.steps()) {
    if (step.domain != FixDomain::Chunk)
      continue;
    if (step.version > *detected && step.version <= kCurrentDataVersion &&
        step.apply) {
      step.apply(root, ctx);
    }
  }
  writeTargetVersion(FixDomain::Chunk, root, kCurrentDataVersion, true);
  return true;
}

bool DataFixer::upgradeChunkNbt(nbt::RootTag &root,
                                std::string_view dimensionId) {
  return upgradeChunkNbt(root.value, dimensionId);
}

bool DataFixer::upgradeLevelDatNbt(nbt::Tag &root) {
  return defaultFixer().upgrade(FixDomain::LevelDat, root, kCurrentDataVersion);
}

bool DataFixer::upgradeLevelDatNbt(nbt::RootTag &root) {
  return upgradeLevelDatNbt(root.value);
}

bool DataFixer::upgradeEntityNbt(nbt::Tag &root) {
  if (!root.isCompound())
    return false;
  if (const nbt::Tag *dv = root.get("DataVersion")) {
    if (!dv->isInteger())
      return false;
    const std::int64_t v = dv->asNumber();
    if (v < 0 || v >= kCurrentDataVersion)
      return false;
    return defaultFixer().upgradeWithVersion(
        FixDomain::Entity, root, static_cast<std::int32_t>(v),
        kCurrentDataVersion, true);
  }
  return defaultFixer().upgradeWithVersion(FixDomain::Entity, root, 0,
                                           kCurrentDataVersion, true);
}

bool DataFixer::upgradeEntityNbt(nbt::RootTag &root) {
  return upgradeEntityNbt(root.value);
}

bool DataFixer::upgradeEntityChunkNbt(nbt::Tag &root) {
  if (!root.isCompound())
    return false;
  const nbt::Tag *dv = root.get("DataVersion");
  if (!dv || !dv->isInteger())
    return false;
  const std::int64_t v = dv->asNumber();
  if (v < 0 || v >= kCurrentDataVersion)
    return false;
  const auto sourceVersion = static_cast<std::int32_t>(v);
  if (nbt::Tag *ents = root.get("Entities"); ents && ents->isList()) {
    for (auto &ent : ents->asList()) {
      if (ent.isCompound()) {
        defaultFixer().upgradeWithVersion(FixDomain::Entity, ent, sourceVersion,
                                          kCurrentDataVersion, false);
      }
    }
  }
  root.put("DataVersion", nbt::Tag::makeInt(kCurrentDataVersion));
  return true;
}

bool DataFixer::upgradeEntityChunkNbt(nbt::RootTag &root) {
  return upgradeEntityChunkNbt(root.value);
}

bool DataFixer::upgradeBlockEntityNbt(nbt::Tag &root) {
  if (!root.isCompound())
    return false;
  std::int32_t sourceVersion = 0;
  bool updateDv = false;
  if (const nbt::Tag *dv = root.get("DataVersion")) {
    if (!dv->isInteger())
      return false;
    const std::int64_t v = dv->asNumber();
    if (v < 0 || v >= kCurrentDataVersion)
      return false;
    sourceVersion = static_cast<std::int32_t>(v);
    updateDv = true;
  }
  return defaultFixer().upgradeWithVersion(
      FixDomain::BlockEntity, root, sourceVersion, kCurrentDataVersion, updateDv);
}

bool DataFixer::upgradeItemStackNbt(nbt::Tag &root) {
  if (!root.isCompound())
    return false;
  std::int32_t sourceVersion = 0;
  bool updateDv = false;
  if (const nbt::Tag *dv = root.get("DataVersion")) {
    if (!dv->isInteger())
      return false;
    const std::int64_t v = dv->asNumber();
    if (v < 0 || v >= kCurrentDataVersion)
      return false;
    sourceVersion = static_cast<std::int32_t>(v);
    updateDv = true;
  }
  return defaultFixer().upgradeWithVersion(
      FixDomain::ItemStack, root, sourceVersion, kCurrentDataVersion, updateDv);
}

bool DataFixer::upgradeSavedDataNbt(nbt::Tag &root, std::string_view dataId) {
  const auto detected = extractDataVersion(root, FixDomain::SavedData);
  if (!detected || *detected >= kCurrentDataVersion)
    return false;
  const DataFixer &df = defaultFixer();
  const FixContext ctx{*detected, kCurrentDataVersion, &df, dataId};
  for (const auto &step : df.steps()) {
    if (step.domain != FixDomain::SavedData)
      continue;
    if (step.version > *detected && step.version <= kCurrentDataVersion &&
        step.apply) {
      step.apply(root, ctx);
    }
  }
  writeTargetVersion(FixDomain::SavedData, root, kCurrentDataVersion, true);
  return true;
}

bool DataFixer::upgradeSavedDataNbt(nbt::RootTag &root,
                                    std::string_view dataId) {
  return upgradeSavedDataNbt(root.value, dataId);
}

namespace {

void appendNbtAsJson(const nbt::Tag &tag, std::string &out) {
  switch (tag.type()) {
  case 1:
  case 2:
  case 3:
  case 4:
    out.append(std::to_string(tag.asNumber()));
    break;
  case 5:
  case 6:
    out.append(std::to_string(tag.asReal()));
    break;
  case 8:
    out.append(escapeJsonString(tag.asStringView()));
    break;
  case 9: {
    out.push_back('[');
    bool first = true;
    for (const auto &el : tag.asList()) {
      if (!first)
        out.push_back(',');
      first = false;
      appendNbtAsJson(el, out);
    }
    out.push_back(']');
    break;
  }
  case 10: {
    out.push_back('{');
    std::vector<std::string> keys;
    keys.reserve(tag.asCompound().size());
    for (const auto &[k, _] : tag.asCompound())
      keys.push_back(k);
    std::sort(keys.begin(), keys.end());
    bool first = true;
    for (const std::string &k : keys) {
      if (!first)
        out.push_back(',');
      first = false;
      out.append(escapeJsonString(k));
      out.push_back(':');
      const nbt::Tag *val = tag.get(k);
      if (val && (k == "bold" || k == "italic" || k == "underlined" ||
                  k == "strikethrough" || k == "obfuscated") &&
          val->isByte()) {
        out.append(val->asNumber() != 0 ? "true" : "false");
      } else if (val) {
        appendNbtAsJson(*val, out);
      } else {
        out.append("null");
      }
    }
    out.push_back('}');
    break;
  }
  default:
    out.append("null");
    break;
  }
}

bool isValidTextComponentTag(const nbt::Tag &tag, int depth) {
  if (depth > 32)
    return false;
  if (tag.isString() || tag.isCompound())
    return true;
  if (tag.isList()) {
    const auto &list = tag.asList();
    if (list.empty())
      return false;
    for (const auto &el : list) {
      if (!isValidTextComponentTag(el, depth + 1))
        return false;
    }
    return true;
  }
  return false;
}

bool tryCollapsePlainTextComponent(const nbt::Tag &tag, std::string &out,
                                   int depth) {
  if (depth > 32)
    return false;
  if (tag.isString()) {
    out.append(tag.asStringView());
    return true;
  }
  if (tag.isCompound()) {
    const auto &comp = tag.asCompound();
    if (comp.size() == 1) {
      if (const nbt::Tag *t = tag.get("text"); t && t->isString()) {
        out.append(t->asStringView());
        return true;
      }
    }
    return false;
  }
  if (tag.isList()) {
    const auto &list = tag.asList();
    if (list.empty())
      return false;
    for (const auto &el : list) {
      if (!tryCollapsePlainTextComponent(el, out, depth + 1))
        return false;
    }
    return true;
  }
  return false;
}

} // namespace

std::optional<std::string>
DataFixer::textComponentTagToString(const nbt::Tag &tag) {
  if (tag.isString())
    return tag.asString();
  if (tag.isList()) {
    // Matches ComponentSerialization.createFromList (ComponentSerialization.java:74-82, 105):
    // reject empty lists and non-component elements; collapse pure plain-text
    // component lists into their concatenated string, or serialize structured
    // lists as JSON array text components.
    if (!isValidTextComponentTag(tag, 0))
      return std::nullopt;
    std::string plain;
    if (tryCollapsePlainTextComponent(tag, plain, 0))
      return plain;
    std::string json;
    appendNbtAsJson(tag, json);
    return json;
  }
  if (!tag.isCompound())
    return std::nullopt;
  const auto &comp = tag.asCompound();
  if (comp.size() == 1) {
    if (const nbt::Tag *t = tag.get("text"); t && t->isString())
      return t->asString();
  }
  std::string json;
  appendNbtAsJson(tag, json);
  return json;
}

} // namespace tuff
