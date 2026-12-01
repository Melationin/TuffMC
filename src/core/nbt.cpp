#include "tuff/core/nbt.hpp"

#include <array>
#include <bit>
#include <cstring>
#include <limits>
#include <memory>
#include <zlib.h>

namespace tuff::nbt {

void CompactString::assign(std::string_view sv) {
  if (sv.size() <= kSmallCap) {
    char *oldPtr = isHeap() ? heap_.ptr : nullptr;
    if (!sv.empty())
      std::memmove(small_.buf, sv.data(), sv.size());
    small_.buf[sv.size()] = '\0';
    small_.meta = static_cast<std::uint8_t>(sv.size());
    delete[] oldPtr;
    return;
  }

  constexpr std::size_t kMaxCompactStringLen =
      (std::numeric_limits<std::size_t>::max() >> 1) - 1;
  if (sv.size() > kMaxCompactStringLen)
    throw std::length_error("CompactString too long");

  if (isHeap() && (heap_.capWithFlag & ~kHeapFlag) >= sv.size()) {
    std::memmove(heap_.ptr, sv.data(), sv.size());
    heap_.ptr[sv.size()] = '\0';
    heap_.size = sv.size();
    return;
  }

  char *oldPtr = isHeap() ? heap_.ptr : nullptr;
  char *newPtr = new char[sv.size() + 1];
  std::memcpy(newPtr, sv.data(), sv.size());
  newPtr[sv.size()] = '\0';
  heap_.ptr = newPtr;
  heap_.size = sv.size();
  heap_.capWithFlag = sv.size() | kHeapFlag;
  delete[] oldPtr;
}

Tag Tag::makeCompound() {
  Tag t;
  t.payload_.compound = new Compound();
  t.type_ = 10;
  return t;
}

void Tag::destroyPayload() noexcept {
  switch (type_) {
  case 7:
    std::destroy_at(&payload_.bytes);
    break;
  case 8:
    std::destroy_at(&payload_.text);
    break;
  case 9:
    std::destroy_at(&payload_.list);
    break;
  case 10:
    delete payload_.compound;
    break;
  case 11:
    std::destroy_at(&payload_.ints);
    break;
  case 12:
    std::destroy_at(&payload_.longs);
    break;
  default:
    break;
  }
  type_ = 0;
  listElementType_ = 0;
  payload_.number = 0;
}

void Tag::copyFrom(const Tag &other) {
  type_ = 0;
  listElementType_ = 0;
  payload_.number = 0;
  switch (other.type_) {
  case 0:
    break;
  case 1:
  case 2:
  case 3:
  case 4:
    payload_.number = other.payload_.number;
    break;
  case 5:
  case 6:
    payload_.real = other.payload_.real;
    break;
  case 7:
    std::construct_at(&payload_.bytes, other.payload_.bytes);
    break;
  case 8:
    std::construct_at(&payload_.text, other.payload_.text);
    break;
  case 9:
    std::construct_at(&payload_.list, other.payload_.list);
    break;
  case 10:
    payload_.compound = new Compound(*other.payload_.compound);
    break;
  case 11:
    std::construct_at(&payload_.ints, other.payload_.ints);
    break;
  case 12:
    std::construct_at(&payload_.longs, other.payload_.longs);
    break;
  default:
    break;
  }
  type_ = other.type_;
  listElementType_ = other.listElementType_;
}

Tag::Tag(const Tag &other) { copyFrom(other); }

Tag &Tag::operator=(const Tag &other) {
  if (this == &other)
    return *this;
  if (type_ == other.type_) {
    switch (type_) {
    case 0:
      return *this;
    case 1:
    case 2:
    case 3:
    case 4:
      payload_.number = other.payload_.number;
      return *this;
    case 5:
    case 6:
      payload_.real = other.payload_.real;
      return *this;
    case 7:
      payload_.bytes = other.payload_.bytes;
      return *this;
    case 8:
      payload_.text = other.payload_.text;
      return *this;
    case 9:
      listElementType_ = other.listElementType_;
      payload_.list = other.payload_.list;
      return *this;
    case 10:
      *payload_.compound = *other.payload_.compound;
      return *this;
    case 11:
      payload_.ints = other.payload_.ints;
      return *this;
    case 12:
      payload_.longs = other.payload_.longs;
      return *this;
    default:
      return *this;
    }
  }
  if (type_ >= 7) {
    destroyPayload();
  } else {
    type_ = 0;
    listElementType_ = 0;
    payload_.number = 0;
  }
  copyFrom(other);
  return *this;
}

bool Tag::operator==(const Tag &other) const {
  if (type_ != other.type_)
    return false;
  switch (type_) {
  case 0:
    return true;
  case 1:
  case 2:
  case 3:
  case 4:
    return payload_.number == other.payload_.number;
  case 5:
  case 6:
    return payload_.real == other.payload_.real;
  case 7:
    return payload_.bytes == other.payload_.bytes;
  case 8:
    return payload_.text == other.payload_.text;
  case 9:
    return listElementType_ == other.listElementType_ &&
           payload_.list == other.payload_.list;
  case 10:
    return *payload_.compound == *other.payload_.compound;
  case 11:
    return payload_.ints == other.payload_.ints;
  case 12:
    return payload_.longs == other.payload_.longs;
  default:
    return true;
  }
}

Compound::Compound(const Compound &other) : entries_(other.entries_) {
  if (other.index_)
    index_ = std::make_unique<IndexMap>(*other.index_);
}

Compound &Compound::operator=(const Compound &other) {
  if (this == &other)
    return *this;
  entries_ = other.entries_;
  if (other.index_)
    index_ = std::make_unique<IndexMap>(*other.index_);
  else
    index_.reset();
  return *this;
}

void Compound::ensureIndexForGrow() {
  if (entries_.size() <= kIndexThreshold || index_)
    return;
  auto map = std::make_unique<IndexMap>();
  map->reserve(entries_.size());
  for (std::size_t i = 0; i < entries_.size(); ++i)
    map->emplace(entries_[i].first, i);
  index_ = std::move(map);
}

Tag &Compound::put(std::string key, Tag value) {
  const std::size_t existing = findIndex(key);
  if (existing != kNpos) {
    entries_[existing].second = std::move(value);
    return entries_[existing].second;
  }
  const std::size_t idx = entries_.size();
  entries_.emplace_back(std::move(key), std::move(value));
  if (entries_.size() > kIndexThreshold) {
    if (!index_)
      ensureIndexForGrow();
    else
      index_->emplace(entries_[idx].first, idx);
  }
  return entries_[idx].second;
}

std::pair<Compound::iterator, bool> Compound::emplace(std::string key,
                                                      Tag value) {
  const std::size_t existing = findIndex(key);
  if (existing != kNpos)
    return {entries_.begin() + static_cast<std::ptrdiff_t>(existing), false};
  const std::size_t idx = entries_.size();
  entries_.emplace_back(std::move(key), std::move(value));
  if (entries_.size() > kIndexThreshold) {
    if (!index_)
      ensureIndexForGrow();
    else
      index_->emplace(entries_[idx].first, idx);
  }
  return {entries_.begin() + static_cast<std::ptrdiff_t>(idx), true};
}

Tag &Compound::operator[](std::string_view key) {
  const std::size_t existing = findIndex(key);
  if (existing != kNpos)
    return entries_[existing].second;
  const std::size_t idx = entries_.size();
  entries_.emplace_back(std::string(key), Tag{});
  if (entries_.size() > kIndexThreshold) {
    if (!index_)
      ensureIndexForGrow();
    else
      index_->emplace(entries_[idx].first, idx);
  }
  return entries_[idx].second;
}

bool Compound::erase(std::string_view key) {
  const std::size_t idx = findIndex(key);
  if (idx == kNpos)
    return false;
  if (index_)
    index_->erase(key);
  entries_.erase(entries_.begin() + static_cast<std::ptrdiff_t>(idx));
  if (entries_.size() <= kIndexThreshold) {
    index_.reset();
  } else if (index_) {
    for (std::size_t i = idx; i < entries_.size(); ++i)
      (*index_)[entries_[i].first] = i;
  }
  return true;
}

std::vector<std::string> Compound::keys() const {
  std::vector<std::string> out;
  out.reserve(entries_.size());
  for (const auto &[k, _] : entries_)
    out.push_back(k);
  return out;
}

bool Compound::operator==(const Compound &other) const {
  if (entries_.size() != other.entries_.size())
    return false;
  for (const auto &[k, v] : entries_) {
    const Tag *rhs = other.get(k);
    if (!rhs || v != *rhs)
      return false;
  }
  return true;
}

namespace {

constexpr std::size_t kMaxCollectionEntries = 16'000'000;
constexpr std::size_t kMaxNodes = 4'000'000;

inline std::uint32_t bswap32(std::uint32_t v) noexcept {
#if defined(__GNUC__) || defined(__clang__)
  return __builtin_bswap32(v);
#elif defined(_MSC_VER)
  return _byteswap_ulong(v);
#else
  return ((v & 0xFF000000u) >> 24) | ((v & 0x00FF0000u) >> 8) |
         ((v & 0x0000FF00u) << 8) | ((v & 0x000000FFu) << 24);
#endif
}

inline std::uint64_t bswap64(std::uint64_t v) noexcept {
#if defined(__GNUC__) || defined(__clang__)
  return __builtin_bswap64(v);
#elif defined(_MSC_VER)
  return _byteswap_uint64(v);
#else
  return ((v & 0xFF00000000000000ULL) >> 56) |
         ((v & 0x00FF000000000000ULL) >> 40) |
         ((v & 0x0000FF0000000000ULL) >> 24) |
         ((v & 0x000000FF00000000ULL) >> 8) |
         ((v & 0x00000000FF000000ULL) << 8) |
         ((v & 0x0000000000FF0000ULL) << 24) |
         ((v & 0x000000000000FF00ULL) << 40) |
         ((v & 0x00000000000000FFULL) << 56);
#endif
}

struct Reader {
  std::span<const uint8_t> d;
  size_t p = 0, nodes = 0;

