#pragma once
// NBT（Named Binary Tag）树形 DOM 解析、序列化以及 gzip/zlib 流编解码接口。
// 存在原因：Minecraft 存档（level.dat、Anvil 区块、POI 与实体）及 .litematic
// 投影均以大端序二进制 NBT 存储，需要紧凑低分配的无损 DOM 与流压缩层供各子系统复用。

#include "tuff/core/hash.hpp"

#include <compare>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <limits>
#include <memory>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace tuff::nbt {

// NBT 格式解析、编码或复杂度/大小校验失败时抛出的异常，用于显式暴露损坏或越界数据。
struct Error : std::runtime_error {
  using std::runtime_error::runtime_error;
};

#if defined(__BYTE_ORDER__) && defined(__ORDER_LITTLE_ENDIAN__) &&             \
    (__BYTE_ORDER__ != __ORDER_LITTLE_ENDIAN__)
#error "tuff::nbt::CompactString requires little-endian byte order"
#endif

// 24 字节紧凑字符串：长度 <= 22 字节时直接内联 SSO（零堆分配），更长时退回堆缓冲。
// 布局约定（64 位小端序）：
//   Small (byte[23] & 0x80 == 0): buf[0..22]（含 '\0' 结尾）+ meta = len (0..22)
//   Heap  (byte[23] & 0x80 != 0): char *ptr + size_t size + size_t (cap | (1ULL << 63))
class CompactString {
public:
  static constexpr std::size_t kSmallCap = 22;
  static constexpr std::size_t kHeapFlag = std::size_t{1} << 63;
  static constexpr std::uint8_t kMetaHeapMask = 0x80;

  CompactString() noexcept { resetSmallEmpty(); }

  CompactString(std::string_view sv) {
    resetSmallEmpty();
    assign(sv);
  }

  CompactString(const std::string &s) : CompactString(std::string_view(s)) {}

  CompactString(const char *s)
      : CompactString(s ? std::string_view(s) : std::string_view{}) {}

  CompactString(const CompactString &other) {
    resetSmallEmpty();
    assign(other.view());
  }

  CompactString(CompactString &&other) noexcept {
    if (other.isHeap()) {
      heap_ = other.heap_;
      other.resetSmallEmpty();
    } else {
      small_ = other.small_;
      other.resetSmallEmpty();
    }
  }

  ~CompactString() {
    if (isHeap())
      delete[] heap_.ptr;
  }

  CompactString &operator=(const CompactString &other) {
    if (this != &other)
      assign(other.view());
    return *this;
  }

  CompactString &operator=(CompactString &&other) noexcept {
    if (this == &other)
      return *this;
    if (isHeap())
      delete[] heap_.ptr;
    if (other.isHeap()) {
      heap_ = other.heap_;
    } else {
      small_ = other.small_;
    }
    other.resetSmallEmpty();
    return *this;
  }

  CompactString &operator=(std::string_view sv) {
    assign(sv);
    return *this;
  }

  CompactString &operator=(const std::string &s) {
    assign(std::string_view(s));
    return *this;
  }

  CompactString &operator=(const char *s) {
    assign(s ? std::string_view(s) : std::string_view{});
    return *this;
  }

  void assign(std::string_view sv);

  void clear() noexcept {
    if (isHeap()) {
      heap_.size = 0;
      heap_.ptr[0] = '\0';
    } else {
      small_.meta = 0;
      small_.buf[0] = '\0';
    }
  }

  std::size_t size() const noexcept {
    return isHeap() ? heap_.size : static_cast<std::size_t>(small_.meta);
  }

  bool empty() const noexcept { return size() == 0; }

  const char *data() const noexcept {
    return isHeap() ? heap_.ptr : small_.buf;
  }

  char *data() noexcept { return isHeap() ? heap_.ptr : small_.buf; }

  const char *c_str() const noexcept { return data(); }

  std::string_view view() const noexcept { return {data(), size()}; }

  std::string str() const { return std::string(view()); }

  operator std::string_view() const noexcept { return view(); }

