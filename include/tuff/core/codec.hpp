#pragma once
/// @file codec.hpp
/// @brief 统一结构化编解码契约：`CodecResult<T>`、`NbtCodec<T>` 与通用 `nbt_util` 读写辅助。
/// 属于 `tuff_core`，严禁引入任何网络/协议层头文件。

#include "tuff/core/nbt.hpp"

#include <cmath>
#include <concepts>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

namespace tuff::codec {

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

/// 主模板：所有支持 NBT 编解码的领域类型只需在各自头文件中特化 `tuff::codec::NbtCodec<T>`。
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

} // namespace tuff::codec

namespace tuff::nbt_util {

/// 向 Compound 标签写入字段（若键已存在则原地覆盖并保持原键序，否则追加到末尾）。
inline void putTag(nbt::Tag &compound, std::string key, nbt::Tag value) {
  compound.put(std::move(key), std::move(value));
}

inline nbt::Tag compoundTag() { return nbt::Tag::makeCompound(); }

inline nbt::Tag intTag(std::uint8_t type, std::int64_t val) {
  return nbt::Tag::makeIntKind(type, val);
}

inline nbt::Tag byteTag(std::int8_t val) { return nbt::Tag::makeByte(val); }
inline nbt::Tag shortTag(std::int16_t val) { return nbt::Tag::makeShort(val); }
inline nbt::Tag int32Tag(std::int32_t val) { return nbt::Tag::makeInt(val); }
inline nbt::Tag longTag(std::int64_t val) { return nbt::Tag::makeLong(val); }

inline nbt::Tag realTag(std::uint8_t type, double val) {
  return nbt::Tag::makeRealKind(type, val);
}

inline nbt::Tag floatTag(float val) { return nbt::Tag::makeFloat(val); }
inline nbt::Tag doubleTag(double val) { return nbt::Tag::makeDouble(val); }

inline nbt::Tag strTag(std::string_view val) {
  return nbt::Tag::makeString(val);
}

inline const nbt::Tag *getField(const nbt::Tag &compound,
                                std::string_view key) {
  return compound.get(key);
}

inline std::optional<std::int64_t> getInt(const nbt::Tag &compound,
                                          std::string_view key) {
  const nbt::Tag *f = getField(compound, key);
  if (!f || !f->isInteger())
    return std::nullopt;
  return f->asNumber();
}

inline std::optional<double> getReal(const nbt::Tag &compound,
                                     std::string_view key) {
  const nbt::Tag *f = getField(compound, key);
  if (!f)
    return std::nullopt;
  if (f->isFloat() || f->isDouble())
    return f->asReal();
  if (f->isInteger())
    return static_cast<double>(f->asNumber());
  return std::nullopt;
}

inline std::optional<std::string_view> getString(const nbt::Tag &compound,
                                                 std::string_view key) {
  const nbt::Tag *f = getField(compound, key);
  if (!f || !f->isString())
    return std::nullopt;
  return f->asStringView();
}

inline std::optional<bool> getBool(const nbt::Tag &compound,
                                   std::string_view key) {
  auto v = getInt(compound, key);
  if (!v)
    return std::nullopt;
  return *v != 0;
}

/// 递归语义比较两个 NBT Tag（NaN 视作相等，忽略 Compound 键序差异）。
inline bool tagsEqual(const nbt::Tag &a, const nbt::Tag &b) {
  if (a.type() != b.type())
    return false;
  switch (a.type()) {
  case 1:
  case 2:
  case 3:
  case 4:
    return a.asNumber() == b.asNumber();
  case 5:
  case 6:
    return a.asReal() == b.asReal() ||
           (std::isnan(a.asReal()) && std::isnan(b.asReal()));
  case 7:
    return a.asBytes() == b.asBytes();
  case 8:
    return a.asStringView() == b.asStringView();
  case 9: {
    const auto &la = a.asList();
    const auto &lb = b.asList();
    if (a.listElementType() != b.listElementType() || la.size() != lb.size())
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
    return true;
  }
}

} // namespace tuff::nbt_util
