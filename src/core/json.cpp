#include "tuff/core/json.hpp"

#include "yyjson/yyjson.h"

#include <charconv>
#include <cmath>
#include <cstdlib>
#include <limits>
#include <system_error>

namespace tuff {

namespace {

// Exact decimal/exponent integer parser for YYJSON_TYPE_RAW numeric tokens
// (handles e.g. 9223372036854775807, -9223372036854775808,
// 9.223372036854775807e18 without intermediate double rounding).
std::optional<std::int64_t> parseExactInt64Token(std::string_view token) noexcept {
  if (token.empty())
    return std::nullopt;
  const auto expPos = token.find_first_of("eE");
  const auto dotPos = token.find('.');
  if (expPos == token.npos && dotPos == token.npos) {
    std::int64_t val = 0;
    const char *end = token.data() + token.size();
    const auto res = std::from_chars(token.data(), end, val);
    if (res.ec == std::errc{} && res.ptr == end)
      return val;
    return std::nullopt;
  }

  const auto sig = token.substr(0, expPos);
  std::string digits;
  digits.reserve(sig.size() + 20);
  std::int64_t shift = 0;
  if (dotPos != token.npos && dotPos < sig.size()) {
    digits.append(sig.substr(0, dotPos));
    digits.append(sig.substr(dotPos + 1));
    shift = -static_cast<std::int64_t>(sig.size() - dotPos - 1);
  } else {
    digits.append(sig);
  }

  const auto firstNonzero = digits.find_first_not_of("-0");
  if (firstNonzero == std::string::npos)
    return 0;
  const std::size_t signLen = (!digits.empty() && digits.front() == '-') ? 1 : 0;
  digits.erase(signLen, firstNonzero - signLen);
  while (!digits.empty() && digits.back() == '0') {
    digits.pop_back();
    ++shift;
  }

  std::int64_t exp = 0;
  if (expPos != token.npos) {
    auto expText = token.substr(expPos + 1);
    if (!expText.empty() && expText.front() == '+')
      expText.remove_prefix(1);
    const char *end = expText.data() + expText.size();
    const auto res = std::from_chars(expText.data(), end, exp);
    if (res.ec != std::errc{} || res.ptr != end)
      return std::nullopt;
  }
  if ((shift > 0 && exp > std::numeric_limits<std::int64_t>::max() - shift) ||
      (shift < 0 && exp < std::numeric_limits<std::int64_t>::min() - shift)) {
    return std::nullopt;
  }
  const std::int64_t zeros = exp + shift;
  if (zeros < 0 || zeros > 18 ||
      digits.size() > 20 - static_cast<std::size_t>(zeros)) {
    return std::nullopt;
  }
  digits.append(static_cast<std::size_t>(zeros), '0');

  std::int64_t val = 0;
  const char *end = digits.data() + digits.size();
  const auto res = std::from_chars(digits.data(), end, val);
  if (res.ec != std::errc{} || res.ptr != end)
    return std::nullopt;
  return val;
}

std::optional<double> parseFiniteDoubleToken(std::string_view token) noexcept {
  if (token.empty())
    return std::nullopt;
  double val = 0.0;
  const char *end = token.data() + token.size();
  const auto res = std::from_chars(token.data(), end, val);
  // from_chars can leave val untouched for both underflow and overflow.
  // The raw yyjson token is null-terminated and its reader rounds underflow
  // to signed zero while rejecting overflow with the default read flags.
  if (res.ptr == end && res.ec == std::errc::result_out_of_range) {
    yyjson_val number{};
    if (yyjson_read_number(token.data(), &number, 0, nullptr, nullptr) == end &&
        yyjson_is_real(&number)) {
      const double rounded = yyjson_get_real(&number);
      if (std::isfinite(rounded))
        return rounded;
    }
  }
  if (res.ec != std::errc{} || res.ptr != end || !std::isfinite(val))
    return std::nullopt;
  return val;
}

} // namespace

namespace detail {

const yyjson_val *jsonArrFirst(const yyjson_val *arr) noexcept {
  return yyjson_arr_get_first(const_cast<yyjson_val *>(arr));
}

const yyjson_val *jsonArrNext(const yyjson_val *cur) noexcept {
  return unsafe_yyjson_get_next(const_cast<yyjson_val *>(cur));
}

const yyjson_val *jsonObjFirst(const yyjson_val *obj) noexcept {
  return (obj && yyjson_obj_size(obj) > 0)
             ? unsafe_yyjson_get_first(const_cast<yyjson_val *>(obj))
             : nullptr;
}

const yyjson_val *jsonObjNext(const yyjson_val *key) noexcept {
  return unsafe_yyjson_get_next(const_cast<yyjson_val *>(key) + 1);
}

std::string_view jsonObjKey(const yyjson_val *key) noexcept {
  const char *s = unsafe_yyjson_get_str(const_cast<yyjson_val *>(key));
  const std::size_t n = unsafe_yyjson_get_len(const_cast<yyjson_val *>(key));
  return s ? std::string_view(s, n) : std::string_view{};
}

const yyjson_val *jsonObjVal(const yyjson_val *key) noexcept {
  return key + 1;
}

void jsonDocFree(yyjson_doc *doc) noexcept { yyjson_doc_free(doc); }
void jsonMutDocFree(yyjson_mut_doc *doc) noexcept { yyjson_mut_doc_free(doc); }

} // namespace detail

bool JsonVal::isNull() const noexcept { return val_ && yyjson_is_null(val_); }
bool JsonVal::isBool() const noexcept { return val_ && yyjson_is_bool(val_); }
bool JsonVal::isNumber() const noexcept {
  return val_ && (yyjson_is_num(val_) || yyjson_is_raw(val_));
}
bool JsonVal::isInt() const noexcept {
  if (!val_)
    return false;
  if (yyjson_is_int(val_))
    return true;
  if (yyjson_is_raw(val_)) {
    const char *s = yyjson_get_raw(val_);
    const std::size_t n = yyjson_get_len(val_);
    if (!s || n == 0)
      return false;
    const std::string_view sv(s, n);
    return sv.find_first_of(".eE") == sv.npos && tryInt64().has_value();
  }
  return false;
}
bool JsonVal::isString() const noexcept { return val_ && yyjson_is_str(val_); }
bool JsonVal::isArray() const noexcept { return val_ && yyjson_is_arr(val_); }
bool JsonVal::isObject() const noexcept { return val_ && yyjson_is_obj(val_); }

bool JsonVal::asBool(bool fallback) const noexcept {
  return isBool() ? yyjson_get_bool(val_) : fallback;
}

std::optional<std::int64_t> JsonVal::tryInt64() const noexcept {
  if (!val_)
    return std::nullopt;
  if (yyjson_is_sint(val_))
    return yyjson_get_sint(val_);
  if (yyjson_is_uint(val_)) {
    const std::uint64_t u = yyjson_get_uint(val_);
    if (u <= static_cast<std::uint64_t>(std::numeric_limits<std::int64_t>::max()))
      return static_cast<std::int64_t>(u);
    return std::nullopt;
  }
  if (yyjson_is_real(val_)) {
    const double d = yyjson_get_real(val_);
    // Only integral doubles strictly within exact signed 64-bit range
    // (-2^63 <= d < 2^63).
    if (!std::isfinite(d) || std::trunc(d) != d ||
        d < -9223372036854775808.0 || d >= 9223372036854775808.0) {
      return std::nullopt;
    }
    return static_cast<std::int64_t>(d);
  }
  if (yyjson_is_raw(val_)) {
    const char *s = yyjson_get_raw(val_);
    const std::size_t n = yyjson_get_len(val_);
    return s ? parseExactInt64Token(std::string_view(s, n)) : std::nullopt;
  }
  return std::nullopt;
}

std::optional<std::int32_t> JsonVal::tryInt32() const noexcept {
  const auto v = tryInt64();
  if (!v || *v < std::numeric_limits<std::int32_t>::min() ||
      *v > std::numeric_limits<std::int32_t>::max()) {
    return std::nullopt;
  }
  return static_cast<std::int32_t>(*v);
}

std::optional<double> JsonVal::tryDouble() const noexcept {
  if (!val_)
    return std::nullopt;
  if (yyjson_is_real(val_)) {
    const double d = yyjson_get_real(val_);
    return std::isfinite(d) ? std::optional<double>(d) : std::nullopt;
  }
  if (yyjson_is_sint(val_))
    return static_cast<double>(yyjson_get_sint(val_));
  if (yyjson_is_uint(val_))
    return static_cast<double>(yyjson_get_uint(val_));
  if (yyjson_is_raw(val_)) {
    const char *s = yyjson_get_raw(val_);
    const std::size_t n = yyjson_get_len(val_);
    return s ? parseFiniteDoubleToken(std::string_view(s, n)) : std::nullopt;
  }
  return std::nullopt;
}

std::int64_t JsonVal::asInt64(std::int64_t fallback) const noexcept {
  if (const auto v = tryInt64())
    return *v;
  // tryInt64() already accepts the exact lower endpoint. A raw number that
  // reaches it only via double rounding can be below INT64_MIN.
  if (const auto d = tryDouble(); d && std::isfinite(*d) &&
      *d > -0x1p63 && *d < 0x1p63)
    return static_cast<std::int64_t>(*d);
  return fallback;
}

int JsonVal::asInt(int fallback) const noexcept {
  if (const auto v = tryInt32())
    return *v;
  if (const auto d = tryDouble(); d && std::isfinite(*d) &&
      *d >= std::numeric_limits<int>::min() &&
      *d <= std::numeric_limits<int>::max())
    return static_cast<int>(*d);
  return fallback;
}

double JsonVal::asDouble(double fallback) const noexcept {
  return tryDouble().value_or(fallback);
}

std::string_view JsonVal::asStringView() const noexcept {
  if (!isString())
    return {};
  const char *s = yyjson_get_str(val_);
  const std::size_t n = yyjson_get_len(val_);
  return s ? std::string_view(s, n) : std::string_view{};
}

std::string JsonVal::asString() const {
  return std::string(asStringView());
}

std::size_t JsonVal::size() const noexcept {
  if (!val_)
    return 0;
  if (yyjson_is_arr(val_))
    return yyjson_arr_size(val_);
  if (yyjson_is_obj(val_))
    return yyjson_obj_size(val_);
  return 0;
}

JsonVal JsonVal::operator[](std::string_view key) const noexcept {
  if (!isObject())
    return {};
  return JsonVal(yyjson_obj_getn(const_cast<yyjson_val *>(val_), key.data(),
                                 key.size()));
}

JsonVal JsonVal::at(std::size_t index) const noexcept {
  if (!isArray())
    return {};
  return JsonVal(yyjson_arr_get(const_cast<yyjson_val *>(val_), index));
}

std::string JsonVal::serialize(bool pretty) const {
  if (!val_)
    return "null";
  std::size_t len = 0;
  const yyjson_write_flag flg = pretty ? YYJSON_WRITE_PRETTY_TWO_SPACES : 0;
  char *buf = yyjson_val_write(val_, flg, &len);
  if (!buf)
    return {};
  std::string out(buf, len);
  std::free(buf);
  return out;
}

JsonDoc JsonDoc::parse(std::string_view text, std::string *outError,
                       bool exactNumbers) {
  if (outError)
    outError->clear();
  if (text.empty()) {
    if (outError)
      *outError = "empty JSON input";
    return {};
  }
  const yyjson_read_flag flg = exactNumbers ? YYJSON_READ_NUMBER_AS_RAW : 0;
  yyjson_read_err err{};
  yyjson_doc *doc = yyjson_read_opts(const_cast<char *>(text.data()),
                                     text.size(), flg, nullptr, &err);
  if (!doc) {
    if (outError)
      *outError = err.msg ? err.msg : "JSON parse error";
    return {};
  }
  return JsonDoc(doc);
}

JsonVal JsonDoc::root() const noexcept {
  return doc_ ? JsonVal(yyjson_doc_get_root(doc_.get())) : JsonVal{};
}

bool JsonMutVal::push(JsonMutVal v) noexcept {
  return doc_ && val_ && v.val_ && yyjson_mut_arr_append(val_, v.val_);
}

bool JsonMutVal::pushNull() noexcept {
  return doc_ && val_ && yyjson_mut_arr_add_null(doc_, val_);
}

bool JsonMutVal::pushBool(bool v) noexcept {
  return doc_ && val_ && yyjson_mut_arr_add_bool(doc_, val_, v);
}

bool JsonMutVal::pushInt(std::int64_t v) noexcept {
  return doc_ && val_ && yyjson_mut_arr_add_sint(doc_, val_, v);
}

bool JsonMutVal::pushDouble(double v) noexcept {
  return doc_ && val_ && yyjson_mut_arr_add_real(doc_, val_, v);
}

bool JsonMutVal::pushString(std::string_view s) noexcept {
  return doc_ && val_ && yyjson_mut_arr_add_strncpy(doc_, val_, s.data(), s.size());
}

bool JsonMutVal::put(std::string_view key, JsonMutVal v) noexcept {
  if (!doc_ || !val_ || !v.val_)
    return false;
  yyjson_mut_val *k = yyjson_mut_strncpy(doc_, key.data(), key.size());
  return k && yyjson_mut_obj_add(val_, k, v.val_);
}

bool JsonMutVal::putNull(std::string_view key) noexcept {
  return put(key, JsonMutVal(doc_, yyjson_mut_null(doc_)));
}

bool JsonMutVal::putBool(std::string_view key, bool v) noexcept {
  return put(key, JsonMutVal(doc_, yyjson_mut_bool(doc_, v)));
}

bool JsonMutVal::putInt(std::string_view key, std::int64_t v) noexcept {
  return put(key, JsonMutVal(doc_, yyjson_mut_sint(doc_, v)));
}

bool JsonMutVal::putDouble(std::string_view key, double v) noexcept {
  return put(key, JsonMutVal(doc_, yyjson_mut_real(doc_, v)));
}

bool JsonMutVal::putString(std::string_view key, std::string_view s) noexcept {
  return put(key, JsonMutVal(doc_, yyjson_mut_strncpy(doc_, s.data(), s.size())));
}

std::string JsonMutVal::serialize(bool pretty) const {
  if (!val_)
    return "null";
  std::size_t len = 0;
  const yyjson_write_flag flg = pretty ? YYJSON_WRITE_PRETTY_TWO_SPACES : 0;
  char *buf = yyjson_mut_val_write(val_, flg, &len);
  if (!buf)
    return {};
  std::string out(buf, len);
  std::free(buf);
  return out;
}

JsonMutDoc::JsonMutDoc() : doc_(yyjson_mut_doc_new(nullptr)) {}

JsonMutVal JsonMutDoc::makeNull() noexcept {
  return JsonMutVal(doc_.get(), yyjson_mut_null(doc_.get()));
}

JsonMutVal JsonMutDoc::makeBool(bool v) noexcept {
  return JsonMutVal(doc_.get(), yyjson_mut_bool(doc_.get(), v));
}

JsonMutVal JsonMutDoc::makeInt(std::int64_t v) noexcept {
  return JsonMutVal(doc_.get(), yyjson_mut_sint(doc_.get(), v));
}

JsonMutVal JsonMutDoc::makeDouble(double v) noexcept {
  return JsonMutVal(doc_.get(), yyjson_mut_real(doc_.get(), v));
}

JsonMutVal JsonMutDoc::makeString(std::string_view s) noexcept {
  return JsonMutVal(doc_.get(), yyjson_mut_strncpy(doc_.get(), s.data(), s.size()));
}

JsonMutVal JsonMutDoc::makeArray() noexcept {
  return JsonMutVal(doc_.get(), yyjson_mut_arr(doc_.get()));
}

JsonMutVal JsonMutDoc::makeObject() noexcept {
  return JsonMutVal(doc_.get(), yyjson_mut_obj(doc_.get()));
}

JsonMutVal JsonMutDoc::copyFrom(JsonVal v) noexcept {
  return JsonMutVal(doc_.get(),
                    v.raw() ? yyjson_val_mut_copy(doc_.get(), v.raw()) : nullptr);
}

void JsonMutDoc::setRoot(JsonMutVal root) noexcept {
  if (doc_)
    yyjson_mut_doc_set_root(doc_.get(), root.raw());
}

std::string JsonMutDoc::serialize(bool pretty) const {
  if (!doc_)
    return {};
  std::size_t len = 0;
  const yyjson_write_flag flg = pretty ? YYJSON_WRITE_PRETTY_TWO_SPACES : 0;
  char *buf = yyjson_mut_write(doc_.get(), flg, &len);
  if (!buf)
    return {};
  std::string out(buf, len);
  std::free(buf);
  return out;
}

} // namespace tuff
