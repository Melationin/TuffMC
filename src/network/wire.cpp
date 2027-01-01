#include "tuff/network/wire.hpp"
#include "tuff/commands/command.hpp"
#include "tuff/world/block/entity/piston.hpp"
#include "tuff/world/item/item.hpp"
#include "tuff/world/item/item_wire_codec.hpp"
#include <algorithm>
#include <bit>
#include <cstring>
#include <deque>
#include <fstream>
#include <limits>
#include <map>
#include <sstream>
#include <zlib.h>

namespace tuff::net {
void Writer::u8(std::uint8_t v) { data.push_back(v); }
void Writer::bool_(bool v) { u8(v ? 1 : 0); }
void Writer::i16(std::int16_t v) {
  auto n = std::bit_cast<std::uint16_t>(v);
  u8(n >> 8);
  u8(n & 255);
}
void Writer::i32(std::int32_t v) {
  auto n = std::bit_cast<std::uint32_t>(v);
  for (int s = 24; s >= 0; s -= 8)
    u8((n >> s) & 255);
}
namespace {
void putI64(std::uint8_t *dst, std::int64_t value) {
  auto bits = std::bit_cast<std::uint64_t>(value);
  for (int shift = 56; shift >= 0; shift -= 8)
    *dst++ = static_cast<std::uint8_t>(bits >> shift);
}

template<class Emit> void putVarInt(std::int32_t value, Emit emit) {
  auto n = std::bit_cast<std::uint32_t>(value);
  do {
    auto b = n & 127;
    n >>= 7;
    emit(static_cast<std::uint8_t>(b | (n ? 128 : 0)));
  } while (n);
}
} // namespace

ScalarPayload ScalarPayload::i64(std::int64_t value) {
  ScalarPayload result;
  putI64(result.bytes_.data(), value);
  result.size_ = 8;
  return result;
}

ScalarPayload ScalarPayload::varInt(std::int32_t value) {
  ScalarPayload result;
  putVarInt(value, [&](std::uint8_t byte) { result.bytes_[result.size_++] = byte; });
  return result;
}

void Writer::i64(std::int64_t v) {
  const auto start = data.size();
  data.resize(start + 8);
  putI64(data.data() + start, v);
}
void Writer::f32(float v) { i32(std::bit_cast<std::int32_t>(v)); }
void Writer::f64(double v) { i64(std::bit_cast<std::int64_t>(v)); }
void Writer::varInt(std::int32_t v) {
  putVarInt(v, [&](std::uint8_t byte) { data.push_back(byte); });
}
void Writer::varLong(std::int64_t v) {
  auto n = std::bit_cast<std::uint64_t>(v);
  do {
    auto b = n & 127;
    n >>= 7;
    u8(static_cast<std::uint8_t>(b | (n ? 128 : 0)));
  } while (n);
}
void Writer::string(std::string_view v) {
  if (v.size() > 32767 * 3)
    throw ProtocolError("string too large");
  varInt(static_cast<int>(v.size()));
  raw({reinterpret_cast<const std::uint8_t *>(v.data()), v.size()});
}
void Writer::position(Pos p) {
  auto v = ((std::uint64_t(p.x) & 0x3ffffff) << 38) |
           ((std::uint64_t(p.z) & 0x3ffffff) << 12) |
           (std::uint64_t(p.y) & 0xfff);
  i64(std::bit_cast<std::int64_t>(v));
}
void Writer::raw(std::span<const std::uint8_t> v) {
  data.insert(data.end(), v.begin(), v.end());
}
std::span<const std::uint8_t> Reader::raw(std::size_t n) {
  if (n > remaining())
    throw ProtocolError("truncated packet");
  auto result = data.subspan(pos, n);
  pos += n;
  return result;
}
std::uint8_t Reader::u8() { return raw(1)[0]; }
bool Reader::bool_() { return u8() != 0; }
std::int16_t Reader::i16() {
  auto a = u8();
  auto b = u8();
  return std::bit_cast<std::int16_t>(static_cast<std::uint16_t>((a << 8) | b));
}
std::int32_t Reader::i32() {
  std::uint32_t n = 0;
  for (auto b : raw(4))
    n = (n << 8) | b;
  return std::bit_cast<std::int32_t>(n);
}
std::int64_t Reader::i64() {
  std::uint64_t n = 0;
  for (auto b : raw(8))
    n = (n << 8) | b;
  return std::bit_cast<std::int64_t>(n);
}
float Reader::f32() { return std::bit_cast<float>(i32()); }
double Reader::f64() { return std::bit_cast<double>(i64()); }
std::int32_t Reader::varInt() {
  std::uint32_t n = 0;
  for (int i = 0; i < 5; ++i) {
    auto b = u8();
    if (i == 4 && (b & 0xf0))
      throw ProtocolError("VarInt overflow");
    n |= std::uint32_t(b & 127) << (i * 7);
    if (!(b & 128))
      return std::bit_cast<std::int32_t>(n);
  }
  throw ProtocolError("VarInt too long");
}
std::int64_t Reader::varLong() {
  std::uint64_t n = 0;
  for (int i = 0; i < 10; ++i) {
    auto b = u8();
    if (i == 9 && (b & 0xfe))
      throw ProtocolError("VarLong overflow");
    n |= std::uint64_t(b & 127) << (i * 7);
    if (!(b & 128))
      return std::bit_cast<std::int64_t>(n);
  }
  throw ProtocolError("VarLong too long");
}
std::string Reader::string(std::size_t maxChars) {
  const std::size_t maxEncodedBytes =
      (maxChars > std::numeric_limits<std::size_t>::max() / 3)
          ? std::numeric_limits<std::size_t>::max()
          : (maxChars * 3);
  const int n = varInt();
  if (n < 0 || static_cast<std::size_t>(n) > maxEncodedBytes)
    throw ProtocolError("invalid string size");
  const auto bytes = raw(static_cast<std::size_t>(n));
  // 对齐 Java Utf8String.read(buf, maxLength)：校验合法 UTF-8 并按 UTF-16 代码单元计数（增补码点计 2）。
  std::size_t utf16Units = 0;
  for (std::size_t i = 0; i < bytes.size();) {
    const std::uint8_t b0 = bytes[i];
    if (b0 < 0x80) {
      ++i;
      ++utf16Units;
    } else if ((b0 & 0xE0) == 0xC0) {
      if (i + 1 >= bytes.size())
        throw ProtocolError("invalid UTF-8 string");
      const std::uint8_t b1 = bytes[i + 1];
      if ((b1 & 0xC0) != 0x80)
        throw ProtocolError("invalid UTF-8 string");
      const std::uint32_t cp =
          (static_cast<std::uint32_t>(b0 & 0x1F) << 6) | (b1 & 0x3F);
      if (cp < 0x80)
        throw ProtocolError("overlong UTF-8 string");
      i += 2;
      ++utf16Units;
    } else if ((b0 & 0xF0) == 0xE0) {
      if (i + 2 >= bytes.size())
        throw ProtocolError("invalid UTF-8 string");
      const std::uint8_t b1 = bytes[i + 1];
      const std::uint8_t b2 = bytes[i + 2];
      if ((b1 & 0xC0) != 0x80 || (b2 & 0xC0) != 0x80)
        throw ProtocolError("invalid UTF-8 string");
      const std::uint32_t cp =
          (static_cast<std::uint32_t>(b0 & 0x0F) << 12) |
          (static_cast<std::uint32_t>(b1 & 0x3F) << 6) | (b2 & 0x3F);
      if (cp < 0x800 || (cp >= 0xD800 && cp <= 0xDFFF))
        throw ProtocolError("invalid UTF-8 code point");
      i += 3;
      ++utf16Units;
    } else if ((b0 & 0xF8) == 0xF0) {
      if (i + 3 >= bytes.size())
        throw ProtocolError("invalid UTF-8 string");
      const std::uint8_t b1 = bytes[i + 1];
      const std::uint8_t b2 = bytes[i + 2];
      const std::uint8_t b3 = bytes[i + 3];
      if ((b1 & 0xC0) != 0x80 || (b2 & 0xC0) != 0x80 || (b3 & 0xC0) != 0x80)
        throw ProtocolError("invalid UTF-8 string");
      const std::uint32_t cp =
          (static_cast<std::uint32_t>(b0 & 0x07) << 18) |
          (static_cast<std::uint32_t>(b1 & 0x3F) << 12) |
          (static_cast<std::uint32_t>(b2 & 0x3F) << 6) | (b3 & 0x3F);
      if (cp < 0x10000 || cp > 0x10FFFF)
        throw ProtocolError("invalid UTF-8 supplementary code point");
      i += 4;
      utf16Units += 2;
    } else {
      throw ProtocolError("invalid UTF-8 leading byte");
    }
    if (utf16Units > maxChars)
      throw ProtocolError("string length exceeds maximum allowed characters");
  }
  return {reinterpret_cast<const char *>(bytes.data()), bytes.size()};
}

std::string encodeModifiedUtf8(std::string_view utf8) {
  std::string out;
  out.reserve(utf8.size());
  const auto appendSurrogate = [&](std::uint32_t unit) {
    out.push_back(static_cast<char>(0xE0 | (unit >> 12)));
    out.push_back(static_cast<char>(0x80 | ((unit >> 6) & 0x3F)));
    out.push_back(static_cast<char>(0x80 | (unit & 0x3F)));
  };
  for (std::size_t i = 0; i < utf8.size();) {
    const auto b0 = static_cast<std::uint8_t>(utf8[i]);
    if (b0 == 0x00) {
      out.push_back(static_cast<char>(0xC0));
      out.push_back(static_cast<char>(0x80));
      ++i;
    } else if (b0 < 0x80) {
      out.push_back(static_cast<char>(b0));
      ++i;
    } else if ((b0 & 0xE0) == 0xC0) {
      if (i + 1 >= utf8.size())
        throw ProtocolError("invalid UTF-8 in NBT string");
      const auto b1 = static_cast<std::uint8_t>(utf8[i + 1]);
      if ((b1 & 0xC0) != 0x80)
        throw ProtocolError("invalid UTF-8 in NBT string");
      const std::uint32_t cp =
          (static_cast<std::uint32_t>(b0 & 0x1F) << 6) | (b1 & 0x3F);
      if (cp < 0x80)
        throw ProtocolError("invalid UTF-8 in NBT string");
      out.push_back(static_cast<char>(b0));
      out.push_back(static_cast<char>(b1));
      i += 2;
    } else if ((b0 & 0xF0) == 0xE0) {
      if (i + 2 >= utf8.size())
        throw ProtocolError("invalid UTF-8 in NBT string");
      const auto b1 = static_cast<std::uint8_t>(utf8[i + 1]);
      const auto b2 = static_cast<std::uint8_t>(utf8[i + 2]);
      if ((b1 & 0xC0) != 0x80 || (b2 & 0xC0) != 0x80)
        throw ProtocolError("invalid UTF-8 in NBT string");
      const std::uint32_t cp =
          (static_cast<std::uint32_t>(b0 & 0x0F) << 12) |
          (static_cast<std::uint32_t>(b1 & 0x3F) << 6) | (b2 & 0x3F);
      if (cp < 0x800 || (cp >= 0xD800 && cp <= 0xDFFF))
        throw ProtocolError("invalid UTF-8 in NBT string");
      out.push_back(static_cast<char>(b0));
      out.push_back(static_cast<char>(b1));
      out.push_back(static_cast<char>(b2));
      i += 3;
    } else if ((b0 & 0xF8) == 0xF0) {
      if (i + 3 >= utf8.size())
        throw ProtocolError("invalid UTF-8 in NBT string");
      const auto b1 = static_cast<std::uint8_t>(utf8[i + 1]);
      const auto b2 = static_cast<std::uint8_t>(utf8[i + 2]);
      const auto b3 = static_cast<std::uint8_t>(utf8[i + 3]);
      if ((b1 & 0xC0) != 0x80 || (b2 & 0xC0) != 0x80 || (b3 & 0xC0) != 0x80)
        throw ProtocolError("invalid UTF-8 in NBT string");
      std::uint32_t cp =
          (static_cast<std::uint32_t>(b0 & 0x07) << 18) |
          (static_cast<std::uint32_t>(b1 & 0x3F) << 12) |
          (static_cast<std::uint32_t>(b2 & 0x3F) << 6) | (b3 & 0x3F);
      if (cp < 0x10000 || cp > 0x10FFFF)
        throw ProtocolError("invalid UTF-8 in NBT string");
      cp -= 0x10000;
      appendSurrogate(0xD800 | (cp >> 10));
      appendSurrogate(0xDC00 | (cp & 0x3FF));
      i += 4;
    } else {
      throw ProtocolError("invalid UTF-8 in NBT string");
    }
  }
  return out;
}

void writeModifiedUtf8String(Writer &out, std::string_view utf8) {
  const std::string encoded = encodeModifiedUtf8(utf8);
  if (encoded.size() > std::numeric_limits<std::uint16_t>::max())
    throw ProtocolError("NBT string too long");
  out.i16(static_cast<std::int16_t>(
      static_cast<std::uint16_t>(encoded.size())));
  out.raw({reinterpret_cast<const std::uint8_t *>(encoded.data()),
           encoded.size()});
}
Pos Reader::position() {
  auto n = std::bit_cast<std::uint64_t>(i64());
  auto sx = [](std::uint32_t v, int bits) {
    auto sign = std::uint32_t(1) << (bits - 1);
    return static_cast<int>((v ^ sign) - sign);
  };
  return {sx(static_cast<std::uint32_t>(n >> 38), 26), sx(n & 0xfff, 12),
          sx((n >> 12) & 0x3ffffff, 26)};
}
namespace {
constexpr std::size_t varIntByteLength(std::int32_t v) noexcept {
  auto n = std::bit_cast<std::uint32_t>(v);
  std::size_t len = 1;
  while (n >= 128) {
    n >>= 7;
    ++len;
  }
  return len;
}
} // namespace
void frameInto(Bytes &dst, int id, std::span<const std::uint8_t> payload) {
  const std::size_t idLen = varIntByteLength(id);
  if (payload.size() > maxFrameSize || idLen > maxFrameSize - payload.size())
    throw ProtocolError("frame too large");
  const std::size_t frameLen = idLen + payload.size();
  const std::size_t lenLen =
      varIntByteLength(static_cast<std::int32_t>(frameLen));
  const std::size_t oldSize = dst.size();
  const std::size_t totalAdd = lenLen + frameLen;
  if (oldSize == 0)
    dst.reserve(totalAdd);
  dst.resize(oldSize + totalAdd);
  std::uint8_t *out = dst.data() + oldSize;
  const auto writeVarInt = [&out](std::int32_t v) noexcept {
    auto n = std::bit_cast<std::uint32_t>(v);
    do {
      const auto b = n & 127;
      n >>= 7;
      *out++ = static_cast<std::uint8_t>(b | (n ? 128 : 0));
    } while (n);
  };
  writeVarInt(static_cast<std::int32_t>(frameLen));
  writeVarInt(id);
  if (!payload.empty())
    std::memcpy(out, payload.data(), payload.size());
}
Bytes frame(int id, std::span<const std::uint8_t> payload) {
  Bytes out;
  frameInto(out, id, payload);
  return out;
}
void frameBodyCompressedInto(Bytes &dst, std::span<const std::uint8_t> body,
                             int threshold) {
  if (threshold < 0)
    throw ProtocolError("invalid compression threshold");
  if (body.size() > maxUncompressedFrameSize)
    throw ProtocolError("uncompressed frame too large");

  const auto writeVarInt = [](std::uint8_t *&out, std::int32_t v) noexcept {
    auto n = std::bit_cast<std::uint32_t>(v);
    do {
      const auto b = n & 127;
      n >>= 7;
      *out++ = static_cast<std::uint8_t>(b | (n ? 128 : 0));
    } while (n);
  };

  if (body.size() < static_cast<std::size_t>(threshold)) {
    const std::size_t innerLen = 1 + body.size();
    if (innerLen > maxFrameSize)
      throw ProtocolError("compressed frame too large");
    const std::size_t outerPrefix =
        varIntByteLength(static_cast<std::int32_t>(innerLen));
    const std::size_t oldSize = dst.size();
    dst.resize(oldSize + outerPrefix + innerLen);
    std::uint8_t *out = dst.data() + oldSize;
    writeVarInt(out, static_cast<std::int32_t>(innerLen));
    *out++ = 0; // dataLength == 0: uncompressed
    if (!body.empty())
      std::memcpy(out, body.data(), body.size());
    return;
  }

  z_stream zs{};
  if (deflateInit(&zs, Z_DEFAULT_COMPRESSION) != Z_OK)
    throw ProtocolError("zlib deflateInit failed");
  struct DeflateGuard {
    z_stream *stream;
    ~DeflateGuard() { deflateEnd(stream); }
  } guard{&zs};

  const uLong srcLen = static_cast<uLong>(body.size());
  Bytes compressed(static_cast<std::size_t>(deflateBound(&zs, srcLen)) + 16);
  zs.next_in = reinterpret_cast<Bytef *>(const_cast<std::uint8_t *>(body.data()));
  zs.avail_in = static_cast<uInt>(srcLen);
  zs.next_out = compressed.data();
  zs.avail_out = static_cast<uInt>(compressed.size());
  const int ret = deflate(&zs, Z_FINISH);
  if (ret != Z_STREAM_END || zs.avail_in != 0)
    throw ProtocolError("zlib deflate failed");
  const std::size_t compressedLen = static_cast<std::size_t>(zs.total_out);

  const std::size_t dataLenPrefix =
      varIntByteLength(static_cast<std::int32_t>(body.size()));
  if (compressedLen > maxFrameSize ||
      dataLenPrefix > maxFrameSize - compressedLen)
    throw ProtocolError("compressed frame too large");
  const std::size_t innerLen = dataLenPrefix + compressedLen;
  const std::size_t outerPrefix =
      varIntByteLength(static_cast<std::int32_t>(innerLen));
  const std::size_t oldSize = dst.size();
  dst.resize(oldSize + outerPrefix + innerLen);
  std::uint8_t *out = dst.data() + oldSize;
  writeVarInt(out, static_cast<std::int32_t>(innerLen));
  writeVarInt(out, static_cast<std::int32_t>(body.size()));
  if (compressedLen > 0)
    std::memcpy(out, compressed.data(), compressedLen);
}
void frameCompressedInto(Bytes &dst, int id,
                         std::span<const std::uint8_t> payload, int threshold) {
  const std::size_t idLen = varIntByteLength(id);
  if (payload.size() > maxUncompressedFrameSize ||
      idLen > maxUncompressedFrameSize - payload.size())
    throw ProtocolError("uncompressed frame too large");
  Bytes body(idLen + payload.size());
  std::uint8_t *out = body.data();
  auto n = std::bit_cast<std::uint32_t>(static_cast<std::int32_t>(id));
  do {
    const auto b = n & 127;
    n >>= 7;
    *out++ = static_cast<std::uint8_t>(b | (n ? 128 : 0));
  } while (n);
  if (!payload.empty())
    std::memcpy(out, payload.data(), payload.size());
  frameBodyCompressedInto(dst, body, threshold);
}
Bytes frameCompressed(int id, std::span<const std::uint8_t> payload,
                      int threshold) {
  Bytes out;
  frameCompressedInto(out, id, payload, threshold);
  return out;
}
Bytes decodeCompressedBody(std::span<const std::uint8_t> frameBody,
                           int threshold, bool validateThreshold) {
  Reader r(frameBody);
  const std::int32_t dataLength = r.varInt();
  if (dataLength < 0)
    throw ProtocolError("negative uncompressed packet length");
  if (dataLength == 0) {
    const auto rest = frameBody.subspan(r.pos);
    return Bytes(rest.begin(), rest.end());
  }
  if (static_cast<std::size_t>(dataLength) > maxUncompressedFrameSize)
    throw ProtocolError("uncompressed packet exceeds 8 MiB limit");
  if (validateThreshold && threshold >= 0 && dataLength < threshold)
    throw ProtocolError("compressed packet size below server threshold");

  const auto compressed = frameBody.subspan(r.pos);
  if (compressed.empty())
    throw ProtocolError("empty compressed payload");

  z_stream zs{};
  if (inflateInit(&zs) != Z_OK)
    throw ProtocolError("zlib inflateInit failed");
  struct InflateGuard {
    z_stream *stream;
    ~InflateGuard() { inflateEnd(stream); }
  } guard{&zs};

  Bytes out(static_cast<std::size_t>(dataLength));
  zs.next_in =
      reinterpret_cast<Bytef *>(const_cast<std::uint8_t *>(compressed.data()));
  zs.avail_in = static_cast<uInt>(compressed.size());
  zs.next_out = out.data();
  zs.avail_out = static_cast<uInt>(out.size());
  const int ret = inflate(&zs, Z_FINISH);
  if (ret != Z_STREAM_END || zs.total_out != static_cast<uLong>(dataLength) ||
      zs.avail_in != 0) {
    throw ProtocolError("invalid or size-mismatched zlib payload");
  }
  return out;
}
std::optional<Bytes> popCompressedFrameView(std::span<const std::uint8_t> input,
                                            std::size_t &offset, int threshold,
                                            bool validateThreshold) {
  std::size_t nextOffset = offset;
  auto frameBody = popFrameView(input, nextOffset);
  if (!frameBody)
    return std::nullopt;
  Bytes decoded =
      decodeCompressedBody(*frameBody, threshold, validateThreshold);
  offset = nextOffset;
  return decoded;
}
std::optional<Bytes> popCompressedFrame(Bytes &input, int threshold,
                                        bool validateThreshold) {
  std::size_t offset = 0;
  auto decoded =
      popCompressedFrameView(input, offset, threshold, validateThreshold);
  if (!decoded)
    return std::nullopt;
  input.erase(input.begin(),
              input.begin() + static_cast<std::ptrdiff_t>(offset));
  return decoded;
}
Bytes decodeCompressedFrame(std::span<const std::uint8_t> framedPacket,
                            int threshold, bool validateThreshold) {
  std::size_t offset = 0;
  auto decoded = popCompressedFrameView(framedPacket, offset, threshold,
                                        validateThreshold);
  if (!decoded || offset != framedPacket.size())
    throw ProtocolError("incomplete or trailing compressed frame");
  return *decoded;
}
Bytes encodeCommandTree(const tuff::command::Node &root,
                        const tuff::command::Source *filterSource) {
  // ClientboundCommandsPacket enumerates nodes breadth first (including redirect
  // targets) and then writes the root index; children and redirects refer to
  // the ids assigned in that same order. When filterSource is supplied, match
  // 26.1 Commands.fillUsableCommands (Commands.java:414-440): exclude nodes
  // failing node.requirement(*filterSource) and drop redirects to excluded nodes.
  const auto canUseNode = [&](const tuff::command::Node *node) -> bool {
    if (!node)
      return false;
    if (!filterSource || node == &root)
      return true;
    return !node->requirement || node->requirement(*filterSource);
  };
  std::vector<const tuff::command::Node *> order;
  phmap::flat_hash_map<const tuff::command::Node *, int> ids;
  std::deque<const tuff::command::Node *> queue;
  queue.push_back(&root);
  while (!queue.empty()) {
    const tuff::command::Node *node = queue.front();
    queue.pop_front();
    if (!node || ids.contains(node))
      continue;
    ids[node] = static_cast<int>(order.size());
    order.push_back(node);
    for (const auto &child : node->children) {
      if (canUseNode(child.get()))
        queue.push_back(child.get());
    }
    if (!filterSource && node->redirectTarget != nullptr)
      queue.push_back(node->redirectTarget);
  }
  constexpr std::uint8_t kFlagExecutable = 4;
  constexpr std::uint8_t kFlagRedirect = 8;
  constexpr std::uint8_t kFlagCustomSuggestions = 16;
  constexpr std::uint8_t kFlagRestricted = 32;
  Writer out;
  out.varInt(static_cast<std::int32_t>(order.size()));
  std::vector<int> childIds;
  for (const tuff::command::Node *node : order) {
    const tuff::command::Node *effectiveRedirect =
        (node->redirectTarget != nullptr && ids.contains(node->redirectTarget))
            ? node->redirectTarget
            : nullptr;
    childIds.clear();
    for (const auto &child : node->children) {
      if (auto it = ids.find(child.get()); it != ids.end())
        childIds.push_back(it->second);
    }
    const bool hasCustomSuggestions =
        node->kind == tuff::command::Node::Kind::Argument &&
        (!node->suggestions.empty() ||
         static_cast<bool>(node->dynamicSuggestions) ||
         static_cast<bool>(node->suggestsCallback) ||
         !node->suggestionProviderId.empty());
    std::uint8_t flags = 0;
    switch (node->kind) {
    case tuff::command::Node::Kind::Root:
      break;
    case tuff::command::Node::Kind::Literal:
      flags = 1;
      break;
    case tuff::command::Node::Kind::Argument:
      flags = 2;
      break;
    }
    if (node->executable())
      flags |= kFlagExecutable;
    if (effectiveRedirect != nullptr)
      flags |= kFlagRedirect;
    if (hasCustomSuggestions)
      flags |= kFlagCustomSuggestions;
    if (node->requirement) {
      tuff::command::Source noPerm;
      noPerm.permissionLevel = 0;
      if (!node->requirement(noPerm))
        flags |= kFlagRestricted;
    }
    out.u8(flags);
    out.varInt(static_cast<std::int32_t>(childIds.size()));
    for (int childId : childIds)
      out.varInt(childId);
    if (effectiveRedirect != nullptr)
      out.varInt(ids.at(effectiveRedirect));
    if (node->kind == tuff::command::Node::Kind::Literal) {
      out.string(node->name);
    } else if (node->kind == tuff::command::Node::Kind::Argument) {
      out.string(node->name);
      using AK = tuff::command::Node::ArgumentKind;
      switch (node->argumentKind) {
      case AK::Bool:
        out.varInt(0); // brigadier:bool
        break;
      case AK::Float: {
        out.varInt(1); // brigadier:float
        const bool legacyRange =
            !node->hasMinimum && !node->hasMaximum &&
            (node->minimum != 0.0 || node->maximum != 0.0);
        const bool hasMin = node->hasMinimum || legacyRange;
        const bool hasMax = node->hasMaximum || legacyRange;
        out.u8(static_cast<std::uint8_t>((hasMin ? 1 : 0) | (hasMax ? 2 : 0)));
        if (hasMin)
          out.f32(static_cast<float>(node->minimum));
        if (hasMax)
          out.f32(static_cast<float>(node->maximum));
        break;
      }
      case AK::Double: {
        out.varInt(2); // brigadier:double
        const bool hasMin = node->hasMinimum;
        const bool hasMax = node->hasMaximum;
        out.u8(static_cast<std::uint8_t>((hasMin ? 1 : 0) | (hasMax ? 2 : 0)));
        if (hasMin)
          out.f64(node->minimum);
        if (hasMax)
          out.f64(node->maximum);
        break;
      }
      case AK::Integer: {
        out.varInt(3); // brigadier:integer
        const bool hasMin = node->hasMinimum;
        const bool hasMax = node->hasMaximum;
        out.u8(static_cast<std::uint8_t>((hasMin ? 1 : 0) | (hasMax ? 2 : 0)));
        if (hasMin)
          out.i32(static_cast<std::int32_t>(node->minimum));
        if (hasMax)
          out.i32(static_cast<std::int32_t>(node->maximum));
        break;
      }
      case AK::Long: {
        out.varInt(4); // brigadier:long
        const bool hasMin = node->hasMinimum;
        const bool hasMax = node->hasMaximum;
        out.u8(static_cast<std::uint8_t>((hasMin ? 1 : 0) | (hasMax ? 2 : 0)));
        if (hasMin)
          out.i64(static_cast<std::int64_t>(node->minimum));
        if (hasMax)
          out.i64(static_cast<std::int64_t>(node->maximum));
        break;
      }
      case AK::StringWord:
        out.varInt(5); // brigadier:string
        out.varInt(0); // SINGLE_WORD
        break;
      case AK::StringQuotable:
        out.varInt(5); // brigadier:string
        out.varInt(1); // QUOTABLE_PHRASE
        break;
      case AK::StringGreedy:
        out.varInt(5); // brigadier:string
        out.varInt(2); // GREEDY_PHRASE
        break;
      case AK::EntitySingle:
        out.varInt(6); // minecraft:entity
        out.u8(0x01);  // FLAG_SINGLE
        break;
      case AK::Entities:
        out.varInt(6); // minecraft:entity
        out.u8(0x00);
        break;
      case AK::PlayerSingle:
        out.varInt(6); // minecraft:entity
        out.u8(0x03);  // FLAG_SINGLE | FLAG_PLAYERS_ONLY
        break;
      case AK::Players:
        out.varInt(6); // minecraft:entity
        out.u8(0x02);  // FLAG_PLAYERS_ONLY
        break;
      case AK::BlockPos:
        out.varInt(8); // minecraft:block_pos
        break;
      case AK::ColumnPos:
        out.varInt(9); // minecraft:column_pos
        break;
      case AK::Vec3:
        out.varInt(10); // minecraft:vec3
        break;
      case AK::Vec2:
        out.varInt(11); // minecraft:vec2
        break;
      case AK::BlockState:
        out.varInt(12); // minecraft:block_state
        break;
      case AK::BlockPredicate:
        out.varInt(13); // minecraft:block_predicate
        break;
      case AK::ItemStack:
        out.varInt(14); // minecraft:item_stack
        break;
      case AK::ItemPredicate:
        out.varInt(15); // minecraft:item_predicate
        break;
      case AK::Color:
        out.varInt(16); // minecraft:color
        break;
      case AK::Component:
        out.varInt(18); // minecraft:component
        break;
      case AK::Style:
        out.varInt(19); // minecraft:style
        break;
      case AK::Message:
        out.varInt(20); // minecraft:message
        break;
      case AK::NbtCompoundTag:
        out.varInt(21); // minecraft:nbt_compound_tag
        break;
      case AK::NbtTag:
        out.varInt(22); // minecraft:nbt_tag
        break;
      case AK::NbtPath:
        out.varInt(23); // minecraft:nbt_path
        break;
      case AK::Objective:
        out.varInt(24); // minecraft:objective
        break;
      case AK::ObjectiveCriteria:
        out.varInt(25); // minecraft:objective_criteria
        break;
      case AK::Operation:
        out.varInt(26); // minecraft:operation
        break;
      case AK::Particle:
        out.varInt(27); // minecraft:particle
        break;
      case AK::Angle:
        out.varInt(28); // minecraft:angle
        break;
      case AK::Rotation:
        out.varInt(29); // minecraft:rotation
        break;
      case AK::ScoreboardSlot:
        out.varInt(30); // minecraft:scoreboard_slot
        break;
      case AK::ScoreHolderSingle:
        out.varInt(31); // minecraft:score_holder
        out.u8(0);
        break;
      case AK::ScoreHolderMultiple:
        out.varInt(31); // minecraft:score_holder
        out.u8(1);
        break;
      case AK::Swizzle:
        out.varInt(32); // minecraft:swizzle
        break;
      case AK::Team:
        out.varInt(33); // minecraft:team
        break;
      case AK::ItemSlot:
        out.varInt(34); // minecraft:item_slot
        break;
      case AK::Identifier:
        out.varInt(36); // minecraft:resource_location
        break;
      case AK::Function:
        out.varInt(37); // minecraft:function
        break;
      case AK::EntityAnchor:
        out.varInt(38); // minecraft:entity_anchor
        break;
      case AK::IntRange:
        out.varInt(39); // minecraft:int_range
        break;
      case AK::FloatRange:
        out.varInt(40); // minecraft:float_range
        break;
      case AK::Dimension:
        out.varInt(41); // minecraft:dimension
        break;
      case AK::GameMode:
        out.varInt(42); // minecraft:gamemode
        break;
      case AK::Time:
        out.varInt(43); // minecraft:time
        out.i32(static_cast<std::int32_t>(node->minimum));
        break;
      case AK::ResourceOrTag:
        out.varInt(44); // minecraft:resource_or_tag
        out.string(node->resourceRegistry);
        break;
      case AK::ResourceOrTagKey:
        out.varInt(45); // minecraft:resource_or_tag_key
        out.string(node->resourceRegistry);
        break;
      case AK::Resource:
        out.varInt(46); // minecraft:resource
        out.string(node->resourceRegistry);
        break;
      case AK::ResourceKey:
        out.varInt(47); // minecraft:resource_key
        out.string(node->resourceRegistry);
        break;
      case AK::TemplateMirror:
        out.varInt(49); // minecraft:template_mirror
        break;
      case AK::TemplateRotation:
        out.varInt(50); // minecraft:template_rotation
        break;
      case AK::LootTable:
        out.varInt(52); // minecraft:loot_table
        break;
      case AK::Uuid:
        out.varInt(56); // minecraft:uuid
        break;
      }
      if (hasCustomSuggestions) {
        out.string(node->suggestionProviderId.empty()
                       ? std::string_view("minecraft:ask_server")
                       : std::string_view(node->suggestionProviderId));
      }
    }
  }
  out.varInt(0); // root index
  return out.data;
}
std::optional<std::span<const std::uint8_t>>
popFrameView(std::span<const std::uint8_t> input, std::size_t &offset) {
  if (offset >= input.size())
    return std::nullopt;
  const std::size_t avail = input.size() - offset;
  std::uint32_t n = 0;
  std::size_t prefix = 0;
  for (; prefix < 3; ++prefix) {
    if (prefix >= avail)
      return std::nullopt;
    const auto b = input[offset + prefix];
    n |= std::uint32_t(b & 127) << (prefix * 7);
    if (!(b & 128)) {
      ++prefix;
      break;
    }
    if (prefix == 2)
      throw ProtocolError("frame prefix too long");
  }
  if (!n || n > maxFrameSize)
    throw ProtocolError("invalid frame size");
  if (avail - prefix < n)
    return std::nullopt;
  auto view = input.subspan(offset + prefix, n);
  offset += prefix + n;
  return view;
}
std::optional<Bytes> popFrame(Bytes &input) {
  std::size_t offset = 0;
  auto view = popFrameView(input, offset);
  if (!view)
    return {};
  Bytes out(view->begin(), view->end());
  input.erase(input.begin(), input.begin() + static_cast<std::ptrdiff_t>(offset));
  return out;
}

namespace {
std::string key(const BlockState &s) {
  std::string k = s.name();
  for (auto &[n, v] : s.properties())
    k += "[" + n + "=" + v + "]";
  return k;
}
template <class Map>
void loadNames(const std::filesystem::path &file, Map &out,
               bool required = true) {
  std::ifstream in(file);
  if (!in) {
    if (required)
      throw ProtocolError("missing registry: " + file.string());
    return;
  }
  std::string line;
  while (std::getline(in, line)) {
    if (line.empty() || line[0] == '#')
      continue;
    if (line.back() == '\r')
      line.pop_back();
    auto tab = line.find('\t');
    if (tab == std::string::npos)
      throw ProtocolError("invalid registry row");
    auto end = line.find('\t', tab + 1);
    auto name = line.substr(tab + 1, end - tab - 1);
    int id = std::stoi(line.substr(0, tab));
    if (id < 0 || !out.emplace(name, id).second)
      throw ProtocolError("duplicate registry name");
  }
}
template <class Map>
int lookup(const Map &m, std::string_view name) {
  auto i = m.find(name);
  if (i == m.end())
    throw ProtocolError("unknown registry value: " + std::string(name));
  return i->second;
}
template <class Map>
auto findPrefixed(const Map &m, std::string_view name) {
  auto i = m.find(name);
  if (i != m.end())
    return i;
  if (!name.empty() && name.find(':') == std::string_view::npos) {
    if (name.size() <= 240) {
      char buf[256];
      std::memcpy(buf, "minecraft:", 10);
      std::memcpy(buf + 10, name.data(), name.size());
      return m.find(std::string_view(buf, 10 + name.size()));
    }
    std::string prefixed;
    prefixed.reserve(10 + name.size());
    prefixed.append("minecraft:");
    prefixed.append(name);
    return m.find(std::string_view(prefixed));
  }
  return m.end();
}
void nbtName(Writer &w, int tag, std::string_view name) {
  if (name.size() > 65535u)
    throw ProtocolError("NBT string too long");
  w.u8(static_cast<std::uint8_t>(tag));
  w.i16(static_cast<std::int16_t>(static_cast<std::uint16_t>(name.size())));
  w.raw({reinterpret_cast<const std::uint8_t *>(name.data()), name.size()});
}
void nbtString(Writer &w, std::string_view name, std::string_view value) {
  if (value.size() > 65535u)
    throw ProtocolError("NBT string too long");
  nbtName(w, 8, name);
  w.i16(static_cast<std::int16_t>(static_cast<std::uint16_t>(value.size())));
  w.raw({reinterpret_cast<const std::uint8_t *>(value.data()), value.size()});
}
// SimpleBitStorage: values never straddle a long boundary.
void packed(Writer &w, std::span<const int> values, int bits, bool length) {
  const int perLong = 64 / bits;
  const int words = static_cast<int>((values.size() + perLong - 1) / perLong);
  if (length)
    w.varInt(words);
  for (int a = 0; a < words; ++a) {
    std::uint64_t word = 0;
    for (int j = 0; j < perLong && a * perLong + j < int(values.size()); ++j)
      word |= std::uint64_t(values[a * perLong + j]) << (j * bits);
    w.i64(std::bit_cast<std::int64_t>(word));
  }
}

void writePackedWords(Writer &w, std::span<const std::uint64_t> words) {
  for (std::uint64_t word : words)
    w.i64(std::bit_cast<std::int64_t>(word));
}

template <class Container>
void writePalettedContainer(Writer &w, const Container &container, int minBits,
                            int maxIndirectBits, int globalBits,
                            std::vector<std::uint64_t> &scratchWords) {
  const auto *st = container.storage();
  if (!st) {
    w.u8(0);
    w.varInt(static_cast<int>(container.singleValue()));
    return;
  }
  if (!st->isDirect()) {
    if (st->paletteSize <= 1) {
      w.u8(0);
      w.varInt(static_cast<int>(st->paletteSize == 1 ? st->palettePtr[0]
                                                     : container.singleValue()));
      return;
    }
    const int wireBits = std::max(
        minBits,
        static_cast<int>(std::bit_width(static_cast<unsigned>(st->paletteSize - 1))));
    if (wireBits <= maxIndirectBits) {
      w.u8(static_cast<std::uint8_t>(wireBits));
      w.varInt(static_cast<int>(st->paletteSize));
      for (std::uint16_t p = 0; p < st->paletteSize; ++p)
        w.varInt(static_cast<int>(st->palettePtr[p]));
      if (wireBits == static_cast<int>(st->bits)) {
        const std::size_t nWords =
            bit_packer::wordCountFor(Container::kVolume, wireBits);
        writePackedWords(w, {st->wordsPtr, nWords});
      } else {
        bit_packer::packFrom(Container::kVolume, wireBits,
                             [st](std::size_t cell) -> std::uint64_t {
                               return st->indexAt(cell);
                             },
                             scratchWords);
        writePackedWords(w, scratchWords);
      }
      return;
    }
  }
  w.u8(static_cast<std::uint8_t>(globalBits));
  bit_packer::packFrom(Container::kVolume, globalBits,
                       [st](std::size_t cell) -> std::uint64_t {
                         return st->valueAt(cell);
                       },
                       scratchWords);
  writePackedWords(w, scratchWords);
}
} // namespace
Registry::Registry(const std::filesystem::path &dir) {
  std::ifstream in(dir / "block_states.tsv");
  if (!in)
    throw ProtocolError("missing block_states.tsv");
  std::string line;
  std::size_t stateCount = 0;
  while (std::getline(in, line)) {
    if (line.empty() || line[0] == '#')
      continue;
    if (line.back() == '\r')
      line.pop_back();
    auto a = line.find('\t');
    auto b = line.find('\t', a + 1);
    if (a == std::string::npos)
      throw ProtocolError("invalid block state row");
    int id = std::stoi(line.substr(0, a));
    const std::string name = line.substr(a + 1, b - a - 1);
    std::map<std::string, std::string> properties;
    if (b != std::string::npos) {
      std::istringstream props(line.substr(b + 1));
      std::string p;
      while (std::getline(props, p, ',')) {
        auto eq = p.find('=');
        if (eq == std::string::npos) {
          if (!p.empty())
            throw ProtocolError("invalid state property");
        } else
          properties.emplace(p.substr(0, eq), p.substr(eq + 1));
      }
    }
    BlockState s(name, std::move(properties));
    if (id < 0 ||
        (static_cast<std::size_t>(id) < hasState_.size() &&
         hasState_[static_cast<std::size_t>(id)]) ||
        !stateIds_.emplace(key(s), id).second)
      throw ProtocolError("duplicate state: " + key(s));
    if (static_cast<std::size_t>(id) >= states_.size()) {
      states_.resize(static_cast<std::size_t>(id) + 1);
      hasState_.resize(static_cast<std::size_t>(id) + 1, 0);
    }
    states_[static_cast<std::size_t>(id)] = s;
    hasState_[static_cast<std::size_t>(id)] = 1;
    ++stateCount;
  }
  loadNames(dir / "items.tsv", items_);
  for (const auto &[name, id] : items_) {
    if (static_cast<std::size_t>(id) >= itemNames_.size())
      itemNames_.resize(static_cast<std::size_t>(id) + 1);
    if (itemNames_[static_cast<std::size_t>(id)].empty())
      itemNames_[static_cast<std::size_t>(id)] = name;
  }
  loadNames(dir / "entities.tsv", entities_);
  loadNames(dir / "biomes.tsv", biomes_, false);
  loadNames(dir / "block_entity_types.tsv", blockEntities_, false);
  loadNames(dir / "particle_types.tsv", particleTypes_, false);
  for (const auto &[name, id] : particleTypes_) {
    if (id < 0)
      continue;
    if (static_cast<std::size_t>(id) >= particleTypeNames_.size())
      particleTypeNames_.resize(static_cast<std::size_t>(id) + 1);
    if (particleTypeNames_[static_cast<std::size_t>(id)].empty())
      particleTypeNames_[static_cast<std::size_t>(id)] = name;
  }
  loadNames(dir / "position_source_types.tsv", positionSourceTypes_, false);
  {
    std::ifstream soundFile(dir / "sound_events.tsv");
    if (soundFile) {
      std::string soundLine;
      while (std::getline(soundFile, soundLine)) {
        if (soundLine.empty() || soundLine[0] == '#')
          continue;
        if (soundLine.back() == '\r')
          soundLine.pop_back();
        const auto t1 = soundLine.find('\t');
        if (t1 == std::string::npos)
          throw ProtocolError("invalid sound_events.tsv row");
        const auto t2 = soundLine.find('\t', t1 + 1);
        const int id = std::stoi(soundLine.substr(0, t1));
        const std::string name =
            t2 == std::string::npos
                ? soundLine.substr(t1 + 1)
                : soundLine.substr(t1 + 1, t2 - t1 - 1);
        if (id < 0 || !soundEvents_.emplace(name, id).second)
          throw ProtocolError("duplicate sound event: " + name);
        if (t2 != std::string::npos && t2 + 1 < soundLine.size()) {
          const std::string rangeStr = soundLine.substr(t2 + 1);
          if (!rangeStr.empty())
            soundFixedRanges_.emplace(name, std::stof(rangeStr));
        }
      }
    }
  }
  {
    std::ifstream regFile(dir / "registry_ids.tsv");
    if (regFile) {
      std::string regLine;
      while (std::getline(regFile, regLine)) {
        if (regLine.empty() || regLine[0] == '#')
          continue;
        if (regLine.back() == '\r')
          regLine.pop_back();
        const auto t1 = regLine.find('\t');
        if (t1 == std::string::npos)
          continue;
        const auto t2 = regLine.find('\t', t1 + 1);
        if (t2 == std::string::npos)
          continue;
        const std::string_view regKind = std::string_view(regLine).substr(0, t1);
        const int entryId =
            std::stoi(regLine.substr(t1 + 1, t2 - t1 - 1));
        const std::string entryName = regLine.substr(t2 + 1);
        if (entryId < 0 || entryName.empty())
          continue;
        if (regKind == "minecraft:enchantment") {
          enchantments_.emplace(entryName, entryId);
          if (static_cast<std::size_t>(entryId) >= enchantmentNames_.size())
            enchantmentNames_.resize(static_cast<std::size_t>(entryId) + 1);
          if (enchantmentNames_[static_cast<std::size_t>(entryId)].empty())
            enchantmentNames_[static_cast<std::size_t>(entryId)] = entryName;
        } else if (regKind == "minecraft:instrument") {
          instruments_.emplace(entryName, entryId);
          if (static_cast<std::size_t>(entryId) >= instrumentNames_.size())
            instrumentNames_.resize(static_cast<std::size_t>(entryId) + 1);
          if (instrumentNames_[static_cast<std::size_t>(entryId)].empty())
            instrumentNames_[static_cast<std::size_t>(entryId)] = entryName;
        } else if (regKind == "minecraft:trim_material") {
          trimMaterials_.emplace(entryName, entryId);
          if (static_cast<std::size_t>(entryId) >= trimMaterialNames_.size())
            trimMaterialNames_.resize(static_cast<std::size_t>(entryId) + 1);
          if (trimMaterialNames_[static_cast<std::size_t>(entryId)].empty())
            trimMaterialNames_[static_cast<std::size_t>(entryId)] = entryName;
        } else if (regKind == "minecraft:trim_pattern") {
          trimPatterns_.emplace(entryName, entryId);
          if (static_cast<std::size_t>(entryId) >= trimPatternNames_.size())
            trimPatternNames_.resize(static_cast<std::size_t>(entryId) + 1);
          if (trimPatternNames_[static_cast<std::size_t>(entryId)].empty())
            trimPatternNames_[static_cast<std::size_t>(entryId)] = entryName;
        } else if (regKind == "minecraft:banner_pattern") {
          bannerPatterns_.emplace(entryName, entryId);
          if (static_cast<std::size_t>(entryId) >= bannerPatternNames_.size())
            bannerPatternNames_.resize(static_cast<std::size_t>(entryId) + 1);
          if (bannerPatternNames_[static_cast<std::size_t>(entryId)].empty())
            bannerPatternNames_[static_cast<std::size_t>(entryId)] = entryName;
        }
      }
    }
  }
  if (stateCount == 0)
    throw ProtocolError("empty states registry");
  std::ifstream flagFile(dir / "state_flags.tsv");
  if (!flagFile)
    throw ProtocolError("missing state_flags.tsv");
  flags_.assign(states_.size(), StateFlags{});
  std::vector<std::uint8_t> hasFlags(states_.size(), 0);
  std::size_t flagCount = 0;
  while (std::getline(flagFile, line)) {
    if (line.empty() || line[0] == '#')
      continue;
    std::istringstream row(line);
    int id, a, f, m, l;
    if (!(row >> id >> a >> f >> m >> l) || id < 0 ||
        static_cast<std::size_t>(id) >= hasState_.size() ||
        !hasState_[static_cast<std::size_t>(id)] ||
        hasFlags[static_cast<std::size_t>(id)])
      throw ProtocolError("invalid state flags row");
    hasFlags[static_cast<std::size_t>(id)] = 1;
    flags_[static_cast<std::size_t>(id)] =
        StateFlags{a != 0, f != 0, m != 0, l != 0};
    ++flagCount;
  }
  if (flagCount != stateCount)
    throw ProtocolError("incomplete state flags");
  // Dense caches: every codec path converts BlockState -> protocol id and
  // protocol id -> flags, so index instead of hashing a name+property string.
  std::size_t localCount = 0;
  for (std::size_t id = 0; id < states_.size(); ++id) {
    if (hasState_[id])
      localCount = std::max<std::size_t>(localCount, states_[id].id() + 1);
  }
  protocolByLocal_.assign(localCount, -1);
  for (std::size_t id = 0; id < states_.size(); ++id) {
    if (hasState_[id])
      protocolByLocal_[states_[id].id()] = static_cast<int>(id);
  }
  std::size_t maxLocalItemId = 0;
  for (const Item *it : allItems())
    maxLocalItemId = std::max<std::size_t>(maxLocalItemId, it->id() + 1);
  itemProtocolByLocal_.assign(maxLocalItemId, -1);
  for (const auto &[name, pid] : items_) {
    if (const Item *it = itemByName(name)) {
      if (it->id() < itemProtocolByLocal_.size())
        itemProtocolByLocal_[it->id()] = pid;
    }
  }
}
int Registry::stateId(const BlockState &s) const {
  const auto local = static_cast<std::size_t>(s.id());
  if (local < protocolByLocal_.size() && protocolByLocal_[local] >= 0)
    return protocolByLocal_[local];
  // Imported extension states register after the protocol table was built;
  // fall back to the name+properties key.
  auto i = stateIds_.find(key(s));
  if (i == stateIds_.end())
    throw ProtocolError("unknown block state: " + key(s));
  return i->second;
}
const BlockState &Registry::stateById(int id) const {
  if (id < 0 || static_cast<std::size_t>(id) >= hasState_.size() ||
      !hasState_[static_cast<std::size_t>(id)])
    throw ProtocolError("unknown block state ID");
  return states_[static_cast<std::size_t>(id)];
}
int Registry::itemId(const Item *item) const {
  if (!item)
    throw ProtocolError("unknown item");
  const auto local = static_cast<std::size_t>(item->id());
  if (local < itemProtocolByLocal_.size() && itemProtocolByLocal_[local] >= 0)
    return itemProtocolByLocal_[local];
  return lookup(items_, item->name());
}
int Registry::itemId(std::string_view n) const { return lookup(items_, n); }
int Registry::tryItemId(std::string_view n) const {
  if (n.empty())
    return -1;
  auto i = findPrefixed(items_, n);
  return i == items_.end() ? -1 : i->second;
}
std::string Registry::itemName(int id) const {
  if (id < 0 || static_cast<std::size_t>(id) >= itemNames_.size() ||
      itemNames_[static_cast<std::size_t>(id)].empty())
    throw ProtocolError("unknown item ID");
  return itemNames_[static_cast<std::size_t>(id)];
}
int Registry::enchantmentId(std::string_view name) const {
  auto i = enchantments_.find(name);
  return i == enchantments_.end() ? -1 : i->second;
}
std::string Registry::enchantmentName(int id) const {
  if (id < 0 || static_cast<std::size_t>(id) >= enchantmentNames_.size())
    return {};
  return enchantmentNames_[static_cast<std::size_t>(id)];
}
int Registry::instrumentId(std::string_view name) const {
  if (name.empty())
    return -1;
  auto i = findPrefixed(instruments_, name);
  return i == instruments_.end() ? -1 : i->second;
}
std::string Registry::instrumentName(int id) const {
  if (id < 0 || static_cast<std::size_t>(id) >= instrumentNames_.size())
    return {};
  return instrumentNames_[static_cast<std::size_t>(id)];
}
int Registry::trimMaterialId(std::string_view name) const {
  if (name.empty())
    return -1;
  auto i = findPrefixed(trimMaterials_, name);
  return i == trimMaterials_.end() ? -1 : i->second;
}
std::string Registry::trimMaterialName(int id) const {
  if (id < 0 || static_cast<std::size_t>(id) >= trimMaterialNames_.size())
    return {};
  return trimMaterialNames_[static_cast<std::size_t>(id)];
}
int Registry::trimPatternId(std::string_view name) const {
  if (name.empty())
    return -1;
  auto i = findPrefixed(trimPatterns_, name);
  return i == trimPatterns_.end() ? -1 : i->second;
}
std::string Registry::trimPatternName(int id) const {
  if (id < 0 || static_cast<std::size_t>(id) >= trimPatternNames_.size())
    return {};
  return trimPatternNames_[static_cast<std::size_t>(id)];
}
int Registry::bannerPatternId(std::string_view name) const {
  if (name.empty())
    return -1;
  auto i = findPrefixed(bannerPatterns_, name);
  return i == bannerPatterns_.end() ? -1 : i->second;
}
std::string Registry::bannerPatternName(int id) const {
  if (id < 0 || static_cast<std::size_t>(id) >= bannerPatternNames_.size())
    return {};
  return bannerPatternNames_[static_cast<std::size_t>(id)];
}
int Registry::soundEventId(std::string_view name) const {
  if (name.empty())
    return -1;
  auto i = findPrefixed(soundEvents_, name);
  return i == soundEvents_.end() ? -1 : i->second;
}
std::optional<float> Registry::soundFixedRange(std::string_view name) const {
  if (name.empty())
    return std::nullopt;
  auto i = findPrefixed(soundFixedRanges_, name);
  return i == soundFixedRanges_.end() ? std::nullopt
                                      : std::optional<float>(i->second);
}
int Registry::particleTypeId(std::string_view name) const {
  if (name.empty())
    return -1;
  auto i = findPrefixed(particleTypes_, name);
  return i == particleTypes_.end() ? -1 : i->second;
}
std::string_view Registry::particleTypeName(int id) const {
  if (id < 0 || static_cast<std::size_t>(id) >= particleTypeNames_.size())
    return {};
  return particleTypeNames_[static_cast<std::size_t>(id)];
}
int Registry::positionSourceTypeId(std::string_view name) const {
  if (name.empty())
    return -1;
  auto i = findPrefixed(positionSourceTypes_, name);
  return i == positionSourceTypes_.end() ? -1 : i->second;
}
int Registry::entityTypeId(std::string_view n) const {
  return lookup(entities_, n);
}
int Registry::blockEntityTypeId(std::string_view id) const {
  if (id.empty())
    return -1;
  auto i = blockEntities_.find(id);
  return i == blockEntities_.end() ? -1 : i->second;
}
int Registry::biomeId(std::string_view n) const { return lookup(biomes_, n); }
Registry::StateFlags Registry::stateFlags(int id) const {
  if (id < 0 || static_cast<std::size_t>(id) >= flags_.size())
    throw ProtocolError("unknown state flags ID");
  return flags_[static_cast<std::size_t>(id)];
}
int Registry::stateBits() const {
  return int(std::bit_width(static_cast<unsigned int>(states_.size() - 1)));
}
int Registry::biomeBits() const {
  if (biomes_.size() <= 1)
    return 1;
  return int(std::bit_width(static_cast<unsigned int>(biomes_.size() - 1)));
}

Bytes encodeMovingPistonNbt(const PistonSnapshot &p) {
  Writer w;
  w.u8(10);
  nbtName(w, 10, "blockState");
  nbtString(w, "Name", p.movedState.name());
  if (!p.movedState.properties().empty()) {
    nbtName(w, 10, "Properties");
    for (auto &[k, v] : p.movedState.properties())
      nbtString(w, k, v);
    w.u8(0);
  }
  w.u8(0);
  nbtName(w, 1, "facing"); // Direction.LEGACY_ID_CODEC is Codec.BYTE.
  w.u8(static_cast<std::uint8_t>(p.direction));
  nbtName(w, 5, "progress");
  w.f32(p.progressO);
  nbtName(w, 1, "extending");
  w.bool_(p.extending);
  nbtName(w, 1, "source");
  w.bool_(p.source);
  w.u8(0);
  return std::move(w.data);
}
Bytes encodeNetworkNbt(const nbt::Tag &compound) {
  if (!compound.isEnd() && !compound.isCompound())
    throw ProtocolError("network NBT root must be a compound or TAG_End");
  try {
    return nbt::writeNetwork(compound);
  } catch (const nbt::Error &e) {
    throw ProtocolError(e.what());
  }
}
Bytes encodeBlockEntityData(Pos pos, int typeId,
                            std::span<const std::uint8_t> networkNbt) {
  if (typeId < 0)
    throw ProtocolError("negative block entity type ID");
  Writer out;
  out.position(pos);
  out.varInt(typeId);
  if (networkNbt.empty())
    out.u8(0);
  else
    out.raw(networkNbt);
  return std::move(out.data);
}
std::optional<Bytes> encodeBlockEntityUpdatePacket(const BlockEntity &be,
                                                   const Registry &registry) {
  if (be.removed)
    return std::nullopt;
  const BlockEntityTypeDesc &desc = blockEntityTypeDesc(be.type);
  if (!desc.buildUpdateTag || desc.id.empty())
    return std::nullopt;
  const int typeId = registry.blockEntityTypeId(desc.id);
  if (typeId < 0)
    return std::nullopt;
  nbt::Tag tag = nbt::Tag::makeCompound();
  if (!desc.buildUpdateTag(be, tag))
    return std::nullopt;
  return encodeBlockEntityData(be.pos, typeId, encodeNetworkNbt(tag));
}

namespace {
void writeSoundEventHolder(Writer &out, std::string_view soundId,
                           const std::optional<float> &fixedRange,
                           const Registry &registry) {
  const int regId = registry.soundEventId(soundId);
  const auto regFixedRange = registry.soundFixedRange(soundId);
  if (regId >= 0 && (!fixedRange.has_value() || regFixedRange == fixedRange)) {
    // ByteBufCodecs.holder: REFERENCE -> VarInt(id + 1); 0 is reserved for DIRECT.
    out.varInt(regId + 1);
    return;
  }
  // DIRECT Holder<SoundEvent>: VarInt(0) + Identifier + Optional<Float>.
  out.varInt(0);
  out.string(soundId);
  out.bool_(fixedRange.has_value());
  if (fixedRange.has_value())
    out.f32(*fixedRange);
}
} // namespace

Bytes encodeBlockDestruction(std::int32_t breakerEntityId, Pos pos,
                             std::uint8_t progress) {
  Writer out;
  out.varInt(breakerEntityId);
  out.position(pos);
  out.u8(progress);
  return std::move(out.data);
}

Bytes encodeLevelEventPayload(int type, Pos pos, int data, bool globalEvent) {
  Writer out;
  out.i32(type);
  out.position(pos);
  out.i32(data);
  out.bool_(globalEvent);
  return std::move(out.data);
}

Bytes encodeLevelEventPayload(const LevelEventBroadcast &event,
                              Pos effectivePos, const Registry &registry) {
  const int wireData = event.blockStateData
                           ? registry.stateId(*event.blockStateData)
                           : event.data;
  return encodeLevelEventPayload(event.type, effectivePos, wireData,
                                 event.globalEvent);
}

Bytes encodeSoundPayload(const SoundBroadcast &event,
                         const Registry &registry) {
  Writer out;
  writeSoundEventHolder(out, event.soundId, event.fixedRange, registry);
  out.varInt(static_cast<std::int32_t>(event.source));
  out.i32(static_cast<std::int32_t>(event.pos.x * 8.0));
  out.i32(static_cast<std::int32_t>(event.pos.y * 8.0));
  out.i32(static_cast<std::int32_t>(event.pos.z * 8.0));
  out.f32(event.volume);
  out.f32(event.pitch);
  out.i64(event.seed);
  return std::move(out.data);
}

Bytes encodeSoundEntityPayload(const EntitySoundBroadcast &event,
                               const Registry &registry) {
  Writer out;
  writeSoundEventHolder(out, event.soundId, event.fixedRange, registry);
  out.varInt(static_cast<std::int32_t>(event.source));
  out.varInt(event.entityId);
  out.f32(event.volume);
  out.f32(event.pitch);
  out.i64(event.seed);
  return std::move(out.data);
}

Bytes encodeLevelParticlesPayload(const ParticleBroadcast &event,
                                  const Registry &registry) {
  const int typeId = registry.particleTypeId(event.particleId);
  if (typeId < 0)
    throw ProtocolError("unknown particle type: " + event.particleId);
  Writer out;
  out.bool_(event.overrideLimiter);
  out.bool_(event.alwaysShow);
  out.f64(event.pos.x);
  out.f64(event.pos.y);
  out.f64(event.pos.z);
  out.f32(static_cast<float>(event.dist.x));
  out.f32(static_cast<float>(event.dist.y));
  out.f32(static_cast<float>(event.dist.z));
  out.f32(event.maxSpeed);
  out.i32(event.count);
  // ParticleTypes.STREAM_CODEC: ByteBufCodecs.registry(PARTICLE_TYPE).dispatch(...)
  out.varInt(typeId);
  std::visit(
      [&](const auto &payload) {
        using T = std::decay_t<decltype(payload)>;
        if constexpr (std::is_same_v<T, SimpleParticlePayload>) {
          // SimpleParticleType: empty payload.
        } else if constexpr (std::is_same_v<T, BlockParticlePayload>) {
          out.varInt(registry.stateId(payload.state));
        } else if constexpr (std::is_same_v<T, ItemParticlePayload>) {
          if (payload.item.empty() || !payload.item.item())
            throw ProtocolError("item particle requires a non-empty item");
          // ItemStackTemplate.STREAM_CODEC: Item holderRegistry + count + DataComponentPatch.
          out.varInt(registry.itemId(payload.item.item()));
          out.varInt(payload.item.count > 0 ? payload.item.count : 1);
          if (payload.item.components) {
            writeComponentPatch(out, registry, *payload.item.components);
          } else {
            out.varInt(0);
            out.varInt(0);
          }
        } else if constexpr (std::is_same_v<T, ColorParticlePayload>) {
          out.i32(payload.argb);
        } else if constexpr (std::is_same_v<T, DustParticlePayload>) {
          out.i32(payload.rgb);
          out.f32(payload.scale);
        } else if constexpr (std::is_same_v<T, DustColorTransitionPayload>) {
          out.i32(payload.fromRgb);
          out.i32(payload.toRgb);
          out.f32(payload.scale);
        } else if constexpr (std::is_same_v<T, PowerParticlePayload>) {
          out.f32(payload.power);
        } else if constexpr (std::is_same_v<T, SpellParticlePayload>) {
          out.i32(payload.rgb);
          out.f32(payload.power);
        } else if constexpr (std::is_same_v<T, SculkChargeParticlePayload>) {
          out.f32(payload.roll);
        } else if constexpr (std::is_same_v<T, ShriekParticlePayload>) {
          out.varInt(payload.delay);
        } else if constexpr (std::is_same_v<T, VibrationParticlePayload>) {
          // PositionSource.STREAM_CODEC + VarInt(arrivalInTicks)
          if (!payload.isEntity) {
            const int srcTypeId =
                registry.positionSourceTypeId("minecraft:block");
            if (srcTypeId < 0)
              throw ProtocolError("missing minecraft:block position source type");
            out.varInt(srcTypeId);
            out.position(payload.blockPos);
          } else {
            const int srcTypeId =
                registry.positionSourceTypeId("minecraft:entity");
            if (srcTypeId < 0)
              throw ProtocolError("missing minecraft:entity position source type");
            out.varInt(srcTypeId);
            out.varInt(payload.entityId);
            out.f32(payload.yOffset);
          }
          out.varInt(payload.arrivalInTicks);
        } else if constexpr (std::is_same_v<T, TrailParticlePayload>) {
          out.f64(payload.target.x);
          out.f64(payload.target.y);
          out.f64(payload.target.z);
          out.i32(payload.rgb);
          out.varInt(payload.duration);
        }
      },
      event.payload);
  return std::move(out.data);
}
namespace {
void setBit(std::vector<std::uint64_t> &bits, int index) {
  if (index < 0)
    throw ProtocolError("negative light section index");
  const auto word = static_cast<std::size_t>(index) / 64;
  if (bits.size() <= word)
    bits.resize(word + 1);
  bits[word] |= std::uint64_t{1} << (index & 63);
}

void writeBitSet(Writer &out, const std::vector<std::uint64_t> &bits) {
  out.varInt(static_cast<int>(bits.size()));
  for (std::uint64_t word : bits)
    out.i64(std::bit_cast<std::int64_t>(word));
}

std::size_t lightSnapshotBytes(const LightChunkSnapshot &snapshot) noexcept {
  std::size_t bytes = sizeof(snapshot) +
                      snapshot.sections.capacity() *
                          sizeof(LightSectionSnapshot) +
                      snapshot.changedSections.capacity() *
                          sizeof(LightChunkSnapshot::LayerChange);
  for (const auto &section : snapshot.sections) {
    for (const auto &layer : section.layers)
      bytes += layer.packedByteCount();
  }
  return bytes;
}

void appendLayer(Writer &out, const LightLayerRef &layer) {
  if (layer.isMixed()) {
    std::array<std::uint8_t, kLightLayerBytes> packed{};
    layer.readPacked(packed);
    out.varInt(static_cast<int>(kLightLayerBytes));
    out.raw(packed);
    return;
  }
  if (!layer.isUniform() || layer.uniformValue() == 0)
    throw ProtocolError("light data layer is not encodable");
  const std::uint8_t value = layer.uniformValue();
  const std::uint8_t packed = static_cast<std::uint8_t>((value << 4) | value);
  Bytes bytes(kLightLayerBytes, packed);
  out.varInt(static_cast<int>(bytes.size()));
  out.raw(bytes);
}

void collectLayerSections(const LightChunkSnapshot &source, LightLayer type,
                          ProtocolLightSections &sections) {
  const std::size_t index = static_cast<std::size_t>(type);
  for (int sectionY = source.minLightSectionY();
       sectionY < source.minBlockSectionY + source.blockSectionCount + 1;
       ++sectionY) {
    const LightSectionSnapshot *section = source.section(sectionY);
    if (!section)
      continue;
    const auto &layer = section->layers[index];
    if (layer.isMissing())
      continue;
    if (layer.isUniform() && layer.uniformValue() == 0)
      sections.emptySections.push_back(sectionY);
    else
      sections.dataSections.push_back(sectionY);
  }
}

void appendLightSections(
    Writer &out, const ProtocolLightUpdate &update,
    const LightChunkSnapshot *skySourceOverride = nullptr,
    const LightChunkSnapshot *blockSourceOverride = nullptr) {
  const auto writeLayer = [&](const ProtocolLightSections &sections,
                              std::vector<std::uint64_t> &mask,
                              std::vector<std::uint64_t> &empty) {
    for (int sectionY : sections.dataSections) {
      const int sectionIndex = sectionY - update.snapshot->minLightSectionY();
      setBit(mask, sectionIndex);
    }
    for (int sectionY : sections.emptySections) {
      const int sectionIndex = sectionY - update.snapshot->minLightSectionY();
      setBit(empty, sectionIndex);
    }
  };
  std::vector<std::uint64_t> skyMask, blockMask, skyEmpty, blockEmpty;
  writeLayer(update.sky, skyMask, skyEmpty);
  writeLayer(update.block, blockMask, blockEmpty);
  writeBitSet(out, skyMask);
  writeBitSet(out, blockMask);
  writeBitSet(out, skyEmpty);
  writeBitSet(out, blockEmpty);
  const auto writeData = [&](LightLayer type,
                             const std::vector<int> &sections) {
    out.varInt(static_cast<int>(sections.size()));
    const auto layer = static_cast<std::size_t>(type);
    const LightChunkSnapshot *source =
        type == LightLayer::Sky ? skySourceOverride : blockSourceOverride;
    if (!source)
      source = update.snapshot.get();
    if (!source && !sections.empty())
      throw ProtocolError("light update has no source for its layer");
    for (int sectionY : sections) {
      const LightSectionSnapshot *section = source->section(sectionY);
      if (!section)
        throw ProtocolError("light update references a missing section");
      appendLayer(out, section->layers[layer]);
    }
  };
  writeData(LightLayer::Sky, update.sky.dataSections);
  writeData(LightLayer::Block, update.block.dataSections);
}
} // namespace

std::size_t ProtocolChunkSnapshot::retainedBytes() const noexcept {
  std::size_t bytes = sizeof(*this) + sections.capacity() * sizeof(SectionSnapshot) +
                      blockEntities.capacity() * sizeof(BlockEntity);
  for (const auto &section : sections)
    bytes += section.blocks.heapBytes() + section.biomes.heapBytes();
  for (const auto &entity : blockEntities)
    bytes += entity.nbt.capacity();
  if (blockLight)
    bytes += lightSnapshotBytes(*blockLight);
  if (skyLight)
    bytes += lightSnapshotBytes(*skyLight);
  return bytes;
}
ProtocolChunkSnapshot prepareChunkSnapshot(
    ChunkSnapshot snapshot, const Registry &registry,
    std::shared_ptr<const LightChunkSnapshot> blockLight,
    std::shared_ptr<const LightChunkSnapshot> skyLight) {
  ProtocolChunkSnapshot result;
  result.minY = snapshot.minY;
  result.maxY = snapshot.maxY;
  result.airId = registry.stateId(BlockState{});
  result.stateBits = registry.stateBits();
  result.biomeId = registry.biomeId("minecraft:plains");
  result.biomeBits = registry.biomeBits();
  result.sections = std::move(snapshot.sections);
  for (auto &section : result.sections) {
    if (section.blocks.isSingle()) {
      section.blocks.setSingleValue(static_cast<BlockState::Id>(
          registry.stateId(BlockState::fromId(section.blocks.singleValue()))));
    } else {
      if (section.blocks.storageShared().use_count() > 1)
        section.blocks = section.blocks.clone();
      auto *st = section.blocks.storageMut();
      if (st->isDirect()) {
        auto *direct = static_cast<BlockPalettedContainer::StorageDirect *>(st);
        for (std::size_t cell = 0; cell < BlockPalettedContainer::kVolume;
             ++cell) {
          const int wireId =
              registry.stateId(BlockState::fromId(direct->indexAt(cell)));
          direct->setIndexAt(cell, static_cast<std::uint16_t>(wireId));
        }
      } else {
        for (std::uint16_t p = 0; p < st->paletteSize; ++p) {
          st->palettePtr[p] = static_cast<BlockState::Id>(
              registry.stateId(BlockState::fromId(st->palettePtr[p])));
        }
      }
    }

    if (section.biomes.isSingle()) {
      const BiomeId bid = section.biomes.singleValue();
      const int wireId = (bid == kDefaultBiomeId)
                             ? result.biomeId
                             : registry.biomeId(biomeName(bid));
      section.biomes.setSingleValue(static_cast<BiomeId>(wireId));
    } else {
      if (section.biomes.storageShared().use_count() > 1)
        section.biomes = section.biomes.clone();
      auto *bst = section.biomes.storageMut();
      if (bst->isDirect()) {
        auto *direct = static_cast<BiomePalettedContainer::StorageDirect *>(bst);
        for (std::size_t cell = 0; cell < BiomePalettedContainer::kVolume;
             ++cell) {
          const int wireId =
              registry.biomeId(biomeName(static_cast<BiomeId>(direct->indexAt(cell))));
          direct->setIndexAt(cell, static_cast<std::uint16_t>(wireId));
        }
      } else {
        for (std::uint16_t p = 0; p < bst->paletteSize; ++p) {
          bst->palettePtr[p] = static_cast<BiomeId>(
              registry.biomeId(biomeName(bst->palettePtr[p])));
        }
      }
    }
  }
  result.blockEntities.reserve(snapshot.blockEntities.size());
  for (const auto &be : snapshot.blockEntities) {
    const int typeId = registry.blockEntityTypeId(be.typeId);
    if (typeId < 0)
      continue;
    Bytes nbtBytes =
        (be.updateTag.isCompound() && be.updateTag.asCompound().empty())
            ? Bytes{0}
            : encodeNetworkNbt(be.updateTag);
    result.blockEntities.push_back(
        ProtocolChunkSnapshot::BlockEntity{be.pos, typeId, std::move(nbtBytes)});
  }
  const auto validate = [&](const std::shared_ptr<const LightChunkSnapshot> &view,
                            LightLayer expected) {
    if (view && (!view->protocolReady || !view->layer ||
                 *view->layer != expected ||
                 view->minLightSectionY() != snapshot.minY / 16 - 1 ||
                 view->lightSectionCount() !=
                     (snapshot.maxY - snapshot.minY) / 16 + 2))
      throw ProtocolError(
          "chunk light is unpublished, incomplete, misaligned or combined");
  };
  validate(blockLight, LightLayer::Block);
  validate(skyLight, LightLayer::Sky);
  result.blockLight = std::move(blockLight);
  result.skyLight = std::move(skyLight);
  return result;
}
Bytes encodeChunk(const ChunkSnapshot &snapshot, int cx, int cz,
                  const Registry &registry) {
  return encodeChunk(prepareChunkSnapshot(snapshot, registry), cx, cz, registry);
}
Bytes encodeChunk(const ProtocolChunkSnapshot &snapshot, int cx, int cz,
                  const Registry &registry) {
  if (snapshot.minY % 16 || snapshot.maxY % 16 ||
      snapshot.minY >= snapshot.maxY)
    throw ProtocolError("chunk height must be aligned to sections");
  for (const auto &view : {snapshot.blockLight, snapshot.skyLight})
    if (view && (view->chunkX != cx || view->chunkZ != cz))
      throw ProtocolError("chunk light belongs to a different chunk identity");
  Writer out;
  out.i32(cx);
  out.i32(cz);
  std::array<std::vector<int>, 3> heights;
  for (auto &h : heights)
    h.resize(256, 0);
  Writer sections;
  const int sectionCount = (snapshot.maxY - snapshot.minY) / 16;
  const int airId = snapshot.airId;
  const int globalBits = snapshot.stateBits;
  std::vector<std::uint64_t> scratchWords;
  scratchWords.reserve(1024);
  std::array<Registry::StateFlags, 256> paletteFlags{};
  for (int i = 0; i < sectionCount; ++i) {
    const SectionSnapshot *snap =
        i < static_cast<int>(snapshot.sections.size()) ? &snapshot.sections[i]
                                                       : nullptr;
    const int sy = snapshot.minY + i * 16;
    int nonEmpty = 0, fluid = 0;
    const BlockPalettedContainer::StorageBase *st =
        snap ? snap->blocks.storage() : nullptr;
    if (!st) {
      const int id = snap ? static_cast<int>(snap->blocks.singleValue()) : airId;
      const auto flags = registry.stateFlags(id);
      if (!flags.air) {
        nonEmpty = 4096;
        const int topH = sy + 16 - snapshot.minY;
        std::fill(heights[0].begin(), heights[0].end(), topH);
      }
      if (flags.fluid)
        fluid = 4096;
      if (flags.blocksMotion || flags.fluid) {
        const int topH = sy + 16 - snapshot.minY;
        std::fill(heights[1].begin(), heights[1].end(), topH);
        if (!flags.leaves)
          std::fill(heights[2].begin(), heights[2].end(), topH);
      }
    } else if (!st->isDirect()) {
      for (std::uint16_t p = 0; p < st->paletteSize; ++p)
        paletteFlags[p] = registry.stateFlags(static_cast<int>(st->palettePtr[p]));
      const bool fast8 =
          (std::endian::native == std::endian::little) && st->bits == 8;
      const auto *bytes8 =
          fast8 ? reinterpret_cast<const std::uint8_t *>(st->wordsPtr) : nullptr;
      for (int y = 0; y < 16; ++y) {
        const int h = sy + y + 1 - snapshot.minY;
        const std::size_t yOff = static_cast<std::size_t>(y) << 8;
        for (int z = 0; z < 16; ++z) {
          const std::size_t zOff = yOff | (static_cast<std::size_t>(z) << 4);
          const int colBase = z * 16;
          for (int x = 0; x < 16; ++x) {
            const std::size_t cell = zOff | static_cast<std::size_t>(x);
            const std::uint16_t pIdx =
                fast8 ? static_cast<std::uint16_t>(bytes8[cell])
                      : st->indexAt(cell);
            const auto flags = paletteFlags[pIdx];
            if (!flags.air) {
              ++nonEmpty;
              heights[0][colBase + x] = h;
            }
            if (flags.fluid)
              ++fluid;
            if (flags.blocksMotion || flags.fluid) {
              heights[1][colBase + x] = h;
              if (!flags.leaves)
                heights[2][colBase + x] = h;
            }
          }
        }
      }
    } else {
      for (int y = 0; y < 16; ++y) {
        const int h = sy + y + 1 - snapshot.minY;
        const std::size_t yOff = static_cast<std::size_t>(y) << 8;
        for (int z = 0; z < 16; ++z) {
          const std::size_t zOff = yOff | (static_cast<std::size_t>(z) << 4);
          const int colBase = z * 16;
          for (int x = 0; x < 16; ++x) {
            const int id =
                static_cast<int>(st->indexAt(zOff | static_cast<std::size_t>(x)));
            const auto flags = registry.stateFlags(id);
            if (!flags.air) {
              ++nonEmpty;
              heights[0][colBase + x] = h;
            }
            if (flags.fluid)
              ++fluid;
            if (flags.blocksMotion || flags.fluid) {
              heights[1][colBase + x] = h;
              if (!flags.leaves)
                heights[2][colBase + x] = h;
            }
          }
        }
      }
    }
    sections.i16(static_cast<std::int16_t>(nonEmpty));
    sections.i16(static_cast<std::int16_t>(fluid));
    if (!snap) {
      sections.u8(0);
      sections.varInt(airId);
      sections.u8(0);
      sections.varInt(snapshot.biomeId);
    } else {
      writePalettedContainer(sections, snap->blocks, 4, 8, globalBits,
                             scratchWords);
      writePalettedContainer(sections, snap->biomes, 1, 3, snapshot.biomeBits,
                             scratchWords);
    }
  }
  out.varInt(3);
  const int types[] = {1, 4, 5};
  int bits = std::bit_width(static_cast<unsigned>(snapshot.maxY - snapshot.minY));
  for (int i = 0; i < 3; ++i) {
    out.varInt(types[i]);
    packed(out, heights[i], bits, true);
  }
  out.varInt(static_cast<int>(sections.data.size()));
  out.raw(sections.data);
  out.varInt(static_cast<int>(snapshot.blockEntities.size()));
  for (const auto &be : snapshot.blockEntities) {
    out.u8(((be.pos.x & 15) << 4) | (be.pos.z & 15));
    out.i16(static_cast<std::int16_t>(be.pos.y));
    out.varInt(be.typeId);
    if (be.nbt.empty())
      out.u8(0);
    else
      out.raw(be.nbt);
  }
  if (snapshot.blockLight || snapshot.skyLight) {
    ProtocolLightUpdate combined;
    combined.chunkX = cx;
    combined.chunkZ = cz;
    combined.snapshot = snapshot.blockLight ? snapshot.blockLight
                                            : snapshot.skyLight;
    if (snapshot.blockLight)
      collectLayerSections(*snapshot.blockLight, LightLayer::Block,
                           combined.block);
    if (snapshot.skyLight)
      collectLayerSections(*snapshot.skyLight, LightLayer::Sky, combined.sky);
    appendLightSections(out, combined, snapshot.skyLight.get(),
                        snapshot.blockLight.get());
    return std::move(out.data);
  }
  // Explicitly unlit worlds retain the legacy visualization fallback. The
  // native server enables the light service, so published snapshots never use
  // this path.
  if (sectionCount > 60)
    throw ProtocolError("unsupported light section count");
  auto mask = (std::uint64_t(1) << (sectionCount + 2)) - 1;
  out.varInt(1);
  out.i64(static_cast<std::int64_t>(mask));
  out.varInt(0);
  out.varInt(0);
  out.varInt(1);
  out.i64(static_cast<std::int64_t>(mask));
  out.varInt(sectionCount + 2);
  Bytes sky(2048, 255);
  for (int i = 0; i < sectionCount + 2; ++i) {
    out.varInt(2048);
    out.raw(sky);
  }
  out.varInt(0);
  return std::move(out.data);
}

std::size_t ProtocolLightUpdate::retainedBytes() const noexcept {
  return sizeof(*this) + (snapshot ? lightSnapshotBytes(*snapshot) : 0) +
         sky.dataSections.capacity() * sizeof(int) +
         sky.emptySections.capacity() * sizeof(int) +
         block.dataSections.capacity() * sizeof(int) +
         block.emptySections.capacity() * sizeof(int);
}

ProtocolLightUpdate prepareLightUpdate(
    std::shared_ptr<const LightChunkSnapshot> current,
    std::shared_ptr<const LightChunkSnapshot> previous) {
  if (!current || !current->protocolReady)
    throw ProtocolError("light update source is not protocol ready");
  if (previous &&
      (previous->chunkX != current->chunkX ||
       previous->chunkZ != current->chunkZ ||
       previous->lifecycleEpoch != current->lifecycleEpoch ||
       previous->revision >= current->revision ||
       current->deltaBaseRevision != previous->revision ||
       previous->minLightSectionY() != current->minLightSectionY() ||
       previous->lightSectionCount() != current->lightSectionCount()))
    throw ProtocolError("light update crossed a chunk lifecycle");

  ProtocolLightUpdate result;
  result.chunkX = current->chunkX;
  result.chunkZ = current->chunkZ;
  result.snapshot = std::move(current);
  const auto append = [&](int sectionY, LightLayer layer, bool changed) {
    if (!changed)
      return;
    const auto *now = result.snapshot->section(sectionY);
    if (!now)
      throw ProtocolError("light delta references a missing section");
    const auto &nowLayer = now->layers[static_cast<std::size_t>(layer)];
    ProtocolLightSections &sections =
        layer == LightLayer::Sky ? result.sky : result.block;
    if (nowLayer.isMissing()) {
      // ClientboundLightUpdatePacketData leaves both masks clear when the
      // storage layer is null. The client's chunk state removal, not an empty
      // light layer, handles that lifecycle; missing is not brightness zero.
      return;
    } else if (nowLayer.isUniform() && nowLayer.uniformValue() == 0) {
      sections.emptySections.push_back(sectionY);
    } else {
      sections.dataSections.push_back(sectionY);
    }
  };
  if (!previous) {
    for (int index = 0; index < result.snapshot->lightSectionCount(); ++index) {
      const int sectionY = result.snapshot->minLightSectionY() + index;
      append(sectionY, LightLayer::Sky, true);
      append(sectionY, LightLayer::Block, true);
    }
  } else {
    for (const auto &change : result.snapshot->changedSections) {
      append(change.sectionY, LightLayer::Sky, change.sky);
      append(change.sectionY, LightLayer::Block, change.block);
    }
  }
  return result;
}

ProtocolLightUpdate prepareLayerLightUpdate(
    std::shared_ptr<const LightChunkSnapshot> current, LightLayer layer,
    const LightLayerVersion *previous) {
  if (!current || !current->protocolReady || !current->layer ||
      *current->layer != layer)
    throw ProtocolError("layer update source is not an independent ready view");
  if (previous &&
      (previous->chunkX != current->chunkX ||
       previous->chunkZ != current->chunkZ ||
       previous->lifecycleEpoch != current->lifecycleEpoch ||
       previous->revision >= current->revision ||
       current->deltaBaseRevision != previous->revision ||
       previous->minBlockSectionY != current->minBlockSectionY ||
       previous->blockSectionCount != current->blockSectionCount))
    throw ProtocolError("layer update crossed a chunk lifecycle");

  ProtocolLightUpdate result;
  result.chunkX = current->chunkX;
  result.chunkZ = current->chunkZ;
  result.snapshot = std::move(current);
  ProtocolLightSections &sections =
      layer == LightLayer::Sky ? result.sky : result.block;
  const std::size_t index = static_cast<std::size_t>(layer);
  const auto append = [&](int sectionY) {
    const LightSectionSnapshot *now = result.snapshot->section(sectionY);
    if (!now)
      return;
    const auto &value = now->layers[index];
    if (value.isMissing())
      return;
    if (value.isUniform() && value.uniformValue() == 0)
      sections.emptySections.push_back(sectionY);
    else
      sections.dataSections.push_back(sectionY);
  };
  if (!previous) {
    for (int sectionY = result.snapshot->minLightSectionY();
         sectionY < result.snapshot->minBlockSectionY +
                        result.snapshot->blockSectionCount + 1;
         ++sectionY)
      append(sectionY);
  } else {
    for (const auto &change : result.snapshot->changedSections)
      if (layer == LightLayer::Sky ? change.sky : change.block)
        append(change.sectionY);
  }
  return result;
}

Bytes encodeLightUpdate(const ProtocolLightUpdate &update) {
  if (!update.snapshot)
    throw ProtocolError("empty light update");
  Writer out;
  // ClientboundLightUpdatePacket writes chunk x/z as VarInts.
  out.varInt(update.chunkX);
  out.varInt(update.chunkZ);
  appendLightSections(out, update);
  return std::move(out.data);
}
} // namespace tuff::net
