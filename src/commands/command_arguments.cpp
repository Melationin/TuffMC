#include "tuff/commands/command_arguments.hpp"
#include "tuff/commands/command.hpp"
#include "tuff/world/block/block_tags.hpp"
#include "tuff/world/block/entity/block_entity.hpp"
#include "tuff/world/entity/entity.hpp"
#include "tuff/world/entity/entity_codec.hpp"
#include "tuff/world/entity/player.hpp"
#include "tuff/world/item/item.hpp"
#include "tuff/world/item/item_tags.hpp"
#include "tuff/world/level/server_worlds.hpp"
#include "tuff/world/level/world.hpp"
#include "tuff/world/levelgen/value_providers.hpp"

#include <algorithm>
#include <cctype>
#include <charconv>
#include <cmath>
#include <cstdlib>
#include <limits>
#include <random>
#include <set>

namespace tuff::command {
namespace {

float wrapDegrees(float value) noexcept {
  float f = std::fmod(value, 360.0f);
  if (f >= 180.0f)
    f -= 360.0f;
  if (f < -180.0f)
    f += 360.0f;
  return f;
}

bool iequalsAscii(std::string_view a, std::string_view b) noexcept {
  if (a.size() != b.size())
    return false;
  for (std::size_t i = 0; i < a.size(); ++i) {
    const unsigned char ca = static_cast<unsigned char>(a[i]);
    const unsigned char cb = static_cast<unsigned char>(b[i]);
    if (std::tolower(ca) != std::tolower(cb))
      return false;
  }
  return true;
}

std::optional<std::array<std::int32_t, 4>> parseUuidString(std::string_view s,
                                                           std::string &canon) {
  // Accept standard 8-4-4-4-12 UUID format (36 chars)
  if (s.size() != 36)
    return std::nullopt;
  if (s[8] != '-' || s[13] != '-' || s[18] != '-' || s[23] != '-')
    return std::nullopt;
  std::string hex;
  hex.reserve(32);
  for (std::size_t i = 0; i < s.size(); ++i) {
    if (i == 8 || i == 13 || i == 18 || i == 23)
      continue;
    const char c = s[i];
    if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') ||
          (c >= 'A' && c <= 'F'))) {
      return std::nullopt;
    }
    hex.push_back(static_cast<char>(
        std::tolower(static_cast<unsigned char>(c))));
  }
  std::array<std::int32_t, 4> words{};
  for (int w = 0; w < 4; ++w) {
    std::uint32_t val = 0;
    const char *begin = hex.data() + w * 8;
    const auto res = std::from_chars(begin, begin + 8, val, 16);
    if (res.ec != std::errc{} || res.ptr != begin + 8)
      return std::nullopt;
    words[static_cast<std::size_t>(w)] = static_cast<std::int32_t>(val);
  }
  canon = hex.substr(0, 8) + "-" + hex.substr(8, 4) + "-" + hex.substr(12, 4) +
          "-" + hex.substr(16, 4) + "-" + hex.substr(20, 12);
  return words;
}

bool tagsEqual(const nbt::Tag &a, const nbt::Tag &b) {
  if (a.type != b.type)
    return false;
  switch (a.type) {
  case 0:
    return true;
  case 1:
  case 2:
  case 3:
  case 4:
    return a.number == b.number;
  case 5:
    return static_cast<float>(a.real) == static_cast<float>(b.real);
  case 6:
    return a.real == b.real;
  case 7:
    return a.bytes == b.bytes;
  case 8:
    return a.text == b.text;
  case 9:
    if (a.list.size() != b.list.size())
      return false;
    for (std::size_t i = 0; i < a.list.size(); ++i) {
      if (!tagsEqual(a.list[i], b.list[i]))
        return false;
    }
    return true;
  case 10:
    if (a.compound.size() != b.compound.size())
      return false;
    for (const auto &[k, v] : a.compound) {
      const auto it = b.compound.find(k);
      if (it == b.compound.end() || !tagsEqual(v, it->second))
        return false;
    }
    return true;
  case 11:
    return a.ints == b.ints;
  case 12:
    return a.longs == b.longs;
  default:
    return false;
  }
}

