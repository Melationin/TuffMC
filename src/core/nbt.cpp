#include "tuff/core/nbt.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <cstdio>
#include <cstring>
#include <iterator>
#include <limits>
#include <memory>
#include <new>
#include <zlib.h>

namespace tuff::nbt {

// 文档级 Bump Arena：单次 `parseRoot` 内的所有 `Compound` 对象与其精确大小的 `entries_`
// 数组共享同一块连续 slab（1 次分配），析构时按批次归还原子引用计数，整棵树仅需 1 次原子减与 1 次释放；
// 若调用方将子树（甚至 `List<Compound>`）移出 `RootTag`，Arena 自动存活至所有逃逸子树析构完成。
class NbtArena {
public:
  struct Slab {
    Slab *next = nullptr;
    std::size_t capacity = 0;
  };

  static NbtArena *create(std::size_t initialSlabBytes) {
    initialSlabBytes = (initialSlabBytes + 7u) & ~std::size_t{7u};
    const std::size_t total = sizeof(NbtArena) + initialSlabBytes;
    void *mem = ::operator new(total);
    auto *arena = new (mem) NbtArena();
    arena->cur_ = reinterpret_cast<uint8_t *>(arena + 1);
    arena->end_ = arena->cur_ + initialSlabBytes;
    arena->nextSlabSize_ = std::min<std::size_t>(
        std::max<std::size_t>(initialSlabBytes * 2, 16384), 1024 * 1024);
    return arena;
  }

  void *allocate(std::size_t bytes, std::size_t alignment) {
    const std::uintptr_t addr = reinterpret_cast<std::uintptr_t>(cur_);
    const std::uintptr_t endAddr = reinterpret_cast<std::uintptr_t>(end_);
    const std::uintptr_t aligned = (addr + (alignment - 1)) & ~(alignment - 1);
    if (aligned <= endAddr) {
      uint8_t *ptr = reinterpret_cast<uint8_t *>(aligned);
      if (static_cast<std::size_t>(end_ - ptr) >= bytes) {
        cur_ = ptr + bytes;
        return ptr;
      }
    }
    return allocateSlow(bytes, alignment);
  }

  template <typename T> T *allocArray(std::size_t count) {
    if (count == 0)
      return nullptr;
    return static_cast<T *>(allocate(count * sizeof(T), alignof(T)));
  }

  void finishBuilding(std::uint32_t totalCompounds) noexcept {
    building_ = false;
    liveCount_.store(totalCompounds, std::memory_order_release);
  }

  bool isBuilding() const noexcept { return building_; }

  void release(std::uint32_t count) noexcept {
    if (count == 0)
      return;
    if (liveCount_.fetch_sub(count, std::memory_order_acq_rel) == count)
      destroySelf(this);
  }

  static void destroySelf(NbtArena *arena) noexcept {
    Slab *s = arena->extraSlabs_;
    while (s) {
      Slab *next = s->next;
      ::operator delete(s);
      s = next;
    }
    arena->~NbtArena();
    ::operator delete(arena);
  }

private:
  void *allocateSlow(std::size_t bytes, std::size_t alignment) {
    const std::size_t minNeed = bytes + alignment;
    const std::size_t slabCap = std::max(nextSlabSize_, minNeed);
    nextSlabSize_ = std::min<std::size_t>(slabCap * 2, 1024 * 1024);
    void *mem = ::operator new(sizeof(Slab) + slabCap);
    auto *slab = new (mem) Slab{extraSlabs_, slabCap};
    extraSlabs_ = slab;
    uint8_t *base = reinterpret_cast<uint8_t *>(slab + 1);
    const std::uintptr_t aligned =
        (reinterpret_cast<std::uintptr_t>(base) + (alignment - 1)) &
        ~(alignment - 1);
    uint8_t *ptr = reinterpret_cast<uint8_t *>(aligned);
    cur_ = ptr + bytes;
    end_ = base + slabCap;
    return ptr;
  }

