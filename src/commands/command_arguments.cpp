#include "tuff/world/entity/entity_section_manager.hpp"
#include "commands/command_arguments_internal.hpp"
#include "tuff/commands/command_arguments.hpp"
#include "tuff/commands/command.hpp"
#include "tuff/world/block/block_tags.hpp"
#include "tuff/world/block/entity/block_entity.hpp"
#include "tuff/world/entity/entity_base.hpp"
#include "tuff/world/entity/entity_codec.hpp"
#include "tuff/world/entity/player.hpp"
#include "tuff/world/item/item.hpp"
#include "tuff/world/item/item_tags.hpp"
#include "tuff/world/level/advancement_system.hpp"
#include "tuff/world/level/server_worlds.hpp"
#include "tuff/world/level/world.hpp"
#include "tuff/world/levelgen/value_providers.hpp"
#include "tuff/world/loot/loot_table.hpp"
#include "tuff/world/loot/loot_table_registry.hpp"
#include "tuff/world/scores/scoreboard.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <charconv>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <limits>
#include <random>
#include <set>

namespace tuff::command {
namespace arg_detail {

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
  if (a.type() != b.type())
    return false;
  switch (a.type()) {
  case 0:
    return true;
  case 1:
  case 2:
  case 3:
  case 4:
    return a.asNumber() == b.asNumber();
  case 5:
    return static_cast<float>(a.asReal()) == static_cast<float>(b.asReal());
  case 6:
    return a.asReal() == b.asReal();
  case 7:
    return a.asBytes() == b.asBytes();
  case 8:
    return a.asStringView() == b.asStringView();
  case 9: {
    const auto &la = a.asList();
    const auto &lb = b.asList();
    if (la.size() != lb.size())
      return false;
    for (std::size_t i = 0; i < la.size(); ++i) {
      if (!tagsEqual(la[i], lb[i]))
        return false;
    }
    return true;
  }
  case 10: {
    const auto &ca = a.asCompound();
    const auto &cb = b.asCompound();
    if (ca.size() != cb.size())
      return false;
    for (const auto &[k, v] : ca) {
      const nbt::Tag *rhs = cb.get(k);
      if (!rhs || !tagsEqual(v, *rhs))
        return false;
    }
    return true;
  }
  case 11:
    return a.asInts() == b.asInts();
  case 12:
    return a.asLongs() == b.asLongs();
  default:
    return false;
  }
}

bool parseNumberToken(std::string_view token, nbt::Tag &out) {
  if (token.empty())
    return false;
  if (token == "true") {
    out = nbt::Tag::makeByte(1);
    return true;
  }
  if (token == "false") {
    out = nbt::Tag::makeByte(0);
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
      out = nbt::Tag::makeByte(static_cast<std::int8_t>(signedMag));
      return true;
    }
    if (targetType == 's') {
      if (uval > 0xFFFFULL)
        return false;
      out = nbt::Tag::makeShort(static_cast<std::int16_t>(signedMag));
      return true;
    }
    if (targetType == 'i') {
      if (uval > 0xFFFFFFFFULL)
        return false;
      out = nbt::Tag::makeInt(static_cast<std::int32_t>(signedMag));
      return true;
    }
    if (targetType == 'l') {
      out = nbt::Tag::makeLong(static_cast<std::int64_t>(signedMag));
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
        out = nbt::Tag::makeByte(static_cast<std::int8_t>(uval));
        return true;
      }
      if (targetType == 's' && uval <= 0xFFFFULL) {
        out = nbt::Tag::makeShort(static_cast<std::int16_t>(uval));
        return true;
      }
      if (targetType == 'i' && uval <= 0xFFFFFFFFULL) {
        out = nbt::Tag::makeInt(static_cast<std::int32_t>(uval));
        return true;
      }
      if (targetType == 'l') {
        out = nbt::Tag::makeLong(static_cast<std::int64_t>(uval));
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
      out = nbt::Tag::makeByte(static_cast<std::int8_t>(sval));
      return true;
    }
    if (targetType == 's') {
      if (sval < std::numeric_limits<std::int16_t>::min() ||
          sval > std::numeric_limits<std::int16_t>::max())
        return false;
      out = nbt::Tag::makeShort(static_cast<std::int16_t>(sval));
      return true;
    }
    if (targetType == 'i') {
      if (sval < std::numeric_limits<std::int32_t>::min() ||
          sval > std::numeric_limits<std::int32_t>::max())
        return false;
      out = nbt::Tag::makeInt(static_cast<std::int32_t>(sval));
      return true;
    }
    if (targetType == 'l') {
      out = nbt::Tag::makeLong(sval);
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
    out = nbt::Tag::makeFloat(fval);
    return true;
  }
  out = nbt::Tag::makeDouble(dval);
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
  nbt::Tag compound = nbt::Tag::makeCompound();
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
    compound.put(std::move(key), std::move(*val));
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

bool parseSnbtTypedArrayElement(std::string_view token, char arrType,
                                std::int64_t &outValue) {
  // Matches Java 26.1 SnbtGrammar.ArrayPrefix.buildNumber +
  // IntegerLiteral.create (SnbtGrammar.java:682-874).
  if (token.empty())
    return false;
  bool negative = false;
  std::size_t pos = 0;
  if (token[pos] == '-') {
    negative = true;
    ++pos;
  } else if (token[pos] == '+') {
    ++pos;
  }
  if (pos >= token.size())
    return false;

  int base = 10;
  if (pos + 2 <= token.size() && token[pos] == '0' &&
      (token[pos + 1] == 'x' || token[pos + 1] == 'X')) {
    base = 16;
    pos += 2;
  } else if (pos + 2 <= token.size() && token[pos] == '0' &&
             (token[pos + 1] == 'b' || token[pos + 1] == 'B')) {
    base = 2;
    pos += 2;
  }
  if (pos >= token.size())
    return false;

  std::string_view body = token.substr(pos);
  char typeSuffix = '\0';
  char signedPrefix = '\0'; // '\0' = default, 's' = signed, 'u' = unsigned

  if (!body.empty()) {
    const char last = static_cast<char>(
        std::tolower(static_cast<unsigned char>(body.back())));
    if (base == 16) {
      // In hex numerals, 'b'/'B' is a valid hex digit, so it is only a byte
      // type suffix when preceded by explicit 'u'/'s' signedness prefix.
      if (last == 's' || last == 'i' || last == 'l') {
        typeSuffix = last;
        body.remove_suffix(1);
        if (!body.empty()) {
          const char pre = static_cast<char>(
              std::tolower(static_cast<unsigned char>(body.back())));
          if (pre == 'u' || pre == 's') {
            signedPrefix = pre;
            body.remove_suffix(1);
          }
        }
      } else if (last == 'b' && body.size() >= 2) {
        const char pre = static_cast<char>(
            std::tolower(static_cast<unsigned char>(body[body.size() - 2])));
        if (pre == 'u' || pre == 's') {
          typeSuffix = 'b';
          signedPrefix = pre;
          body.remove_suffix(2);
        }
      }
    } else if (last == 'b' || last == 's' || last == 'i' || last == 'l') {
      typeSuffix = last;
      body.remove_suffix(1);
      if (!body.empty()) {
        const char pre = static_cast<char>(
            std::tolower(static_cast<unsigned char>(body.back())));
        if (pre == 'u' || pre == 's') {
          signedPrefix = pre;
          body.remove_suffix(1);
        }
      }
    }
  }
  if (body.empty() || body.front() == '_' || body.back() == '_')
    return false;

  std::string digits;
  digits.reserve(body.size());
  for (char c : body) {
    if (c == '_')
      continue;
    if (base == 10) {
      if (c < '0' || c > '9')
        return false;
    } else if (base == 2) {
      if (c != '0' && c != '1')
        return false;
    } else {
      if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') ||
            (c >= 'A' && c <= 'F'))) {
        return false;
      }
    }
    digits.push_back(c);
  }
  if (digits.empty())
    return false;
  if (base == 10 && digits.size() > 1 && digits[0] == '0')
    return false;

