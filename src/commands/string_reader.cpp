#include "tuff/commands/string_reader.hpp"

#include <algorithm>
#include <cerrno>
#include <charconv>
#include <cmath>
#include <cstdlib>

namespace tuff::command {

void StringReader::setCursor(std::size_t cursor) noexcept {
  cursor_ = std::min(cursor, string_.size());
}

bool StringReader::canRead(std::size_t length) const noexcept {
  return length <= string_.size() - cursor_;
}

char StringReader::peek(std::size_t offset) const noexcept {
  if (!canRead(offset + 1))
    return '\0';
  return string_[cursor_ + offset];
}

char StringReader::read() noexcept {
  if (!canRead())
    return '\0';
  return string_[cursor_++];
}

void StringReader::skip() noexcept {
  if (canRead())
    ++cursor_;
}

void StringReader::skipWhitespace() noexcept {
  while (canRead() &&
         (peek() == ' ' || peek() == '\t' || peek() == '\n' ||
          peek() == '\r')) {
    skip();
  }
}

std::string_view StringReader::getRemaining() const noexcept {
  return std::string_view(string_).substr(cursor_);
}

std::string_view StringReader::getRead() const noexcept {
  return std::string_view(string_).substr(0, cursor_);
}

bool StringReader::isAllowedNumber(char c) noexcept {
  return (c >= '0' && c <= '9') || c == '.' || c == '-';
}

bool StringReader::isQuotedStringStart(char c) noexcept {
  return c == '"' || c == '\'';
}

bool StringReader::isAllowedInUnquotedString(char c) noexcept {
  return (c >= '0' && c <= '9') || (c >= 'A' && c <= 'Z') ||
         (c >= 'a' && c <= 'z') || c == '_' || c == '-' || c == '.' ||
         c == '+';
}

bool StringReader::isAllowedInIdentifier(char c) noexcept {
  return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') || c == '_' ||
         c == ':' || c == '/' || c == '.' || c == '-';
}

void StringReader::setError(std::string key, std::vector<std::string> args,
                            std::string message) {
  lastError_ = CommandSyntaxError{std::move(key), std::move(args), cursor_,
                                  std::move(message)};
}

void StringReader::setError(CommandSyntaxError *err, std::string key,
                            std::vector<std::string> args,
                            std::string message) {
  CommandSyntaxError syntaxError{std::move(key), std::move(args), cursor_,
                                 std::move(message)};
  lastError_ = syntaxError;
  if (err)
    *err = std::move(syntaxError);
}

std::optional<int> StringReader::readInt(CommandSyntaxError *err) {
  const std::size_t start = cursor_;
  while (canRead() && isAllowedNumber(peek()))
    skip();
  if (cursor_ == start) {
    setError(err, "parsing.int.expected", {}, "Expected integer");
    return std::nullopt;
  }
  const std::string_view token =
      std::string_view(string_).substr(start, cursor_ - start);
  int value = 0;
  const char *begin = token.data();
  const char *end = begin + token.size();
  const auto res = std::from_chars(begin, end, value);
  if (res.ec != std::errc{} || res.ptr != end) {
    cursor_ = start;
    setError(err, "parsing.int.invalid", {std::string(token)},
             "Invalid integer");
    return std::nullopt;
  }
  return value;
}

std::optional<std::int64_t> StringReader::readLong(CommandSyntaxError *err) {
  const std::size_t start = cursor_;
  while (canRead() && isAllowedNumber(peek()))
    skip();
  if (cursor_ == start) {
    setError(err, "parsing.long.expected", {}, "Expected long");
    return std::nullopt;
  }
  const std::string_view token =
      std::string_view(string_).substr(start, cursor_ - start);
  std::int64_t value = 0;
  const char *begin = token.data();
  const char *end = begin + token.size();
  const auto res = std::from_chars(begin, end, value);
  if (res.ec != std::errc{} || res.ptr != end) {
    cursor_ = start;
    setError(err, "parsing.long.invalid", {std::string(token)}, "Invalid long");
    return std::nullopt;
  }
  return value;
}

std::optional<float> StringReader::readFloat(CommandSyntaxError *err) {
  const std::size_t start = cursor_;
  while (canRead() && isAllowedNumber(peek()))
    skip();
  if (cursor_ == start) {
    setError(err, "parsing.float.expected", {}, "Expected float");
    return std::nullopt;
  }
  const std::string token(string_, start, cursor_ - start);
  const bool hasDigit = std::any_of(
      token.begin(), token.end(), [](char c) { return c >= '0' && c <= '9'; });
  if (!hasDigit) {
    cursor_ = start;
    setError(err, "parsing.float.invalid", {token}, "Invalid float");
    return std::nullopt;
  }
  errno = 0;
  char *end = nullptr;
  const float value = std::strtof(token.c_str(), &end);
  if (end != token.c_str() + token.size() || !std::isfinite(value)) {
    cursor_ = start;
    setError(err, "parsing.float.invalid", {token}, "Invalid float");
    return std::nullopt;
  }
  return value;
}

std::optional<double> StringReader::readDouble(CommandSyntaxError *err) {
  const std::size_t start = cursor_;
  while (canRead() && isAllowedNumber(peek()))
    skip();
  if (cursor_ == start) {
    setError(err, "parsing.double.expected", {}, "Expected double");
    return std::nullopt;
  }
  const std::string token(string_, start, cursor_ - start);
  const bool hasDigit = std::any_of(
      token.begin(), token.end(), [](char c) { return c >= '0' && c <= '9'; });
  if (!hasDigit) {
    cursor_ = start;
    setError(err, "parsing.double.invalid", {token}, "Invalid double");
    return std::nullopt;
  }
  errno = 0;
  char *end = nullptr;
  const double value = std::strtod(token.c_str(), &end);
  if (end != token.c_str() + token.size() || !std::isfinite(value)) {
    cursor_ = start;
    setError(err, "parsing.double.invalid", {token}, "Invalid double");
    return std::nullopt;
  }
  return value;
}

std::optional<bool> StringReader::readBoolean(CommandSyntaxError *err) {
  const std::size_t start = cursor_;
  const auto text = readString(err);
  if (!text)
    return std::nullopt;
  if (*text == "true")
    return true;
  if (*text == "false")
    return false;
  cursor_ = start;
  setError(err, "parsing.bool.invalid", {*text}, "Invalid boolean");
  return std::nullopt;
}

std::string StringReader::readUnquotedString() {
  const std::size_t start = cursor_;
  while (canRead() && isAllowedInUnquotedString(peek()))
    skip();
  return string_.substr(start, cursor_ - start);
}

std::optional<std::string>
StringReader::readQuotedString(CommandSyntaxError *err) {
  if (!canRead())
    return std::string{};
  const char quote = peek();
  if (!isQuotedStringStart(quote)) {
    setError(err, "parsing.quote.expected.start", {}, "Expected quote to start a string");
    return std::nullopt;
  }
  skip();
  return readStringUntil(quote, err);
}

std::optional<std::string> StringReader::readString(CommandSyntaxError *err) {
  if (!canRead())
    return std::string{};
  if (isQuotedStringStart(peek()))
    return readQuotedString(err);
  return readUnquotedString();
}

std::optional<std::string>
StringReader::readStringUntil(char terminator, CommandSyntaxError *err) {
  std::string result;
  bool escaped = false;
  while (canRead()) {
    const char c = read();
    if (escaped) {
      if (c == terminator || c == '\\') {
        result.push_back(c);
        escaped = false;
      } else {
        --cursor_;
        setError(err, "parsing.quote.escape", {std::string(1, c)},
                 "Invalid escape sequence");
        return std::nullopt;
      }
    } else if (c == '\\') {
      escaped = true;
    } else if (c == terminator) {
      return result;
    } else {
      result.push_back(c);
    }
  }
  setError(err, "parsing.quote.expected.end", {}, "Unclosed quoted string");
  return std::nullopt;
}

std::optional<std::string>
StringReader::readIdentifier(CommandSyntaxError *err, bool requireNonEmpty) {
  const std::size_t start = cursor_;
  while (canRead() && isAllowedInIdentifier(peek()))
    skip();
  const std::string_view raw =
      std::string_view(string_).substr(start, cursor_ - start);
  if (requireNonEmpty && raw.empty()) {
    setError(err, "argument.id.invalid", {}, "Expected identifier");
    return std::nullopt;
  }
  auto normalized = normalizeCommandIdentifier(raw);
  if (!normalized) {
    cursor_ = start;
    setError(err, "argument.id.invalid", {std::string(raw)},
             "Invalid identifier");
    return std::nullopt;
  }
  return normalized;
}

bool StringReader::expect(char c, CommandSyntaxError *err) {
  if (!canRead() || peek() != c) {
    setError(err, "parsing.expected", {std::string(1, c)},
             std::string("Expected '") + c + "'");
    return false;
  }
  skip();
  return true;
}

std::optional<std::string> normalizeCommandIdentifier(std::string_view token) {
  if (token.empty())
    return std::nullopt;
  const auto colon = token.find(':');
  if (colon != std::string_view::npos &&
      token.find(':', colon + 1) != std::string_view::npos) {
    return std::nullopt;
  }
  const auto valid = [](char c, bool path) {
    return (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_' ||
           c == '-' || c == '.' || (path && c == '/');
  };
  std::string_view ns, path;
  if (colon == std::string_view::npos) {
    ns = "minecraft";
    path = token;
  } else {
    ns = token.substr(0, colon);
    path = token.substr(colon + 1);
  }
  if (ns.empty() || path.empty() ||
      !std::all_of(ns.begin(), ns.end(),
                   [&](char c) { return valid(c, false); }) ||
      !std::all_of(path.begin(), path.end(),
                   [&](char c) { return valid(c, true); })) {
    return std::nullopt;
  }
  std::string out;
  out.reserve(ns.size() + 1 + path.size());
  out.append(ns);
  out.push_back(':');
  out.append(path);
  return out;
}

} // namespace tuff::command