bool parseNumberToken(std::string_view token, nbt::Tag &out) {
  if (token.empty())
    return false;
  if (token == "true") {
    out.type = 1;
    out.number = 1;
    return true;
  }
  if (token == "false") {
    out.type = 1;
    out.number = 0;
    return true;
  }
  const char first = token.front();
  if (!((first >= '0' && first <= '9') || first == '-' || first == '+' ||
        first == '.')) {
    return false;
  }

  // Strip optional type suffix (b/B, s/S, i/I, l/L, f/F, d/D) and optional
  // unsigned/signed prefix before suffix (u/s)
  char suffix = '\0';
  bool hasUnsigned = false;
  std::string_view body = token;
  if (!body.empty()) {
    const char last = static_cast<char>(
        std::tolower(static_cast<unsigned char>(body.back())));
    if (last == 'b' || last == 's' || last == 'i' || last == 'l' ||
        last == 'f' || last == 'd') {
      suffix = last;
      body.remove_suffix(1);
      if (!body.empty()) {
        const char pre = static_cast<char>(
            std::tolower(static_cast<unsigned char>(body.back())));
        if ((pre == 'u' || pre == 's') &&
            (suffix == 'b' || suffix == 's' || suffix == 'i' ||
             suffix == 'l')) {
          hasUnsigned = (pre == 'u');
          body.remove_suffix(1);
        }
      }
    }
  }
  if (body.empty())
    return false;

  // Reject bare '+' / '-' / '.'
  bool hasDigit = false;
  bool isFloatSyntax = (suffix == 'f' || suffix == 'd');
  int sign = 1;
  std::size_t pos = 0;
  if (body[pos] == '-') {
    sign = -1;
    ++pos;
  } else if (body[pos] == '+') {
    ++pos;
  }
  if (pos >= body.size())
    return false;

  int base = 10;
  if (pos + 2 <= body.size() && body[pos] == '0' &&
      (body[pos + 1] == 'x' || body[pos + 1] == 'X')) {
    base = 16;
    pos += 2;
  } else if (pos + 2 <= body.size() && body[pos] == '0' &&
             (body[pos + 1] == 'b' || body[pos + 1] == 'B')) {
    base = 2;
    pos += 2;
  }

  std::string clean;
  clean.reserve(body.size());
  if (sign < 0)
    clean.push_back('-');

  if (base != 10) {
    if (isFloatSyntax)
      return false;
    if (pos >= body.size())
      return false;
    for (std::size_t i = pos; i < body.size(); ++i) {
      const char c = body[i];
      if (c == '_')
        continue;
      if (base == 2 && (c == '0' || c == '1')) {
        clean.push_back(c);
        hasDigit = true;
      } else if (base == 16 &&
                 ((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') ||
                  (c >= 'A' && c <= 'F'))) {
        clean.push_back(c);
        hasDigit = true;
      } else {
        return false;
      }
    }
    if (!hasDigit)
      return false;
    const std::string_view digitsView =
        (sign < 0) ? std::string_view(clean).substr(1) : std::string_view(clean);
    std::uint64_t uval = 0;
    const auto res = std::from_chars(
        digitsView.data(), digitsView.data() + digitsView.size(), uval, base);
    if (res.ec != std::errc{} || res.ptr != digitsView.data() + digitsView.size())
      return false;
    const std::uint64_t signedMag =
        sign < 0 ? (0ULL - uval) : uval;
    const char targetType = suffix ? suffix : 'i';
    if (targetType == 'b') {
      if (uval > 0xFFULL)
        return false;
      out.type = 1;
      out.number = static_cast<std::int8_t>(signedMag);
      return true;
    }
    if (targetType == 's') {
      if (uval > 0xFFFFULL)
        return false;
      out.type = 2;
      out.number = static_cast<std::int16_t>(signedMag);
      return true;
    }
    if (targetType == 'i') {
      if (uval > 0xFFFFFFFFULL)
        return false;
      out.type = 3;
      out.number = static_cast<std::int32_t>(signedMag);
      return true;
    }
    if (targetType == 'l') {
      out.type = 4;
      out.number = static_cast<std::int64_t>(signedMag);
      return true;
    }
    return false;
  }

  // Decimal integer or floating-point
  for (std::size_t i = pos; i < body.size(); ++i) {
    const char c = body[i];
    if (c == '_')
      continue;
    if (c >= '0' && c <= '9') {
      clean.push_back(c);
      hasDigit = true;
    } else if (c == '.' || c == 'e' || c == 'E' || c == '+' || c == '-') {
      isFloatSyntax = true;
      clean.push_back(c);
    } else {
      return false;
    }
  }
  if (!hasDigit)
    return false;

  if (!isFloatSyntax &&
      (suffix == '\0' || suffix == 'b' || suffix == 's' || suffix == 'i' ||
       suffix == 'l')) {
    const char targetType = suffix ? suffix : 'i';
    if (hasUnsigned) {
      if (sign < 0)
        return false;
      std::uint64_t uval = 0;
      const auto res = std::from_chars(
          clean.data(), clean.data() + clean.size(), uval, 10);
      if (res.ec != std::errc{} || res.ptr != clean.data() + clean.size())
        return false;
      if (targetType == 'b' && uval <= 0xFFULL) {
        out.type = 1;
        out.number = static_cast<std::int8_t>(uval);
        return true;
      }
      if (targetType == 's' && uval <= 0xFFFFULL) {
        out.type = 2;
        out.number = static_cast<std::int16_t>(uval);
        return true;
      }
      if (targetType == 'i' && uval <= 0xFFFFFFFFULL) {
        out.type = 3;
        out.number = static_cast<std::int32_t>(uval);
        return true;
      }
      if (targetType == 'l') {
        out.type = 4;
        out.number = static_cast<std::int64_t>(uval);
        return true;
      }
      return false;
    }
    std::int64_t sval = 0;
    const auto res = std::from_chars(clean.data(), clean.data() + clean.size(),
                                     sval, 10);
    if (res.ec != std::errc{} || res.ptr != clean.data() + clean.size())
      return false;
    if (targetType == 'b') {
      if (sval < std::numeric_limits<std::int8_t>::min() ||
          sval > std::numeric_limits<std::int8_t>::max())
        return false;
      out.type = 1;
      out.number = sval;
      return true;
    }
    if (targetType == 's') {
      if (sval < std::numeric_limits<std::int16_t>::min() ||
          sval > std::numeric_limits<std::int16_t>::max())
        return false;
      out.type = 2;
      out.number = sval;
      return true;
    }
    if (targetType == 'i') {
      if (sval < std::numeric_limits<std::int32_t>::min() ||
          sval > std::numeric_limits<std::int32_t>::max())
        return false;
      out.type = 3;
      out.number = sval;
      return true;
    }
    if (targetType == 'l') {
      out.type = 4;
      out.number = sval;
      return true;
    }
    return false;
  }

  if (suffix == 'b' || suffix == 's' || suffix == 'i' || suffix == 'l')
    return false;

  char *end = nullptr;
  const double dval = std::strtod(clean.c_str(), &end);
  if (end != clean.c_str() + clean.size() || !std::isfinite(dval))
    return false;
  if (suffix == 'f') {
    const float fval = static_cast<float>(dval);
    if (!std::isfinite(fval))
      return false;
    out.type = 5;
    out.real = static_cast<double>(fval);
    return true;
  }
  out.type = 6;
  out.real = dval;
  return true;
}

std::optional<std::string> parseSnbtQuotedString(StringReader &reader,
                                                 CommandSyntaxError *err) {
  const char quote = reader.peek();
  if (quote != '"' && quote != '\'') {
    reader.setError(err, "parsing.quote.expected.start", {},
                    "Expected quote");
    return std::nullopt;
  }
  reader.skip();
  std::string out;
  while (reader.canRead()) {
    const char c = reader.read();
    if (c == quote)
      return out;
    if (c == '\\') {
      if (!reader.canRead()) {
        reader.setError(err, "parsing.quote.expected.end", {},
                        "Unclosed quoted string");
        return std::nullopt;
      }
      const char esc = reader.read();
      switch (esc) {
      case '\\':
      case '"':
      case '\'':
        out.push_back(esc);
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
      case 'b':
        out.push_back('\b');
        break;
      case 'f':
        out.push_back('\f');
        break;
      case 's':
        out.push_back(' ');
        break;
      default:
        out.push_back(esc);
        break;
      }
    } else {
      out.push_back(c);
    }
  }
  reader.setError(err, "parsing.quote.expected.end", {},
                  "Unclosed quoted string");
  return std::nullopt;
}

std::optional<nbt::Tag> parseSnbtValueImpl(StringReader &reader, int depth,
                                           CommandSyntaxError *err);

std::optional<nbt::Tag> parseSnbtCompoundImpl(StringReader &reader, int depth,
                                              CommandSyntaxError *err) {
  if (depth > 64) {
    reader.setError(err, "snbt.parser.depth", {}, "SNBT depth limit exceeded");
    return std::nullopt;
  }
  const std::size_t start = reader.cursor();
  reader.skipWhitespace();
  if (!reader.expect('{', err)) {
    reader.setCursor(start);
    return std::nullopt;
  }
  nbt::Tag compound;
  compound.type = 10;
  reader.skipWhitespace();
  while (reader.canRead() && reader.peek() != '}') {
    reader.skipWhitespace();
    std::string key;
    if (StringReader::isQuotedStringStart(reader.peek())) {
      auto q = parseSnbtQuotedString(reader, err);
      if (!q) {
        reader.setCursor(start);
        return std::nullopt;
      }
      key = std::move(*q);
    } else {
      key = reader.readUnquotedString();
      if (key.empty()) {
        reader.setCursor(start);
        reader.setError(err, "argument.nbt.expected.key", {},
                        "Expected compound key");
        return std::nullopt;
      }
    }
    reader.skipWhitespace();
    if (!reader.expect(':', err)) {
      reader.setCursor(start);
      return std::nullopt;
    }
    reader.skipWhitespace();
    auto val = parseSnbtValueImpl(reader, depth + 1, err);
    if (!val) {
      reader.setCursor(start);
      return std::nullopt;
    }
    if (!compound.compound.contains(key))
      compound.compoundOrder.push_back(key);
    compound.compound[std::move(key)] = std::move(*val);
    reader.skipWhitespace();
    if (reader.canRead() && reader.peek() == ',') {
      reader.skip();
      reader.skipWhitespace();
      if (!reader.canRead() || reader.peek() == '}')
        break;
    } else {
      break;
    }
  }
  reader.skipWhitespace();
  if (!reader.expect('}', err)) {
    reader.setCursor(start);
    return std::nullopt;
  }
  return compound;
}

std::optional<nbt::Tag> parseSnbtListOrArrayImpl(StringReader &reader,
                                                 int depth,
                                                 CommandSyntaxError *err) {
  if (depth > 64) {
    reader.setError(err, "snbt.parser.depth", {}, "SNBT depth limit exceeded");
    return std::nullopt;
  }
  const std::size_t start = reader.cursor();
  if (!reader.expect('[', err))
    return std::nullopt;
  reader.skipWhitespace();

  // Check for typed array prefix: B; I; L;
  if (reader.canRead(2) &&
      (reader.peek() == 'B' || reader.peek() == 'I' || reader.peek() == 'L') &&
      reader.peek(1) == ';') {
    const char arrType = reader.read();
    reader.skip(); // ';'
    reader.skipWhitespace();
    nbt::Tag arr;
    arr.type = arrType == 'B' ? 7 : (arrType == 'I' ? 11 : 12);
    while (reader.canRead() && reader.peek() != ']') {
      reader.skipWhitespace();
      auto elem = parseSnbtValueImpl(reader, depth + 1, err);
      if (!elem || elem->type < 1 || elem->type > 4) {
        reader.setCursor(start);
        reader.setError(err, "snbt.parser.invalid_array_element_type", {},
                        "Invalid typed array element");
        return std::nullopt;
      }
      if (arrType == 'B') {
        arr.bytes.push_back(static_cast<std::int8_t>(elem->number));
      } else if (arrType == 'I') {
        arr.ints.push_back(static_cast<std::int32_t>(elem->number));
      } else {
        arr.longs.push_back(elem->number);
      }
      reader.skipWhitespace();
      if (reader.canRead() && reader.peek() == ',') {
        reader.skip();
        reader.skipWhitespace();
        if (reader.peek() == ']')
          break;
      } else {
        break;
      }
    }
    reader.skipWhitespace();
    if (!reader.expect(']', err)) {
      reader.setCursor(start);
      return std::nullopt;
    }
    return arr;
  }

  nbt::Tag list;
  list.type = 9;
  list.listElementType = 0;
  bool heterogeneous = false;
  while (reader.canRead() && reader.peek() != ']') {
    reader.skipWhitespace();
    auto elem = parseSnbtValueImpl(reader, depth + 1, err);
    if (!elem) {
      reader.setCursor(start);
      return std::nullopt;
    }
    if (list.list.empty()) {
      list.listElementType = elem->type;
    } else if (elem->type != list.listElementType) {
      heterogeneous = true;
    }
    list.list.push_back(std::move(*elem));
    reader.skipWhitespace();
    if (reader.canRead() && reader.peek() == ',') {
      reader.skip();
      reader.skipWhitespace();
      if (reader.peek() == ']')
        break;
    } else {
      break;
    }
  }
  reader.skipWhitespace();
  if (!reader.expect(']', err)) {
    reader.setCursor(start);
    return std::nullopt;
  }
  if (heterogeneous) {
    // 26.1 heterogeneous list wraps non-compound items as {"": value}.
    list.listElementType = 10;
    for (auto &item : list.list) {
      if (item.type != 10) {
        nbt::Tag wrapped;
        wrapped.type = 10;
        wrapped.compoundOrder.push_back("");
        wrapped.compound[""] = std::move(item);
        item = std::move(wrapped);
      }
    }
  }
  return list;
}

std::optional<nbt::Tag> parseSnbtValueImpl(StringReader &reader, int depth,
                                           CommandSyntaxError *err) {
  reader.skipWhitespace();
  if (!reader.canRead()) {
    reader.setError(err, "argument.nbt.expected.value", {},
                    "Expected NBT value");
    return std::nullopt;
  }
  const char c = reader.peek();
  if (c == '{')
    return parseSnbtCompoundImpl(reader, depth, err);
  if (c == '[')
    return parseSnbtListOrArrayImpl(reader, depth, err);
  if (c == '"' || c == '\'') {
    auto s = parseSnbtQuotedString(reader, err);
    if (!s)
      return std::nullopt;
    nbt::Tag t;
    t.type = 8;
    t.text = std::move(*s);
    return t;
  }
  const std::string token = reader.readUnquotedString();
  if (token.empty()) {
    reader.setError(err, "argument.nbt.expected.value", {},
                    "Expected NBT value");
    return std::nullopt;
  }
  nbt::Tag num;
  if (parseNumberToken(token, num))
    return num;
  nbt::Tag str;
  str.type = 8;
  str.text = token;
  return str;
}

// Parse a 3-element coordinate/vector SNBT list `[x, y, z]` or int RGB `[r,g,b]`.
std::optional<std::int32_t> parseRgbColorTag(const nbt::Tag &tag) {
  if (tag.type >= 1 && tag.type <= 4)
    return static_cast<std::int32_t>(tag.number);
  if (tag.type == 9 && tag.list.size() == 3) {
    auto comp = [&](std::size_t idx) -> int {
      const nbt::Tag &e = tag.list[idx];
      const double f = (e.type == 5 || e.type == 6) ? e.real
                                                    : static_cast<double>(e.number);
      return std::clamp(static_cast<int>(std::round(f * 255.0)), 0, 255);
    };
    return (comp(0) << 16) | (comp(1) << 8) | comp(2);
  }
  return std::nullopt;
}

std::optional<std::int32_t> parseArgbColorTag(const nbt::Tag &tag) {
  if (tag.type >= 1 && tag.type <= 4)
    return static_cast<std::int32_t>(tag.number);
  if (tag.type == 9 && (tag.list.size() == 3 || tag.list.size() == 4)) {
    auto comp = [&](std::size_t idx) -> int {
      const nbt::Tag &e = tag.list[idx];
      const double f = (e.type == 5 || e.type == 6) ? e.real
                                                    : static_cast<double>(e.number);
      return std::clamp(static_cast<int>(std::round(f * 255.0)), 0, 255);
    };
    const int r = comp(0), g = comp(1), b = comp(2);
    const int a = tag.list.size() == 4 ? comp(3) : 255;
    return static_cast<std::int32_t>(
        (static_cast<std::uint32_t>(a) << 24) |
        (static_cast<std::uint32_t>(r) << 16) |
        (static_cast<std::uint32_t>(g) << 8) |
        static_cast<std::uint32_t>(b));
  }
  return std::nullopt;
}

double tagAsDouble(const nbt::Tag &t, double fallback = 0.0) noexcept {
  if (t.type == 5 || t.type == 6)
    return t.real;
  if (t.type >= 1 && t.type <= 4)
    return static_cast<double>(t.number);
  return fallback;
}

std::optional<BlockState> parseBlockStateFromNbt(const nbt::Tag &tag) {
  if (tag.type == 8) {
    auto norm = normalizeCommandIdentifier(tag.text);
    if (!norm)
      return std::nullopt;
    const Block *b = findBlockByName(*norm);
    return b ? std::optional<BlockState>(b->defaultState()) : std::nullopt;
  }
  if (tag.type == 10) {
    const nbt::Tag *nameTag = tag.get("Name");
    if (!nameTag || nameTag->type != 8)
      return std::nullopt;
    auto norm = normalizeCommandIdentifier(nameTag->text);
    if (!norm)
      return std::nullopt;
    const Block *b = findBlockByName(*norm);
    if (!b)
      return std::nullopt;
    BlockState state = b->defaultState();
    if (const nbt::Tag *props = tag.get("Properties");
        props && props->type == 10) {
      for (const auto &[k, v] : props->compound) {
        if (v.type != 8)
          return std::nullopt;
        const Property *prop = b->stateDefinition().find(k);
        if (!prop)
          return std::nullopt;
        std::uint32_t idx = 0;
        if (!prop->indexOf(v.text, idx))
          return std::nullopt;
        state = state.with(k, v.text);
      }
    }
    return state;
  }
  return std::nullopt;
}

std::vector<World *> collectTargetWorlds(const Context &ctx, const Source &src,
                                         bool worldLimited) {
  std::vector<World *> worlds;
  World *primary = src.world ? src.world : ctx.world;
  if (worldLimited) {
    if (primary)
      worlds.push_back(primary);
    return worlds;
  }
  if (ctx.worlds) {
    for (const auto &lvl : ctx.worlds->levels()) {
      if (lvl && lvl->world)
        worlds.push_back(lvl->world.get());
    }
  }
  if (primary && std::find(worlds.begin(), worlds.end(), primary) == worlds.end())
    worlds.push_back(primary);
  return worlds;
}

std::string entityPlainName(const Entity &e) {
  if (const auto *sp = dynamic_cast<const ServerPlayer *>(&e))
    return sp->username;
  if (const auto &cn = e.customName(); cn.has_value())
    return *cn;
  return std::string(e.type().name);
}

nbt::Tag buildComparableEntityNbt(const Entity &e) {
  if (!e.isPlayer()) {
    std::string err;
    nbt::Tag tag = entity_codec::encodeEntityNbt(e, err);
    if (tag.type == 10)
      return tag;
  }
  nbt::Tag tag;
  tag.type = 10;
  auto addStr = [&](const char *k, std::string v) {
    nbt::Tag t;
    t.type = 8;
    t.text = std::move(v);
    tag.compoundOrder.push_back(k);
    tag.compound[k] = std::move(t);
  };
  addStr("id", e.typeName());
  {
    nbt::Tag u;
    u.type = 11;
    u.ints = {e.uuid[0], e.uuid[1], e.uuid[2], e.uuid[3]};
    tag.compoundOrder.push_back("UUID");
    tag.compound["UUID"] = std::move(u);
  }
  {
    nbt::Tag p;
    p.type = 9;
    p.listElementType = 6;
    for (double v : {e.position.x, e.position.y, e.position.z}) {
      nbt::Tag dt;
      dt.type = 6;
      dt.real = v;
      p.list.push_back(dt);
    }
    tag.compoundOrder.push_back("Pos");
    tag.compound["Pos"] = std::move(p);
  }
  {
    nbt::Tag r;
    r.type = 9;
    r.listElementType = 5;
    for (float v : {e.yaw, e.pitch}) {
      nbt::Tag ft;
      ft.type = 5;
      ft.real = v;
      r.list.push_back(ft);
    }
    tag.compoundOrder.push_back("Rotation");
    tag.compound["Rotation"] = std::move(r);
  }
  if (!e.commandTags.empty()) {
    nbt::Tag tl;
    tl.type = 9;
    tl.listElementType = 8;
    for (const auto &s : e.commandTags) {
      nbt::Tag st;
      st.type = 8;
      st.text = s;
      tl.list.push_back(std::move(st));
    }
    tag.compoundOrder.push_back("Tags");
    tag.compound["Tags"] = std::move(tl);
  }
  if (const auto &cn = e.customName(); cn.has_value())
    addStr("CustomName", *cn);
  if (const auto *sp = dynamic_cast<const ServerPlayer *>(&e)) {
    nbt::Tag lvl;
    lvl.type = 3;
    lvl.number = sp->experienceLevel;
    tag.compoundOrder.push_back("XpLevel");
    tag.compound["XpLevel"] = lvl;
    const ItemStack selected = sp->getItemBySlot(EquipmentSlot::MainHand);
    if (!selected.empty()) {
      tag.compoundOrder.push_back("SelectedItem");
      tag.compound["SelectedItem"] = encodeItemStackNbt(selected);
    }
  }
  return tag;
}

bool rotationMatches(const NumberRange &range, float rawDeg) noexcept {
  const float min = wrapDegrees(static_cast<float>(range.min.value_or(0.0)));
  const float max = wrapDegrees(static_cast<float>(range.max.value_or(359.0)));
  const float rot = wrapDegrees(rawDeg);
  return min > max ? (rot >= min || rot <= max) : (rot >= min && rot <= max);
}

bool entityMatchesSelector(const EntitySelector &sel, const Entity &e,
                           const Vec3 &origin,
                           const std::optional<Aabb> &absAabb) {
  if (sel.aliveOnly && !e.isAlive())
    return false;
  if (sel.playersOnlyType && !e.isPlayer())
    return false;
  if (absAabb && !e.boundingBox().intersects(*absAabb))
    return false;
  if (sel.distance && !sel.distance->matchesSqr(e.distanceToSqr(origin)))
    return false;
  if (sel.rotX && !rotationMatches(*sel.rotX, e.pitch))
    return false;
  if (sel.rotY && !rotationMatches(*sel.rotY, e.yaw))
    return false;
  if (sel.level) {
    const auto *sp = dynamic_cast<const ServerPlayer *>(&e);
    if (!sp || !sel.level->matches(static_cast<double>(sp->experienceLevel)))
      return false;
  }
  for (const auto &nf : sel.nameFilters) {
    if ((entityPlainName(e) == nf.value) == nf.inverted)
      return false;
  }
  for (const auto &tf : sel.tagFilters) {
    const bool has = tf.value.empty() ? e.commandTags.empty()
                                      : e.commandTags.contains(tf.value);
    if (has == tf.inverted)
      return false;
  }
  for (const auto &gf : sel.gameModeFilters) {
    const auto *sp = dynamic_cast<const ServerPlayer *>(&e);
    if (!sp)
      return false;
    const bool eq = (sp->effectiveGameMode() == static_cast<int>(gf.mode));
    if (eq == gf.inverted)
      return false;
  }
  for (const auto &tyf : sel.typeFilters) {
    bool matches = false;
    if (tyf.isTag) {
      matches = isKnownEntityTypeTag(tyf.id, e.typeName());
    } else {
      matches = (e.typeName() == tyf.id);
    }
    if (matches == tyf.inverted)
      return false;
  }
  if (!sel.nbtFilters.empty()) {
    const nbt::Tag actual = buildComparableEntityNbt(e);
    for (const auto &nbf : sel.nbtFilters) {
      if (compareNbt(nbf.compound, actual, true) == nbf.inverted)
        return false;
    }
  }
  return true;
}

Aabb buildDeltaAabb(double dx, double dy, double dz) noexcept {
  const bool xNeg = dx < 0.0;
  const bool yNeg = dy < 0.0;
  const bool zNeg = dz < 0.0;
  return Aabb{xNeg ? dx : 0.0, yNeg ? dy : 0.0, zNeg ? dz : 0.0,
              (xNeg ? 0.0 : dx) + 1.0, (yNeg ? 0.0 : dy) + 1.0,
              (zNeg ? 0.0 : dz) + 1.0};
}

} // namespace