  const char defaultType =
      (arrType == 'B') ? 'b' : (arrType == 'I' ? 'i' : 'l');
  const char actualType = typeSuffix ? typeSuffix : defaultType;
  if (arrType == 'B') {
    if (actualType != 'b')
      return false;
  } else if (arrType == 'I') {
    if (actualType != 'b' && actualType != 's' && actualType != 'i')
      return false;
  } else if (arrType == 'L') {
    if (actualType != 'b' && actualType != 's' && actualType != 'i' &&
        actualType != 'l') {
      return false;
    }
  } else {
    return false;
  }

  const bool isSigned =
      signedPrefix != '\0' ? (signedPrefix == 's') : (base == 10);
  if (!isSigned) {
    if (negative)
      return false;
    std::uint64_t uval = 0;
    const auto res = std::from_chars(digits.data(), digits.data() + digits.size(),
                                     uval, base);
    if (res.ec != std::errc{} || res.ptr != digits.data() + digits.size())
      return false;
    switch (actualType) {
    case 'b':
      if (uval > 0xFFULL)
        return false;
      outValue = static_cast<std::int8_t>(uval);
      return true;
    case 's':
      if (uval > 0xFFFFULL)
        return false;
      outValue = static_cast<std::int16_t>(uval);
      return true;
    case 'i':
      if (uval > 0xFFFFFFFFULL)
        return false;
      outValue = static_cast<std::int32_t>(uval);
      return true;
    case 'l':
      outValue = static_cast<std::int64_t>(uval);
      return true;
    default:
      return false;
    }
  }

  std::string signedDigits;
  signedDigits.reserve(digits.size() + (negative ? 1 : 0));
  if (negative)
    signedDigits.push_back('-');
  signedDigits.append(digits);

  std::int64_t sval = 0;
  const auto res = std::from_chars(
      signedDigits.data(), signedDigits.data() + signedDigits.size(), sval, base);
  if (res.ec != std::errc{} ||
      res.ptr != signedDigits.data() + signedDigits.size()) {
    return false;
  }
  switch (actualType) {
  case 'b':
    if (sval < std::numeric_limits<std::int8_t>::min() ||
        sval > std::numeric_limits<std::int8_t>::max()) {
      return false;
    }
    outValue = static_cast<std::int8_t>(sval);
    return true;
  case 's':
    if (sval < std::numeric_limits<std::int16_t>::min() ||
        sval > std::numeric_limits<std::int16_t>::max()) {
      return false;
    }
    outValue = static_cast<std::int16_t>(sval);
    return true;
  case 'i':
    if (sval < std::numeric_limits<std::int32_t>::min() ||
        sval > std::numeric_limits<std::int32_t>::max()) {
      return false;
    }
    outValue = static_cast<std::int32_t>(sval);
    return true;
  case 'l':
    outValue = sval;
    return true;
  default:
    return false;
  }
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

