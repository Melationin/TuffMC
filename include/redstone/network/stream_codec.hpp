#pragma once
/// @file stream_codec.hpp
/// @brief 协议 775 二进制流编解码契约：`StreamCodec<T>`、无上下文与带上下文（如 `Registry`）统一入口。
/// 属于 `redstone_protocol`，禁止被 `redstone_core` 引入。

#include "redstone/core/codec.hpp"
#include "redstone/network/wire.hpp"

#include <concepts>

namespace redstone::net {

/// 主模板：支持二进制流编解码的类型特化 `redstone::net::StreamCodec<T>`。
/// - 无上下文类型提供：
///     static void write(Writer &out, const T &value);
///     static codec::CodecResult<T> read(Reader &in);
/// - 需要注册表上下文的类型提供：
///     static void write(Writer &out, const Registry &registry, const T &value);
///     static codec::CodecResult<T> read(Reader &in, const Registry &registry);
template <typename T>
struct StreamCodec;

template <typename T>
concept StreamWritable = requires(Writer &out, const T &val) {
  { StreamCodec<T>::write(out, val) } -> std::same_as<void>;
};

template <typename T>
concept StreamReadable = requires(Reader &in) {
  { StreamCodec<T>::read(in) } -> std::same_as<codec::CodecResult<T>>;
};

template <typename T, typename Ctx>
concept ContextualStreamWritable =
    requires(Writer &out, const Ctx &ctx, const T &val) {
      { StreamCodec<T>::write(out, ctx, val) } -> std::same_as<void>;
    };

template <typename T, typename Ctx>
concept ContextualStreamReadable = requires(Reader &in, const Ctx &ctx) {
  { StreamCodec<T>::read(in, ctx) } -> std::same_as<codec::CodecResult<T>>;
};

template <StreamWritable T>
inline void writeValue(Writer &out, const T &value) {
  StreamCodec<T>::write(out, value);
}

template <StreamReadable T>
inline codec::CodecResult<T> readValue(Reader &in) {
  return StreamCodec<T>::read(in);
}

template <typename T, typename Ctx>
  requires ContextualStreamWritable<T, Ctx>
inline void writeValue(Writer &out, const Ctx &ctx, const T &value) {
  StreamCodec<T>::write(out, ctx, value);
}

template <typename T, typename Ctx>
  requires ContextualStreamReadable<T, Ctx>
inline codec::CodecResult<T> readValue(Reader &in, const Ctx &ctx) {
  return StreamCodec<T>::read(in, ctx);
}

} // namespace redstone::net