// ---------------------------------------------------------------------------
// Coordinates / RotationCoord / NumberRange
// ---------------------------------------------------------------------------

Vec3 Coordinates::resolve(const Source &src) const {
  if (!local) {
    return Vec3{x.resolve(src.position.x), y.resolve(src.position.y),
                z.resolve(src.position.z)};
  }
  // Align with Java Vec3.applyLocalCoordinatesToRotation using Mth.sin/Mth.cos
  // (65536-entry LUT), avoiding std::cos(90deg)=-4.37e-8f negative floor drift.
  constexpr float kDegToRad =
      static_cast<float>(3.14159265358979323846 / 180.0);
  const float yCos =
      worldgen::worldgen_math::minecraftCos((src.yaw + 90.0f) * kDegToRad);
  const float ySin =
      worldgen::worldgen_math::minecraftSin((src.yaw + 90.0f) * kDegToRad);
  const float xCos =
      worldgen::worldgen_math::minecraftCos(-src.pitch * kDegToRad);
  const float xSin =
      worldgen::worldgen_math::minecraftSin(-src.pitch * kDegToRad);
  const float xCosUp =
      worldgen::worldgen_math::minecraftCos((-src.pitch + 90.0f) * kDegToRad);
  const float xSinUp =
      worldgen::worldgen_math::minecraftSin((-src.pitch + 90.0f) * kDegToRad);

  const Vec3 forwards{static_cast<double>(yCos * xCos),
                      static_cast<double>(xSin),
                      static_cast<double>(ySin * xCos)};
  const Vec3 up{static_cast<double>(yCos * xCosUp),
                static_cast<double>(xSinUp),
                static_cast<double>(ySin * xCosUp)};
  const Vec3 left{-(forwards.y * up.z - forwards.z * up.y),
                  -(forwards.z * up.x - forwards.x * up.z),
                  -(forwards.x * up.y - forwards.y * up.x)};
  const Vec3 origin = src.anchorPosition();
  return Vec3{
      origin.x + forwards.x * z.value + up.x * y.value + left.x * x.value,
      origin.y + forwards.y * z.value + up.y * y.value + left.y * x.value,
      origin.z + forwards.z * z.value + up.z * y.value + left.z * x.value};
}

Pos Coordinates::resolveBlockPos(const Source &src) const {
  const Vec3 v = resolve(src);
  return Pos{static_cast<int>(std::floor(v.x)),
             static_cast<int>(std::floor(v.y)),
             static_cast<int>(std::floor(v.z))};
}

std::pair<float, float> RotationCoord::resolve(const Source &src) const {
  return {static_cast<float>(yRot.resolve(src.yaw)),
          static_cast<float>(xRot.resolve(src.pitch))};
}

bool NumberRange::matches(double v) const noexcept {
  if (min && v < *min)
    return false;
  if (max && v > *max)
    return false;
  return true;
}

bool NumberRange::matchesSqr(double vSqr) const noexcept {
  if (min && vSqr < (*min) * (*min))
    return false;
  if (max && vSqr > (*max) * (*max))
    return false;
  return true;
}

// ---------------------------------------------------------------------------
// Coordinate & Range Parsers
// ---------------------------------------------------------------------------

std::optional<RelativeCoord> parseWorldCoordinate(StringReader &reader,
                                                  bool isDouble, bool center,
                                                  CommandSyntaxError *err) {
  if (reader.canRead() && reader.peek() == '^') {
    reader.setError(err, "argument.pos.mixed", {},
                    "Cannot mix world & local coordinates");
    return std::nullopt;
  }
  if (!reader.canRead()) {
    reader.setError(err,
                    isDouble ? "argument.pos.missing.double"
                             : "argument.pos.missing.int",
                    {}, "Expected coordinate");
    return std::nullopt;
  }
  bool relative = false;
  if (reader.peek() == '~') {
    relative = true;
    reader.skip();
  }
  const std::size_t start = reader.cursor();
  double value = 0.0;
  if (reader.canRead() && reader.peek() != ' ') {
    if (isDouble || relative) {
      auto d = reader.readDouble(err);
      if (!d)
        return std::nullopt;
      value = *d;
    } else {
      auto i = reader.readInt(err);
      if (!i)
        return std::nullopt;
      value = static_cast<double>(*i);
    }
  } else {
    if (!relative) {
      reader.setError(err,
                      isDouble ? "argument.pos.missing.double"
                               : "argument.pos.missing.int",
                      {}, "Expected coordinate");
      return std::nullopt;
    }
    return RelativeCoord{0.0, true};
  }
  if (isDouble && !relative && center) {
    const std::string_view slice =
        std::string_view(reader.string()).substr(start, reader.cursor() - start);
    if (slice.find('.') == std::string_view::npos)
      value += 0.5;
  }
  return RelativeCoord{value, relative};
}

namespace {

std::optional<Coordinates> parseLocalCoordinates(StringReader &reader,
                                                 CommandSyntaxError *err) {
  const std::size_t start = reader.cursor();
  auto readLocal = [&](double &out) -> bool {
    if (!reader.canRead()) {
      reader.setError(err, "argument.pos.missing.double", {},
                      "Expected local coordinate");
      return false;
    }
    if (reader.peek() != '^') {
      reader.setCursor(start);
      reader.setError(err, "argument.pos.mixed", {},
                      "Cannot mix local & world coordinates");
      return false;
    }
    reader.skip();
    if (reader.canRead() && reader.peek() != ' ') {
      auto d = reader.readDouble(err);
      if (!d)
        return false;
      out = *d;
    } else {
      out = 0.0;
    }
    return true;
  };
  double l = 0.0, u = 0.0, f = 0.0;
  if (!readLocal(l))
    return std::nullopt;
  if (!reader.canRead() || reader.peek() != ' ') {
    reader.setCursor(start);
    reader.setError(err, "argument.pos3d.incomplete", {},
                    "Incomplete local coordinates");
    return std::nullopt;
  }
  reader.skip();
  if (!readLocal(u)) {
    reader.setCursor(start);
    return std::nullopt;
  }
  if (!reader.canRead() || reader.peek() != ' ') {
    reader.setCursor(start);
    reader.setError(err, "argument.pos3d.incomplete", {},
                    "Incomplete local coordinates");
    return std::nullopt;
  }
  reader.skip();
  if (!readLocal(f)) {
    reader.setCursor(start);
    return std::nullopt;
  }
  return Coordinates{true, {l, true}, {u, true}, {f, true}};
}

std::optional<Coordinates> parseCoords3(StringReader &reader, bool isDouble,
                                        bool center, CommandSyntaxError *err) {
  if (reader.canRead() && reader.peek() == '^')
    return parseLocalCoordinates(reader, err);
  const std::size_t start = reader.cursor();
  auto x = parseWorldCoordinate(reader, isDouble, center, err);
  if (!x)
    return std::nullopt;
  if (!reader.canRead() || reader.peek() != ' ') {
    reader.setCursor(start);
    reader.setError(err, "argument.pos3d.incomplete", {},
                    "Incomplete coordinates");
    return std::nullopt;
  }
  reader.skip();
  auto y = parseWorldCoordinate(reader, isDouble, false, err);
  if (!y) {
    reader.setCursor(start);
    return std::nullopt;
  }
  if (!reader.canRead() || reader.peek() != ' ') {
    reader.setCursor(start);
    reader.setError(err, "argument.pos3d.incomplete", {},
                    "Incomplete coordinates");
    return std::nullopt;
  }
  reader.skip();
  auto z = parseWorldCoordinate(reader, isDouble, center, err);
  if (!z) {
    reader.setCursor(start);
    return std::nullopt;
  }
  return Coordinates{false, *x, *y, *z};
}

} // namespace

std::optional<Coordinates> parseBlockPos(StringReader &reader,
                                         CommandSyntaxError *err) {
  return parseCoords3(reader, false, false, err);
}

std::optional<Coordinates> parseVec3(StringReader &reader, bool centerIntegers,
                                     CommandSyntaxError *err) {
  return parseCoords3(reader, true, centerIntegers, err);
}

std::optional<Coordinates> parseColumnPos(StringReader &reader,
                                          CommandSyntaxError *err) {
  const std::size_t start = reader.cursor();
  auto x = parseWorldCoordinate(reader, false, false, err);
  if (!x)
    return std::nullopt;
  if (!reader.canRead() || reader.peek() != ' ') {
    reader.setCursor(start);
    reader.setError(err, "argument.pos2d.incomplete", {},
                    "Incomplete column pos");
    return std::nullopt;
  }
  reader.skip();
  auto z = parseWorldCoordinate(reader, false, false, err);
  if (!z) {
    reader.setCursor(start);
    return std::nullopt;
  }
  return Coordinates{false, *x, {0.0, false}, *z};
}

std::optional<Coordinates> parseVec2(StringReader &reader, bool centerIntegers,
                                     CommandSyntaxError *err) {
  const std::size_t start = reader.cursor();
  auto x = parseWorldCoordinate(reader, true, centerIntegers, err);
  if (!x)
    return std::nullopt;
  if (!reader.canRead() || reader.peek() != ' ') {
    reader.setCursor(start);
    reader.setError(err, "argument.pos2d.incomplete", {},
                    "Incomplete vec2");
    return std::nullopt;
  }
  reader.skip();
  auto z = parseWorldCoordinate(reader, true, centerIntegers, err);
  if (!z) {
    reader.setCursor(start);
    return std::nullopt;
  }
  return Coordinates{false, *x, {0.0, false}, *z};
}