  uint64_t read(int n) {
    if (n < 0 || size_t(n) > d.size() - p)
      throw Error("truncated NBT");
    uint64_t v = 0;
    while (n--)
      v = (v << 8) | d[p++];
    return v;
  }

  std::string_view strView() {
    auto n = read(2);
    if (n > d.size() - p)
      throw Error("truncated NBT string");
    std::string_view sv(reinterpret_cast<const char *>(d.data() + p), size_t(n));
    p += size_t(n);
    return sv;
  }

  std::string str() { return std::string(strView()); }

  size_t count(size_t width = 1) {
    auto n = static_cast<int32_t>(read(4));
    if (n < 0 || size_t(n) > (d.size() - p) / width ||
        static_cast<size_t>(n) > kMaxCollectionEntries)
      throw Error("invalid NBT length");
    return size_t(n);
  }

  Tag payload(uint8_t t, int depth) {
    if (depth > 64 || ++nodes > kMaxNodes)
      throw Error("NBT complexity limit exceeded");
    switch (t) {
    case 1:
      return Tag::makeByte(static_cast<int8_t>(read(1)));
    case 2:
      return Tag::makeShort(static_cast<int16_t>(read(2)));
    case 3:
      return Tag::makeInt(static_cast<int32_t>(read(4)));
    case 4:
      return Tag::makeLong(std::bit_cast<int64_t>(read(8)));
    case 5: {
      auto x = static_cast<uint32_t>(read(4));
      return Tag::makeFloat(std::bit_cast<float>(x));
    }
    case 6: {
      auto x = read(8);
      return Tag::makeDouble(std::bit_cast<double>(x));
    }
    case 7: {
      auto n = count();
      std::vector<int8_t> bytes(n);
      if (n > 0) {
        std::memcpy(bytes.data(), d.data() + p, n);
        p += n;
      }
      return Tag::makeByteArray(std::move(bytes));
    }
    case 8:
      return Tag::makeString(strView());
    case 9: {
      auto e = static_cast<uint8_t>(read(1));
      auto n = count();
      if (e > 12 || (e == 0 && n))
        throw Error("invalid NBT list type");
      std::vector<Tag> list;
      list.reserve(n);
      while (n--)
        list.push_back(payload(e, depth + 1));
      return Tag::makeList(e, std::move(list));
    }
    case 10: {
      Tag tag = Tag::makeCompound();
      Compound &comp = tag.asCompound();
      for (;;) {
        auto e = static_cast<uint8_t>(read(1));
        if (!e)
          break;
        if (e > 12)
          throw Error("invalid NBT tag type");
        auto name = str();
        auto val = payload(e, depth + 1);
        if (!comp.emplace(std::move(name), std::move(val)).second)
          throw Error("duplicate NBT key");
      }
      return tag;
    }
    case 11: {
      auto n = count(4);
      std::vector<int32_t> ints(n);
      if (n > 0) {
        const uint8_t *src = d.data() + p;
        for (size_t i = 0; i < n; ++i) {
          uint32_t be;
          std::memcpy(&be, src + i * 4, 4);
          if constexpr (std::endian::native == std::endian::little)
            be = bswap32(be);
          ints[i] = static_cast<int32_t>(be);
        }
        p += n * 4;
      }
      return Tag::makeIntArray(std::move(ints));
    }
    case 12: {
      auto n = count(8);
      std::vector<int64_t> longs(n);
      if (n > 0) {
        const uint8_t *src = d.data() + p;
        for (size_t i = 0; i < n; ++i) {
          uint64_t be;
          std::memcpy(&be, src + i * 8, 8);
          if constexpr (std::endian::native == std::endian::little)
            be = bswap64(be);
          longs[i] = static_cast<int64_t>(be);
        }
        p += n * 8;
      }
      return Tag::makeLongArray(std::move(longs));
    }
    default:
      throw Error("invalid NBT tag type");
    }
  }
};

} // namespace

RootTag parseRoot(std::span<const uint8_t> data) {
  Reader r{data};
  auto t = r.read(1);
  if (t != 10)
    throw Error("NBT root must be a compound");
  RootTag result;
  result.name = r.str();
  result.value = r.payload(10, 0);
  if (r.p != data.size())
    throw Error("trailing NBT data");
  return result;
}

Tag parse(std::span<const uint8_t> data) { return parseRoot(data).value; }

namespace {

void u16(std::vector<uint8_t> &out, std::size_t value) {
  if (value > 0xffff)
    throw Error("NBT string too long");
  out.push_back(static_cast<uint8_t>(value >> 8));
  out.push_back(static_cast<uint8_t>(value));
}

void u32(std::vector<uint8_t> &out, uint32_t value) {
  for (int shift = 24; shift >= 0; shift -= 8)
    out.push_back(static_cast<uint8_t>(value >> shift));
}

void u64(std::vector<uint8_t> &out, uint64_t value) {
  for (int shift = 56; shift >= 0; shift -= 8)
    out.push_back(static_cast<uint8_t>(value >> shift));
}

void str(std::vector<uint8_t> &out, std::string_view value) {
  if (value.size() > std::numeric_limits<std::uint16_t>::max())
    throw Error("NBT string too long");
  u16(out, value.size());
  if (!value.empty()) {
    const auto *raw = reinterpret_cast<const uint8_t *>(value.data());
    out.insert(out.end(), raw, raw + value.size());
  }
}

void collectionCount(std::vector<uint8_t> &out, std::size_t count) {
  if (count > kMaxCollectionEntries ||
      count > static_cast<std::size_t>(std::numeric_limits<std::int32_t>::max()))
    throw Error("NBT collection too large");
  u32(out, static_cast<std::uint32_t>(count));
}

void payload(std::vector<uint8_t> &out, const Tag &tag, int depth,
             std::size_t &nodes) {
  if (depth > 64 || ++nodes > kMaxNodes)
    throw Error("NBT write complexity limit exceeded");
  switch (tag.type()) {
  case 1:
    out.push_back(static_cast<uint8_t>(tag.asNumber()));
    break;
  case 2:
    out.push_back(static_cast<uint8_t>(tag.asNumber() >> 8));
    out.push_back(static_cast<uint8_t>(tag.asNumber()));
    break;
  case 3:
    u32(out, static_cast<uint32_t>(tag.asNumber()));
    break;
  case 4:
    u64(out, static_cast<uint64_t>(tag.asNumber()));
    break;
  case 5:
    u32(out, std::bit_cast<uint32_t>(static_cast<float>(tag.asReal())));
    break;
  case 6:
    u64(out, std::bit_cast<uint64_t>(tag.asReal()));
    break;
  case 7: {
    const auto &bytes = tag.asBytes();
    collectionCount(out, bytes.size());
    if (!bytes.empty()) {
      const std::size_t oldSize = out.size();
      out.resize(oldSize + bytes.size());
      std::memcpy(out.data() + oldSize, bytes.data(), bytes.size());
    }
    break;
  }
  case 8:
    str(out, tag.asStringView());
    break;
  case 9: {
    const auto &list = tag.asList();
    uint8_t elementType = tag.listElementType();
    if (!elementType && !list.empty())
      elementType = list.front().type();
    if (elementType > 12 || (elementType == 0 && !list.empty()))
      throw Error("invalid NBT list type");
    for (const Tag &value : list)
      if (value.type() != elementType)
        throw Error("heterogeneous NBT list");
    out.push_back(elementType);
    collectionCount(out, list.size());
    for (const Tag &value : list)
      payload(out, value, depth + 1, nodes);
    break;
  }
  case 10: {
    for (const auto &[name, value] : tag.asCompound()) {
      const uint8_t t = value.type();
      if (t == 0 || t > 12)
        throw Error("invalid NBT compound tag");
      out.push_back(t);
      str(out, name);
      payload(out, value, depth + 1, nodes);
    }
    out.push_back(0);
    break;
  }
  case 11: {
    const auto &ints = tag.asInts();
    collectionCount(out, ints.size());
    if (!ints.empty()) {
      const std::size_t oldSize = out.size();
      out.resize(oldSize + ints.size() * 4);
      uint8_t *dst = out.data() + oldSize;
      for (std::size_t i = 0; i < ints.size(); ++i) {
        uint32_t be = static_cast<uint32_t>(ints[i]);
        if constexpr (std::endian::native == std::endian::little)
          be = bswap32(be);
        std::memcpy(dst + i * 4, &be, 4);
      }
    }
    break;
  }
  case 12: {
    const auto &longs = tag.asLongs();
    collectionCount(out, longs.size());
    if (!longs.empty()) {
      const std::size_t oldSize = out.size();
      out.resize(oldSize + longs.size() * 8);
      uint8_t *dst = out.data() + oldSize;
      for (std::size_t i = 0; i < longs.size(); ++i) {
        uint64_t be = static_cast<uint64_t>(longs[i]);
        if constexpr (std::endian::native == std::endian::little)
          be = bswap64(be);
        std::memcpy(dst + i * 8, &be, 8);
      }
    }
    break;
  }
  default:
    throw Error("invalid NBT tag type");
  }
}

} // namespace

std::vector<uint8_t> writeRoot(const RootTag &root) {
  if (!root.value.isCompound())
    throw Error("NBT root must be a compound");
  std::vector<uint8_t> out;
  out.reserve(std::size_t{1} << 16);
  out.push_back(10);
  str(out, root.name);
  std::size_t nodes = 0;
  payload(out, root.value, 0, nodes);
  return out;
}

std::vector<uint8_t> writeNetwork(const Tag &tag) {
  if (tag.isEnd())
    return {0};
  if (!tag.isCompound())
    throw Error("network NBT root must be a compound");
  std::vector<uint8_t> out;
  out.push_back(10);
  std::size_t nodes = 0;
  payload(out, tag, 0, nodes);
  return out;
}

std::vector<uint8_t> compress(std::span<const uint8_t> data, int bits) {
  if (data.size() > std::numeric_limits<uInt>::max())
    throw Error("NBT too large to compress");
  z_stream z{};
  if (deflateInit2(&z, Z_DEFAULT_COMPRESSION, Z_DEFLATED, bits, 8,
                   Z_DEFAULT_STRATEGY) != Z_OK)
    throw Error("deflate initialization failed");
  struct DeflateGuard {
    z_stream *stream;
    ~DeflateGuard() { deflateEnd(stream); }
  } guard{&z};
  z.next_in = const_cast<Bytef *>(data.data());
  z.avail_in = static_cast<uInt>(data.size());
  std::vector<uint8_t> out;
  std::array<uint8_t, 16384> buffer{};
  for (;;) {
    z.next_out = buffer.data();
    z.avail_out = static_cast<uInt>(buffer.size());
    const int rc = deflate(&z, Z_FINISH);
    const std::size_t produced = buffer.size() - z.avail_out;
    out.insert(out.end(), buffer.begin(), buffer.begin() + produced);
    if (rc == Z_STREAM_END)
      break;
    if (rc != Z_OK)
      throw Error("invalid deflate stream");
  }
  return out;
}

std::vector<uint8_t> decompress(std::span<const uint8_t> data, int bits,
                                size_t limit) {
  if (data.size() > std::numeric_limits<uInt>::max())
    throw Error("compressed NBT too large");
  z_stream z{};
  if (inflateInit2(&z, bits) != Z_OK)
    throw Error("inflate initialization failed");
  struct InflateGuard {
    z_stream *stream;
    ~InflateGuard() { inflateEnd(stream); }
  } guard{&z};
  z.next_in = const_cast<Bytef *>(data.data());
  z.avail_in = static_cast<uInt>(data.size());
  std::vector<uint8_t> out;
  uint8_t buf[16384];
  int rc;
  do {
    z.next_out = buf;
    z.avail_out = sizeof(buf);
    rc = inflate(&z, Z_NO_FLUSH);
    auto n = sizeof(buf) - z.avail_out;
    if (n > limit - out.size()) {
      throw Error("decompressed NBT exceeds limit");
    }
    out.insert(out.end(), buf, buf + n);
    if (rc != Z_OK && rc != Z_STREAM_END) {
      throw Error("invalid compressed NBT");
    }
  } while (rc != Z_STREAM_END);
  bool trailing = z.avail_in != 0;
  if (trailing)
    throw Error("trailing compressed data");
  return out;
}

} // namespace tuff::nbt