  friend bool operator==(const CompactString &a,
                         const CompactString &b) noexcept {
    return a.view() == b.view();
  }
  friend bool operator==(const CompactString &a, std::string_view b) noexcept {
    return a.view() == b;
  }
  friend bool operator==(const CompactString &a,
                         const std::string &b) noexcept {
    return a.view() == b;
  }
  friend bool operator==(const CompactString &a, const char *b) noexcept {
    return b != nullptr && a.view() == b;
  }

  friend auto operator<=>(const CompactString &a,
                          const CompactString &b) noexcept {
    return a.view() <=> b.view();
  }
  friend auto operator<=>(const CompactString &a, std::string_view b) noexcept {
    return a.view() <=> b;
  }
  friend auto operator<=>(const CompactString &a,
                          const std::string &b) noexcept {
    return a.view() <=> std::string_view(b);
  }
  friend auto operator<=>(const CompactString &a, const char *b) noexcept {
    return a.view() <=> (b ? std::string_view(b) : std::string_view{});
  }

private:
  struct Heap {
    char *ptr;
    std::size_t size;
    std::size_t capWithFlag;
  };
  struct Small {
    char buf[23];
    std::uint8_t meta;
  };
  union {
    Heap heap_;
    Small small_;
  };

  bool isHeap() const noexcept {
    return (reinterpret_cast<const unsigned char *>(this)[23] & kMetaHeapMask) !=
           0;
  }

  void resetSmallEmpty() noexcept {
    small_.buf[0] = '\0';
    small_.meta = 0;
  }
};

#if INTPTR_MAX == INT64_MAX
static_assert(sizeof(CompactString) == 24);
#endif

class Compound;
class NbtArena;

// 32 字节紧凑 NBT 标签节点（Scheme B：`uint8_t type_ + union Payload`）。
// 存在原因：通过保留空列表元素类型与复合标签原始键序，支持读入未知扩展字段并在
// 未修改时稳定回写，同时将节点体积从旧 DOM 的 ~160B 降至 32B。
class Tag {
public:
  Tag() noexcept = default;
  ~Tag();
  Tag(const Tag &other);
  Tag(Tag &&other) noexcept;
  Tag &operator=(const Tag &other);
  Tag &operator=(Tag &&other) noexcept;

  bool operator==(const Tag &other) const;

  // --- 静态工厂构造函数 ---
  static Tag makeEnd() noexcept { return Tag{}; }

  static Tag makeByte(std::int8_t v) noexcept {
    Tag t;
    t.type_ = 1;
    t.payload_.number = v;
    return t;
  }

  static Tag makeShort(std::int16_t v) noexcept {
    Tag t;
    t.type_ = 2;
    t.payload_.number = v;
    return t;
  }

  static Tag makeInt(std::int32_t v) noexcept {
    Tag t;
    t.type_ = 3;
    t.payload_.number = v;
    return t;
  }

  static Tag makeLong(std::int64_t v) noexcept {
    Tag t;
    t.type_ = 4;
    t.payload_.number = v;
    return t;
  }

  static Tag makeIntKind(std::uint8_t kind, std::int64_t v) noexcept {
    Tag t;
    t.type_ = (kind >= 1 && kind <= 4) ? kind : 3;
    t.payload_.number = v;
    return t;
  }

  static Tag makeFloat(float v) noexcept {
    Tag t;
    t.type_ = 5;
    t.payload_.real = static_cast<double>(v);
    return t;
  }

  static Tag makeDouble(double v) noexcept {
    Tag t;
    t.type_ = 6;
    t.payload_.real = v;
    return t;
  }

  static Tag makeRealKind(std::uint8_t kind, double v) noexcept {
    Tag t;
    t.type_ = (kind == 5 || kind == 6) ? kind : 6;
    t.payload_.real = v;
    return t;
  }

  static Tag makeByteArray(std::vector<std::int8_t> v = {}) noexcept {
    Tag t;
    t.type_ = 7;
    std::construct_at(&t.payload_.bytes, std::move(v));
    return t;
  }