std::optional<RotationCoord> parseRotation(StringReader &reader,
                                           CommandSyntaxError *err) {
  const std::size_t start = reader.cursor();
  if (!reader.canRead()) {
    reader.setError(err, "argument.rotation.incomplete", {},
                    "Expected rotation");
    return std::nullopt;
  }
  auto y = parseWorldCoordinate(reader, true, false, err);
  if (!y)
    return std::nullopt;
  if (!reader.canRead() || reader.peek() != ' ') {
    reader.setCursor(start);
    reader.setError(err, "argument.rotation.incomplete", {},
                    "Incomplete rotation");
    return std::nullopt;
  }
  reader.skip();
  auto x = parseWorldCoordinate(reader, true, false, err);
  if (!x) {
    reader.setCursor(start);
    return std::nullopt;
  }
  return RotationCoord{*y, *x};
}

std::optional<RelativeCoord> parseAngle(StringReader &reader,
                                        CommandSyntaxError *err) {
  if (!reader.canRead()) {
    reader.setError(err, "argument.angle.incomplete", {}, "Expected angle");
    return std::nullopt;
  }
  if (reader.peek() == '^') {
    reader.setError(err, "argument.pos.mixed", {},
                    "Cannot use local coordinate for angle");
    return std::nullopt;
  }
  const std::size_t start = reader.cursor();
  auto coord = parseWorldCoordinate(reader, true, false, err);
  if (!coord)
    return std::nullopt;
  if (!std::isfinite(coord->value)) {
    reader.setCursor(start);
    reader.setError(err, "argument.angle.invalid", {}, "Invalid angle");
    return std::nullopt;
  }
  coord->value = static_cast<double>(wrapDegrees(static_cast<float>(coord->value)));
  return coord;
}

namespace {

std::optional<double> readRangeBound(StringReader &reader, bool isInt,
                                     bool &hadToken, CommandSyntaxError *err) {
  const std::size_t start = reader.cursor();
  auto isAllowed = [&]() -> bool {
    const char c = reader.peek();
    if ((c >= '0' && c <= '9') || c == '-')
      return true;
    if (c == '.')
      return !reader.canRead(2) || reader.peek(1) != '.';
    return false;
  };
  while (reader.canRead() && isAllowed())
    reader.skip();
  const std::string_view token =
      std::string_view(reader.string()).substr(start, reader.cursor() - start);
  if (token.empty()) {
    hadToken = false;
    return std::nullopt;
  }
  hadToken = true;
  if (isInt) {
    int v = 0;
    const auto res = std::from_chars(token.data(), token.data() + token.size(), v);
    if (res.ec != std::errc{} || res.ptr != token.data() + token.size()) {
      reader.setCursor(start);
      reader.setError(err, "parsing.int.invalid", {std::string(token)},
                      "Invalid integer in range");
      return std::nullopt;
    }
    return static_cast<double>(v);
  }
  const std::string s(token);
  if (std::none_of(s.begin(), s.end(),
                   [](char c) { return c >= '0' && c <= '9'; })) {
    reader.setCursor(start);
    reader.setError(err, "parsing.double.invalid", {s},
                    "Invalid float in range");
    return std::nullopt;
  }
  char *end = nullptr;
  const double d = std::strtod(s.c_str(), &end);
  if (end != s.c_str() + s.size() || !std::isfinite(d)) {
    reader.setCursor(start);
    reader.setError(err, "parsing.double.invalid", {s},
                    "Invalid float in range");
    return std::nullopt;
  }
  return d;
}

std::optional<NumberRange> parseRangeImpl(StringReader &reader, bool isInt,
                                          CommandSyntaxError *err) {
  if (!reader.canRead()) {
    reader.setError(err, "argument.range.empty", {}, "Expected range");
    return std::nullopt;
  }
  const std::size_t start = reader.cursor();
  bool hadMin = false;
  auto minVal = readRangeBound(reader, isInt, hadMin, err);
  if (hadMin && !minVal) {
    reader.setCursor(start);
    return std::nullopt;
  }
  std::optional<double> maxVal;
  if (reader.canRead(2) && reader.peek() == '.' && reader.peek(1) == '.') {
    reader.skip();
    reader.skip();
    bool hadMax = false;
    maxVal = readRangeBound(reader, isInt, hadMax, err);
    if (hadMax && !maxVal) {
      reader.setCursor(start);
      return std::nullopt;
    }
  } else {
    maxVal = minVal;
  }
  if (!minVal && !maxVal) {
    reader.setCursor(start);
    reader.setError(err, "argument.range.empty", {}, "Empty range");
    return std::nullopt;
  }
  if (minVal && maxVal && *minVal > *maxVal) {
    reader.setCursor(start);
    reader.setError(err, "argument.range.swapped", {}, "Swapped range bounds");
    return std::nullopt;
  }
  return NumberRange{minVal, maxVal, isInt};
}

} // namespace

std::optional<NumberRange> parseIntRange(StringReader &reader,
                                         CommandSyntaxError *err) {
  return parseRangeImpl(reader, true, err);
}

std::optional<NumberRange> parseFloatRange(StringReader &reader,
                                           CommandSyntaxError *err) {
  return parseRangeImpl(reader, false, err);
}

// ---------------------------------------------------------------------------
// SNBT
// ---------------------------------------------------------------------------

std::optional<nbt::Tag> parseSnbtCompound(StringReader &reader,
                                          CommandSyntaxError *err) {
  return parseSnbtCompoundImpl(reader, 0, err);
}

std::optional<nbt::Tag> parseSnbtTag(StringReader &reader,
                                     CommandSyntaxError *err) {
  return parseSnbtValueImpl(reader, 0, err);
}

bool compareNbt(const nbt::Tag &expected, const nbt::Tag &actual,
                bool partialListMatches) {
  if (expected.type != actual.type)
    return false;
  if (expected.type == 10) {
    if (actual.compound.size() < expected.compound.size())
      return false;
    for (const auto &[k, ev] : expected.compound) {
      const auto it = actual.compound.find(k);
      if (it == actual.compound.end() ||
          !compareNbt(ev, it->second, partialListMatches)) {
        return false;
      }
    }
    return true;
  }
  if (expected.type == 9 && partialListMatches) {
    if (expected.list.empty())
      return actual.list.empty();
    if (actual.list.size() < expected.list.size())
      return false;
    for (const auto &ev : expected.list) {
      bool found = false;
      for (const auto &av : actual.list) {
        if (compareNbt(ev, av, partialListMatches)) {
          found = true;
          break;
        }
      }
      if (!found)
        return false;
    }
    return true;
  }
  return tagsEqual(expected, actual);
}

// ---------------------------------------------------------------------------
// EntitySelector & EntityTypeTags
// ---------------------------------------------------------------------------

bool isKnownEntityTypeTag(std::string_view tagId, std::string_view entityTypeId) {
  auto hasSuffix = [&](std::initializer_list<std::string_view> ids) {
    for (std::string_view id : ids)
      if (entityTypeId == id)
        return true;
    return false;
  };
  // TODO: replace this built-in subset with full data-pack entity_type tag loading.
  if (tagId == "minecraft:skeletons") {
    return hasSuffix({"minecraft:skeleton", "minecraft:stray",
                      "minecraft:wither_skeleton", "minecraft:bogged"});
  }
  if (tagId == "minecraft:zombies") {
    return hasSuffix({"minecraft:zombie", "minecraft:zombie_villager",
                      "minecraft:husk", "minecraft:drowned",
                      "minecraft:zombified_piglin"});
  }
  if (tagId == "minecraft:raiders") {
    return hasSuffix({"minecraft:evoker", "minecraft:pillager",
                      "minecraft:ravager", "minecraft:vindicator",
                      "minecraft:illusioner", "minecraft:witch"});
  }
  if (tagId == "minecraft:undead") {
    return isKnownEntityTypeTag("minecraft:skeletons", entityTypeId) ||
           isKnownEntityTypeTag("minecraft:zombies", entityTypeId) ||
           hasSuffix({"minecraft:wither", "minecraft:phantom",
                      "minecraft:skeleton_horse", "minecraft:zombie_horse",
                      "minecraft:zoglin"});
  }
  if (tagId == "minecraft:arrows") {
    return hasSuffix({"minecraft:arrow", "minecraft:spectral_arrow"});
  }
  if (tagId == "minecraft:illager") {
    return hasSuffix({"minecraft:evoker", "minecraft:illusioner",
                      "minecraft:pillager", "minecraft:vindicator"});
  }
  if (tagId == "minecraft:arthropod") {
    return hasSuffix({"minecraft:bee", "minecraft:endermite",
                      "minecraft:silverfish", "minecraft:spider",
                      "minecraft:cave_spider"});
  }
  if (tagId == "minecraft:aquatic") {
    return hasSuffix({"minecraft:turtle", "minecraft:axolotl",
                      "minecraft:guardian", "minecraft:elder_guardian",
                      "minecraft:cod", "minecraft:pufferfish",
                      "minecraft:salmon", "minecraft:tropical_fish",
                      "minecraft:dolphin", "minecraft:squid",
                      "minecraft:glow_squid", "minecraft:tadpole"});
  }
  if (tagId == "minecraft:boat") {
    return entityTypeId.ends_with("_boat") || entityTypeId.ends_with("_raft");
  }
  return false;
}

