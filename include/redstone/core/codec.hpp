#pragma once
/// @file codec.hpp
/// @brief 统一结构化编解码契约：`CodecResult<T>`、`NbtCodec<T>` 与通用 `nbt_util` 读写辅助。
/// 属于 `redstone_core`，严禁引入任何网络/协议层头文件。

#include "redstone/core/nbt.hpp"

#include <cmath>
#include <concepts>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

namespace redstone::codec {

/// 统一编解码状态码（对齐原版 Codec DataResult 与既有 entity_codec 状态区分）。
enum class CodecErrorCode : std::uint8_t {
  Ok = 0,
  Missing,
  InvalidType,
  InvalidValue,
  Unsupported,
  Corrupt,
};

struct CodecError {
  CodecErrorCode code = CodecErrorCode::InvalidValue;
  std::string message;
};

/// 统一编解码返回类型：成功携带 value，失败携带 error（替代散落的 optional/bool/异常混用）。
template <typename T>
class CodecResult {
public:
  static CodecResult ok(T value) {
    CodecResult r;
    r.value_.emplace(std::move(value));
    r.error_.code = CodecErrorCode::Ok;
    return r;
  }

  static CodecResult fail(CodecErrorCode code, std::string message = {}) {
    CodecResult r;
    r.error_.code = (code == CodecErrorCode::Ok) ? CodecErrorCode::InvalidValue : code;
    r.error_.message = std::move(message);
    return r;
  }

  bool hasValue() const noexcept { return value_.has_value(); }
  explicit operator bool() const noexcept { return hasValue(); }

  const T &value() const & { return *value_; }
  T &value() & { return *value_; }
  T &&value() && { return std::move(*value_); }

  const CodecError &error() const noexcept { return error_; }
  CodecErrorCode code() const noexcept { return error_.code; }

  std::optional<T> toOptional() && { return std::move(value_); }
  std::optional<T> toOptional() const & { return value_; }

private:
  std::optional<T> value_;
  CodecError error_{};
};

/// 主模板：所有支持 NBT 编解码的领域类型只需在各自头文件中特化 `redstone::codec::NbtCodec<T>`。
/// 要求提供：
///   static nbt::Tag encode(const T &value);
///   static CodecResult<T> decode(const nbt::Tag &tag);
/// 若某类型需要编码选项（如 ItemStackNbtOptions），可额外提供重载：
///   static nbt::Tag encode(const T &value, const Options &opts);
template <typename T>
struct NbtCodec;

template <typename T>
concept NbtCodable = requires(const T &val, const nbt::Tag &tag) {
  { NbtCodec<T>::encode(val) } -> std::same_as<nbt::Tag>;
  { NbtCodec<T>::decode(tag) } -> std::same_as<CodecResult<T>>;
};

/// 统一 NBT 编码入口。
template <NbtCodable T>
inline nbt::Tag encodeNbt(const T &value) {
  return NbtCodec<T>::encode(value);
}

/// 带可选参数的 NBT 编码入口（例如 `encodeNbt(stack, ItemStackNbtOptions{...})`）。
template <typename T, typename Options>
  requires requires(const T &val, const Options &opts) {
    { NbtCodec<T>::encode(val, opts) } -> std::same_as<nbt::Tag>;
  }
inline nbt::Tag encodeNbt(const T &value, const Options &opts) {
  return NbtCodec<T>::encode(value, opts);
}

/// 统一 NBT 解码入口。
template <NbtCodable T>
inline CodecResult<T> decodeNbt(const nbt::Tag &tag) {
  return NbtCodec<T>::decode(tag);
}

} // namespace redstone::codec

namespace redstone::nbt_util {

/// 向 Compound 标签写入字段并维护 `compoundOrder`（若键已存在则原地覆盖，不重复追加顺序项）。
inline void putTag(nbt::Tag &compound, std::string key, nbt::Tag value) {
  auto it = compound.compound.find(key);
  if (it != compound.compound.end()) {
    it->second = std::move(value);
    return;
  }
  compound.compoundOrder.push_back(key);
  compound.compound.emplace(std::move(key), std::move(value));
}

inline nbt::Tag compoundTag() {
  nbt::Tag t;
  t.type = 10;
  return t;
}

inline nbt::Tag intTag(std::uint8_t type, std::int64_t val) {
  nbt::Tag t;
  t.type = type;
  t.number = val;
  return t;
}

inline nbt::Tag byteTag(std::int8_t val) { return intTag(1, val); }
inline nbt::Tag shortTag(std::int16_t val) { return intTag(2, val); }
inline nbt::Tag int32Tag(std::int32_t val) { return intTag(3, val); }
inline nbt::Tag longTag(std::int64_t val) { return intTag(4, val); }

inline nbt::Tag realTag(std::uint8_t type, double val) {
  nbt::Tag t;
  t.type = type;
  t.real = val;
  return t;
}

inline nbt::Tag floatTag(float val) { return realTag(5, val); }
inline nbt::Tag doubleTag(double val) { return realTag(6, val); }

inline nbt::Tag strTag(std::string val) {
  nbt::Tag t;
  t.type = 8;
  t.text = std::move(val);
  return t;
}

inline const nbt::Tag *getField(const nbt::Tag &compound, std::string_view key) {
  if (compound.type != 10)
    return nullptr;
  auto it = compound.compound.find(std::string(key));
  return it == compound.compound.end() ? nullptr : &it->second;
}

inline std::optional<std::int64_t> getInt(const nbt::Tag &compound,
                                          std::string_view key) {
  const nbt::Tag *f = getField(compound, key);
  if (!f || f->type < 1 || f->type > 4)
    return std::nullopt;
  return f->number;
}

inline std::optional<double> getReal(const nbt::Tag &compound,
                                     std::string_view key) {
  const nbt::Tag *f = getField(compound, key);
  if (!f)
    return std::nullopt;
  if (f->type == 5 || f->type == 6)
    return f->real;
  if (f->type >= 1 && f->type <= 4)
    return static_cast<double>(f->number);
  return std::nullopt;
}

inline std::optional<std::string_view> getString(const nbt::Tag &compound,
                                                 std::string_view key) {
  const nbt::Tag *f = getField(compound, key);
  if (!f || f->type != 8)
    return std::nullopt;
  return std::string_view(f->text);
}

inline std::optional<bool> getBool(const nbt::Tag &compound,
                                   std::string_view key) {
  auto v = getInt(compound, key);
  if (!v)
    return std::nullopt;
  return *v != 0;
}

/// 递归语义比较两个 NBT Tag（NaN 视作相等，忽略 compoundOrder 差异）。
inline bool tagsEqual(const nbt::Tag &a, const nbt::Tag &b) {
  if (a.type != b.type)
    return false;
  switch (a.type) {
  case 1:
  case 2:
  case 3:
  case 4:
    return a.number == b.number;
  case 5:
  case 6:
    return a.real == b.real || (std::isnan(a.real) && std::isnan(b.real));
  case 7:
    return a.bytes == b.bytes;
  case 8:
    return a.text == b.text;
  case 9:
    if (a.listElementType != b.listElementType || a.list.size() != b.list.size())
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
      auto it = b.compound.find(k);
      if (it == b.compound.end() || !tagsEqual(v, it->second))
        return false;
    }
    return true;
  case 11:
    return a.ints == b.ints;
  case 12:
    return a.longs == b.longs;
  default:
    return true;
  }
}

} // namespace redstone::nbt_util