  static Tag makeString(std::string_view v = {}) {
    Tag t;
    t.type_ = 8;
    std::construct_at(&t.payload_.text, v);
    return t;
  }

  static Tag makeList(std::uint8_t elemType = 0,
                      std::vector<Tag> v = {}) noexcept {
    Tag t;
    t.type_ = 9;
    if (elemType == 0 && !v.empty()) {
      std::uint8_t homog = v.front().type();
      for (std::size_t i = 1; i < v.size(); ++i) {
        if (v[i].type() != homog) {
          homog = 0;
          break;
        }
      }
      t.listElementType_ = homog;
    } else {
      t.listElementType_ = elemType;
    }
    std::construct_at(&t.payload_.list, std::move(v));
    return t;
  }

  static Tag makeCompound();

  static Tag makeIntArray(std::vector<std::int32_t> v = {}) noexcept {
    Tag t;
    t.type_ = 11;
    std::construct_at(&t.payload_.ints, std::move(v));
    return t;
  }

  static Tag makeLongArray(std::vector<std::int64_t> v = {}) noexcept {
    Tag t;
    t.type_ = 12;
    std::construct_at(&t.payload_.longs, std::move(v));
    return t;
  }

  // --- 类型查询 ---
  std::uint8_t type() const noexcept { return type_; }
  bool isEnd() const noexcept { return type_ == 0; }
  bool isByte() const noexcept { return type_ == 1; }
  bool isShort() const noexcept { return type_ == 2; }
  bool isInt() const noexcept { return type_ == 3; }
  bool isLong() const noexcept { return type_ == 4; }
  bool isInteger() const noexcept { return type_ >= 1 && type_ <= 4; }
  bool isFloat() const noexcept { return type_ == 5; }
  bool isDouble() const noexcept { return type_ == 6; }
  bool isNumeric() const noexcept { return type_ >= 1 && type_ <= 6; }
  bool isByteArray() const noexcept { return type_ == 7; }
  bool isString() const noexcept { return type_ == 8; }
  bool isList() const noexcept { return type_ == 9; }
  bool isCompound() const noexcept { return type_ == 10; }
  bool isIntArray() const noexcept { return type_ == 11; }
  bool isLongArray() const noexcept { return type_ == 12; }

  // --- 值访问器 ---
  std::int64_t asNumber() const noexcept {
    return isInteger() ? payload_.number : 0;
  }
  std::int64_t &numberRef() {
    if (!isInteger())
      throw Error("NBT tag is not an integer");
    return payload_.number;
  }

  double asReal() const noexcept {
    return (type_ == 5 || type_ == 6) ? payload_.real : 0.0;
  }
  double &realRef() {
    if (type_ != 5 && type_ != 6)
      throw Error("NBT tag is not a floating-point number");
    return payload_.real;
  }

  std::string_view asStringView() const noexcept {
    return type_ == 8 ? payload_.text.view() : std::string_view{};
  }
  std::string asString() const {
    return type_ == 8 ? payload_.text.str() : std::string{};
  }
  CompactString &stringRef() {
    if (type_ != 8)
      throw Error("NBT tag is not a string");
    return payload_.text;
  }
  const CompactString &stringRef() const {
    if (type_ != 8)
      throw Error("NBT tag is not a string");
    return payload_.text;
  }

  const std::vector<std::int8_t> &asBytes() const {
    if (type_ != 7)
      throw Error("NBT tag is not a byte array");
    return payload_.bytes;
  }
  std::vector<std::int8_t> &asBytes() {
    if (type_ != 7)
      throw Error("NBT tag is not a byte array");
    return payload_.bytes;
  }

  const std::vector<std::int32_t> &asInts() const {
    if (type_ != 11)
      throw Error("NBT tag is not an int array");
    return payload_.ints;
  }
  std::vector<std::int32_t> &asInts() {
    if (type_ != 11)
      throw Error("NBT tag is not an int array");
    return payload_.ints;
  }