std::optional<EntitySelector>
parseEntitySelector(StringReader &reader, bool singleOnly, bool playersOnly,
                    CommandSyntaxError *err) {
  const std::size_t start = reader.cursor();
  if (!reader.canRead()) {
    reader.setError(err, "argument.entity.invalid", {}, "Expected selector");
    return std::nullopt;
  }

  EntitySelector sel;
  if (reader.peek() == '@') {
    sel.usesSelector = true;
    reader.skip();
    if (!reader.canRead()) {
      reader.setCursor(start);
      reader.setError(err, "argument.entity.selector.missing", {},
                      "Missing selector type");
      return std::nullopt;
    }
    const char var = reader.read();
    switch (var) {
    case 'p':
      sel.maxResults = 1;
      sel.includesEntities = false;
      sel.sort = SelectorSort::Nearest;
      sel.playersOnlyType = true;
      break;
    case 'a':
      sel.maxResults = std::numeric_limits<int>::max();
      sel.includesEntities = false;
      sel.sort = SelectorSort::Arbitrary;
      sel.playersOnlyType = true;
      break;
    case 'r':
      sel.maxResults = 1;
      sel.includesEntities = false;
      sel.sort = SelectorSort::Random;
      sel.playersOnlyType = true;
      break;
    case 's':
      sel.maxResults = 1;
      sel.includesEntities = true;
      sel.currentEntity = true;
      break;
    case 'e':
      sel.maxResults = std::numeric_limits<int>::max();
      sel.includesEntities = true;
      sel.sort = SelectorSort::Arbitrary;
      sel.aliveOnly = true;
      break;
    case 'n':
      sel.maxResults = 1;
      sel.includesEntities = true;
      sel.sort = SelectorSort::Nearest;
      sel.aliveOnly = true;
      break;
    default:
      reader.setCursor(start);
      reader.setError(err, "argument.entity.selector.unknown",
                      {std::string("@") + var}, "Unknown selector type");
      return std::nullopt;
    }

    if (reader.canRead() && reader.peek() == '[') {
      reader.skip();
      reader.skipWhitespace();
      bool hasNameEquals = false;
      bool hasNameNotEquals = false;
      bool hasGamemodeEquals = false;
      bool hasGamemodeNotEquals = false;
      bool hasTypeEquals = false;
      bool hasTypeInverse = false;
      bool isLimited = false;
      bool isSorted = false;

      auto shouldInvert = [&]() {
        reader.skipWhitespace();
        if (reader.canRead() && reader.peek() == '!') {
          reader.skip();
          reader.skipWhitespace();
          return true;
        }
        return false;
      };

      while (reader.canRead() && reader.peek() != ']') {
        reader.skipWhitespace();
        const std::size_t keyStart = reader.cursor();
        auto keyOpt = reader.readString(err);
        if (!keyOpt || keyOpt->empty()) {
          reader.setCursor(start);
          return std::nullopt;
        }
        const std::string &key = *keyOpt;
        reader.skipWhitespace();
        if (!reader.canRead() || reader.peek() != '=') {
          reader.setCursor(keyStart);
          reader.setError(err, "argument.entity.options.valueless", {key},
                          "Expected '=' after selector option");
          reader.setCursor(start);
          return std::nullopt;
        }
        reader.skip();
        reader.skipWhitespace();

        if (key == "x") {
          auto v = reader.readDouble(err);
          if (!v) {
            reader.setCursor(start);
            return std::nullopt;
          }
          sel.x = *v;
          sel.worldLimited = true;
        } else if (key == "y") {
          auto v = reader.readDouble(err);
          if (!v) {
            reader.setCursor(start);
            return std::nullopt;
          }
          sel.y = *v;
          sel.worldLimited = true;
        } else if (key == "z") {
          auto v = reader.readDouble(err);
          if (!v) {
            reader.setCursor(start);
            return std::nullopt;
          }
          sel.z = *v;
          sel.worldLimited = true;
        } else if (key == "dx") {
          auto v = reader.readDouble(err);
          if (!v) {
            reader.setCursor(start);
            return std::nullopt;
          }
          sel.deltaX = *v;
          sel.worldLimited = true;
        } else if (key == "dy") {
          auto v = reader.readDouble(err);
          if (!v) {
            reader.setCursor(start);
            return std::nullopt;
          }
          sel.deltaY = *v;
          sel.worldLimited = true;
        } else if (key == "dz") {
          auto v = reader.readDouble(err);
          if (!v) {
            reader.setCursor(start);
            return std::nullopt;
          }
          sel.deltaZ = *v;
          sel.worldLimited = true;
        } else if (key == "distance") {
          auto r = parseFloatRange(reader, err);
          if (!r || (r->min && *r->min < 0.0) || (r->max && *r->max < 0.0)) {
            reader.setCursor(start);
            reader.setError(err, "argument.entity.options.distance.negative", {},
                            "Distance cannot be negative");
            return std::nullopt;
          }
          sel.distance = *r;
          sel.worldLimited = true;
        } else if (key == "level") {
          auto r = parseIntRange(reader, err);
          if (!r || (r->min && *r->min < 0.0) || (r->max && *r->max < 0.0)) {
            reader.setCursor(start);
            reader.setError(err, "argument.entity.options.level.negative", {},
                            "Level cannot be negative");
            return std::nullopt;
          }
          sel.level = *r;
          sel.includesEntities = false;
        } else if (key == "x_rotation") {
          auto r = parseFloatRange(reader, err);
          if (!r) {
            reader.setCursor(start);
            return std::nullopt;
          }
          sel.rotX = *r;
        } else if (key == "y_rotation") {
          auto r = parseFloatRange(reader, err);
          if (!r) {
            reader.setCursor(start);
            return std::nullopt;
          }
          sel.rotY = *r;
        } else if (key == "limit") {
          if (sel.currentEntity || isLimited) {
            reader.setCursor(start);
            reader.setError(err, "argument.entity.options.inapplicable",
                            {"limit"}, "Option limit not applicable");
            return std::nullopt;
          }
          auto lim = reader.readInt(err);
          if (!lim || *lim < 1) {
            reader.setCursor(start);
            reader.setError(err, "argument.entity.options.limit.toosmall", {},
                            "Limit must be at least 1");
            return std::nullopt;
          }
          sel.maxResults = *lim;
          isLimited = true;
        } else if (key == "sort") {
          if (sel.currentEntity || isSorted) {
            reader.setCursor(start);
            reader.setError(err, "argument.entity.options.inapplicable",
                            {"sort"}, "Option sort not applicable");
            return std::nullopt;
          }
          const std::string sname = reader.readUnquotedString();
          if (sname == "nearest")
            sel.sort = SelectorSort::Nearest;
          else if (sname == "furthest")
            sel.sort = SelectorSort::Furthest;
          else if (sname == "random")
            sel.sort = SelectorSort::Random;
          else if (sname == "arbitrary")
            sel.sort = SelectorSort::Arbitrary;
          else {
            reader.setCursor(start);
            reader.setError(err, "argument.entity.options.sort.irreversible",
                            {sname}, "Unknown sort mode");
            return std::nullopt;
          }
          isSorted = true;
        } else if (key == "name") {
          if (hasNameEquals) {
            reader.setCursor(start);
            reader.setError(err, "argument.entity.options.inapplicable",
                            {"name"}, "Duplicate name option");
            return std::nullopt;
          }
          const bool inv = shouldInvert();
          if (hasNameNotEquals && !inv) {
            reader.setCursor(start);
            reader.setError(err, "argument.entity.options.inapplicable",
                            {"name"}, "Inapplicable name option");
            return std::nullopt;
          }
          auto nm = reader.readString(err);
          if (!nm) {
            reader.setCursor(start);
            return std::nullopt;
          }
          if (inv)
            hasNameNotEquals = true;
          else
            hasNameEquals = true;
          sel.nameFilters.push_back({std::move(*nm), inv});
        } else if (key == "tag") {
          const bool inv = shouldInvert();
          const std::string t = reader.readUnquotedString();
          sel.tagFilters.push_back({t, inv});
        } else if (key == "gamemode") {
          if (hasGamemodeEquals) {
            reader.setCursor(start);
            reader.setError(err, "argument.entity.options.inapplicable",
                            {"gamemode"}, "Duplicate gamemode option");
            return std::nullopt;
          }
          const bool inv = shouldInvert();
          if (hasGamemodeNotEquals && !inv) {
            reader.setCursor(start);
            reader.setError(err, "argument.entity.options.inapplicable",
                            {"gamemode"}, "Inapplicable gamemode option");
            return std::nullopt;
          }
          auto gm = parseGameMode(reader, err);
          if (!gm) {
            reader.setCursor(start);
            return std::nullopt;
          }
          sel.includesEntities = false;
          if (inv)
            hasGamemodeNotEquals = true;
          else
            hasGamemodeEquals = true;
          sel.gameModeFilters.push_back({*gm, inv});
        } else if (key == "type") {
          if (hasTypeEquals) {
            reader.setCursor(start);
            reader.setError(err, "argument.entity.options.inapplicable",
                            {"type"}, "Duplicate type option");
            return std::nullopt;
          }
          const bool inv = shouldInvert();
          if (hasTypeInverse && !inv) {
            reader.setCursor(start);
            reader.setError(err, "argument.entity.options.inapplicable",
                            {"type"}, "Inapplicable type option");
            return std::nullopt;
          }
          if (inv)
            hasTypeInverse = true;
          reader.skipWhitespace();
          bool isTag = false;
          if (reader.canRead() && reader.peek() == '#') {
            isTag = true;
            reader.skip();
            reader.skipWhitespace();
          }
          auto id = reader.readIdentifier(err);
          if (!id) {
            reader.setCursor(start);
            return std::nullopt;
          }
          if (!isTag) {
            if (!entityType(*id)) {
              reader.setCursor(start);
              reader.setError(err, "argument.entity.options.type.invalid",
                              {*id}, "Unknown entity type");
              return std::nullopt;
            }
            if (*id == "minecraft:player" && !inv)
              sel.includesEntities = false;
            if (!inv)
              hasTypeEquals = true;
          }
          sel.typeFilters.push_back({std::move(*id), isTag, inv});
        } else if (key == "nbt") {
          const bool inv = shouldInvert();
          auto nbtCompound = parseSnbtCompound(reader, err);
          if (!nbtCompound) {
            reader.setCursor(start);
            return std::nullopt;
          }
          sel.nbtFilters.push_back({std::move(*nbtCompound), inv});
        } else {
          reader.setCursor(start);
          reader.setError(err, "argument.entity.options.unknown", {key},
                          "Unknown selector option");
          return std::nullopt;
        }

        reader.skipWhitespace();
        if (reader.canRead()) {
          if (reader.peek() == ',') {
            reader.skip();
            reader.skipWhitespace();
            continue;
          }
          if (reader.peek() == ']')
            break;
          reader.setCursor(start);
          reader.setError(err, "argument.entity.options.unterminated", {},
                          "Expected ',' or ']' in selector options");
          return std::nullopt;
        }
      }
      if (!reader.canRead() || reader.peek() != ']') {
        reader.setCursor(start);
        reader.setError(err, "argument.entity.options.unterminated", {},
                        "Unterminated selector options");
        return std::nullopt;
      }
      reader.skip();
    }
  } else {
    auto nameOpt = reader.readString(err);
    if (!nameOpt) {
      reader.setCursor(start);
      return std::nullopt;
    }
    std::string canon;
    if (auto words = parseUuidString(*nameOpt, canon)) {
      sel.entityUuid = *words;
      sel.includesEntities = true;
    } else {
      if (nameOpt->empty() || nameOpt->size() > 16) {
        reader.setCursor(start);
        reader.setError(err, "argument.entity.invalid", {},
                        "Invalid player name or UUID");
        return std::nullopt;
      }
      sel.playerName = std::move(*nameOpt);
      sel.includesEntities = false;
    }
    sel.maxResults = 1;
  }

  if (singleOnly && sel.maxResults > 1) {
    reader.setCursor(start);
    reader.setError(
        err,
        playersOnly ? "argument.player.toomany" : "argument.entity.toomany",
        {}, "Too many entities selected");
    return std::nullopt;
  }
  if (playersOnly && sel.includesEntities && !sel.isSelfSelector()) {
    reader.setCursor(start);
    reader.setError(err, "argument.player.entities", {},
                    "Only players may be selected");
    return std::nullopt;
  }
  return sel;
}

std::vector<Entity *> EntitySelector::findEntities(const Context &ctx,
                                                   const Source &src) const {
  std::vector<Entity *> result;
  if (playerName) {
    for (World *w : collectTargetWorlds(ctx, src, false)) {
      for (Entity *p : w->players()) {
        auto *sp = dynamic_cast<ServerPlayer *>(p);
        if (sp && iequalsAscii(sp->username, *playerName))
          return {sp};
      }
    }
    return result;
  }
  if (entityUuid) {
    for (World *w : collectTargetWorlds(ctx, src, false)) {
      for (const auto &ent : w->entities) {
        if (ent && !ent->isRemoved() && ent->uuid == *entityUuid)
          return {ent.get()};
      }
    }
    return result;
  }

  const Vec3 origin{x.value_or(src.position.x), y.value_or(src.position.y),
                    z.value_or(src.position.z)};
  std::optional<Aabb> absAabb;
  if (deltaX || deltaY || deltaZ) {
    absAabb =
        buildDeltaAabb(deltaX.value_or(0.0), deltaY.value_or(0.0),
                       deltaZ.value_or(0.0))
            .move(origin);
  } else if (distance && distance->max) {
    const double r = *distance->max;
    absAabb = Aabb{-r, -r, -r, r + 1.0, r + 1.0, r + 1.0}.move(origin);
  }

  if (currentEntity) {
    if (src.entity &&
        entityMatchesSelector(*this, *src.entity, origin, absAabb)) {
      result.push_back(src.entity);
    }
    return result;
  }

  for (World *w : collectTargetWorlds(ctx, src, worldLimited)) {
    for (const auto &ent : w->entities) {
      if (!ent || ent->isRemoved())
        continue;
      if (entityMatchesSelector(*this, *ent, origin, absAabb))
        result.push_back(ent.get());
    }
  }

  if (result.size() > 1) {
    switch (sort) {
    case SelectorSort::Nearest:
      std::stable_sort(result.begin(), result.end(),
                       [&](const Entity *a, const Entity *b) {
                         return a->distanceToSqr(origin) <
                                b->distanceToSqr(origin);
                       });
      break;
    case SelectorSort::Furthest:
      std::stable_sort(result.begin(), result.end(),
                       [&](const Entity *a, const Entity *b) {
                         return a->distanceToSqr(origin) >
                                b->distanceToSqr(origin);
                       });
      break;
    case SelectorSort::Random: {
      std::mt19937_64 rng(
          src.world ? static_cast<std::uint64_t>(src.world->gameTime())
                    : 0x9E3779B97F4A7C15ULL);
      std::shuffle(result.begin(), result.end(), rng);
      break;
    }
    case SelectorSort::Arbitrary:
      break;
    }
  }
  if (static_cast<int>(result.size()) > maxResults)
    result.resize(static_cast<std::size_t>(maxResults));
  return result;
}

Entity *EntitySelector::findSingleEntity(const Context &ctx, const Source &src,
                                         CommandSyntaxError *err) const {
  auto list = findEntities(ctx, src);
  if (list.empty()) {
    if (err)
      *err = {"argument.entity.notfound.entity", {}, 0, "No entity was found"};
    return nullptr;
  }
  if (list.size() > 1) {
    if (err)
      *err = {"argument.entity.toomany", {}, 0, "Only one entity is allowed"};
    return nullptr;
  }
  return list.front();
}