  // Check for typed array prefix: B; I; L; allowing optional whitespace between
  // the prefix letter and `;` (matching Java 26.1 SnbtGrammar.java:623-646 +
  // StringReaderTerms.java:55-58).
  const std::size_t afterOpen = reader.cursor();
  char arrType = '\0';
  if (reader.canRead() &&
      (reader.peek() == 'B' || reader.peek() == 'I' || reader.peek() == 'L')) {
    const char candidate = reader.read();
    reader.skipWhitespace();
    if (reader.canRead() && reader.peek() == ';') {
      reader.skip(); // ';'
      arrType = candidate;
    } else {
      reader.setCursor(afterOpen);
    }
  }
  if (arrType != '\0') {
    reader.skipWhitespace();
    nbt::Tag arr = arrType == 'B'
                       ? nbt::Tag::makeByteArray()
                       : (arrType == 'I' ? nbt::Tag::makeIntArray()
                                         : nbt::Tag::makeLongArray());
    while (reader.canRead() && reader.peek() != ']') {
      reader.skipWhitespace();
      const std::string elemToken = reader.readUnquotedString();
      std::int64_t elemValue = 0;
      if (!parseSnbtTypedArrayElement(elemToken, arrType, elemValue)) {
        reader.setCursor(start);
        reader.setError(err, "snbt.parser.invalid_array_element_type", {},
                        "Invalid typed array element");
        return std::nullopt;
      }
      if (arrType == 'B') {
        arr.asBytes().push_back(static_cast<std::int8_t>(elemValue));
      } else if (arrType == 'I') {
        arr.asInts().push_back(static_cast<std::int32_t>(elemValue));
      } else {
        arr.asLongs().push_back(elemValue);
      }
      reader.skipWhitespace();
      if (reader.canRead() && reader.peek() == ',') {
        reader.skip();
        reader.skipWhitespace();
        if (reader.canRead() && reader.peek() == ']')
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

  std::vector<nbt::Tag> items;
  while (reader.canRead() && reader.peek() != ']') {
    reader.skipWhitespace();
    auto elem = parseSnbtValueImpl(reader, depth + 1, err);
    if (!elem) {
      reader.setCursor(start);
      return std::nullopt;
    }
    items.push_back(std::move(*elem));
    reader.skipWhitespace();
    if (reader.canRead() && reader.peek() == ',') {
      reader.skip();
      reader.skipWhitespace();
      if (reader.canRead() && reader.peek() == ']')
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
  // Java 26.1 ListTag stores mixed/heterogeneous elements natively in memory
  // (SnbtGrammar.java:654-656, NbtOps.java:345-347); binary NBT wrapping is
  // handled transparently at serialization boundaries in nbt.cpp.
  return nbt::Tag::makeList(0, std::move(items));
}

bool isAllowedToStartSnbtUnquoted(char c) noexcept {
  return !((c >= '0' && c <= '9') || c == '.' || c == '+' || c == '-');
}

// Matches Java 26.1 java.util.UUID.fromString + UUIDUtil.uuidToIntArray
// (SnbtOperations.java:54-73, UUIDUtil.java:61-69): accepts 5 dash-separated
// hex groups each up to 16 hex digits, combined via the same shifts/ORs.
bool parseSnbtUuidString(std::string_view s,
                         std::array<std::int32_t, 4> &out) noexcept {
  std::array<std::uint64_t, 5> groups{};
  std::size_t pos = 0;
  for (std::size_t g = 0; g < 5; ++g) {
    const std::size_t dash = s.find('-', pos);
    if (g < 4 && dash == std::string_view::npos)
      return false;
    if (g == 4 && dash != std::string_view::npos)
      return false;
    const std::string_view part =
        (g < 4) ? s.substr(pos, dash - pos) : s.substr(pos);
    if (part.empty() || part.size() > 16)
      return false;
    std::uint64_t val = 0;
    for (char ch : part) {
      std::uint64_t nib = 0;
      if (ch >= '0' && ch <= '9')
        nib = static_cast<std::uint64_t>(ch - '0');
      else if (ch >= 'a' && ch <= 'f')
        nib = static_cast<std::uint64_t>(10 + (ch - 'a'));
      else if (ch >= 'A' && ch <= 'F')
        nib = static_cast<std::uint64_t>(10 + (ch - 'A'));
      else
        return false;
      val = (val << 4) | nib;
    }
    groups[g] = val;
    if (g < 4)
      pos = dash + 1;
  }
  std::uint64_t msb = groups[0];
  msb = (msb << 16) | groups[1];
  msb = (msb << 16) | groups[2];
  const std::uint64_t lsb = (groups[3] << 48) | groups[4];
  out[0] = static_cast<std::int32_t>(msb >> 32);
  out[1] = static_cast<std::int32_t>(msb & 0xFFFFFFFFULL);
  out[2] = static_cast<std::int32_t>(lsb >> 32);
  out[3] = static_cast<std::int32_t>(lsb & 0xFFFFFFFFULL);
  return true;
}

// Matches Java Number.byteValue() = (byte)intValue() used by
// DynamicOps.getBooleanValue on NbtOps (SnbtOperations.java:45-53).
std::int8_t javaDoubleToByte(double d) noexcept {
  if (std::isnan(d))
    return 0;
  if (d >= 2147483647.0)
    return static_cast<std::int8_t>(std::numeric_limits<std::int32_t>::max());
  if (d <= -2147483648.0)
    return static_cast<std::int8_t>(std::numeric_limits<std::int32_t>::min());
  return static_cast<std::int8_t>(static_cast<std::int32_t>(d));
}

std::optional<nbt::Tag> parseSnbtValueImpl(StringReader &reader, int depth,
                                           CommandSyntaxError *err) {
  if (depth > 64) {
    reader.setError(err, "snbt.parser.depth", {}, "SNBT depth limit exceeded");
    return std::nullopt;
  }
  reader.skipWhitespace();
  if (!reader.canRead()) {
    reader.setError(err, "argument.nbt.expected.value", {},
                    "Expected NBT value");
    return std::nullopt;
  }
  const std::size_t start = reader.cursor();
  const char c = reader.peek();
  if (c == '{')
    return parseSnbtCompoundImpl(reader, depth, err);
  if (c == '[')
    return parseSnbtListOrArrayImpl(reader, depth, err);
  if (c == '"' || c == '\'') {
    auto s = parseSnbtQuotedString(reader, err);
    if (!s)
      return std::nullopt;
    return nbt::Tag::makeString(*s);
  }
  const std::string token = reader.readUnquotedString();
  if (token.empty()) {
    reader.setError(err, "argument.nbt.expected.value", {},
                    "Expected NBT value");
    return std::nullopt;
  }

  // Matches Java 26.1 SnbtGrammar.java:551-581 + SnbtOperations.java:31-74:
  // Built-in SNBT operations: bool(arg), uuid(arg).
  const std::size_t afterToken = reader.cursor();
  reader.skipWhitespace();
  if (reader.canRead() && reader.peek() == '(') {
    if (!isAllowedToStartSnbtUnquoted(token.front())) {
      reader.setCursor(start);
      reader.setError(err, "snbt.parser.invalid_unquoted_start", {},
                      "Invalid unquoted string start");
      return std::nullopt;
    }
    reader.skip(); // '('
    reader.skipWhitespace();
    std::vector<nbt::Tag> args;
    while (reader.canRead() && reader.peek() != ')') {
      reader.skipWhitespace();
      auto arg = parseSnbtValueImpl(reader, depth + 1, err);
      if (!arg) {
        reader.setCursor(start);
        return std::nullopt;
      }
      args.push_back(std::move(*arg));
      reader.skipWhitespace();
      if (reader.canRead() && reader.peek() == ',') {
        reader.skip();
        reader.skipWhitespace();
        if (reader.canRead() && reader.peek() == ')')
          break;
      } else {
        break;
      }
    }
    reader.skipWhitespace();
    if (!reader.expect(')', err)) {
      reader.setCursor(start);
      return std::nullopt;
    }
    if (token == "bool" && args.size() == 1) {
      const nbt::Tag &arg = args[0];
      if (arg.isInteger())
        return nbt::Tag::makeByte(
            static_cast<std::int8_t>(arg.asNumber()) != 0 ? 1 : 0);
      if (arg.isFloat() || arg.isDouble())
        return nbt::Tag::makeByte(javaDoubleToByte(arg.asReal()) != 0 ? 1 : 0);
      reader.setCursor(start);
      reader.setError(err, "snbt.parser.expected_number_or_boolean", {},
                      "Expected number or boolean argument for bool()");
      return std::nullopt;
    }
    if (token == "uuid" && args.size() == 1) {
      const nbt::Tag &arg = args[0];
      std::array<std::int32_t, 4> ints{};
      if (!arg.isString() || !parseSnbtUuidString(arg.asStringView(), ints)) {
        reader.setCursor(start);
        reader.setError(err, "snbt.parser.expected_string_uuid", {},
                        "Expected UUID string argument for uuid()");
        return std::nullopt;
      }
      return nbt::Tag::makeIntArray(
          {ints[0], ints[1], ints[2], ints[3]});
    }
    reader.setCursor(start);
    reader.setError(err, "snbt.parser.no_such_operation",
                    {token + "/" + std::to_string(args.size())},
                    "Unknown SNBT built-in operation");
    return std::nullopt;
  }
  reader.setCursor(afterToken);

  nbt::Tag num;
  if (parseNumberToken(token, num))
    return num;
  if (token.size() == 4 &&
      (token[0] == 't' || token[0] == 'T') &&
      (token[1] == 'r' || token[1] == 'R') &&
      (token[2] == 'u' || token[2] == 'U') &&
      (token[3] == 'e' || token[3] == 'E')) {
    return nbt::Tag::makeByte(1);
  }
  if (token.size() == 5 &&
      (token[0] == 'f' || token[0] == 'F') &&
      (token[1] == 'a' || token[1] == 'A') &&
      (token[2] == 'l' || token[2] == 'L') &&
      (token[3] == 's' || token[3] == 'S') &&
      (token[4] == 'e' || token[4] == 'E')) {
    return nbt::Tag::makeByte(0);
  }
  return nbt::Tag::makeString(token);
}

// Parse a 3-element coordinate/vector SNBT list `[x, y, z]` or int RGB `[r,g,b]`.
std::optional<std::int32_t> parseRgbColorTag(const nbt::Tag &tag) {
  if (tag.isInteger())
    return static_cast<std::int32_t>(tag.asNumber());
  if (tag.isList() && tag.asList().size() == 3) {
    const auto &items = tag.asList();
    auto comp = [&](std::size_t idx) -> int {
      const nbt::Tag &e = items[idx];
      const double f = (e.isFloat() || e.isDouble())
                           ? e.asReal()
                           : static_cast<double>(e.asNumber());
      return std::clamp(static_cast<int>(std::round(f * 255.0)), 0, 255);
    };
    return (comp(0) << 16) | (comp(1) << 8) | comp(2);
  }
  return std::nullopt;
}

std::optional<std::int32_t> parseArgbColorTag(const nbt::Tag &tag) {
  if (tag.isInteger())
    return static_cast<std::int32_t>(tag.asNumber());
  if (tag.isList() && (tag.asList().size() == 3 || tag.asList().size() == 4)) {
    const auto &items = tag.asList();
    auto comp = [&](std::size_t idx) -> int {
      const nbt::Tag &e = items[idx];
      const double f = (e.isFloat() || e.isDouble())
                           ? e.asReal()
                           : static_cast<double>(e.asNumber());
      return std::clamp(static_cast<int>(std::round(f * 255.0)), 0, 255);
    };
    const int r = comp(0), g = comp(1), b = comp(2);
    const int a = items.size() == 4 ? comp(3) : 255;
    return static_cast<std::int32_t>(
        (static_cast<std::uint32_t>(a) << 24) |
        (static_cast<std::uint32_t>(r) << 16) |
        (static_cast<std::uint32_t>(g) << 8) |
        static_cast<std::uint32_t>(b));
  }
  return std::nullopt;
}

double tagAsDouble(const nbt::Tag &t, double fallback) noexcept {
  if (t.isFloat() || t.isDouble())
    return t.asReal();
  if (t.isInteger())
    return static_cast<double>(t.asNumber());
  return fallback;
}

std::optional<BlockState> parseBlockStateFromNbt(const nbt::Tag &tag) {
  if (tag.isString()) {
    auto norm = normalizeCommandIdentifier(tag.asStringView());
    if (!norm)
      return std::nullopt;
    const Block *b = findBlockByName(*norm);
    return b ? std::optional<BlockState>(b->defaultState()) : std::nullopt;
  }
  if (tag.isCompound()) {
    const nbt::Tag *nameTag = tag.get("Name");
    if (!nameTag || !nameTag->isString())
      return std::nullopt;
    auto norm = normalizeCommandIdentifier(nameTag->asStringView());
    if (!norm)
      return std::nullopt;
    const Block *b = findBlockByName(*norm);
    if (!b)
      return std::nullopt;
    BlockState state = b->defaultState();
    if (const nbt::Tag *props = tag.get("Properties");
        props && props->isCompound()) {
      for (const auto &[k, v] : props->asCompound()) {
        if (!v.isString())
          return std::nullopt;
        const Property *prop = b->stateDefinition().find(k);
        if (!prop)
          return std::nullopt;
        std::uint32_t idx = 0;
        if (!prop->indexOf(v.asStringView(), idx))
          return std::nullopt;
        state = state.with(k, v.asStringView());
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

World *resolveEntityOwnWorld(const Context &ctx, const Source &src,
                             const Entity *entity) {
  if (entity) {
    if (ctx.worlds) {
      for (const auto &lvl : ctx.worlds->levels()) {
        if (!lvl || !lvl->world)
          continue;
        if (lvl->world->entitySectionManager().findById(entity->id).get() == entity)
          return lvl->world.get();
      }
    }
    if (World *lastW = entity->lastWorldPtr())
      return lastW;
  }
  return src.world ? src.world : ctx.world;
}

std::string entityPlainName(const Entity &e) {
  if (const auto *sp = dynamic_cast<const ServerPlayer *>(&e))
    return sp->username;
  if (const auto &cn = e.customName(); cn.has_value())
    return *cn;
  return std::string(e.type().name);
}

std::mt19937_64 &selectorRandomEngine() {
  // Matches Java EntitySelectorParser.ORDER_RANDOM (Collections.shuffle):
  // advances on every random selection call even within the same game tick,
  // without perturbing the deterministic World::random simulation stream.
  thread_local std::mt19937_64 engine([]() {
    std::random_device rd;
    const std::uint64_t s0 =
        (static_cast<std::uint64_t>(rd()) << 32) ^ static_cast<std::uint64_t>(rd());
    const std::uint64_t s1 = static_cast<std::uint64_t>(
        std::chrono::steady_clock::now().time_since_epoch().count());
    return s0 ^ (s1 + 0x9E3779B97F4A7C15ULL);
  }());
  return engine;
}

nbt::Tag buildComparableEntityNbt(const Entity &e, const World *entityWorld) {
  if (!e.isPlayer()) {
    std::string err;
    nbt::Tag tag = entity_codec::encodeEntityNbt(e, err);
    if (tag.isCompound())
      return tag;
  }
  nbt::Tag tag = nbt::Tag::makeCompound();
  tag.put("UUID", nbt::Tag::makeIntArray(
                      {e.uuid[0], e.uuid[1], e.uuid[2], e.uuid[3]}));
  Vec3 savedPos = e.position;
  if (const auto veh = e.getVehicle()) {
    savedPos = {veh->position.x, e.position.y, veh->position.z};
  }
  tag.put("Pos", nbt::Tag::makeList(6, {nbt::Tag::makeDouble(savedPos.x),
                                        nbt::Tag::makeDouble(savedPos.y),
                                        nbt::Tag::makeDouble(savedPos.z)}));
  tag.put("Motion",
          nbt::Tag::makeList(6, {nbt::Tag::makeDouble(e.deltaMovement.x),
                                 nbt::Tag::makeDouble(e.deltaMovement.y),
                                 nbt::Tag::makeDouble(e.deltaMovement.z)}));
  tag.put("Rotation",
          nbt::Tag::makeList(5, {nbt::Tag::makeFloat(e.yaw),
                                 nbt::Tag::makeFloat(e.pitch)}));
  tag.put("OnGround", nbt::Tag::makeByte(e.onGround ? 1 : 0));
  tag.put("Fire", nbt::Tag::makeShort(static_cast<std::int16_t>(
                      std::clamp<int>(e.remainingFireTicks, -32768, 32767))));
  tag.put("fall_distance", nbt::Tag::makeDouble(e.fallDistance));
  tag.put("Air", nbt::Tag::makeShort(static_cast<std::int16_t>(e.airSupply())));
  tag.put("PortalCooldown", nbt::Tag::makeInt(e.portalCooldown));
  tag.put("Invulnerable", nbt::Tag::makeByte(e.isInvulnerable() ? 1 : 0));
  if (e.isNoGravity())
    tag.put("NoGravity", nbt::Tag::makeByte(1));
  if (e.isSilent())
    tag.put("Silent", nbt::Tag::makeByte(1));
  if (e.isInvisible())
    tag.put("Invisible", nbt::Tag::makeByte(1));
  if (e.hasGlowingTag())
    tag.put("Glowing", nbt::Tag::makeByte(1));
  if (e.ticksFrozen() > 0)
    tag.put("TicksFrozen", nbt::Tag::makeInt(e.ticksFrozen()));
  if (e.hasVisualFire())
    tag.put("HasVisualFire", nbt::Tag::makeByte(1));
  if (const auto &cn = e.customName(); cn.has_value())
    tag.put("CustomName", nbt::Tag::makeString(*cn));
  if (e.isCustomNameVisible())
    tag.put("CustomNameVisible", nbt::Tag::makeByte(1));
  if (!e.commandTags.empty()) {
    std::vector<nbt::Tag> tagList;
    tagList.reserve(e.commandTags.size());
    for (const auto &s : e.commandTags)
      tagList.push_back(nbt::Tag::makeString(s));
    tag.put("Tags", nbt::Tag::makeList(8, std::move(tagList)));
  }
  if (const auto *sp = dynamic_cast<const ServerPlayer *>(&e)) {
    // LivingEntity + ServerPlayer additional save data (Health, AbsorptionAmount,
    // attributes, active_effects, equipment, EnderItems, seenCredits, etc.).
    sp->addAdditionalSaveData(tag);

    // Player.addAdditionalSaveData & ServerPlayer.addAdditionalSaveData fields
    // (Player.java:646-661, ServerPlayer.java:420-440).
    std::vector<nbt::Tag> invList;
    for (int i = 0; i < 36; ++i) {
      const ItemStack &st = sp->getInventoryItem(i);
      if (st.empty())
        continue;
      nbt::Tag entry = encodeItemStackNbt(st, true);
      if (!entry.isCompound())
        entry = nbt::Tag::makeCompound();
      entry.put("Slot", nbt::Tag::makeByte(static_cast<std::int8_t>(i)));
      invList.push_back(std::move(entry));
    }
    tag.put("Inventory",
            nbt::Tag::makeList(invList.empty() ? 0 : 10, std::move(invList)));
    tag.put("SelectedItemSlot", nbt::Tag::makeInt(sp->selectedSlot));
    tag.put("SleepTimer",
            nbt::Tag::makeShort(static_cast<std::int16_t>(sp->sleepCounter)));
    tag.put("XpP", nbt::Tag::makeFloat(sp->experienceProgress));
    tag.put("XpLevel", nbt::Tag::makeInt(sp->experienceLevel));
    tag.put("XpTotal", nbt::Tag::makeInt(sp->totalExperience));
    tag.put("XpSeed", nbt::Tag::makeInt(sp->enchantmentSeed));
    tag.put("Score", nbt::Tag::makeInt(
                         sp->entityData().get<int>(ServerPlayer::kDataScoreId)));
    tag.put("foodLevel", nbt::Tag::makeInt(sp->foodData.foodLevel));
    tag.put("foodTickTimer", nbt::Tag::makeInt(sp->foodData.tickTimer));
    tag.put("foodSaturationLevel",
            nbt::Tag::makeFloat(sp->foodData.saturationLevel));
    tag.put("foodExhaustionLevel",
            nbt::Tag::makeFloat(sp->foodData.exhaustionLevel));
    {
      nbt::Tag abilities = nbt::Tag::makeCompound();
      abilities.put("invulnerable", nbt::Tag::makeByte(sp->creative ? 1 : 0));
      abilities.put("flying", nbt::Tag::makeByte(sp->flying ? 1 : 0));
      abilities.put("mayfly",
                    nbt::Tag::makeByte((sp->creative || sp->spectator) ? 1 : 0));
      abilities.put("instabuild", nbt::Tag::makeByte(sp->creative ? 1 : 0));
      abilities.put("mayBuild", nbt::Tag::makeByte(sp->mayBuild ? 1 : 0));
      abilities.put("flySpeed", nbt::Tag::makeFloat(0.05f));
      abilities.put("walkSpeed", nbt::Tag::makeFloat(0.1f));
      tag.put("abilities", std::move(abilities));
    }
    tag.put("playerGameType", nbt::Tag::makeInt(sp->effectiveGameMode()));
    tag.put("Dimension", nbt::Tag::makeString(
                             entityWorld ? entityWorld->dimensionId()
                                         : std::string("minecraft:overworld")));

    // EntitySelectorOptions.java:319-324: include SelectedItem from active slot.
    const ItemStack &selected =
        sp->getInventoryItem(std::clamp(sp->selectedSlot, 0, 8));
    if (!selected.empty())
      tag.put("SelectedItem", encodeItemStackNbt(selected, true));
  } else {
    e.addAdditionalSaveData(tag);
  }
  if (e.extraNbt && e.extraNbt->isCompound()) {
    for (const auto &[key, val] : e.extraNbt->asCompound()) {
      if (!tag.contains(key))
        tag.put(key, val);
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

bool entityMatchesSelector(const EntitySelector &sel, const Context &ctx,
                           const Source &src, World *entityWorld, Entity &e,
                           const Vec3 &origin,
                           const std::optional<Aabb> &absAabb) {
  World *resolvedWorld = entityWorld ? entityWorld
                                     : (src.world ? src.world : ctx.world);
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
  const Scoreboard *sb = ctx.scoreboard;
  if (!sb && resolvedWorld)
    sb = &resolvedWorld->scoreboard();
  if (!sel.teamFilters.empty()) {
    const PlayerTeam *team =
        sb ? sb->getPlayersTeam(entityScoreboardName(e)) : nullptr;
    const std::string actualTeam = team ? team->name : std::string{};
    for (const auto &tf : sel.teamFilters) {
      const bool eq = (actualTeam == tf.value);
      if (eq == tf.inverted)
        return false;
    }
  }
  if (!sel.scoreFilters.empty()) {
    if (!sb)
      return false;
    const std::string holder = entityScoreboardName(e);
    for (const auto &sf : sel.scoreFilters) {
      const Score *sc = sb->getPlayerScoreInfo(holder, sf.objective);
      if (!sc || !sf.range.matches(static_cast<double>(sc->value)))
        return false;
    }
  }
  if (!sel.advancementFilters.empty()) {
    // Matches Java EntitySelectorOptions.java:436-455: player-only, and unknown
    // advancements or unknown criteria always evaluate to false.
    const auto *sp = dynamic_cast<const ServerPlayer *>(&e);
    if (!sp || !resolvedWorld)
      return false;
    // Online players earn criteria in the same store that is synced and saved.
    const auto *live = ctx.playerAdvancements ? ctx.playerAdvancements(*sp) : nullptr;
    for (const auto &af : sel.advancementFilters) {
      if (live && ctx.advancementRegistry) {
        if (const auto *entry = ctx.advancementRegistry->get(af.id)) {
          const auto *progress = live->progressOf(entry->id);
          if (af.done && *af.done != (progress && progress->isDone()))
            return false;
          for (const auto &[criterion, expected] : af.criteria) {
            if (!entry->criteria.contains(criterion))
              return false;
            const bool granted = progress && progress->criteria.contains(criterion) &&
                                 progress->criteria.at(criterion).granted;
            if (granted != expected)
              return false;
          }
          continue;
        }
      }
      const AdvancementDefinition *def = resolvedWorld->findAdvancement(af.id);
      if (!def)
        return false;
      const auto advIt = sp->advancements.find(af.id);
      if (af.done.has_value()) {
        const bool isDone =
            (advIt != sp->advancements.end() && advIt->second.done);
        if (isDone != *af.done)
          return false;
      } else {
        for (const auto &[crit, expected] : af.criteria) {
          if (std::find(def->criteria.begin(), def->criteria.end(), crit) ==
              def->criteria.end()) {
            return false;
          }
          const bool hasCrit =
              (advIt != sp->advancements.end() &&
               advIt->second.obtainedCriteria.contains(crit));
          if (hasCrit != expected)
            return false;
        }
      }
    }
  }
  if (!sel.predicates.empty()) {
    // Matches Java EntitySelectorOptions.java:459-487: evaluate against the
    // entity's own dimension (`entity.level()`), while looking up reloadable
    // predicate definitions from the entity's world or server overworld; an
    // unknown predicate returns false even when negated.
    if (!resolvedWorld)
      return false;
    const LootTableRegistry *predRegistry = &resolvedWorld->lootTables();
    for (const auto &[predId, inverted] : sel.predicates) {
      const LootConditionNode *pred = predRegistry->findPredicate(predId);
      const LootTableRegistry *activeRegistry = predRegistry;
      if (!pred && ctx.worlds && ctx.worlds->overworld() &&
          ctx.worlds->overworld()->world) {
        activeRegistry = &ctx.worlds->overworld()->world->lootTables();
        pred = activeRegistry->findPredicate(predId);
      }
      if (!pred)
        return false;
      LootParams params;
      params.world = resolvedWorld;
      params.origin = e.position;
      params.thisEntity = &e;
      LootContext lootCtx = LootContext::Builder(params)
                                .withRegistry(activeRegistry)
                                .create();
      const bool matched = evaluateLootCondition(*pred, lootCtx);
      if (inverted == matched)
        return false;
    }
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
      const WorldTagBundle &tags =
          resolvedWorld ? resolvedWorld->tagBundle() : *vanillaTagBundle();
      matches = tags.entityTypes.containsByName(tyf.id, e.typeName())
                    .value_or(false);
    } else {
      matches = (e.typeName() == tyf.id);
    }
    if (matches == tyf.inverted)
      return false;
  }
  if (!sel.nbtFilters.empty()) {
    const nbt::Tag actual = buildComparableEntityNbt(e, resolvedWorld);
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

} // namespace arg_detail
using namespace arg_detail;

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
  if (expected.type() != actual.type())
    return false;
  if (expected.isCompound()) {
    const auto &ec = expected.asCompound();
    const auto &ac = actual.asCompound();
    if (ac.size() < ec.size())
      return false;
    for (const auto &[k, ev] : ec) {
      const nbt::Tag *av = ac.get(k);
      if (!av || !compareNbt(ev, *av, partialListMatches))
        return false;
    }
    return true;
  }
  if (expected.isList() && partialListMatches) {
    const auto &el = expected.asList();
    const auto &al = actual.asList();
    if (el.empty())
      return al.empty();
    if (al.size() < el.size())
      return false;
    for (const auto &ev : el) {
      bool found = false;
      for (const auto &av : al) {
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
  return vanillaTagBundle()
      ->entityTypes.containsByName(tagId, entityTypeId)
      .value_or(false);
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
      bool hasTeamEquals = false;
      bool hasTeamNotEquals = false;
      bool hasGamemodeEquals = false;
      bool hasGamemodeNotEquals = false;
      bool hasTypeEquals = false;
      bool hasTypeInverse = false;
      bool hasAdvancements = false;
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
        } else if (key == "team") {
          if (hasTeamEquals) {
            reader.setCursor(start);
            reader.setError(err, "argument.entity.options.inapplicable",
                            {"team"}, "Duplicate team option");
            return std::nullopt;
          }
          const bool inv = shouldInvert();
          if (hasTeamNotEquals && !inv) {
            reader.setCursor(start);
            reader.setError(err, "argument.entity.options.inapplicable",
                            {"team"}, "Inapplicable team option");
            return std::nullopt;
          }
          const std::string t = reader.readUnquotedString();
          if (inv)
            hasTeamNotEquals = true;
          else
            hasTeamEquals = true;
          sel.teamFilters.push_back({t, inv});
        } else if (key == "scores") {
          if (!reader.canRead() || reader.peek() != '{') {
            reader.setCursor(start);
            return std::nullopt;
          }
          reader.skip();
          reader.skipWhitespace();
          while (reader.canRead() && reader.peek() != '}') {
            const std::string obj = reader.readUnquotedString();
            reader.skipWhitespace();
            if (obj.empty() || !reader.canRead() || reader.peek() != '=') {
              reader.setCursor(start);
              return std::nullopt;
            }
            reader.skip();
            reader.skipWhitespace();
            auto range = parseIntRange(reader, err);
            if (!range) {
              reader.setCursor(start);
              return std::nullopt;
            }
            sel.scoreFilters.push_back({obj, *range});
            reader.skipWhitespace();
            if (reader.canRead() && reader.peek() == ',') {
              reader.skip();
              reader.skipWhitespace();
            } else {
              break;
            }
          }
          if (!reader.canRead() || reader.peek() != '}') {
            reader.setCursor(start);
            return std::nullopt;
          }
          reader.skip();
        } else if (key == "advancements") {
          if (hasAdvancements) {
            reader.setCursor(start);
            reader.setError(err, "argument.entity.options.inapplicable",
                            {"advancements"}, "Duplicate advancements option");
            return std::nullopt;
          }
          if (!reader.canRead() || reader.peek() != '{') {
            reader.setCursor(start);
            return std::nullopt;
          }
          reader.skip();
          reader.skipWhitespace();
          const std::size_t beforeAdvCount = sel.advancementFilters.size();
          while (reader.canRead() && reader.peek() != '}') {
            auto id = reader.readIdentifier(err);
            reader.skipWhitespace();
            if (!id || !reader.canRead() || reader.peek() != '=') {
              reader.setCursor(start);
              return std::nullopt;
            }
            reader.skip();
            reader.skipWhitespace();
            EntitySelector::AdvancementFilter af;
            af.id = std::move(*id);
            if (reader.canRead() && reader.peek() == '{') {
              reader.skip();
              reader.skipWhitespace();
              while (reader.canRead() && reader.peek() != '}') {
                const std::string crit = reader.readUnquotedString();
                reader.skipWhitespace();
                if (crit.empty() || !reader.canRead() || reader.peek() != '=') {
                  reader.setCursor(start);
                  return std::nullopt;
                }
                reader.skip();
                reader.skipWhitespace();
                auto b = reader.readBoolean(err);
                if (!b) {
                  reader.setCursor(start);
                  return std::nullopt;
                }
                af.criteria.emplace_back(crit, *b);
                reader.skipWhitespace();
                if (reader.canRead() && reader.peek() == ',') {
                  reader.skip();
                  reader.skipWhitespace();
                } else {
                  break;
                }
              }
              if (!reader.canRead() || reader.peek() != '}') {
                reader.setCursor(start);
                return std::nullopt;
              }
              reader.skip();
            } else {
              auto b = reader.readBoolean(err);
              if (!b) {
                reader.setCursor(start);
                return std::nullopt;
              }
              af.done = *b;
            }
            sel.advancementFilters.push_back(std::move(af));
            reader.skipWhitespace();
            if (reader.canRead() && reader.peek() == ',') {
              reader.skip();
              reader.skipWhitespace();
            } else {
              break;
            }
          }
          if (!reader.canRead() || reader.peek() != '}') {
            reader.setCursor(start);
            return std::nullopt;
          }
          reader.skip();
          if (sel.advancementFilters.size() > beforeAdvCount)
            sel.includesEntities = false;
          hasAdvancements = true;
        } else if (key == "predicate") {
          const bool inv = shouldInvert();
          auto id = reader.readIdentifier(err);
          if (!id) {
            reader.setCursor(start);
            return std::nullopt;
          }
          sel.predicates.emplace_back(std::move(*id), inv);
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
      if (auto ent = w->entitySectionManager().findByUuid(*entityUuid))
        return {ent.get()};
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
    World *selfWorld = resolveEntityOwnWorld(ctx, src, src.entity);
    if (src.entity &&
        entityMatchesSelector(*this, ctx, src, selfWorld, *src.entity, origin,
                              absAabb)) {
      result.push_back(src.entity);
    }
    return result;
  }

  for (World *w : collectTargetWorlds(ctx, src, worldLimited)) {
    if (playersOnlyType) {
      // PlayerGrid uses swap removal. Preserve world order for selector limits
      // and equal-distance ties before applying the selector's own sort.
      std::vector<std::shared_ptr<Entity>> players;
      w->playerGrid().forEachPlayer([&](Entity &p) {
        if (auto player = w->entitySectionManager().findById(p.id);
            player.get() == &p)
          players.push_back(std::move(player));
      });
      w->entitySectionManager().sortByRegistration(players);
      for (const auto &p : players) {
        if (entityMatchesSelector(*this, ctx, src, w, *p, origin, absAabb))
          result.push_back(p.get());
      }
      continue;
    }
    for (const auto &ent : w->entities) {
      if (!ent || ent->isRemoved())
        continue;
      if (entityMatchesSelector(*this, ctx, src, w, *ent, origin, absAabb))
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
    case SelectorSort::Random:
      std::shuffle(result.begin(), result.end(), selectorRandomEngine());
      break;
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
    World *selfWorld = resolveEntityOwnWorld(ctx, src, src.entity);
    if (auto *sp = dynamic_cast<ServerPlayer *>(src.entity)) {
      if (entityMatchesSelector(*this, ctx, src, selfWorld, *sp, origin,
                                absAabb))
        result.push_back(sp);
    }
    return result;
  }

  for (World *w : collectTargetWorlds(ctx, src, worldLimited)) {
    for (Entity *p : w->players()) {
      auto *sp = dynamic_cast<ServerPlayer *>(p);
      if (!sp || sp->isRemoved())
        continue;
      if (entityMatchesSelector(*this, ctx, src, w, *sp, origin, absAabb))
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
    case SelectorSort::Random:
      std::shuffle(result.begin(), result.end(), selectorRandomEngine());
      break;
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


} // namespace tuff::command