  const std::vector<std::int64_t> &asLongs() const {
    if (type_ != 12)
      throw Error("NBT tag is not a long array");
    return payload_.longs;
  }
  std::vector<std::int64_t> &asLongs() {
    if (type_ != 12)
      throw Error("NBT tag is not a long array");
    return payload_.longs;
  }

  const std::vector<Tag> &asList() const {
    if (type_ != 9)
      throw Error("NBT tag is not a list");
    return payload_.list;
  }
  std::vector<Tag> &asList() {
    if (type_ != 9)
      throw Error("NBT tag is not a list");
    return payload_.list;
  }
  std::uint8_t listElementType() const noexcept {
    return type_ == 9 ? listElementType_ : 0;
  }
  // Matches Java 26.1 ListTag.identifyRawElementType() (ListTag.java:200-213):
  // returns homogeneous element type when all entries match, 10 (Compound) for
  // heterogeneous lists, and preserves stored listElementType_ when empty.
  std::uint8_t identifyRawListElementType() const noexcept {
    if (type_ != 9)
      return 0;
    if (payload_.list.empty())
      return listElementType_;
    std::uint8_t homog = 0;
    for (const Tag &el : payload_.list) {
      const std::uint8_t et = el.type();
      if (homog == 0)
        homog = et;
      else if (homog != et)
        return 10;
    }
    return homog;
  }
  void setListElementType(std::uint8_t e) noexcept {
    if (type_ == 9)
      listElementType_ = e;
  }

  const Compound &asCompound() const {
    if (type_ != 10)
      throw Error("NBT tag is not a compound");
    return *payload_.compound;
  }
  Compound &asCompound() {
    if (type_ != 10)
      throw Error("NBT tag is not a compound");
    return *payload_.compound;
  }

  // --- Compound 便捷代理接口 ---
  const Tag *get(std::string_view key) const noexcept;
  Tag *get(std::string_view key) noexcept;
  bool contains(std::string_view key) const noexcept;
  Tag &put(std::string key, Tag value);
  bool erase(std::string_view key);

private:
  std::uint8_t type_ = 0;
  std::uint8_t listElementType_ = 0;
  union Payload {
    std::int64_t number;
    double real;
    CompactString text;
    std::vector<std::int8_t> bytes;
    std::vector<std::int32_t> ints;
    std::vector<std::int64_t> longs;
    std::vector<Tag> list;
    Compound *compound;

    Payload() noexcept : number(0) {}
    ~Payload() {}
  } payload_;

  friend class Compound;
  friend class NbtArena;
  friend struct Reader;

  void destroyPayload() noexcept;
  void destroyPayloadBatched(NbtArena *&batchArena,
                             std::uint32_t &batchCount) noexcept;
  void copyFrom(const Tag &other);
  void moveFrom(Tag &&other) noexcept;
};

#if INTPTR_MAX == INT64_MAX && (!defined(_MSC_VER) || !defined(_DEBUG))
static_assert(sizeof(Tag) == 32);
#endif

// 有序紧凑复合标签容器：合并原 `std::map` + `compoundOrder` 为单份键存储，
// 条目数 <= 16 时连续线性扫描（零哈希表分配），> 16 时启用惰性 `phmap` 透明索引。
// 解析路径下的 `Compound` 及其初始 `entries_` 由文档级 `NbtArena` 线性 bump 分配，
// 支持零开销子树逃逸（原子引用计数批量释放）与按需写时升级至常规堆数组。
class Compound {
public:
  using value_type = std::pair<std::string, Tag>;
  using iterator = value_type *;
  using const_iterator = const value_type *;
  using IndexMap = phmap::flat_hash_map<std::string, std::size_t,
                                        AnkerlStringHash, std::equal_to<>>;

  static constexpr std::size_t kIndexThreshold = 16;

  Compound() noexcept = default;
  ~Compound();
  Compound(const Compound &other);
  Compound(Compound &&other);
  Compound &operator=(const Compound &other);
  Compound &operator=(Compound &&other);