std::vector<ServerPlayer *>
EntitySelector::findPlayers(const Context &ctx, const Source &src) const {
  std::vector<ServerPlayer *> result;
  if (playerName) {
    for (World *w : collectTargetWorlds(ctx, src, false)) {
      for (Entity *p : w->players()) {
        auto *sp = dynamic_cast<ServerPlayer *>(p);
        if (sp && iequalsAscii(sp->username, *playerName))
          return {sp};
      }
    }
    return result;
  }
  if (entityUuid) {
    for (World *w : collectTargetWorlds(ctx, src, false)) {
      for (Entity *p : w->players()) {
        auto *sp = dynamic_cast<ServerPlayer *>(p);
        if (sp && sp->uuid == *entityUuid)
          return {sp};
      }
    }
    return result;
  }

  const Vec3 origin{x.value_or(src.position.x), y.value_or(src.position.y),
                    z.value_or(src.position.z)};
  std::optional<Aabb> absAabb;
  if (deltaX || deltaY || deltaZ) {
    absAabb =
        buildDeltaAabb(deltaX.value_or(0.0), deltaY.value_or(0.0),
                       deltaZ.value_or(0.0))
            .move(origin);
  } else if (distance && distance->max) {
    const double r = *distance->max;
    absAabb = Aabb{-r, -r, -r, r + 1.0, r + 1.0, r + 1.0}.move(origin);
  }

  if (currentEntity) {
    if (auto *sp = dynamic_cast<ServerPlayer *>(src.entity)) {
      if (entityMatchesSelector(*this, *sp, origin, absAabb))
        result.push_back(sp);
    }
    return result;
  }

  for (World *w : collectTargetWorlds(ctx, src, worldLimited)) {
    for (Entity *p : w->players()) {
      auto *sp = dynamic_cast<ServerPlayer *>(p);
      if (!sp || sp->isRemoved())
        continue;
      if (entityMatchesSelector(*this, *sp, origin, absAabb))
        result.push_back(sp);
    }
  }

  if (result.size() > 1) {
    switch (sort) {
    case SelectorSort::Nearest:
      std::stable_sort(result.begin(), result.end(),
                       [&](const ServerPlayer *a, const ServerPlayer *b) {
                         return a->distanceToSqr(origin) <
                                b->distanceToSqr(origin);
                       });
      break;
    case SelectorSort::Furthest:
      std::stable_sort(result.begin(), result.end(),
                       [&](const ServerPlayer *a, const ServerPlayer *b) {
                         return a->distanceToSqr(origin) >
                                b->distanceToSqr(origin);
                       });
      break;
    case SelectorSort::Random: {
      std::mt19937_64 rng(
          src.world ? static_cast<std::uint64_t>(src.world->gameTime())
                    : 0x9E3779B97F4A7C15ULL);
      std::shuffle(result.begin(), result.end(), rng);
      break;
    }
    case SelectorSort::Arbitrary:
      break;
    }
  }
  if (static_cast<int>(result.size()) > maxResults)
    result.resize(static_cast<std::size_t>(maxResults));
  return result;
}

ServerPlayer *EntitySelector::findSinglePlayer(const Context &ctx,
                                               const Source &src,
                                               CommandSyntaxError *err) const {
  auto list = findPlayers(ctx, src);
  if (list.empty()) {
    if (err)
      *err = {"argument.entity.notfound.player", {}, 0, "No player was found"};
    return nullptr;
  }
  if (list.size() > 1) {
    if (err)
      *err = {"argument.player.toomany", {}, 0, "Only one player is allowed"};
    return nullptr;
  }
  return list.front();
}

// ---------------------------------------------------------------------------
// BlockStateInput & BlockPredicateInput
// ---------------------------------------------------------------------------

bool BlockStateInput::place(World &world, Pos pos, int flags) const {
  if (!world.setBlock(pos, state, flags))
    return false;
  if (nbt && state.block().hasBlockEntity()) {
    nbt::Tag full = *nbt;
    full.type = 10;
    auto putInt = [&](const char *k, int v) {
      nbt::Tag t;
      t.type = 3;
      t.number = v;
      full.compound[k] = t;
    };
    putInt("x", pos.x);
    putInt("y", pos.y);
    putInt("z", pos.z);
    const auto &desc = blockEntityTypeDesc(state.block().blockEntityType());
    if (!desc.id.empty() && !full.get("id")) {
      nbt::Tag idTag;
      idTag.type = 8;
      idTag.text = std::string(desc.id);
      full.compound["id"] = std::move(idTag);
    }
    if (auto be = loadBlockEntityFromNbt(full, state))
      world.setBlockEntity(std::move(be));
  }
  return true;
}

std::optional<BlockStateInput>
parseBlockStateInput(StringReader &reader, bool allowNbt,
                     CommandSyntaxError *err) {
  const std::size_t start = reader.cursor();
  if (reader.canRead() && reader.peek() == '#') {
    reader.setError(err, "argument.block.tag.disallowed", {},
                    "Block tags are not allowed here");
    return std::nullopt;
  }
  auto id = reader.readIdentifier(err);
  if (!id) {
    reader.setCursor(start);
    return std::nullopt;
  }
  const Block *block = findBlockByName(*id);
  if (!block) {
    reader.setCursor(start);
    reader.setError(err, "argument.block.id.invalid", {*id},
                    "Unknown block type");
    return std::nullopt;
  }
  BlockStateInput out;
  out.state = block->defaultState();

  if (reader.canRead() && reader.peek() == '[') {
    reader.skip();
    reader.skipWhitespace();
    while (reader.canRead() && reader.peek() != ']') {
      reader.skipWhitespace();
      auto propName = reader.readString(err);
      if (!propName || propName->empty()) {
        reader.setCursor(start);
        return std::nullopt;
      }
      const Property *prop = block->stateDefinition().find(*propName);
      if (!prop) {
        reader.setCursor(start);
        reader.setError(err, "argument.block.property.unknown",
                        {*id, *propName}, "Unknown block property");
        return std::nullopt;
      }
      if (!out.specifiedProperties.insert(*propName).second) {
        reader.setCursor(start);
        reader.setError(err, "argument.block.property.duplicate",
                        {*propName, *id}, "Duplicate block property");
        return std::nullopt;
      }
      reader.skipWhitespace();
      if (!reader.expect('=', err)) {
        reader.setCursor(start);
        return std::nullopt;
      }
      reader.skipWhitespace();
      auto propVal = reader.readString(err);
      if (!propVal || propVal->empty()) {
        reader.setCursor(start);
        reader.setError(err, "argument.block.property.novalue",
                        {*propName, *id}, "Expected property value");
        return std::nullopt;
      }
      std::uint32_t idx = 0;
      if (!prop->indexOf(*propVal, idx)) {
        reader.setCursor(start);
        reader.setError(err, "argument.block.property.invalid",
                        {*id, *propVal, *propName}, "Invalid property value");
        return std::nullopt;
      }
      out.state = out.state.with(*propName, *propVal);
      reader.skipWhitespace();
      if (reader.canRead() && reader.peek() == ',') {
        reader.skip();
        reader.skipWhitespace();
        continue;
      }
      if (reader.canRead() && reader.peek() == ']')
        break;
      reader.setCursor(start);
      reader.setError(err, "argument.block.property.unclosed", {},
                      "Expected ']' after block properties");
      return std::nullopt;
    }
    if (!reader.expect(']', err)) {
      reader.setCursor(start);
      return std::nullopt;
    }
  }

  if (allowNbt && reader.canRead() && reader.peek() == '{') {
    auto nbt = parseSnbtCompound(reader, err);
    if (!nbt) {
      reader.setCursor(start);
      return std::nullopt;
    }
    out.nbt = std::move(*nbt);
  }
  return out;
}

bool BlockPredicateInput::matches(const World &world, Pos pos) const {
  if (!world.isLoaded(pos))
    return false;
  const BlockState actual = world.getBlock(pos);
  if (isTag) {
    if (!world.hasBlockTag(actual, id).value_or(false))
      return false;
    for (const auto &[k, v] : properties) {
      const Property *prop = actual.block().stateDefinition().find(k);
      if (!prop)
        return false;
      std::uint32_t idx = 0;
      if (!prop->indexOf(v, idx))
        return false;
      if (actual.getView(k) != v)
        return false;
    }
  } else {
    if (!state || !actual.is(state->block()))
      return false;
    for (const auto &[k, v] : properties) {
      if (actual.getView(k) != v)
        return false;
    }
  }
  if (!nbt)
    return true;
  const auto be = world.getBlockEntity(pos);
  if (!be)
    return false;
  const nbt::Tag actualNbt = saveBlockEntityWithId(*be);
  return compareNbt(*nbt, actualNbt, true);
}

bool BlockPredicateInput::matches(const BlockState &actual,
                                  const BlockEntity *blockEntity) const {
  if (isTag) {
    if (!blockHasTag(actual, id).value_or(false))
      return false;
    for (const auto &[k, v] : properties) {
      const Property *prop = actual.block().stateDefinition().find(k);
      if (!prop)
        return false;
      std::uint32_t idx = 0;
      if (!prop->indexOf(v, idx))
        return false;
      if (actual.getView(k) != v)
        return false;
    }
  } else {
    if (!state || !actual.is(state->block()))
      return false;
    for (const auto &[k, v] : properties) {
      if (actual.getView(k) != v)
        return false;
    }
  }
  if (!nbt)
    return true;
  if (!blockEntity)
    return false;
  const nbt::Tag actualNbt = saveBlockEntityWithId(*blockEntity);
  return compareNbt(*nbt, actualNbt, true);
}

std::optional<BlockPredicateInput>
parseBlockPredicateInput(StringReader &reader, CommandSyntaxError *err) {
  const std::size_t start = reader.cursor();
  BlockPredicateInput out;
  if (reader.canRead() && reader.peek() == '#') {
    out.isTag = true;
    reader.skip();
    auto id = reader.readIdentifier(err);
    if (!id) {
      reader.setCursor(start);
      return std::nullopt;
    }
    static const BlockTagRegistry kBuiltinBlockTags;
    if (!kBuiltinBlockTags.entries().contains(*id)) {
      reader.setCursor(start);
      reader.setError(err, "arguments.block.tag.unknown", {*id},
                      "Unknown block tag");
      return std::nullopt;
    }
    out.id = std::move(*id);
    if (reader.canRead() && reader.peek() == '[') {
      reader.skip();
      reader.skipWhitespace();
      while (reader.canRead() && reader.peek() != ']') {
        reader.skipWhitespace();
        auto propName = reader.readString(err);
        if (!propName || propName->empty()) {
          reader.setCursor(start);
          return std::nullopt;
        }
        if (out.properties.contains(*propName)) {
          reader.setCursor(start);
          reader.setError(err, "argument.block.property.duplicate",
                          {*propName, out.id}, "Duplicate block property");
          return std::nullopt;
        }
        reader.skipWhitespace();
        if (!reader.expect('=', err)) {
          reader.setCursor(start);
          return std::nullopt;
        }
        reader.skipWhitespace();
        auto propVal = reader.readString(err);
        if (!propVal || propVal->empty()) {
          reader.setCursor(start);
          return std::nullopt;
        }
        out.properties.emplace(std::move(*propName), std::move(*propVal));
        reader.skipWhitespace();
        if (reader.canRead() && reader.peek() == ',') {
          reader.skip();
          reader.skipWhitespace();
          continue;
        }
        if (reader.canRead() && reader.peek() == ']')
          break;
        reader.setCursor(start);
        reader.setError(err, "argument.block.property.unclosed", {},
                        "Unclosed block properties");
        return std::nullopt;
      }
      if (!reader.expect(']', err)) {
        reader.setCursor(start);
        return std::nullopt;
      }
    }
    if (reader.canRead() && reader.peek() == '{') {
      auto nbt = parseSnbtCompound(reader, err);
      if (!nbt) {
        reader.setCursor(start);
        return std::nullopt;
      }
      out.nbt = std::move(*nbt);
    }
    return out;
  }

  auto stateInput = parseBlockStateInput(reader, true, err);
  if (!stateInput) {
    reader.setCursor(start);
    return std::nullopt;
  }
  out.isTag = false;
  out.id = stateInput->state.name();
  out.state = stateInput->state;
  for (const auto &k : stateInput->specifiedProperties)
    out.properties.emplace(k, stateInput->state.get(k));
  out.nbt = std::move(stateInput->nbt);
  return out;
}

// ---------------------------------------------------------------------------
// ItemInput & ItemPredicateInput
// ---------------------------------------------------------------------------

ItemStack ItemInput::createStack(int count) const {
  if (!item)
    return {};
  ItemStack s = stack;
  s.setItem(item);
  s.count = count;
  return s;
}

