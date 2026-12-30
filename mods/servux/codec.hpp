#pragma once

#include "settings.hpp"
#include <tuff/core/nbt.hpp>
#include <tuff/network/wire.hpp>

#include <algorithm>
#include <array>
#include <optional>

namespace tuff::servux {
using nbt::Tag;
using net::Bytes;
using net::Reader;
using net::Writer;

enum Channel : unsigned {
  EntityData,
  Hud,
  Structures,
  Litematics,
  Tweaks,
  Count
};
struct Descriptor {
  std::string_view id, name;
  int legacyVersion;
  int version(bool modern) const { return legacyVersion + int(modern); }
};
inline constexpr std::array<Descriptor, Count> channels{{
    {"servux:entity_data", "entity_data", 1},
    {"servux:hud_metadata", "hud_data", 2},
    {"servux:structures", "structure_bounding_boxes", 2},
    {"servux:litematics", "litematic_data", 1},
    {"servux:tweaks", "tweaks_data", 1},
}};

inline int integer(const Tag &tag, std::string_view key, int fallback) {
  auto *value = tag.get(key);
  return value && value->isInt() ? int(value->asNumber()) : fallback;
}

// Pre-0.10.5 clients put their mod build string in "version". Newer
// clients send an integer protocol number. Never guess an unknown integer.
inline std::optional<bool> negotiate(Channel channel, Mode mode,
                                     const Tag &request) {
  const auto &d = channels[channel];
  const auto *field = request.get("version");
  const int v = !field || field->isString() ? d.legacyVersion
                                            : integer(request, "version", -1);
  if (v == d.version(true) && mode != Mode::Legacy)
    return true;
  if (v == d.version(false) && mode != Mode::Modern)
    return false;
  return std::nullopt;
}

inline void writeTag(Writer &out, const Tag &tag, bool modern) {
  if (!modern) {
    out.raw(nbt::writeNetwork(tag));
    return;
  }
  // DataByteBufUtils writes a length-prefixed GZIP stream with a named root.
  auto data = nbt::writeNetwork(tag);
  data.insert(data.begin() + 1, 2, 0);
  auto compressed = nbt::compress(data, 31);
  out.i32(static_cast<int>(compressed.size()));
  out.raw(compressed);
}

inline Tag readTag(Reader &in, bool modern, bool upload = false) {
  const unsigned limit = upload ? 64 * 1024 * 1024 : 65536;
  if (in.remaining() > (upload ? 16 * 1024 * 1024 : 32767))
    throw nbt::Error("Oversized Servux request");
  Bytes raw;
  if (modern) {
    int n = in.i32();
    if (n <= 0 || std::size_t(n) != in.remaining())
      throw nbt::Error("Invalid Servux data length");
    auto data = in.raw(n);
    if (n >= 2 && data[0] == 31 && data[1] == 139)
      raw = nbt::decompress(data, 31, limit);
    else
      raw.assign(data.begin(), data.end());
    if (raw.size() == 1 && raw[0] == 0)
      return Tag::makeCompound();
    if (raw.size() < 4 || raw[0] != 10 || raw[1] || raw[2])
      throw nbt::Error("Expected unnamed Servux compound");
    raw.erase(raw.begin() + 1, raw.begin() + 3);
  } else {
    auto data = in.raw(in.remaining());
    raw.assign(data.begin(), data.end());
  }
  auto tag = nbt::readNetworkAny(raw, nullptr, limit, upload ? 64 : 16);
  if (tag.isEnd())
    return Tag::makeCompound();
  if (!tag.isCompound())
    throw nbt::Error("Invalid Servux request tag");
  return tag;
}

// PacketSplitter uses a VarInt total only in the first slice. START is
// internal to the provider, not a separate custom payload sent on the wire.
template <typename Send>
void split(Channel channel, bool modern, const Tag &tag, std::size_t limit,
           Send send) {
  Writer body;
  if (channel == Litematics && !modern)
    body.varInt(-1);
  writeTag(body, tag, modern);
  if (body.data.size() > limit)
    return;
  constexpr std::size_t slice = 1048576 - 8;
  for (std::size_t offset = 0; offset < body.data.size(); offset += slice) {
    Writer out;
    out.varInt(channel == Structures ? 2 : 11);
    if (!offset)
      out.varInt(int(body.data.size()));
    out.raw(std::span(body.data).subspan(
        offset, std::min(slice, body.data.size() - offset)));
    send(std::move(out));
  }
}
} // namespace tuff::servux