  std::size_t size() const noexcept { return size_; }
  bool empty() const noexcept { return size_ == 0; }

  void clear() noexcept;
  void reserve(std::size_t n);

  iterator begin() noexcept { return entries_; }
  iterator end() noexcept { return entries_ + size_; }
  const_iterator begin() const noexcept { return entries_; }
  const_iterator end() const noexcept { return entries_ + size_; }
  const_iterator cbegin() const noexcept { return entries_; }
  const_iterator cend() const noexcept { return entries_ + size_; }

  const Tag *get(std::string_view key) const noexcept {
    const std::size_t idx = findIndex(key);
    return idx == kNpos ? nullptr : &entries_[idx].second;
  }

  Tag *get(std::string_view key) noexcept {
    const std::size_t idx = findIndex(key);
    return idx == kNpos ? nullptr : &entries_[idx].second;
  }

  const_iterator find(std::string_view key) const noexcept {
    const std::size_t idx = findIndex(key);
    return idx == kNpos ? end() : entries_ + idx;
  }

  iterator find(std::string_view key) noexcept {
    const std::size_t idx = findIndex(key);
    return idx == kNpos ? end() : entries_ + idx;
  }

  bool contains(std::string_view key) const noexcept {
    return findIndex(key) != kNpos;
  }

  Tag &put(std::string key, Tag value);
  std::pair<iterator, bool> emplace(std::string key, Tag value);
  Tag &operator[](std::string_view key);
  bool erase(std::string_view key);
  std::vector<std::string> keys() const;
  bool operator==(const Compound &other) const;

private:
  friend class Tag;
  friend struct Reader;

  static constexpr std::size_t kNpos = static_cast<std::size_t>(-1);
  static constexpr std::uint32_t kHeapEntriesFlag = std::uint32_t{1} << 31;
  static constexpr std::uint32_t kCapMask = ~kHeapEntriesFlag;

  value_type *entries_ = nullptr;
  std::uint32_t size_ = 0;
  std::uint32_t cap_ = 0;
  NbtArena *arena_ = nullptr;
  std::unique_ptr<IndexMap> index_;

  std::uint32_t capacity() const noexcept { return cap_ & kCapMask; }
  bool isHeapEntries() const noexcept { return (cap_ & kHeapEntriesFlag) != 0; }

  std::size_t findIndex(std::string_view key) const noexcept {
    if (!index_) {
      for (std::size_t i = 0; i < size_; ++i) {
        if (entries_[i].first == key)
          return i;
      }
      return kNpos;
    }
    const auto it = index_->find(key);
    return it == index_->end() ? kNpos : it->second;
  }

  void ensureCapacityForAppend();
  void ensureIndexForGrow();
  void destroyEntriesBatched(NbtArena *&batchArena,
                             std::uint32_t &batchCount) noexcept;
};

#if INTPTR_MAX == INT64_MAX && (!defined(_MSC_VER) || !defined(_DEBUG))
static_assert(sizeof(Compound) == 32);
#endif

// `Tag` 内联析构、移动与复合标签快捷方法（依赖完整 `Compound` 与 `Tag` 定义）。
inline Tag::~Tag() {
  if (type_ >= 7)
    destroyPayload();
}

inline void Tag::moveFrom(Tag &&other) noexcept {
  type_ = other.type_;
  listElementType_ = other.listElementType_;
  switch (type_) {
  case 0:
    payload_.number = 0;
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
    std::construct_at(&payload_.bytes, std::move(other.payload_.bytes));
    std::destroy_at(&other.payload_.bytes);
    break;
  case 8:
    std::construct_at(&payload_.text, std::move(other.payload_.text));
    std::destroy_at(&other.payload_.text);
    break;
  case 9:
    std::construct_at(&payload_.list, std::move(other.payload_.list));
    std::destroy_at(&other.payload_.list);
    break;
  case 10:
    payload_.compound = other.payload_.compound;
    break;
  case 11:
    std::construct_at(&payload_.ints, std::move(other.payload_.ints));
    std::destroy_at(&other.payload_.ints);
    break;
  case 12:
    std::construct_at(&payload_.longs, std::move(other.payload_.longs));
    std::destroy_at(&other.payload_.longs);
    break;
  default:
    payload_.number = 0;
    break;
  }
  other.type_ = 0;
  other.listElementType_ = 0;
  other.payload_.number = 0;
}