std::optional<ItemInput> parseItemInput(StringReader &reader,
                                        CommandSyntaxError *err) {
  const std::size_t start = reader.cursor();
  auto id = reader.readIdentifier(err);
  if (!id) {
    reader.setCursor(start);
    return std::nullopt;
  }
  const Item *item = itemByName(*id);
  if (!item) {
    reader.setCursor(start);
    reader.setError(err, "argument.item.id.invalid", {*id}, "Unknown item");
    return std::nullopt;
  }
  ItemInput out;
  out.item = item;
  out.stack = ItemStack(item, 1);

  if (reader.canRead() && reader.peek() == '[') {
    reader.skip();
    reader.skipWhitespace();
    ItemComponentData compData;
    std::set<std::string> visited;
    while (reader.canRead() && reader.peek() != ']') {
      reader.skipWhitespace();
      if (reader.canRead() && reader.peek() == '!') {
        reader.skip();
        auto cname = reader.readIdentifier(err);
        if (!cname) {
          reader.setCursor(start);
          return std::nullopt;
        }
        if (!visited.insert(*cname).second) {
          reader.setCursor(start);
          reader.setError(err, "arguments.item.component.repeated", {*cname},
                          "Repeated component");
          return std::nullopt;
        }
        out.removedComponents.insert(std::move(*cname));
        reader.skipWhitespace();
      } else {
        auto cname = reader.readIdentifier(err);
        if (!cname) {
          reader.setCursor(start);
          return std::nullopt;
        }
        if (!visited.insert(*cname).second) {
          reader.setCursor(start);
          reader.setError(err, "arguments.item.component.repeated", {*cname},
                          "Repeated component");
          return std::nullopt;
        }
        reader.skipWhitespace();
        if (!reader.expect('=', err)) {
          reader.setCursor(start);
          return std::nullopt;
        }
        reader.skipWhitespace();
        auto val = parseSnbtTag(reader, err);
        if (!val) {
          reader.setCursor(start);
          return std::nullopt;
        }
        if (*cname == "minecraft:damage" && val->type >= 1 && val->type <= 4) {
          compData.damage = static_cast<int>(val->number);
        } else if (*cname == "minecraft:max_damage" && val->type >= 1 &&
                   val->type <= 4) {
          compData.maxDamage = static_cast<int>(val->number);
        } else if (*cname == "minecraft:max_stack_size" && val->type >= 1 &&
                   val->type <= 4) {
          compData.maxStackSize = static_cast<int>(val->number);
        } else if (*cname == "minecraft:repair_cost" && val->type >= 1 &&
                   val->type <= 4) {
          compData.repairCost = static_cast<int>(val->number);
        } else if (*cname == "minecraft:unbreakable") {
          compData.unbreakable = true;
        } else if (*cname == "minecraft:custom_name" && val->type == 8) {
          compData.customName = val->text;
        } else if (*cname == "minecraft:item_name" && val->type == 8) {
          compData.itemName = val->text;
        } else if (*cname == "minecraft:dyed_color" && val->type >= 1 &&
                   val->type <= 4) {
          compData.dyedColor = static_cast<std::uint32_t>(val->number);
        } else if (*cname == "minecraft:enchantments" && val->type == 10) {
          for (const auto &[ek, ev] : val->compound) {
            if (ev.type >= 1 && ev.type <= 4) {
              auto norm = normalizeCommandIdentifier(ek);
              compData.enchantments[norm.value_or(ek)] =
                  static_cast<int>(ev.number);
            }
          }
        } else if (*cname == "minecraft:stored_enchantments" &&
                   val->type == 10) {
          for (const auto &[ek, ev] : val->compound) {
            if (ev.type >= 1 && ev.type <= 4) {
              auto norm = normalizeCommandIdentifier(ek);
              compData.storedEnchantments[norm.value_or(ek)] =
                  static_cast<int>(ev.number);
            }
          }
        } else if (*cname == "minecraft:block_state" && val->type == 10) {
          for (const auto &[pk, pv] : val->compound) {
            if (pv.type == 8)
              compData.blockState[pk] = pv.text;
          }
        } else if (*cname == "minecraft:potion_contents") {
          if (val->type == 8) {
            compData.potionId = normalizeCommandIdentifier(val->text).value_or(val->text);
          } else if (val->type == 10) {
            if (const auto *pid = val->get("potion"); pid && pid->type == 8) {
              compData.potionId =
                  normalizeCommandIdentifier(pid->text).value_or(pid->text);
            }
            if (const auto *cc = val->get("custom_color");
                cc && cc->type >= 1 && cc->type <= 4) {
              compData.potionCustomColor = static_cast<std::int32_t>(cc->number);
            }
          }
        } else {
          compData.extraComponents[*cname] = std::move(*val);
        }
        reader.skipWhitespace();
      }
      if (reader.canRead() && reader.peek() == ',') {
        reader.skip();
        reader.skipWhitespace();
        if (!reader.canRead()) {
          reader.setCursor(start);
          reader.setError(err, "arguments.item.component.expected", {},
                          "Expected component");
          return std::nullopt;
        }
        continue;
      }
      if (reader.canRead() && reader.peek() == ']')
        break;
      reader.setCursor(start);
      reader.setError(err, "arguments.item.component.expected", {},
                      "Expected ',' or ']' in item components");
      return std::nullopt;
    }
    if (!reader.expect(']', err)) {
      reader.setCursor(start);
      return std::nullopt;
    }
    if (!compData.empty())
      out.stack = withItemComponents(std::move(out.stack), std::move(compData));
  }
  return out;
}

bool ItemPredicateInput::matches(const ItemStack &stack) const {
  if (stack.empty())
    return false;
  switch (kind) {
  case Kind::Any:
    break;
  case Kind::Item:
    if (!stack.is(item))
      return false;
    break;
  case Kind::Tag:
    if (!stack.item() || !itemHasTag(*stack.item(), id).value_or(false))
      return false;
    break;
  }
  if (componentsPredicate && componentsPredicate->type == 10) {
    const nbt::Tag encoded = encodeItemStackNbt(stack);
    const nbt::Tag *actualComps = encoded.get("components");
    if (!actualComps)
      return componentsPredicate->compound.empty();
    if (!compareNbt(*componentsPredicate, *actualComps, true))
      return false;
  }
  return true;
}

std::optional<ItemPredicateInput>
parseItemPredicateInput(StringReader &reader, CommandSyntaxError *err) {
  const std::size_t start = reader.cursor();
  if (!reader.canRead()) {
    reader.setError(err, "argument.item.id.invalid", {},
                    "Expected item predicate");
    return std::nullopt;
  }
  ItemPredicateInput out;
  if (reader.peek() == '*') {
    reader.skip();
    out.kind = ItemPredicateInput::Kind::Any;
    out.id = "*";
  } else if (reader.peek() == '#') {
    reader.skip();
    auto id = reader.readIdentifier(err);
    if (!id) {
      reader.setCursor(start);
      return std::nullopt;
    }
    if (itemsInTag(*id).empty()) {
      static const ItemTagRegistry kBuiltinItemTags;
      if (!kBuiltinItemTags.entries().contains(*id)) {
        reader.setCursor(start);
        reader.setError(err, "arguments.item.tag.unknown", {*id},
                        "Unknown item tag");
        return std::nullopt;
      }
    }
    out.kind = ItemPredicateInput::Kind::Tag;
    out.id = std::move(*id);
  } else {
    auto id = reader.readIdentifier(err);
    if (!id) {
      reader.setCursor(start);
      return std::nullopt;
    }
    const Item *item = itemByName(*id);
    if (!item) {
      reader.setCursor(start);
      reader.setError(err, "argument.item.id.invalid", {*id}, "Unknown item");
      return std::nullopt;
    }
    out.kind = ItemPredicateInput::Kind::Item;
    out.id = std::move(*id);
    out.item = item;
  }

  if (reader.canRead() && reader.peek() == '[') {
    reader.skip();
    reader.skipWhitespace();
    nbt::Tag compPred;
    compPred.type = 10;
    while (reader.canRead() && reader.peek() != ']') {
      reader.skipWhitespace();
      auto cname = reader.readIdentifier(err);
      if (!cname) {
        reader.setCursor(start);
        return std::nullopt;
      }
      reader.skipWhitespace();
      if (reader.canRead() && (reader.peek() == '=' || reader.peek() == '~')) {
        reader.skip();
        reader.skipWhitespace();
        auto val = parseSnbtTag(reader, err);
        if (!val) {
          reader.setCursor(start);
          return std::nullopt;
        }
        compPred.compound[*cname] = std::move(*val);
      }
      reader.skipWhitespace();
      if (reader.canRead() && reader.peek() == ',') {
        reader.skip();
        reader.skipWhitespace();
        continue;
      }
      if (reader.canRead() && reader.peek() == ']')
        break;
      reader.setCursor(start);
      return std::nullopt;
    }
    if (!reader.expect(']', err)) {
      reader.setCursor(start);
      return std::nullopt;
    }
    if (!compPred.compound.empty())
      out.componentsPredicate = std::move(compPred);
  }
  return out;
}

// ---------------------------------------------------------------------------
// ParticleInput
// ---------------------------------------------------------------------------

const std::vector<std::string> &vanillaParticleNames() {
  static const std::vector<std::string> kParticles = {
      "minecraft:angry_villager", "minecraft:block", "minecraft:block_marker",
      "minecraft:bubble", "minecraft:cloud", "minecraft:copper_fire_flame",
      "minecraft:crit", "minecraft:damage_indicator", "minecraft:dragon_breath",
      "minecraft:dripping_lava", "minecraft:falling_lava",
      "minecraft:landing_lava", "minecraft:dripping_water",
      "minecraft:falling_water", "minecraft:dust",
      "minecraft:dust_color_transition", "minecraft:effect",
      "minecraft:elder_guardian", "minecraft:enchanted_hit",
      "minecraft:enchant", "minecraft:end_rod", "minecraft:entity_effect",
      "minecraft:explosion_emitter", "minecraft:explosion", "minecraft:gust",
      "minecraft:small_gust", "minecraft:gust_emitter_large",
      "minecraft:gust_emitter_small", "minecraft:sonic_boom",
      "minecraft:falling_dust", "minecraft:firework", "minecraft:fishing",
      "minecraft:flame", "minecraft:infested", "minecraft:cherry_leaves",
      "minecraft:pale_oak_leaves", "minecraft:tinted_leaves",
      "minecraft:sculk_soul", "minecraft:sculk_charge",
      "minecraft:sculk_charge_pop", "minecraft:soul_fire_flame",
      "minecraft:soul", "minecraft:flash", "minecraft:happy_villager",
      "minecraft:composter", "minecraft:heart", "minecraft:instant_effect",
      "minecraft:item", "minecraft:vibration", "minecraft:trail",
      "minecraft:pause_mob_growth", "minecraft:reset_mob_growth",
      "minecraft:item_slime", "minecraft:item_cobweb",
      "minecraft:item_snowball", "minecraft:large_smoke", "minecraft:lava",
      "minecraft:mycelium", "minecraft:note", "minecraft:poof",
      "minecraft:portal", "minecraft:rain", "minecraft:smoke",
      "minecraft:white_smoke", "minecraft:sneeze", "minecraft:spit",
      "minecraft:squid_ink", "minecraft:sweep_attack",
      "minecraft:totem_of_undying", "minecraft:underwater",
      "minecraft:splash", "minecraft:witch", "minecraft:bubble_pop",
      "minecraft:current_down", "minecraft:bubble_column_up",
      "minecraft:nautilus", "minecraft:dolphin",
      "minecraft:campfire_cosy_smoke", "minecraft:campfire_signal_smoke",
      "minecraft:dripping_honey", "minecraft:falling_honey",
      "minecraft:landing_honey", "minecraft:falling_nectar",
      "minecraft:falling_spore_blossom", "minecraft:ash",
      "minecraft:crimson_spore", "minecraft:warped_spore",
      "minecraft:spore_blossom_air", "minecraft:dripping_obsidian_tear",
      "minecraft:falling_obsidian_tear", "minecraft:landing_obsidian_tear",
      "minecraft:reverse_portal", "minecraft:white_ash",
      "minecraft:small_flame", "minecraft:snowflake",
      "minecraft:dripping_dripstone_lava", "minecraft:falling_dripstone_lava",
      "minecraft:dripping_dripstone_water", "minecraft:falling_dripstone_water",
      "minecraft:glow_squid_ink", "minecraft:glow", "minecraft:wax_on",
      "minecraft:wax_off", "minecraft:electric_spark", "minecraft:scrape",
      "minecraft:shriek", "minecraft:egg_crack", "minecraft:dust_plume",
      "minecraft:trial_spawner_detection",
      "minecraft:trial_spawner_detection_ominous",
      "minecraft:vault_connection", "minecraft:dust_pillar",
      "minecraft:ominous_spawning", "minecraft:raid_omen",
      "minecraft:trial_omen", "minecraft:block_crumble", "minecraft:firefly",
  };
  return kParticles;
}