  std::atomic<std::uint32_t> liveCount_{0};
  bool building_ = true;
  uint8_t *cur_ = nullptr;
  uint8_t *end_ = nullptr;
  Slab *extraSlabs_ = nullptr;
  std::size_t nextSlabSize_ = 65536;
};

namespace {
inline void flushArenaBatch(NbtArena *&batchArena,
                            std::uint32_t &batchCount) noexcept {
  if (batchArena && batchCount > 0)
    batchArena->release(batchCount);
  batchArena = nullptr;
  batchCount = 0;
}
} // namespace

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

void Tag::destroyPayloadBatched(NbtArena *&batchArena,
                                std::uint32_t &batchCount) noexcept {
  switch (type_) {
  case 7:
    std::destroy_at(&payload_.bytes);
    break;
  case 8:
    std::destroy_at(&payload_.text);
    break;
  case 9:
    for (Tag &el : payload_.list) {
      if (el.type_ >= 7)
        el.destroyPayloadBatched(batchArena, batchCount);
    }
    std::destroy_at(&payload_.list);
    break;
  case 10: {
    Compound *c = payload_.compound;
    c->destroyEntriesBatched(batchArena, batchCount);
    NbtArena *a = c->arena_;
    if (!a) {
      delete c;
    } else {
      c->index_.reset();
      if (!a->isBuilding()) {
        if (batchArena == a) {
          ++batchCount;
        } else {
          flushArenaBatch(batchArena, batchCount);
          batchArena = a;
          batchCount = 1;
        }
      }
    }
    break;
  }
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

void Tag::destroyPayload() noexcept {
  NbtArena *batchArena = nullptr;
  std::uint32_t batchCount = 0;
  destroyPayloadBatched(batchArena, batchCount);
  flushArenaBatch(batchArena, batchCount);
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
    if (payload_.list.empty() && other.payload_.list.empty())
      return listElementType_ == other.listElementType_;
    return payload_.list == other.payload_.list;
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

Compound::~Compound() {
  NbtArena *batchArena = nullptr;
  std::uint32_t batchCount = 0;
  destroyEntriesBatched(batchArena, batchCount);
  flushArenaBatch(batchArena, batchCount);
}

void Compound::destroyEntriesBatched(NbtArena *&batchArena,
                                     std::uint32_t &batchCount) noexcept {
  for (std::uint32_t i = 0; i < size_; ++i) {
    entries_[i].first.~basic_string();
    if (entries_[i].second.type_ >= 7)
      entries_[i].second.destroyPayloadBatched(batchArena, batchCount);
  }
  if (isHeapEntries())
    ::operator delete(entries_);
  entries_ = nullptr;
  size_ = 0;
  cap_ = 0;
}

void Compound::clear() noexcept {
  NbtArena *batchArena = nullptr;
  std::uint32_t batchCount = 0;
  for (std::uint32_t i = 0; i < size_; ++i) {
    entries_[i].first.~basic_string();
    if (entries_[i].second.type_ >= 7)
      entries_[i].second.destroyPayloadBatched(batchArena, batchCount);
  }
  flushArenaBatch(batchArena, batchCount);
  size_ = 0;
  index_.reset();
}

void Compound::reserve(std::size_t n) {
  if (n <= capacity())
    return;
  if (n > kCapMask)
    throw std::length_error("Compound capacity overflow");
  auto *newEntries =
      static_cast<value_type *>(::operator new(n * sizeof(value_type)));
  std::uninitialized_move_n(entries_, size_, newEntries);
  std::destroy_n(entries_, size_);
  if (isHeapEntries())
    ::operator delete(entries_);
  entries_ = newEntries;
  cap_ = static_cast<std::uint32_t>(n) | kHeapEntriesFlag;
  if (index_)
    index_->reserve(n);
}

void Compound::ensureCapacityForAppend() {
  const std::uint32_t curCap = capacity();
  if (size_ < curCap)
    return;
  const std::size_t newCap = curCap == 0 ? 2u : static_cast<std::size_t>(curCap) * 2u;
  reserve(newCap);
}

Compound::Compound(const Compound &other) {
  if (other.size_ > 0) {
    auto *mem = static_cast<value_type *>(
        ::operator new(other.size_ * sizeof(value_type)));
    try {
      std::uninitialized_copy_n(other.entries_, other.size_, mem);
    } catch (...) {
      ::operator delete(mem);
      throw;
    }
    entries_ = mem;
    size_ = other.size_;
    cap_ = other.size_ | kHeapEntriesFlag;
  }
  if (other.index_)
    index_ = std::make_unique<IndexMap>(*other.index_);
}

Compound::Compound(Compound &&other) {
  if (other.entries_ == nullptr || other.isHeapEntries()) {
    entries_ = other.entries_;
    size_ = other.size_;
    cap_ = other.cap_;
    index_ = std::move(other.index_);
    other.entries_ = nullptr;
    other.size_ = 0;
    other.cap_ = 0;
    return;
  }
  // `other.entries_` 指向某 `NbtArena`：为独立的堆/栈目标分配堆缓冲以保证生命周期安全。
  if (other.size_ > 0) {
    auto *mem = static_cast<value_type *>(
        ::operator new(other.size_ * sizeof(value_type)));
    std::uninitialized_move_n(other.entries_, other.size_, mem);
    std::destroy_n(other.entries_, other.size_);
    entries_ = mem;
    size_ = other.size_;
    cap_ = other.size_ | kHeapEntriesFlag;
    other.size_ = 0;
  }
  index_ = std::move(other.index_);
}

Compound &Compound::operator=(const Compound &other) {
  if (this == &other)
    return *this;
  clear();
  if (other.size_ > 0) {
    if (other.size_ > capacity())
      reserve(other.size_);
    std::uninitialized_copy_n(other.entries_, other.size_, entries_);
    size_ = other.size_;
  }
  if (other.index_)
    index_ = std::make_unique<IndexMap>(*other.index_);
  else
    index_.reset();
  return *this;
}

Compound &Compound::operator=(Compound &&other) {
  if (this == &other)
    return *this;
  NbtArena *batchArena = nullptr;
  std::uint32_t batchCount = 0;
  destroyEntriesBatched(batchArena, batchCount);
  flushArenaBatch(batchArena, batchCount);
  index_.reset();
  if (other.entries_ == nullptr || other.isHeapEntries()) {
    entries_ = other.entries_;
    size_ = other.size_;
    cap_ = other.cap_;
    index_ = std::move(other.index_);
    other.entries_ = nullptr;
    other.size_ = 0;
    other.cap_ = 0;
    return *this;
  }
  if (other.size_ > 0) {
    auto *mem = static_cast<value_type *>(
        ::operator new(other.size_ * sizeof(value_type)));
    std::uninitialized_move_n(other.entries_, other.size_, mem);
    std::destroy_n(other.entries_, other.size_);
    entries_ = mem;
    size_ = other.size_;
    cap_ = other.size_ | kHeapEntriesFlag;
    other.size_ = 0;
  }
  index_ = std::move(other.index_);
  return *this;
}

void Compound::ensureIndexForGrow() {
  if (size_ <= kIndexThreshold || index_)
    return;
  auto map = std::make_unique<IndexMap>();
  map->reserve(size_);
  for (std::size_t i = 0; i < size_; ++i)
    map->emplace(entries_[i].first, i);
  index_ = std::move(map);
}

Tag &Compound::put(std::string key, Tag value) {
  const std::size_t existing = findIndex(key);
  if (existing != kNpos) {
    entries_[existing].second = std::move(value);
    return entries_[existing].second;
  }
  ensureCapacityForAppend();
  const std::uint32_t idx = size_;
  std::construct_at(entries_ + idx, std::move(key), std::move(value));
  ++size_;
  if (size_ > kIndexThreshold) {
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
    return {entries_ + existing, false};
  ensureCapacityForAppend();
  const std::uint32_t idx = size_;
  std::construct_at(entries_ + idx, std::move(key), std::move(value));
  ++size_;
  if (size_ > kIndexThreshold) {
    if (!index_)
      ensureIndexForGrow();
    else
      index_->emplace(entries_[idx].first, idx);
  }
  return {entries_ + idx, true};
}

Tag &Compound::operator[](std::string_view key) {
  const std::size_t existing = findIndex(key);
  if (existing != kNpos)
    return entries_[existing].second;
  ensureCapacityForAppend();
  const std::uint32_t idx = size_;
  std::construct_at(entries_ + idx, std::string(key), Tag{});
  ++size_;
  if (size_ > kIndexThreshold) {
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
  for (std::size_t i = idx + 1; i < size_; ++i)
    entries_[i - 1] = std::move(entries_[i]);
  --size_;
  std::destroy_at(entries_ + size_);
  if (size_ <= kIndexThreshold) {
    index_.reset();
  } else if (index_) {
    for (std::size_t i = idx; i < size_; ++i)
      (*index_)[entries_[i].first] = i;
  }
  return true;
}

std::vector<std::string> Compound::keys() const {
  std::vector<std::string> out;
  out.reserve(size_);
  for (std::uint32_t i = 0; i < size_; ++i)
    out.push_back(entries_[i].first);
  return out;
}

bool Compound::operator==(const Compound &other) const {
  if (size_ != other.size_)
    return false;
  for (std::uint32_t i = 0; i < size_; ++i) {
    const Tag *rhs = other.get(entries_[i].first);
    if (!rhs || entries_[i].second != *rhs)
      return false;
  }
  return true;
}

namespace {

constexpr std::size_t kMaxCollectionEntries = 16'000'000;
constexpr std::size_t kMaxNodes = 4'000'000;

inline std::uint16_t bswap16(std::uint16_t v) noexcept {
#if defined(__GNUC__) || defined(__clang__)
  return __builtin_bswap16(v);
#elif defined(_MSC_VER)
  return _byteswap_ushort(v);
#else
  return static_cast<std::uint16_t>((v >> 8) | (v << 8));
#endif
}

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

// 随机访问转换迭代器：用于 `std::vector<int32_t/int64_t>(first, last)` 直接一次分配并
// 原地大端解码，避免 `vector(n)` 先 `memset(0)` 再覆写导致的冗余写缓存缺失（D1mw）。
template <typename IntT> struct BigEndianArrayIter {
  using iterator_category = std::random_access_iterator_tag;
  using value_type = IntT;
  using difference_type = std::ptrdiff_t;
  using pointer = const IntT *;
  using reference = IntT;

  const uint8_t *ptr = nullptr;

  IntT operator*() const noexcept {
    if constexpr (sizeof(IntT) == 4) {
      uint32_t be;
      std::memcpy(&be, ptr, 4);
      if constexpr (std::endian::native == std::endian::little)
        be = bswap32(be);
      return static_cast<IntT>(be);
    } else {
      uint64_t be;
      std::memcpy(&be, ptr, 8);
      if constexpr (std::endian::native == std::endian::little)
        be = bswap64(be);
      return static_cast<IntT>(be);
    }
  }

  IntT operator[](difference_type n) const noexcept { return *(*this + n); }
  BigEndianArrayIter &operator++() noexcept {
    ptr += sizeof(IntT);
    return *this;
  }
  BigEndianArrayIter operator++(int) noexcept {
    auto copy = *this;
    ptr += sizeof(IntT);
    return copy;
  }
  BigEndianArrayIter &operator--() noexcept {
    ptr -= sizeof(IntT);
    return *this;
  }
  BigEndianArrayIter &operator+=(difference_type n) noexcept {
    ptr += n * static_cast<difference_type>(sizeof(IntT));
    return *this;
  }
  BigEndianArrayIter &operator-=(difference_type n) noexcept {
    ptr -= n * static_cast<difference_type>(sizeof(IntT));
    return *this;
  }
  friend BigEndianArrayIter operator+(BigEndianArrayIter it,
                                      difference_type n) noexcept {
    it += n;
    return it;
  }
  friend BigEndianArrayIter operator-(BigEndianArrayIter it,
                                      difference_type n) noexcept {
    it -= n;
    return it;
  }
  friend difference_type operator-(BigEndianArrayIter a,
                                   BigEndianArrayIter b) noexcept {
    return (a.ptr - b.ptr) / static_cast<difference_type>(sizeof(IntT));
  }
  friend bool operator==(BigEndianArrayIter a, BigEndianArrayIter b) noexcept {
    return a.ptr == b.ptr;
  }
  friend auto operator<=>(BigEndianArrayIter a, BigEndianArrayIter b) noexcept {
    return a.ptr <=> b.ptr;
  }
};

} // namespace

namespace {

std::size_t modifiedUtf8Start(std::string_view bytes) noexcept {
  // Fast path: 8-byte SWAR scan for pure ASCII (no byte has high bit 0x80 set).
  // Modified UTF-8 markers (0xc0, 0xed) both have bit 7 set, so any 8-byte word
  // with (word & 0x8080808080808080ULL) == 0 is guaranteed pure ASCII.
  const char *ptr = bytes.data();
  const std::size_t len = bytes.size();
  std::size_t i = 0;
  while (i + 8 <= len) {
    std::uint64_t word = 0;
    std::memcpy(&word, ptr + i, 8);
    if ((word & 0x8080808080808080ULL) != 0ULL)
      break;
    i += 8;
  }
  while (i < len && (static_cast<std::uint8_t>(ptr[i]) & 0x80u) == 0u)
    ++i;
  if (i == len)
    return std::string_view::npos;
  // Other bytes can be copied as-is, including UTF-8 from older TuffMC saves.
  for (; i < len; ++i) {
    const std::uint8_t b = static_cast<std::uint8_t>(ptr[i]);
    if (b == 0xc0u ||
        (b == 0xedu && i + 1 < len &&
         static_cast<std::uint8_t>(ptr[i + 1]) >= 0xa0u &&
         static_cast<std::uint8_t>(ptr[i + 1]) <= 0xbfu)) {
      return i;
    }
  }
  return std::string_view::npos;
}

std::string decodeModifiedUtf8(std::string_view bytes, std::size_t first) {
  std::string text(bytes.substr(0, first));
  text.reserve(bytes.size());
  const auto byteAt = [&](std::size_t i) {
    return static_cast<uint8_t>(bytes[i]);
  };
  const auto isContinuation = [](uint8_t byte) { return (byte & 0xc0) == 0x80; };
  const auto isSurrogate = [&](std::size_t i) {
    return byteAt(i) == 0xed && i + 1 < bytes.size() &&
           byteAt(i + 1) >= 0xa0 && byteAt(i + 1) <= 0xbf;
  };
  for (std::size_t i = first; i < bytes.size();) {
    if (byteAt(i) == 0xc0) {
      if (bytes.size() - i < 2 || byteAt(i + 1) != 0x80)
        throw Error("invalid Modified UTF-8 in NBT string");
      text.push_back('\0');
      i += 2;
    } else if (isSurrogate(i)) {
      if (bytes.size() - i < 6 || byteAt(i + 1) >= 0xb0 ||
          !isContinuation(byteAt(i + 2)) || byteAt(i + 3) != 0xed ||
          byteAt(i + 4) < 0xb0 || byteAt(i + 4) > 0xbf ||
          !isContinuation(byteAt(i + 5)))
        throw Error("unpaired surrogate in NBT string");
      const uint32_t high = ((byteAt(i + 1) & 0x0f) << 6) | (byteAt(i + 2) & 0x3f);
      const uint32_t low = ((byteAt(i + 4) & 0x0f) << 6) | (byteAt(i + 5) & 0x3f);
      const uint32_t cp = 0x10000 + (high << 10) + low;
      text.push_back(static_cast<char>(0xf0 | (cp >> 18)));
      text.push_back(static_cast<char>(0x80 | ((cp >> 12) & 0x3f)));
      text.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3f)));
      text.push_back(static_cast<char>(0x80 | (cp & 0x3f)));
      i += 6;
    } else {
      text.push_back(bytes[i++]);
    }
  }
  return text;
}

std::string encodeModifiedUtf8(std::string_view text, std::size_t first) {
  std::string bytes(text.substr(0, first));
  bytes.reserve(text.size());
  const auto appendSurrogate = [&](uint32_t unit) {
    bytes.push_back(static_cast<char>(0xe0 | (unit >> 12)));
    bytes.push_back(static_cast<char>(0x80 | ((unit >> 6) & 0x3f)));
    bytes.push_back(static_cast<char>(0x80 | (unit & 0x3f)));
  };
  for (std::size_t i = first; i < text.size();) {
    const auto lead = static_cast<uint8_t>(text[i]);
    if (lead == 0) {
      bytes.append("\xc0\x80", 2);
      ++i;
    } else if (lead >= 0xf0) {
      if (lead > 0xf4 || text.size() - i < 4)
        throw Error("invalid UTF-8 in NBT string");
      uint32_t cp = lead & 0x07;
      for (std::size_t j = 1; j < 4; ++j) {
        const auto next = static_cast<uint8_t>(text[i + j]);
        if ((next & 0xc0) != 0x80)
          throw Error("invalid UTF-8 in NBT string");
        cp = (cp << 6) | (next & 0x3f);
      }
      if (cp < 0x10000 || cp > 0x10ffff)
        throw Error("invalid UTF-8 in NBT string");
      cp -= 0x10000;
      appendSurrogate(0xd800 | (cp >> 10));
      appendSurrogate(0xdc00 | (cp & 0x3ff));
      i += 4;
    } else {
      bytes.push_back(text[i++]);
    }
  }
  return bytes;
}

std::string readUtf8(std::string_view bytes) {
  const auto first = modifiedUtf8Start(bytes);
  return first == std::string_view::npos ? std::string(bytes)
                                         : decodeModifiedUtf8(bytes, first);
}

} // namespace

struct Reader {
  std::span<const uint8_t> d;
  NbtArena *arena = nullptr;
  std::vector<Compound::value_type> *scratch = nullptr;
  size_t p = 0, nodes = 0;
  std::uint32_t arenaCompounds = 0;

  std::uint32_t countArenaCompounds(const Tag &tag) const noexcept {
    if (tag.type_ == 10 && tag.payload_.compound) {
      std::uint32_t count = (tag.payload_.compound->arena_ == arena) ? 1u : 0u;
      for (const auto &[_, child] : *tag.payload_.compound)
        count += countArenaCompounds(child);
      return count;
    }
    if (tag.type_ == 9) {
      std::uint32_t count = 0;
      for (const auto &child : tag.payload_.list)
        count += countArenaCompounds(child);
      return count;
    }
    return 0;
  }

  uint8_t readU8() {
    if (p >= d.size())
      throw Error("truncated NBT");
    return d[p++];
  }

  uint16_t readBe16() {
    if (d.size() - p < 2)
      throw Error("truncated NBT");
    uint16_t v;
    std::memcpy(&v, d.data() + p, 2);
    p += 2;
    if constexpr (std::endian::native == std::endian::little)
      v = bswap16(v);
    return v;
  }

  uint32_t readBe32() {
    if (d.size() - p < 4)
      throw Error("truncated NBT");
    uint32_t v;
    std::memcpy(&v, d.data() + p, 4);
    p += 4;
    if constexpr (std::endian::native == std::endian::little)
      v = bswap32(v);
    return v;
  }

  uint64_t readBe64() {
    if (d.size() - p < 8)
      throw Error("truncated NBT");
    uint64_t v;
    std::memcpy(&v, d.data() + p, 8);
    p += 8;
    if constexpr (std::endian::native == std::endian::little)
      v = bswap64(v);
    return v;
  }

  std::string_view strView() {
    const size_t n = readBe16();
    if (n > d.size() - p)
      throw Error("truncated NBT string");
    std::string_view sv(reinterpret_cast<const char *>(d.data() + p), n);
    p += n;
    return sv;
  }

  std::string str() { return readUtf8(strView()); }

  size_t count(size_t width = 1) {
    auto n = static_cast<int32_t>(readBe32());
    if (n < 0 || size_t(n) > (d.size() - p) / width ||
        static_cast<size_t>(n) > kMaxCollectionEntries)
      throw Error("invalid NBT length");
    return size_t(n);
  }

  void payloadInto(uint8_t t, int depth, Tag &out) {
    if (depth > kMaxDepth || ++nodes > kMaxNodes)
      throw Error("NBT complexity limit exceeded");
    switch (t) {
    case 1:
      out.type_ = 1;
      out.payload_.number = static_cast<int8_t>(readU8());
      return;
    case 2:
      out.type_ = 2;
      out.payload_.number = static_cast<int16_t>(readBe16());
      return;
    case 3:
      out.type_ = 3;
      out.payload_.number = static_cast<int32_t>(readBe32());
      return;
    case 4:
      out.type_ = 4;
      out.payload_.number = static_cast<int64_t>(readBe64());
      return;
    case 5:
      out.type_ = 5;
      out.payload_.real =
          static_cast<double>(std::bit_cast<float>(readBe32()));
      return;
    case 6:
      out.type_ = 6;
      out.payload_.real = std::bit_cast<double>(readBe64());
      return;
    case 7: {
      auto n = count();
      const auto *src = reinterpret_cast<const int8_t *>(d.data() + p);
      std::construct_at(&out.payload_.bytes, src, src + n);
      out.type_ = 7;
      p += n;
      return;
    }
    case 8: {
      const auto bytes = strView();
      const auto first = modifiedUtf8Start(bytes);
      if (first == std::string_view::npos)
        std::construct_at(&out.payload_.text, bytes);
      else
        std::construct_at(&out.payload_.text,
                          std::string_view(decodeModifiedUtf8(bytes, first)));
      out.type_ = 8;
      return;
    }
    case 9: {
      auto e = readU8();
      auto n = count();
      if (e > 12 || (e == 0 && n))
        throw Error("invalid NBT list type");
      std::construct_at(&out.payload_.list);
      out.type_ = 9;
      out.listElementType_ = e;
      out.payload_.list.reserve(n);
      bool unwrappedAny = false;
      for (size_t i = 0; i < n; ++i) {
        out.payload_.list.emplace_back();
        Tag &slot = out.payload_.list.back();
        payloadInto(e, depth + 1, slot);
        // Matches Java 26.1 ListTag.addAndUnwrap / tryUnwrap (ListTag.java:161-170,215-221):
        // unwrap single-entry empty-key wrapper compounds {"": inner} in TAG_Compound lists.
        if (e == 10 && slot.payload_.compound->size_ == 1 &&
            slot.payload_.compound->entries_[0].first.empty()) [[unlikely]] {
          Compound *wrapper = slot.payload_.compound;
          const bool wrapperInArena = wrapper->arena_ == arena;
          Tag extracted = std::move(wrapper->entries_[0].second);
          slot = std::move(extracted);
          if (wrapperInArena && arenaCompounds > 0)
            --arenaCompounds;
          unwrappedAny = true;
        }
      }
      if (unwrappedAny && !out.payload_.list.empty()) {
        uint8_t homog = out.payload_.list.front().type();
        for (size_t i = 1; i < out.payload_.list.size(); ++i) {
          if (out.payload_.list[i].type() != homog) {
            homog = 0;
            break;
          }
        }
        out.listElementType_ = homog;
      }
      return;
    }
    case 10: {
      auto &buf = *scratch;
      const std::size_t base = buf.size();
      struct ScratchFrameGuard {
        std::vector<Compound::value_type> &s;
        std::size_t baseIdx;
        ~ScratchFrameGuard() {
          if (s.size() > baseIdx)
            s.erase(s.begin() + static_cast<std::ptrdiff_t>(baseIdx), s.end());
        }
      } frameGuard{buf, base};

      std::unique_ptr<Compound::IndexMap> localIndex;
      for (;;) {
        auto e = readU8();
        if (!e)
          break;
        if (e > 12)
          throw Error("invalid NBT tag type");
        const std::string_view rawName = strView();
        const std::size_t mUtf8 = modifiedUtf8Start(rawName);
        std::string decodedName;
        const std::string_view nameSv =
            (mUtf8 == std::string_view::npos)
                ? rawName
                : (decodedName = decodeModifiedUtf8(rawName, mUtf8),
                   std::string_view(decodedName));
        const std::size_t curCount = buf.size() - base;
        // Matches Java 26.1 CompoundTag.loadCompound (CompoundTag.java:57-70):
        // duplicate keys in the same compound keep the last value (map.put).
        constexpr std::size_t kNotFound = std::numeric_limits<std::size_t>::max();
        std::size_t existingOffset = kNotFound;
        if (!localIndex) {
          for (std::size_t i = 0; i < curCount; ++i) {
            if (buf[base + i].first == nameSv) {
              existingOffset = i;
              break;
            }
          }
        } else if (const auto it = localIndex->find(nameSv);
                   it != localIndex->end()) {
          existingOffset = it->second;
        }

        if (existingOffset != kNotFound) {
          Tag replacement;
          payloadInto(e, depth + 1, replacement);
          const std::uint32_t dropped =
              countArenaCompounds(buf[base + existingOffset].second);
          arenaCompounds =
              (dropped <= arenaCompounds) ? (arenaCompounds - dropped) : 0u;
          buf[base + existingOffset].second = std::move(replacement);
          continue;
        }

        if (e == 9 || e == 10) {
          // 嵌套容器可能递归向 `scratch` 压栈触发扩容，先在局部 `Tag` 完成解析再压入。
          Tag child;
          payloadInto(e, depth + 1, child);
          if (mUtf8 == std::string_view::npos)
            buf.emplace_back(std::string(nameSv), std::move(child));
          else
            buf.emplace_back(std::move(decodedName), std::move(child));
        } else {
          if (mUtf8 == std::string_view::npos)
            buf.emplace_back(std::string(nameSv), Tag{});
          else
            buf.emplace_back(std::move(decodedName), Tag{});
          payloadInto(e, depth + 1, buf.back().second);
        }

        const std::size_t newCount = curCount + 1;
        if (newCount > Compound::kIndexThreshold) {
          if (!localIndex) {
            localIndex = std::make_unique<Compound::IndexMap>();
            localIndex->reserve(newCount * 2);
            for (std::size_t i = 0; i < newCount; ++i)
              localIndex->emplace(buf[base + i].first, i);
          } else {
            localIndex->emplace(buf[base + curCount].first, curCount);
          }
        }
      }

      const std::size_t n = buf.size() - base;
      if (n > Compound::kCapMask)
        throw Error("NBT compound too large");

      void *compMem = arena->allocate(sizeof(Compound), alignof(Compound));
      Compound *comp = new (compMem) Compound();
      comp->arena_ = arena;
      ++arenaCompounds;

      if (n > 0) {
        auto *dst = arena->allocArray<Compound::value_type>(n);
        std::uninitialized_move_n(buf.data() + base, n, dst);
        comp->entries_ = dst;
        comp->size_ = static_cast<std::uint32_t>(n);
        comp->cap_ = static_cast<std::uint32_t>(n); // kHeapEntriesFlag = 0 (arena-owned)
      }
      if (localIndex)
        comp->index_ = std::move(localIndex);

      out.payload_.compound = comp;
      out.type_ = 10;
      return;
    }
    case 11: {
      auto n = count(4);
      const uint8_t *src = d.data() + p;
      std::construct_at(&out.payload_.ints, BigEndianArrayIter<int32_t>{src},
                        BigEndianArrayIter<int32_t>{src + n * 4});
      out.type_ = 11;
      p += n * 4;
      return;
    }
    case 12: {
      auto n = count(8);
      const uint8_t *src = d.data() + p;
      std::construct_at(&out.payload_.longs, BigEndianArrayIter<int64_t>{src},
                        BigEndianArrayIter<int64_t>{src + n * 8});
      out.type_ = 12;
      p += n * 8;
      return;
    }
    default:
      throw Error("invalid NBT tag type");
    }
  }
};

RootTag parseRoot(std::span<const uint8_t> data) {
  thread_local std::vector<Compound::value_type> tlScratch;
  if (tlScratch.capacity() < 128)
    tlScratch.reserve(128);
  struct ScratchCapacityGuard {
    std::vector<Compound::value_type> &s;
    ~ScratchCapacityGuard() {
      if (s.empty() && s.capacity() > 4096) {
        std::vector<Compound::value_type>().swap(s);
      }
    }
  } scratchCapacityGuard{tlScratch};

  const std::size_t initialSlab =
      std::clamp<std::size_t>(data.size(), 2048, 98304);
  NbtArena *arena = NbtArena::create(initialSlab);
  struct ArenaGuard {
    NbtArena *a;
    ~ArenaGuard() {
      if (a)
        NbtArena::destroySelf(a);
    }
    void dismiss() noexcept { a = nullptr; }
  } arenaGuard{arena};

  Reader r{data, arena, &tlScratch};
  auto t = r.readU8();
  if (t != 10)
    throw Error("NBT root must be a compound");
  RootTag result;
  result.name = r.str();
  r.payloadInto(10, 0, result.value);
  if (r.p != data.size())
    throw Error("trailing NBT data");
  arena->finishBuilding(r.arenaCompounds);
  arenaGuard.dismiss();
  return result;
}

Tag parse(std::span<const uint8_t> data) { return parseRoot(data).value; }

namespace {

// 单遍无清零快速 NBT 写入器：通过 L1 热的 4 KiB 栈暂存缓冲合并所有小写入（tag/key/标量），
// 仅在满块或大数组时批量 `insert` 到 `out_`，彻底消除 `resize()` 零初始化与逐字段 `_M_range_insert` 开销。
class FastByteWriter {
public:
  explicit FastByteWriter(std::size_t reserveBytes,
                          bool fallbackOversizedStrings = false)
      : fallbackOversizedStrings_(fallbackOversizedStrings) {
    out_.reserve(reserveBytes);
  }

  void flush() {
    if (pos_ > 0) {
      out_.insert(out_.end(), buf_, buf_ + pos_);
      pos_ = 0;
    }
  }

  void putU8(uint8_t v) {
    if (pos_ == kBufSize)
      flush();
    buf_[pos_++] = v;
  }

  void putBe16(uint16_t v) {
    if (pos_ + 2 > kBufSize)
      flush();
    if constexpr (std::endian::native == std::endian::little)
      v = bswap16(v);
    std::memcpy(buf_ + pos_, &v, 2);
    pos_ += 2;
  }

  void putBe32(uint32_t v) {
    if (pos_ + 4 > kBufSize)
      flush();
    if constexpr (std::endian::native == std::endian::little)
      v = bswap32(v);
    std::memcpy(buf_ + pos_, &v, 4);
    pos_ += 4;
  }

  void putBe64(uint64_t v) {
    if (pos_ + 8 > kBufSize)
      flush();
    if constexpr (std::endian::native == std::endian::little)
      v = bswap64(v);
    std::memcpy(buf_ + pos_, &v, 8);
    pos_ += 8;
  }

  void putStr(std::string_view value) {
    if (value.size() > std::numeric_limits<std::uint16_t>::max()) {
      if (fallbackOversizedStrings_) {
        std::fprintf(stderr,
                     "[TuffMC] Failed to write NBT String (length %zu > 65535); "
                     "falling back to empty string\n",
                     value.size());
        putBe16(0);
        return;
      }
      throw Error("NBT string too long");
    }
    const auto first = std::find_if(value.begin(), value.end(), [](char byte) {
      return byte == '\0' || static_cast<uint8_t>(byte) >= 0xf0;
    });
    if (first == value.end())
      putEncodedStr(value);
    else
      putEncodedStr(encodeModifiedUtf8(
          value, static_cast<std::size_t>(first - value.begin())));
  }

  void putEncodedStr(std::string_view value) {
    const std::size_t n = value.size();
    if (n > std::numeric_limits<std::uint16_t>::max()) {
      if (fallbackOversizedStrings_) {
        std::fprintf(stderr,
                     "[TuffMC] Failed to write NBT String (modified UTF-8 "
                     "length %zu > 65535); falling back to empty string\n",
                     n);
        putBe16(0);
        return;
      }
      throw Error("NBT string too long");
    }
    if (pos_ + 2 + n <= kBufSize) {
      uint16_t be = static_cast<uint16_t>(n);
      if constexpr (std::endian::native == std::endian::little)
        be = bswap16(be);
      std::memcpy(buf_ + pos_, &be, 2);
      if (n > 0)
        std::memcpy(buf_ + pos_ + 2, value.data(), n);
      pos_ += 2 + n;
      return;
    }
    putBe16(static_cast<uint16_t>(n));
    putRaw(value.data(), n);
  }

  void putCollectionCount(std::size_t count) {
    if (count > kMaxCollectionEntries ||
        count > static_cast<std::size_t>(std::numeric_limits<std::int32_t>::max()))
      throw Error("NBT collection too large");
    putBe32(static_cast<uint32_t>(count));
  }

  void putRaw(const void *src, std::size_t n) {
    if (n == 0)
      return;
    if (pos_ + n <= kBufSize) {
      std::memcpy(buf_ + pos_, src, n);
      pos_ += n;
      return;
    }
    flush();
    const auto *raw = static_cast<const uint8_t *>(src);
    out_.insert(out_.end(), raw, raw + n);
  }

  void putPayload(const Tag &tag, int depth, std::size_t &nodes) {
    if (depth > kMaxDepth || ++nodes > kMaxNodes)
      throw Error("NBT write complexity limit exceeded");
    switch (tag.type()) {
    case 1:
      putU8(static_cast<uint8_t>(tag.asNumber()));
      break;
    case 2:
      putBe16(static_cast<uint16_t>(tag.asNumber()));
      break;
    case 3:
      putBe32(static_cast<uint32_t>(tag.asNumber()));
      break;
    case 4:
      putBe64(static_cast<uint64_t>(tag.asNumber()));
      break;
    case 5:
      putBe32(std::bit_cast<uint32_t>(static_cast<float>(tag.asReal())));
      break;
    case 6:
      putBe64(std::bit_cast<uint64_t>(tag.asReal()));
      break;
    case 7: {
      const auto &bytes = tag.asBytes();
      putCollectionCount(bytes.size());
      putRaw(bytes.data(), bytes.size());
      break;
    }
    case 8:
      putStr(tag.asStringView());
      break;
    case 9: {
      const auto &list = tag.asList();
      // Matches Java 26.1 ListTag.write / identifyRawElementType / wrapIfNeeded
      // (ListTag.java:172-213): heterogeneous lists serialize with element type
      // 10 (Compound), wrapping non-compound elements and single-empty-key
      // compounds {"": x} inside {"": elem}.
      uint8_t elementType = 0;
      if (list.empty()) {
        elementType = tag.listElementType();
      } else {
        for (const Tag &value : list) {
          const uint8_t t = value.type();
          if (t == 0 || t > 12)
            throw Error("invalid NBT list type");
          if (elementType == 0) {
            elementType = t;
          } else if (elementType != t) {
            elementType = 10;
            break;
          }
        }
      }
      if (elementType > 12 || (elementType == 0 && !list.empty()))
        throw Error("invalid NBT list type");
      putU8(elementType);
      putCollectionCount(list.size());
      for (const Tag &value : list) {
        const uint8_t valueType = value.type();
        if (valueType == 0 || valueType > 12)
          throw Error("invalid NBT list type");
        if (elementType == 10) {
          const bool isWrapperCompound =
              value.isCompound() && value.asCompound().size() == 1 &&
              value.contains("");
          if (value.isCompound() && !isWrapperCompound) {
            putPayload(value, depth + 1, nodes);
          } else {
            if (depth + 1 > kMaxDepth)
              throw Error("NBT nesting depth exceeded");
            if (++nodes > kMaxNodes)
              throw Error("NBT node limit exceeded");
            putU8(valueType);
            putStr(std::string_view{});
            putPayload(value, depth + 2, nodes);
            putU8(0);
          }
        } else {
          putPayload(value, depth + 1, nodes);
        }
      }
      break;
    }
    case 10: {
      for (const auto &[name, value] : tag.asCompound()) {
        const uint8_t t = value.type();
        if (t == 0 || t > 12)
          throw Error("invalid NBT compound tag");
        putU8(t);
        putStr(name);
        putPayload(value, depth + 1, nodes);
      }
      putU8(0);
      break;
    }
    case 11: {
      const auto &ints = tag.asInts();
      putCollectionCount(ints.size());
      if (!ints.empty()) {
        flush();
        constexpr std::size_t kIntsPerBuf = kBufSize / 4;
        for (std::size_t off = 0; off < ints.size(); off += kIntsPerBuf) {
          const std::size_t n = std::min(kIntsPerBuf, ints.size() - off);
          for (std::size_t i = 0; i < n; ++i) {
            uint32_t be = static_cast<uint32_t>(ints[off + i]);
            if constexpr (std::endian::native == std::endian::little)
              be = bswap32(be);
            std::memcpy(buf_ + i * 4, &be, 4);
          }
          out_.insert(out_.end(), buf_, buf_ + n * 4);
        }
      }
      break;
    }
    case 12: {
      const auto &longs = tag.asLongs();
      putCollectionCount(longs.size());
      if (!longs.empty()) {
        flush();
        constexpr std::size_t kLongsPerBuf = kBufSize / 8;
        for (std::size_t off = 0; off < longs.size(); off += kLongsPerBuf) {
          const std::size_t n = std::min(kLongsPerBuf, longs.size() - off);
          for (std::size_t i = 0; i < n; ++i) {
            uint64_t be = static_cast<uint64_t>(longs[off + i]);
            if constexpr (std::endian::native == std::endian::little)
              be = bswap64(be);
            std::memcpy(buf_ + i * 8, &be, 8);
          }
          out_.insert(out_.end(), buf_, buf_ + n * 8);
        }
      }
      break;
    }
    default:
      throw Error("invalid NBT tag type");
    }
  }

  std::vector<uint8_t> finish() {
    flush();
    return std::move(out_);
  }

private:
  static constexpr std::size_t kBufSize = 4096;
  std::vector<uint8_t> out_;
  std::size_t pos_ = 0;
  bool fallbackOversizedStrings_ = false;
  uint8_t buf_[kBufSize];
};

} // namespace

std::vector<uint8_t> writeRoot(const RootTag &root) {
  if (!root.value.isCompound())
    throw Error("NBT root must be a compound");
  const auto &comp = root.value.asCompound();
  const std::size_t initialReserve =
      comp.contains("sections") ? (std::size_t{192} << 10) : (std::size_t{4} << 10);
  // Matches Java 26.1 NbtIo.write -> writeUnnamedTagWithFallback /
  // StringFallbackDataOutput (NbtIo.java:328-329,374-375,400-414).
  FastByteWriter writer(initialReserve, /*fallbackOversizedStrings=*/true);
  writer.putU8(10);
  writer.putStr(root.name);
  std::size_t nodes = 0;
  writer.putPayload(root.value, 0, nodes);
  return writer.finish();
}

std::vector<uint8_t> writeNetwork(const Tag &tag) {
  if (tag.isEnd())
    return {0};
  if (!tag.isCompound())
    throw Error("network NBT root must be a compound");
  FastByteWriter writer(1024);
  writer.putU8(10);
  std::size_t nodes = 0;
  writer.putPayload(tag, 0, nodes);
  return writer.finish();
}

namespace {

struct NetworkAnyReader {
  std::span<const uint8_t> d;
  std::size_t p = 0;
  std::size_t usedBytes = 0;
  std::size_t maxBytes = kDefaultNetworkQuotaBytes;
  int maxDepth = kMaxDepth;

  void account(std::size_t n) {
    if (n > maxBytes || usedBytes > maxBytes - n)
      throw Error("NBT byte quota exceeded");
    usedBytes += n;
  }

  uint8_t readU8() {
    if (p >= d.size())
      throw Error("truncated NBT");
    return d[p++];
  }

  uint16_t readBe16() {
    if (d.size() - p < 2)
      throw Error("truncated NBT");
    uint16_t v;
    std::memcpy(&v, d.data() + p, 2);
    p += 2;
    if constexpr (std::endian::native == std::endian::little)
      v = bswap16(v);
    return v;
  }

  uint32_t readBe32() {
    if (d.size() - p < 4)
      throw Error("truncated NBT");
    uint32_t v;
    std::memcpy(&v, d.data() + p, 4);
    p += 4;
    if constexpr (std::endian::native == std::endian::little)
      v = bswap32(v);
    return v;
  }

  uint64_t readBe64() {
    if (d.size() - p < 8)
      throw Error("truncated NBT");
    uint64_t v;
    std::memcpy(&v, d.data() + p, 8);
    p += 8;
    if constexpr (std::endian::native == std::endian::little)
      v = bswap64(v);
    return v;
  }

  std::string_view readStrView() {
    const std::size_t n = readBe16();
    if (n > d.size() - p)
      throw Error("truncated NBT string");
    account(32 + n);
    std::string_view sv(reinterpret_cast<const char *>(d.data() + p), n);
    p += n;
    return sv;
  }

  Tag readPayload(uint8_t type, int depth, bool preChargedTagSlot) {
    if (!preChargedTagSlot)
      account(sizeof(Tag));
    if (depth > maxDepth)
      throw Error("NBT complexity limit exceeded");
    switch (type) {
    case 0:
      return Tag::makeEnd();
    case 1:
      return Tag::makeByte(static_cast<int8_t>(readU8()));
    case 2:
      return Tag::makeShort(static_cast<int16_t>(readBe16()));
    case 3:
      return Tag::makeInt(static_cast<int32_t>(readBe32()));
    case 4:
      return Tag::makeLong(static_cast<int64_t>(readBe64()));
    case 5:
      return Tag::makeFloat(std::bit_cast<float>(readBe32()));
    case 6:
      return Tag::makeDouble(std::bit_cast<double>(readBe64()));
    case 7: {
      const auto n = static_cast<int32_t>(readBe32());
      if (n < 0 || static_cast<std::size_t>(n) > d.size() - p)
        throw Error("invalid NBT byte array length");
      const auto count = static_cast<std::size_t>(n);
      account(24 + count);
      const auto *src = reinterpret_cast<const int8_t *>(d.data() + p);
      std::vector<int8_t> bytes(src, src + count);
      p += count;
      return Tag::makeByteArray(std::move(bytes));
    }
    case 8: {
      const auto bytes = readStrView();
      const auto first = modifiedUtf8Start(bytes);
      return first == std::string_view::npos
                 ? Tag::makeString(bytes)
                 : Tag::makeString(decodeModifiedUtf8(bytes, first));
    }
    case 9: {
      const uint8_t elemType = readU8();
      const auto n = static_cast<int32_t>(readBe32());
      if (elemType > 12 || n < 0 || (elemType == 0 && n > 0))
        throw Error("invalid NBT list type");
      const auto count = static_cast<std::size_t>(n);
      if (count > d.size() - p)
        throw Error("invalid NBT list length");
      if (count > (maxBytes - usedBytes) / sizeof(Tag))
        throw Error("NBT byte quota exceeded");
      account(24 + count * sizeof(Tag));
      std::vector<Tag> list;
      list.reserve(count);
      bool unwrappedAny = false;
      for (std::size_t i = 0; i < count; ++i) {
        Tag elem = readPayload(elemType, depth + 1, true);
        // Matches Java 26.1 ListTag.addAndUnwrap / tryUnwrap (ListTag.java:161-170,215-221).
        if (elemType == 10 && elem.isCompound() &&
            elem.asCompound().size() == 1) {
          if (Tag *inner = elem.get("")) {
            Tag extracted = std::move(*inner);
            elem = std::move(extracted);
            unwrappedAny = true;
          }
        }
        list.push_back(std::move(elem));
      }
      uint8_t logicalType = elemType;
      if (unwrappedAny && !list.empty()) {
        logicalType = list.front().type();
        for (std::size_t i = 1; i < list.size(); ++i) {
          if (list[i].type() != logicalType) {
            logicalType = 0;
            break;
          }
        }
      }
      return Tag::makeList(logicalType, std::move(list));
    }
    case 10: {
      account(sizeof(Compound));
      Tag compound = Tag::makeCompound();
      for (;;) {
        const uint8_t entryType = readU8();
        if (entryType == 0)
          break;
        if (entryType > 12)
          throw Error("invalid NBT tag type");
        std::string key = readUtf8(readStrView());
        account(sizeof(Compound::value_type));
        Tag value = readPayload(entryType, depth + 1, true);
        compound.put(std::move(key), std::move(value));
      }
      return compound;
    }
    case 11: {
      const auto n = static_cast<int32_t>(readBe32());
      if (n < 0 || static_cast<std::size_t>(n) > (d.size() - p) / 4)
        throw Error("invalid NBT int array length");
      const auto count = static_cast<std::size_t>(n);
      account(24 + count * 4);
      const uint8_t *src = d.data() + p;
      std::vector<int32_t> ints(BigEndianArrayIter<int32_t>{src},
                                BigEndianArrayIter<int32_t>{src + count * 4});
      p += count * 4;
      return Tag::makeIntArray(std::move(ints));
    }
    case 12: {
      const auto n = static_cast<int32_t>(readBe32());
      if (n < 0 || static_cast<std::size_t>(n) > (d.size() - p) / 8)
        throw Error("invalid NBT long array length");
      const auto count = static_cast<std::size_t>(n);
      account(24 + count * 8);
      const uint8_t *src = d.data() + p;
      std::vector<int64_t> longs(BigEndianArrayIter<int64_t>{src},
                                 BigEndianArrayIter<int64_t>{src + count * 8});
      p += count * 8;
      return Tag::makeLongArray(std::move(longs));
    }
    default:
      throw Error("invalid NBT tag type");
    }
  }
};

} // namespace

Tag readNetworkAny(std::span<const uint8_t> data, std::size_t *consumed,
                   std::size_t maxBytes, int maxDepth) {
  if (maxDepth < 0)
    throw Error("invalid NBT depth limit");
  NetworkAnyReader reader{data, 0, 0, maxBytes, maxDepth};
  const uint8_t rootType = reader.readU8();
  Tag tag = reader.readPayload(rootType, 0, false);
  if (consumed) {
    *consumed = reader.p;
  } else if (reader.p != data.size()) {
    throw Error("trailing NBT data");
  }
  return tag;
}

std::vector<uint8_t> writeNetworkAny(const Tag &tag) {
  if (tag.isEnd())
    return {0};
  FastByteWriter writer(tag.isCompound() ? 1024 : 128);
  writer.putU8(tag.type());
  std::size_t nodes = 0;
  writer.putPayload(tag, 0, nodes);
  return writer.finish();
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