inline Tag::Tag(Tag &&other) noexcept { moveFrom(std::move(other)); }

inline Tag &Tag::operator=(Tag &&other) noexcept {
  if (this == &other)
    return *this;
  if (type_ >= 7)
    destroyPayload();
  moveFrom(std::move(other));
  return *this;
}

inline const Tag *Tag::get(std::string_view key) const noexcept {
  return type_ == 10 ? payload_.compound->get(key) : nullptr;
}

inline Tag *Tag::get(std::string_view key) noexcept {
  return type_ == 10 ? payload_.compound->get(key) : nullptr;
}

inline bool Tag::contains(std::string_view key) const noexcept {
  return type_ == 10 && payload_.compound->contains(key);
}

inline Tag &Tag::put(std::string key, Tag value) {
  if (type_ != 10)
    throw Error("NBT tag is not a compound");
  return payload_.compound->put(std::move(key), std::move(value));
}

inline bool Tag::erase(std::string_view key) {
  return type_ == 10 && payload_.compound->erase(key);
}

// 带根名称的顶层 NBT 复合标签；某些格式（如投影或 level.dat）需要区分根标签名。
struct RootTag {
  std::string name;
  Tag value;
};

// 网络与持久化 NBT 默认复杂度限制（对齐原版 NbtAccounter(2097152L, 512)）。
inline constexpr int kMaxDepth = 512;
inline constexpr std::size_t kDefaultNetworkQuotaBytes = 2 * 1024 * 1024;

// 内存中的字符串使用 UTF-8，二进制 NBT 的名称和字符串值使用 Java Modified UTF-8。
// 从完整字节流解析带根名称的 NBT 复合文档，并校验无尾部残留字节。
RootTag parseRoot(std::span<const uint8_t> data);
// parseRoot 的便捷封装：直接提取根复合标签的值，适用于不关心根名称的场景。
Tag parse(std::span<const uint8_t> data);
// 将 RootTag 序列化为标准大端序二进制 NBT 字节流。
std::vector<uint8_t> writeRoot(const RootTag &root);
// 将网络格式无名根标签（TAG_Compound 0x0A + 条目 + 0x00，或 TAG_End 0x00）序列化为字节流。
std::vector<uint8_t> writeNetwork(const Tag &tag);
// 读取网络格式无名根 NBT（支持任意 Tag 类型 0..12，对应 NbtIo.readAnyTag + NbtAccounter）：
// 使用 2 字节大端 uint16 字符串长度、深度上限 <= maxDepth（默认 512）及字节配额 maxBytes（默认 2 MiB）；
// 当 consumed 非空时从 data 起点读取单个完整标签并将已消费字节数写入 *consumed，
// 为空时校验无尾部残留字节。
Tag readNetworkAny(std::span<const uint8_t> data,
                   std::size_t *consumed = nullptr,
                   std::size_t maxBytes = kDefaultNetworkQuotaBytes,
                   int maxDepth = kMaxDepth);
// 将任意 NBT 标签（0..12）按网络格式无名根（type + payload）序列化为字节流。
std::vector<uint8_t> writeNetworkAny(const Tag &tag);
// 解压 zlib/gzip 流；limit 用于限制最大输出字节数以防止恶意或损坏数据耗尽内存。
std::vector<uint8_t> decompress(std::span<const uint8_t> data, int window_bits,
                                size_t limit = 128 * 1024 * 1024);
// zlib 流写入器：window_bits=31 生成 level.dat 与 SavedDataStorage 使用的 gzip
// 封装；window_bits=15 生成标准 zlib 流。
std::vector<uint8_t> compress(std::span<const uint8_t> data, int window_bits);

} // namespace tuff::nbt