std::optional<ParticleInput> parseParticleInput(StringReader &reader,
                                                CommandSyntaxError *err) {
  const std::size_t start = reader.cursor();
  auto id = reader.readIdentifier(err);
  if (!id) {
    reader.setCursor(start);
    return std::nullopt;
  }
  const auto &known = vanillaParticleNames();
  if (std::find(known.begin(), known.end(), *id) == known.end()) {
    reader.setCursor(start);
    reader.setError(err, "particle.notFound", {*id}, "Unknown particle");
    return std::nullopt;
  }

  nbt::Tag opts;
  opts.type = 10;
  if (reader.canRead() && reader.peek() == '{') {
    auto parsed = parseSnbtCompound(reader, err);
    if (!parsed) {
      reader.setCursor(start);
      return std::nullopt;
    }
    opts = std::move(*parsed);
  }

  ParticleInput out;
  out.particleId = *id;

  if (*id == "minecraft:block" || *id == "minecraft:block_marker" ||
      *id == "minecraft:falling_dust" || *id == "minecraft:dust_pillar" ||
      *id == "minecraft:block_crumble") {
    const nbt::Tag *bs = opts.get("block_state");
    auto state = bs ? parseBlockStateFromNbt(*bs) : std::nullopt;
    if (!state) {
      reader.setCursor(start);
      reader.setError(err, "particle.invalidOptions", {*id},
                      "Expected block_state option");
      return std::nullopt;
    }
    out.payload = BlockParticlePayload{*state};
  } else if (*id == "minecraft:item") {
    const nbt::Tag *it = opts.get("item");
    ItemStack stack;
    if (it && it->type == 8) {
      auto itemId = normalizeCommandIdentifier(it->text);
      if (itemId)
        stack = itemStack(*itemId, 1);
    } else if (it && it->type == 10) {
      if (const auto decoded = decodeItemStackNbt(*it))
        stack = *decoded;
    }
    if (stack.empty()) {
      reader.setCursor(start);
      reader.setError(err, "particle.invalidOptions", {*id},
                      "Expected item option");
      return std::nullopt;
    }
    out.payload = ItemParticlePayload{std::move(stack)};
  } else if (*id == "minecraft:entity_effect" ||
             *id == "minecraft:tinted_leaves" || *id == "minecraft:flash") {
    const nbt::Tag *c = opts.get("color");
    auto argb = c ? parseArgbColorTag(*c) : std::nullopt;
    if (!argb) {
      reader.setCursor(start);
      reader.setError(err, "particle.invalidOptions", {*id},
                      "Expected color option");
      return std::nullopt;
    }
    out.payload = ColorParticlePayload{*argb};
  } else if (*id == "minecraft:dust") {
    const nbt::Tag *c = opts.get("color");
    const nbt::Tag *s = opts.get("scale");
    auto rgb = c ? parseRgbColorTag(*c) : std::nullopt;
    if (!rgb || !s) {
      reader.setCursor(start);
      reader.setError(err, "particle.invalidOptions", {*id},
                      "Expected color and scale options");
      return std::nullopt;
    }
    out.payload = DustParticlePayload{*rgb, static_cast<float>(tagAsDouble(*s, 1.0))};
  } else if (*id == "minecraft:dust_color_transition") {
    const nbt::Tag *fc = opts.get("from_color");
    const nbt::Tag *tc = opts.get("to_color");
    const nbt::Tag *s = opts.get("scale");
    auto frgb = fc ? parseRgbColorTag(*fc) : std::nullopt;
    auto trgb = tc ? parseRgbColorTag(*tc) : std::nullopt;
    if (!frgb || !trgb || !s) {
      reader.setCursor(start);
      reader.setError(err, "particle.invalidOptions", {*id},
                      "Expected from_color, to_color and scale");
      return std::nullopt;
    }
    out.payload = DustColorTransitionPayload{
        *frgb, *trgb, static_cast<float>(tagAsDouble(*s, 1.0))};
  } else if (*id == "minecraft:dragon_breath") {
    const nbt::Tag *p = opts.get("power");
    out.payload = PowerParticlePayload{
        p ? static_cast<float>(tagAsDouble(*p, 1.0)) : 1.0f};
  } else if (*id == "minecraft:effect" || *id == "minecraft:instant_effect") {
    const nbt::Tag *c = opts.get("color");
    const nbt::Tag *p = opts.get("power");
    const std::int32_t rgb =
        c ? parseRgbColorTag(*c).value_or(-1) : -1;
    const float power = p ? static_cast<float>(tagAsDouble(*p, 1.0)) : 1.0f;
    out.payload = SpellParticlePayload{rgb, power};
  } else if (*id == "minecraft:sculk_charge") {
    const nbt::Tag *r = opts.get("roll");
    if (!r) {
      reader.setCursor(start);
      reader.setError(err, "particle.invalidOptions", {*id},
                      "Expected roll option");
      return std::nullopt;
    }
    out.payload = SculkChargeParticlePayload{static_cast<float>(tagAsDouble(*r))};
  } else if (*id == "minecraft:shriek") {
    const nbt::Tag *d = opts.get("delay");
    if (!d) {
      reader.setCursor(start);
      reader.setError(err, "particle.invalidOptions", {*id},
                      "Expected delay option");
      return std::nullopt;
    }
    out.payload = ShriekParticlePayload{static_cast<std::int32_t>(d->number)};
  } else if (*id == "minecraft:vibration") {
    const nbt::Tag *dest = opts.get("destination");
    const nbt::Tag *arr = opts.get("arrival_in_ticks");
    if (!dest || dest->type != 10 || !arr) {
      reader.setCursor(start);
      reader.setError(err, "particle.invalidOptions", {*id},
                      "Expected destination and arrival_in_ticks");
      return std::nullopt;
    }
    VibrationParticlePayload vp;
    vp.isEntity = false;
    if (const nbt::Tag *posTag = dest->get("pos");
        posTag && (posTag->type == 11 || posTag->type == 9)) {
      if (posTag->type == 11 && posTag->ints.size() == 3)
        vp.blockPos = {posTag->ints[0], posTag->ints[1], posTag->ints[2]};
      else if (posTag->type == 9 && posTag->list.size() == 3)
        vp.blockPos = {static_cast<int>(posTag->list[0].number),
                       static_cast<int>(posTag->list[1].number),
                       static_cast<int>(posTag->list[2].number)};
    }
    vp.arrivalInTicks = static_cast<std::int32_t>(arr->number);
    out.payload = vp;
  } else if (*id == "minecraft:trail") {
    const nbt::Tag *target = opts.get("target");
    const nbt::Tag *color = opts.get("color");
    const nbt::Tag *dur = opts.get("duration");
    auto rgb = color ? parseRgbColorTag(*color) : std::nullopt;
    if (!target || target->type != 9 || target->list.size() != 3 || !rgb ||
        !dur) {
      reader.setCursor(start);
      reader.setError(err, "particle.invalidOptions", {*id},
                      "Expected target, color, and duration");
      return std::nullopt;
    }
    out.payload = TrailParticlePayload{
        Vec3{tagAsDouble(target->list[0]), tagAsDouble(target->list[1]),
             tagAsDouble(target->list[2])},
        *rgb, static_cast<std::int32_t>(dur->number)};
  } else {
    out.payload = SimpleParticlePayload{};
  }
  return out;
}

// ---------------------------------------------------------------------------
// Scalar / Enum Argument Parsers
// ---------------------------------------------------------------------------

std::optional<SwizzleMask> parseSwizzle(StringReader &reader,
                                        CommandSyntaxError *err) {
  const std::size_t start = reader.cursor();
  SwizzleMask mask;
  while (reader.canRead() && reader.peek() != ' ') {
    const char c = reader.read();
    std::uint8_t bit = 0;
    if (c == 'x')
      bit = SwizzleMask::kX;
    else if (c == 'y')
      bit = SwizzleMask::kY;
    else if (c == 'z')
      bit = SwizzleMask::kZ;
    else {
      reader.setCursor(start);
      reader.setError(err, "arguments.swizzle.invalid", {}, "Invalid swizzle");
      return std::nullopt;
    }
    if ((mask.mask & bit) != 0) {
      reader.setCursor(start);
      reader.setError(err, "arguments.swizzle.invalid", {},
                      "Duplicate axis in swizzle");
      return std::nullopt;
    }
    mask.mask |= bit;
  }
  if (mask.mask == 0) {
    reader.setCursor(start);
    reader.setError(err, "arguments.swizzle.invalid", {}, "Empty swizzle");
    return std::nullopt;
  }
  return mask;
}

std::optional<EntityAnchor> parseEntityAnchor(StringReader &reader,
                                              CommandSyntaxError *err) {
  const std::size_t start = reader.cursor();
  const std::string s = reader.readUnquotedString();
  if (s == "feet")
    return EntityAnchor::Feet;
  if (s == "eyes")
    return EntityAnchor::Eyes;
  reader.setCursor(start);
  reader.setError(err, "argument.anchor.invalid", {s}, "Invalid entity anchor");
  return std::nullopt;
}

std::optional<GameMode> parseGameMode(StringReader &reader,
                                      CommandSyntaxError *err) {
  const std::size_t start = reader.cursor();
  const std::string s = reader.readUnquotedString();
  if (s == "survival")
    return GameMode::Survival;
  if (s == "creative")
    return GameMode::Creative;
  if (s == "adventure")
    return GameMode::Adventure;
  if (s == "spectator")
    return GameMode::Spectator;
  reader.setCursor(start);
  reader.setError(err, "argument.gamemode.invalid", {s}, "Invalid gamemode");
  return std::nullopt;
}

std::optional<TemplateRotation>
parseTemplateRotation(StringReader &reader, CommandSyntaxError *err) {
  const std::size_t start = reader.cursor();
  const std::string s = reader.readUnquotedString();
  if (s == "none")
    return TemplateRotation::None;
  if (s == "clockwise_90")
    return TemplateRotation::Clockwise90;
  if (s == "180")
    return TemplateRotation::Clockwise180;
  if (s == "counterclockwise_90")
    return TemplateRotation::Counterclockwise90;
  reader.setCursor(start);
  reader.setError(err, "argument.enum.invalid", {s}, "Invalid rotation");
  return std::nullopt;
}

std::optional<TemplateMirror>
parseTemplateMirror(StringReader &reader, CommandSyntaxError *err) {
  const std::size_t start = reader.cursor();
  const std::string s = reader.readUnquotedString();
  if (s == "none")
    return TemplateMirror::None;
  if (s == "left_right")
    return TemplateMirror::LeftRight;
  if (s == "front_back")
    return TemplateMirror::FrontBack;
  reader.setCursor(start);
  reader.setError(err, "argument.enum.invalid", {s}, "Invalid mirror");
  return std::nullopt;
}

std::optional<UuidValue> parseUuid(StringReader &reader,
                                   CommandSyntaxError *err) {
  const std::size_t start = reader.cursor();
  const std::string_view rem = reader.getRemaining();
  std::size_t len = 0;
  while (len < rem.size()) {
    const char c = rem[len];
    if ((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') ||
        (c >= 'A' && c <= 'F') || c == '-') {
      ++len;
    } else {
      break;
    }
  }
  std::string canon;
  if (auto words = parseUuidString(rem.substr(0, len), canon)) {
    reader.setCursor(start + len);
    return UuidValue{*words, std::move(canon)};
  }
  reader.setCursor(start);
  reader.setError(err, "argument.uuid.invalid", {}, "Invalid UUID");
  return std::nullopt;
}

const std::vector<std::string> &vanillaColorNames() {
  static const std::vector<std::string> kColors = {
      "black",       "dark_blue",  "dark_green", "dark_aqua",
      "dark_red",    "dark_purple","gold",       "gray",
      "dark_gray",   "blue",       "green",      "aqua",
      "red",         "light_purple","yellow",    "white",
      "reset",
  };
  return kColors;
}

std::optional<std::string> parseColor(StringReader &reader,
                                      CommandSyntaxError *err) {
  const std::size_t start = reader.cursor();
  const std::string s = reader.readUnquotedString();
  const auto &colors = vanillaColorNames();
  if (std::find(colors.begin(), colors.end(), s) != colors.end())
    return s;
  reader.setCursor(start);
  reader.setError(err, "argument.color.invalid", {s}, "Unknown color");
  return std::nullopt;
}

std::optional<int> parseTimeDuration(StringReader &reader, int minTicks,
                                     CommandSyntaxError *err) {
  const std::size_t start = reader.cursor();
  auto value = reader.readFloat(err);
  if (!value)
    return std::nullopt;
  const std::string unit = reader.readUnquotedString();
  int factor = 0;
  if (unit == "d")
    factor = 24000;
  else if (unit == "s")
    factor = 20;
  else if (unit == "t" || unit.empty())
    factor = 1;
  if (factor == 0) {
    reader.setCursor(start);
    reader.setError(err, "argument.time.invalid_unit", {unit},
                    "Invalid time unit");
    return std::nullopt;
  }
  const float scaled = (*value) * static_cast<float>(factor);
  int ticks = 0;
  if (!std::isnan(scaled)) {
    const double rounded = std::floor(static_cast<double>(scaled) + 0.5);
    if (rounded <= std::numeric_limits<int>::min())
      ticks = std::numeric_limits<int>::min();
    else if (rounded >= std::numeric_limits<int>::max())
      ticks = std::numeric_limits<int>::max();
    else
      ticks = static_cast<int>(rounded);
  }
  if (ticks < minTicks) {
    reader.setCursor(start);
    reader.setError(err, "argument.time.tick_count_too_low",
                    {std::to_string(minTicks), std::to_string(ticks)},
                    "Time tick count too low");
    return std::nullopt;
  }
  return ticks;
}

} // namespace tuff::command
