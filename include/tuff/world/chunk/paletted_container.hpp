#pragma once
// 统一调色板容器（`PalettedContainer<T, Strategy>`）与非跨字 64 位打包器（`BitPacker`）。
// 对齐原版 26.1 `PalettedContainer<T>` + `Strategy` 架构，同时保留 C++20 零虚表、无分支、
// 无运行期 `idiv` 的 2 的幂位宽热路径：
// - `bits == 0`：单值模式（`single_`，0 B 堆分配）；
// - `bits ∈ {1, 2, 4, 8}`：间接调色板模式（每字存 64/bits 个下标，移位+掩码直读）；
// - `bits == 16`：Direct 直存模式（直接存 `T`，不分配 20 KiB 假调色板）。
// 支持方块状态（4096 格，`BlockState::Id`）与生物群系（64 格，`BiomeId`）共用同一实现，
// 并提供统一的 `compact()` 自动降级/单值回收、线程安全 `resizeMutex` 换页与 Anvil/协议位流转换。

#include "tuff/world/biome/biome_registry.hpp"
#include "tuff/world/block/block.hpp"
#include "tuff/world/light/types.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <memory>
#include <shared_mutex>
#include <span>
#include <stdexcept>
#include <type_traits>
#include <vector>

namespace tuff {

// ---------------------------------------------------------------------------
// 通用非跨字 64 位位流打包器（对齐原版 Anvil NBT 与协议 775 SimpleBitStorage）
// ---------------------------------------------------------------------------
namespace bit_packer {

inline constexpr std::size_t wordCountFor(std::size_t entryCount,
                                          int bits) noexcept {
  if (bits <= 0 || entryCount == 0)
    return 0;
  const std::size_t perLong = 64u / static_cast<std::size_t>(bits);
  return (entryCount + perLong - 1u) / perLong;
}

inline std::uint32_t unpackAt(std::span<const std::uint64_t> words,
                              std::size_t index, int bits) noexcept {
  if (bits <= 0 || words.empty())
    return 0;
  const std::size_t perLong = 64u / static_cast<std::size_t>(bits);
  const std::size_t wordIdx = index / perLong;
  if (wordIdx >= words.size())
    return 0;
  const std::size_t bitOffset = (index % perLong) * static_cast<std::size_t>(bits);
  const std::uint64_t mask =
      bits >= 64 ? ~std::uint64_t{0} : ((std::uint64_t{1} << bits) - 1ull);
  return static_cast<std::uint32_t>((words[wordIdx] >> bitOffset) & mask);
}

template <typename IndexFn>
inline void packFrom(std::size_t entryCount, int bits, IndexFn &&indexAt,
                     std::vector<std::uint64_t> &outWords) {
  outWords.clear();
  if (bits <= 0 || entryCount == 0)
    return;
  const std::size_t perLong = 64u / static_cast<std::size_t>(bits);
  const std::size_t words = (entryCount + perLong - 1u) / perLong;
  const std::uint64_t mask =
      bits >= 64 ? ~std::uint64_t{0} : ((std::uint64_t{1} << bits) - 1ull);
  outWords.assign(words, 0ull);
  for (std::size_t i = 0; i < entryCount; ++i) {
    const std::size_t w = i / perLong;
    const std::size_t shift = (i % perLong) * static_cast<std::size_t>(bits);
    outWords[w] |= (static_cast<std::uint64_t>(indexAt(i)) & mask) << shift;
  }
}

} // namespace bit_packer

// ---------------------------------------------------------------------------
// 策略附属载荷：方块调色板带 256-bit 随机刻位图（32 B），群系为空类型（0 B）
// ---------------------------------------------------------------------------
struct EmptyPaletteExtra {};

struct BlockPaletteExtra {
  std::array<std::uint64_t, 4> tickingMask{};

  bool isTickingIndex(std::uint16_t idx) const noexcept {
    return idx < 256u &&
           ((tickingMask[idx >> 6u] >> (idx & 63u)) & 1ull) != 0ull;
  }
  void setTickingIndex(std::uint16_t idx, bool ticking) noexcept {
    if (idx >= 256u)
      return;
    const std::uint64_t bit = std::uint64_t{1} << (idx & 63u);
    if (ticking)
      tickingMask[idx >> 6u] |= bit;
    else
      tickingMask[idx >> 6u] &= ~bit;
  }
  void clear() noexcept { tickingMask.fill(0ull); }
};

// ---------------------------------------------------------------------------
// 统一存储基类与定长位宽派生类（无虚表、无分支、无 idiv 热路径）
// ---------------------------------------------------------------------------
template <typename T, typename ExtraPayload = EmptyPaletteExtra>
struct PalettedStorageBase {
  std::uint64_t *wordsPtr = nullptr;
  // 非空表示间接调色板模式（1/2/4/8 bit）；为 `nullptr` 表示 16-bit Direct 直存模式。
  T *palettePtr = nullptr;
  std::uint64_t entryMask = 0;
  std::uint16_t wordCount = 0;
  std::uint16_t paletteCapacity = 0;
  std::uint16_t paletteSize = 0;
  std::uint8_t bits = 0;        // 1, 2, 4, 8 (indirect) 或 16 (direct)
  std::uint8_t log2Bits = 0;    // 0, 1, 2, 3, 4
  std::uint8_t log2PerWord = 0; // 6, 5, 4, 3, 2
  std::uint8_t perWordMask = 0; // 63, 31, 15, 7, 3
  [[no_unique_address]] ExtraPayload extra{};

  bool isDirect() const noexcept { return palettePtr == nullptr; }

  std::uint16_t indexAt(std::size_t cell) const noexcept {
    const std::size_t word = cell >> log2PerWord;
    const std::size_t shift = (cell & perWordMask) << log2Bits;
    return static_cast<std::uint16_t>((wordsPtr[word] >> shift) & entryMask);
  }

  T valueAt(std::size_t cell) const noexcept {
    const std::uint16_t raw = indexAt(cell);
    if (palettePtr != nullptr) [[likely]]
      return palettePtr[raw];
    return static_cast<T>(raw);
  }

  // 与旧 `SectionStorage::stateAt` 保持别名兼容。
  T stateAt(std::size_t cell) const noexcept { return valueAt(cell); }
};

template <typename T, std::size_t Volume, std::uint8_t Bits,
          typename ExtraPayload = EmptyPaletteExtra>
struct PalettedStoragePacked final : PalettedStorageBase<T, ExtraPayload> {
  static_assert(Bits == 1 || Bits == 2 || Bits == 4 || Bits == 8,
                "PalettedStoragePacked only supports indirect power-of-2 widths (1/2/4/8)");
  static_assert(Volume > 0 && (Volume % 64u) == 0u,
                "PalettedStoragePacked Volume must be a positive multiple of 64");

  static constexpr bool kIsDirect = false;
  static constexpr std::size_t kVolume = Volume;
  static constexpr std::uint8_t kBits = Bits;
  static constexpr std::uint8_t kLog2Bits =
      Bits == 1 ? 0 : Bits == 2 ? 1 : Bits == 4 ? 2 : 3;
  static constexpr std::uint8_t kLog2PerWord =
      static_cast<std::uint8_t>(6 - kLog2Bits);
  static constexpr std::size_t kPerWord = std::size_t{1} << kLog2PerWord;
  static constexpr std::size_t kWords = Volume >> kLog2PerWord;
  static constexpr std::size_t kPaletteCapacity = std::size_t{1} << Bits;
  static constexpr std::uint64_t kMask = (std::uint64_t{1} << Bits) - 1ull;

  PalettedStoragePacked() {
    this->wordsPtr = words.data();
    this->palettePtr = palette.data();
    this->entryMask = kMask;
    this->wordCount = static_cast<std::uint16_t>(kWords);
    this->paletteCapacity = static_cast<std::uint16_t>(kPaletteCapacity);
    this->bits = Bits;
    this->log2Bits = kLog2Bits;
    this->log2PerWord = kLog2PerWord;
    this->perWordMask = static_cast<std::uint8_t>(kPerWord - 1u);
  }

  std::array<std::uint64_t, kWords> words{};
  std::array<T, kPaletteCapacity> palette{};

  std::uint16_t indexAt(std::size_t cell) const noexcept {
    const std::size_t word = cell >> kLog2PerWord;
    const std::size_t shift = (cell & (kPerWord - 1u)) << kLog2Bits;
    return static_cast<std::uint16_t>((words[word] >> shift) & kMask);
  }

  T valueAt(std::size_t cell) const noexcept { return palette[indexAt(cell)]; }

  void setIndexAt(std::size_t cell, std::uint16_t value) noexcept {
    const std::size_t word = cell >> kLog2PerWord;
    const std::size_t shift = (cell & (kPerWord - 1u)) << kLog2Bits;
    words[word] = (words[word] & ~(kMask << shift)) |
                  ((static_cast<std::uint64_t>(value) & kMask) << shift);
  }

  void atomicSetIndexAt(std::size_t cell, std::uint16_t value) noexcept {
    const std::size_t word = cell >> kLog2PerWord;
    const std::size_t shift = (cell & (kPerWord - 1u)) << kLog2Bits;
    std::atomic_ref<std::uint64_t> atomicWord(words[word]);
    const std::uint64_t next =
        (atomicWord.load(std::memory_order_relaxed) & ~(kMask << shift)) |
        ((static_cast<std::uint64_t>(value) & kMask) << shift);
    atomicWord.store(next, std::memory_order_release);
  }
};

// 16-bit Direct 直存模式：直接将 `T`（<= 65535）打包在 64 位字中，彻底消除 20 KiB 调色板数组。
template <typename T, std::size_t Volume,
          typename ExtraPayload = EmptyPaletteExtra>
struct PalettedStorageDirect final : PalettedStorageBase<T, ExtraPayload> {
  static_assert(Volume > 0 && (Volume % 64u) == 0u,
                "PalettedStorageDirect Volume must be a positive multiple of 64");

  static constexpr bool kIsDirect = true;
  static constexpr std::size_t kVolume = Volume;
  static constexpr std::uint8_t kBits = 16;
  static constexpr std::uint8_t kLog2Bits = 4;
  static constexpr std::uint8_t kLog2PerWord = 2;
  static constexpr std::size_t kPerWord = 4;
  static constexpr std::size_t kWords = Volume >> kLog2PerWord;
  static constexpr std::size_t kPaletteCapacity = 0;
  static constexpr std::uint64_t kMask = 0xFFFFull;

  PalettedStorageDirect() {
    this->wordsPtr = words.data();
    this->palettePtr = nullptr;
    this->entryMask = kMask;
    this->wordCount = static_cast<std::uint16_t>(kWords);
    this->paletteCapacity = 0;
    this->paletteSize = 0;
    this->bits = 16;
    this->log2Bits = kLog2Bits;
    this->log2PerWord = kLog2PerWord;
    this->perWordMask = static_cast<std::uint8_t>(kPerWord - 1u);
  }

  std::array<std::uint64_t, kWords> words{};

  std::uint16_t indexAt(std::size_t cell) const noexcept {
    const std::size_t word = cell >> kLog2PerWord;
    const std::size_t shift = (cell & (kPerWord - 1u)) << kLog2Bits;
    return static_cast<std::uint16_t>((words[word] >> shift) & kMask);
  }

  T valueAt(std::size_t cell) const noexcept {
    return static_cast<T>(indexAt(cell));
  }

  void setIndexAt(std::size_t cell, std::uint16_t value) noexcept {
    const std::size_t word = cell >> kLog2PerWord;
    const std::size_t shift = (cell & (kPerWord - 1u)) << kLog2Bits;
    words[word] = (words[word] & ~(kMask << shift)) |
                  ((static_cast<std::uint64_t>(value) & kMask) << shift);
  }

  void atomicSetIndexAt(std::size_t cell, std::uint16_t value) noexcept {
    const std::size_t word = cell >> kLog2PerWord;
    const std::size_t shift = (cell & (kPerWord - 1u)) << kLog2Bits;
    std::atomic_ref<std::uint64_t> atomicWord(words[word]);
    const std::uint64_t next =
        (atomicWord.load(std::memory_order_relaxed) & ~(kMask << shift)) |
        ((static_cast<std::uint64_t>(value) & kMask) << shift);
    atomicWord.store(next, std::memory_order_release);
  }
};

// ---------------------------------------------------------------------------
// 策略定义：BlockStateStrategy（4096 格）与 BiomeStrategy（64 格）
// ---------------------------------------------------------------------------
struct BlockStateStrategy {
  using ValueType = BlockState::Id;
  using ExtraPayload = BlockPaletteExtra;
  static constexpr std::size_t kVolume = kLightVolume; // 4096
  static constexpr ValueType kDefaultValue = 0;
  static constexpr std::uint8_t kMaxIndirectBits = 8;
  static constexpr int kMinWireIndirectBits = 4;

  static constexpr std::uint8_t minBitsForPaletteSize(
      std::size_t uniqueCount) noexcept {
    if (uniqueCount <= 1)
      return 0;
    if (uniqueCount <= 2)
      return 1;
    if (uniqueCount <= 4)
      return 2;
    if (uniqueCount <= 16)
      return 4;
    if (uniqueCount <= 256)
      return 8;
    return 16;
  }

  static constexpr std::uint8_t nextBits(std::uint8_t bits) noexcept {
    if (bits < 2)
      return 2;
    if (bits < 4)
      return 4;
    if (bits < 8)
      return 8;
    return 16;
  }

  static void onPaletteInsert(ExtraPayload &extra, std::uint16_t idx,
                              ValueType val) noexcept {
    extra.setTickingIndex(idx, stateIsRandomlyTickingId(val));
  }
};

struct BiomeStrategy {
  using ValueType = BiomeId;
  using ExtraPayload = EmptyPaletteExtra;
  static constexpr std::size_t kVolume = 64;
  static constexpr ValueType kDefaultValue = kDefaultBiomeId;
  static constexpr std::uint8_t kMaxIndirectBits = 4;
  static constexpr int kMinWireIndirectBits = 1;

  static constexpr std::uint8_t minBitsForPaletteSize(
      std::size_t uniqueCount) noexcept {
    if (uniqueCount <= 1)
      return 0;
    if (uniqueCount <= 2)
      return 1;
    if (uniqueCount <= 4)
      return 2;
    if (uniqueCount <= 16)
      return 4;
    return 16;
  }

  static constexpr std::uint8_t nextBits(std::uint8_t bits) noexcept {
    if (bits < 2)
      return 2;
    if (bits < 4)
      return 4;
    return 16;
  }

  static void onPaletteInsert(ExtraPayload &, std::uint16_t,
                              ValueType) noexcept {}
};

// ---------------------------------------------------------------------------
// 统一模板容器：PalettedContainer<T, Strategy>
// ---------------------------------------------------------------------------
template <typename Strategy> class PalettedContainer {
public:
  using T = typename Strategy::ValueType;
  using Extra = typename Strategy::ExtraPayload;
  using StorageBase = PalettedStorageBase<T, Extra>;
  using Storage1 = PalettedStoragePacked<T, Strategy::kVolume, 1, Extra>;
  using Storage2 = PalettedStoragePacked<T, Strategy::kVolume, 2, Extra>;
  using Storage4 = PalettedStoragePacked<T, Strategy::kVolume, 4, Extra>;
  using Storage8 = PalettedStoragePacked<T, Strategy::kVolume, 8, Extra>;
  using StorageDirect = PalettedStorageDirect<T, Strategy::kVolume, Extra>;

  static constexpr std::size_t kVolume = Strategy::kVolume;

  PalettedContainer() noexcept = default;
  explicit PalettedContainer(T singleValue) noexcept : single_(singleValue) {}

  static std::shared_ptr<StorageBase> makeStorageForBits(std::uint8_t bits) {
    if (bits <= 1)
      return std::make_shared<Storage1>();
    if (bits <= 2)
      return std::make_shared<Storage2>();
    if (bits <= 4)
      return std::make_shared<Storage4>();
    if constexpr (Strategy::kMaxIndirectBits >= 8) {
      if (bits <= 8)
        return std::make_shared<Storage8>();
    }
    return std::make_shared<StorageDirect>();
  }

  template <typename StoragePtr, typename Fn>
  static decltype(auto) visitStorage(StoragePtr *base, Fn &&fn) {
    if constexpr (std::is_const_v<StoragePtr>) {
      switch (base->bits) {
      case 1:
        return fn(static_cast<const Storage1 *>(base));
      case 2:
        return fn(static_cast<const Storage2 *>(base));
      case 4:
        return fn(static_cast<const Storage4 *>(base));
      case 8:
        if constexpr (Strategy::kMaxIndirectBits >= 8)
          return fn(static_cast<const Storage8 *>(base));
        return fn(static_cast<const StorageDirect *>(base));
      default:
        return fn(static_cast<const StorageDirect *>(base));
      }
    } else {
      switch (base->bits) {
      case 1:
        return fn(static_cast<Storage1 *>(base));
      case 2:
        return fn(static_cast<Storage2 *>(base));
      case 4:
        return fn(static_cast<Storage4 *>(base));
      case 8:
        if constexpr (Strategy::kMaxIndirectBits >= 8)
          return fn(static_cast<Storage8 *>(base));
        return fn(static_cast<StorageDirect *>(base));
      default:
        return fn(static_cast<StorageDirect *>(base));
      }
    }
  }

  T singleValue() const noexcept { return single_; }
  void setSingleValue(T value) noexcept { single_ = value; }
  bool isSingle() const noexcept { return data_ == nullptr; }
  std::uint8_t bits() const noexcept { return data_ ? data_->bits : 0; }
  const StorageBase *storage() const noexcept { return data_.get(); }
  StorageBase *storageMut() noexcept { return data_.get(); }
  const std::shared_ptr<StorageBase> &storageShared() const noexcept {
    return data_;
  }
  std::shared_ptr<StorageBase> &storageSharedMut() noexcept { return data_; }

  std::size_t heapBytes() const noexcept {
    if (!data_)
      return 0;
    return visitStorage(data_.get(),
                        [](const auto *blk) { return sizeof(*blk); });
  }

  T get(std::size_t cell) const noexcept {
    const StorageBase *base = data_.get();
    return base ? base->valueAt(cell) : single_;
  }

  // 独立深拷贝底层存储（用于跨线程网络快照等需要隔离后续写入的场景）。
  PalettedContainer clone() const {
    PalettedContainer copy(single_);
    if (data_) {
      copy.data_ = visitStorage(data_.get(), [](const auto *blk) {
        using BlockT = std::remove_cv_t<std::remove_pointer_t<decltype(blk)>>;
        auto cloned = std::make_shared<BlockT>();
        cloned->words = blk->words;
        if constexpr (!BlockT::kIsDirect) {
          cloned->paletteSize = blk->paletteSize;
          std::copy_n(blk->palette.begin(), blk->paletteSize,
                      cloned->palette.begin());
        }
        cloned->extra = blk->extra;
        return std::static_pointer_cast<StorageBase>(std::move(cloned));
      });
    }
    return copy;
  }

  void fill(T value, std::shared_mutex *resizeMutex = nullptr) noexcept {
    single_ = value;
    if (data_) {
      if (resizeMutex) {
        std::unique_lock lock(*resizeMutex);
        data_.reset();
      } else {
        data_.reset();
      }
    }
  }

  // 写入单个槽位并返回旧值；当 `cowIfShared == true` 且 `data_.use_count() > 1` 时先写时复制。
  T set(std::size_t cell, T value, bool compactStart = false,
        std::shared_mutex *resizeMutex = nullptr, bool cowIfShared = false) {
    const T previous = get(cell);
    if (previous == value)
      return previous;
    if (!data_) {
      const std::uint8_t initBits =
          compactStart ? 1 : Strategy::kMaxIndirectBits;
      auto next = makeStorageForBits(initBits);
      visitStorage(next.get(), [&](auto *blk) {
        using BlockT = std::remove_pointer_t<decltype(blk)>;
        if constexpr (BlockT::kIsDirect) {
          for (std::size_t i = 0; i < kVolume; ++i)
            blk->setIndexAt(i, static_cast<std::uint16_t>(single_));
          blk->setIndexAt(cell, static_cast<std::uint16_t>(value));
        } else {
          blk->palette[0] = single_;
          Strategy::onPaletteInsert(blk->extra, 0, single_);
          blk->palette[1] = value;
          Strategy::onPaletteInsert(blk->extra, 1, value);
          blk->paletteSize = 2;
          blk->setIndexAt(cell, 1);
        }
      });
      if (resizeMutex) {
        std::unique_lock lock(*resizeMutex);
        data_ = std::move(next);
      } else {
        data_ = std::move(next);
      }
      return previous;
    }

    if (cowIfShared && data_.use_count() > 1) {
      data_ = clone().data_;
    }

    visitStorage(data_.get(), [&](auto *blk) {
      using BlockT = std::remove_pointer_t<decltype(blk)>;
      if constexpr (BlockT::kIsDirect) {
        if (static_cast<std::uint64_t>(value) > 0xFFFFull)
          throw std::out_of_range("PalettedContainer direct value exceeds 16 bits");
        if (resizeMutex)
          blk->atomicSetIndexAt(cell, static_cast<std::uint16_t>(value));
        else
          blk->setIndexAt(cell, static_cast<std::uint16_t>(value));
      } else {
        const auto end = blk->palette.begin() + blk->paletteSize;
        auto found = std::find(blk->palette.begin(), end, value);
        std::uint16_t targetIdx = 0;
        if (found == end) {
          if (blk->paletteSize < BlockT::kPaletteCapacity) {
            targetIdx = blk->paletteSize;
            std::atomic_ref<T>(blk->palette[targetIdx])
                .store(value, std::memory_order_release);
            Strategy::onPaletteInsert(blk->extra, targetIdx, value);
            std::atomic_ref<std::uint16_t>(blk->paletteSize)
                .store(static_cast<std::uint16_t>(targetIdx + 1u),
                       std::memory_order_release);
          } else {
            const std::uint8_t nextW = Strategy::nextBits(blk->bits);
            auto nextStorage = makeStorageForBits(nextW);
            visitStorage(nextStorage.get(), [&](auto *wider) {
              using WiderT = std::remove_pointer_t<decltype(wider)>;
              if constexpr (WiderT::kIsDirect) {
                for (std::size_t i = 0; i < kVolume; ++i) {
                  const T v = blk->palette[blk->indexAt(i)];
                  if (static_cast<std::uint64_t>(v) > 0xFFFFull)
                    throw std::out_of_range(
                        "PalettedContainer direct value exceeds 16 bits");
                  wider->setIndexAt(i, static_cast<std::uint16_t>(v));
                }
                if (static_cast<std::uint64_t>(value) > 0xFFFFull)
                  throw std::out_of_range(
                      "PalettedContainer direct value exceeds 16 bits");
                wider->setIndexAt(cell, static_cast<std::uint16_t>(value));
              } else if constexpr (WiderT::kBits > BlockT::kBits) {
                std::copy(blk->palette.begin(), end, wider->palette.begin());
                wider->extra = blk->extra;
                wider->palette[blk->paletteSize] = value;
                Strategy::onPaletteInsert(wider->extra, blk->paletteSize, value);
                wider->paletteSize =
                    static_cast<std::uint16_t>(blk->paletteSize + 1u);
                for (std::size_t i = 0; i < kVolume; ++i)
                  wider->setIndexAt(i, blk->indexAt(i));
                wider->setIndexAt(cell, blk->paletteSize);
              }
            });
            if (resizeMutex) {
              std::unique_lock lock(*resizeMutex);
              data_ = std::move(nextStorage);
            } else {
              data_ = std::move(nextStorage);
            }
            return;
          }
        } else {
          targetIdx = static_cast<std::uint16_t>(found - blk->palette.begin());
        }
        if (resizeMutex)
          blk->atomicSetIndexAt(cell, targetIdx);
        else
          blk->setIndexAt(cell, targetIdx);
      }
    });
    return previous;
  }

  // 自动压缩与位宽降级：
  // - 仅剩 1 种唯一值时退回 `SingleValue`（释放全部堆存储）；
  // - 死调色板项清除后若可降到更窄位宽（如 16->8->4->2->1），自动重打包为最小 2 的幂位宽。
  // 返回是否实际发生了存储切换/释放。
  bool compact(std::shared_mutex *resizeMutex = nullptr) {
    if (!data_)
      return false;

    if (!data_->isDirect()) {
      std::array<std::uint64_t, 4> usedMask{};
      const std::uint16_t oldPalSize = data_->paletteSize;
      visitStorage(data_.get(), [&](const auto *blk) {
        using SrcT = std::remove_pointer_t<decltype(blk)>;
        if constexpr (!SrcT::kIsDirect) {
          if constexpr (SrcT::kBits == 8 &&
                        std::endian::native == std::endian::little) {
            const auto *bytes =
                reinterpret_cast<const std::uint8_t *>(blk->words.data());
            for (std::size_t i = 0; i < kVolume; ++i) {
              const std::uint8_t idx = bytes[i];
              usedMask[idx >> 6u] |= (std::uint64_t{1} << (idx & 63u));
            }
          } else {
            for (std::size_t i = 0; i < kVolume; ++i) {
              const std::uint16_t idx = blk->indexAt(i);
              if (idx < 256u)
                usedMask[idx >> 6u] |= (std::uint64_t{1} << (idx & 63u));
            }
          }
        }
      });

      std::array<T, 256> liveValues{};
      std::array<std::uint16_t, 256> remap{};
      std::size_t uniqueCount = 0;
      for (std::size_t w = 0; w < 4u; ++w) {
        std::uint64_t bitsWord = usedMask[w];
        while (bitsWord != 0ull) {
          const unsigned b = static_cast<unsigned>(std::countr_zero(bitsWord));
          bitsWord &= (bitsWord - 1ull);
          const std::size_t oldIdx = (w << 6u) | b;
          if (oldIdx >= oldPalSize)
            continue;
          remap[oldIdx] = static_cast<std::uint16_t>(uniqueCount);
          liveValues[uniqueCount++] = data_->palettePtr[oldIdx];
        }
      }

      if (uniqueCount <= 1u) {
        single_ = uniqueCount == 1u ? liveValues[0] : Strategy::kDefaultValue;
        if (resizeMutex) {
          std::unique_lock lock(*resizeMutex);
          data_.reset();
        } else {
          data_.reset();
        }
        return true;
      }

      const std::uint8_t targetBits =
          Strategy::minBitsForPaletteSize(uniqueCount);
      const bool canShrinkWidth = (targetBits < data_->bits);
      const bool hasHeavyDeadEntries =
          (uniqueCount < oldPalSize &&
           oldPalSize >= (data_->paletteCapacity * 3u) / 4u);
      if (!canShrinkWidth && !hasHeavyDeadEntries)
        return false;

      auto nextStorage = makeStorageForBits(targetBits);
      visitStorage(nextStorage.get(), [&](auto *dst) {
        using DstT = std::remove_pointer_t<decltype(dst)>;
        if constexpr (!DstT::kIsDirect) {
          dst->paletteSize = static_cast<std::uint16_t>(uniqueCount);
          for (std::size_t p = 0; p < uniqueCount; ++p) {
            dst->palette[p] = liveValues[p];
            Strategy::onPaletteInsert(dst->extra, static_cast<std::uint16_t>(p),
                                      liveValues[p]);
          }
          visitStorage(data_.get(), [&](const auto *src) {
            using SrcT = std::remove_pointer_t<decltype(src)>;
            if constexpr (!SrcT::kIsDirect) {
              if constexpr (SrcT::kBits == 8 && DstT::kBits == 4 &&
                            std::endian::native == std::endian::little) {
                const auto *bytes =
                    reinterpret_cast<const std::uint8_t *>(src->words.data());
                for (std::size_t w = 0; w < DstT::kWords; ++w) {
                  const std::uint8_t *p = bytes + (w << 4u);
                  std::uint64_t packed = 0;
                  for (std::size_t k = 0; k < 16u; ++k) {
                    packed |= static_cast<std::uint64_t>(remap[p[k]]) << (k << 2u);
                  }
                  dst->words[w] = packed;
                }
              } else {
                for (std::size_t i = 0; i < kVolume; ++i)
                  dst->setIndexAt(i, remap[src->indexAt(i)]);
              }
            }
          });
        }
      });
      if (resizeMutex) {
        std::unique_lock lock(*resizeMutex);
        data_ = std::move(nextStorage);
      } else {
        data_ = std::move(nextStorage);
      }
      return true;
    }

    // Direct 16-bit 模式：用栈上 512 槽开放寻址表零堆分配统计唯一值（超过 256 种即停止）。
    constexpr std::size_t kTableSize = 512u;
    constexpr std::size_t kTableMask = kTableSize - 1u;
    std::array<std::uint16_t, kTableSize> slotVal{};
    std::array<std::uint16_t, kTableSize> slotIdx{};
    std::array<std::uint8_t, kTableSize> slotUsed{};
    std::array<T, 256> uniqueVals{};
    std::size_t uniqueCount = 0;

    const auto *direct = static_cast<const StorageDirect *>(data_.get());
    const std::size_t maxIndirect =
        std::size_t{1} << Strategy::kMaxIndirectBits;
    for (std::size_t i = 0; i < kVolume; ++i) {
      const std::uint16_t v = direct->indexAt(i);
      std::size_t h = (static_cast<std::size_t>(v) * 2654435761u) & kTableMask;
      while (slotUsed[h] != 0u && slotVal[h] != v)
        h = (h + 1u) & kTableMask;
      if (slotUsed[h] == 0u) {
        if (uniqueCount >= maxIndirect)
          return false; // 确实需要 Direct 16-bit
        slotUsed[h] = 1u;
        slotVal[h] = v;
        slotIdx[h] = static_cast<std::uint16_t>(uniqueCount);
        uniqueVals[uniqueCount++] = static_cast<T>(v);
      }
    }

    if (uniqueCount <= 1u) {
      single_ = uniqueCount == 1u ? uniqueVals[0] : Strategy::kDefaultValue;
      if (resizeMutex) {
        std::unique_lock lock(*resizeMutex);
        data_.reset();
      } else {
        data_.reset();
      }
      return true;
    }

    const std::uint8_t targetBits = Strategy::minBitsForPaletteSize(uniqueCount);
    auto nextStorage = makeStorageForBits(targetBits);
    visitStorage(nextStorage.get(), [&](auto *dst) {
      using DstT = std::remove_pointer_t<decltype(dst)>;
      if constexpr (!DstT::kIsDirect) {
        dst->paletteSize = static_cast<std::uint16_t>(uniqueCount);
        for (std::size_t p = 0; p < uniqueCount; ++p) {
          dst->palette[p] = uniqueVals[p];
          Strategy::onPaletteInsert(dst->extra, static_cast<std::uint16_t>(p),
                                    uniqueVals[p]);
        }
        for (std::size_t i = 0; i < kVolume; ++i) {
          const std::uint16_t v = direct->indexAt(i);
          std::size_t h =
              (static_cast<std::size_t>(v) * 2654435761u) & kTableMask;
          while (slotVal[h] != v)
            h = (h + 1u) & kTableMask;
          dst->setIndexAt(i, slotIdx[h]);
        }
      }
    });
    if (resizeMutex) {
      std::unique_lock lock(*resizeMutex);
      data_ = std::move(nextStorage);
    } else {
      data_ = std::move(nextStorage);
    }
    return true;
  }

  // 从完整 `kVolume` 个单元格一次性构造最紧凑的容器（单值 -> 0 B 堆；多值 -> 最小 2 的幂位宽或 Direct16）。
  static PalettedContainer fromValues(std::span<const T, kVolume> values) {
    const T first = values[0];
    bool allSame = true;
    for (std::size_t i = 1; i < kVolume; ++i) {
      if (values[i] != first) {
        allSame = false;
        break;
      }
    }
    if (allSame)
      return PalettedContainer(first);

    constexpr std::size_t kMaxIndirect =
        std::size_t{1} << Strategy::kMaxIndirectBits;
    std::array<T, kMaxIndirect> palette{};
    std::array<std::uint8_t, kVolume> mapped{};
    std::size_t uniqueCount = 0;
    bool overflow = false;
    for (std::size_t i = 0; i < kVolume; ++i) {
      const T v = values[i];
      std::size_t found = uniqueCount;
      for (std::size_t p = 0; p < uniqueCount; ++p) {
        if (palette[p] == v) {
          found = p;
          break;
        }
      }
      if (found == uniqueCount) {
        if (uniqueCount >= kMaxIndirect) {
          overflow = true;
          break;
        }
        palette[uniqueCount++] = v;
      }
      mapped[i] = static_cast<std::uint8_t>(found);
    }

    PalettedContainer out(first);
    if (overflow) {
      auto direct = std::make_shared<StorageDirect>();
      for (std::size_t i = 0; i < kVolume; ++i) {
        if (static_cast<std::uint64_t>(values[i]) > 0xFFFFull)
          throw std::out_of_range(
              "PalettedContainer direct value exceeds 16 bits");
        direct->setIndexAt(i, static_cast<std::uint16_t>(values[i]));
      }
      out.data_ = std::static_pointer_cast<StorageBase>(std::move(direct));
      return out;
    }

    const std::uint8_t targetBits = Strategy::minBitsForPaletteSize(uniqueCount);
    auto storage = makeStorageForBits(targetBits);
    visitStorage(storage.get(), [&](auto *dst) {
      using DstT = std::remove_pointer_t<decltype(dst)>;
      if constexpr (!DstT::kIsDirect) {
        dst->paletteSize = static_cast<std::uint16_t>(uniqueCount);
        for (std::size_t p = 0; p < uniqueCount; ++p) {
          dst->palette[p] = palette[p];
          Strategy::onPaletteInsert(dst->extra, static_cast<std::uint16_t>(p),
                                    palette[p]);
        }
        for (std::size_t i = 0; i < kVolume; ++i)
          dst->setIndexAt(i, mapped[i]);
      }
    });
    out.data_ = std::move(storage);
    return out;
  }

private:
  T single_ = Strategy::kDefaultValue;
  std::shared_ptr<StorageBase> data_;
};

using BlockPalettedContainer = PalettedContainer<BlockStateStrategy>;
using BiomePalettedContainer = PalettedContainer<BiomeStrategy>;

inline BiomePalettedContainer makeUniformSectionBiomes(BiomeId id) noexcept {
  return BiomePalettedContainer(id == kInvalidBiomeId ? kDefaultBiomeId : id);
}

inline BiomePalettedContainer
makeUniformSectionBiomes(std::string_view name) {
  return BiomePalettedContainer(name.empty() ? kDefaultBiomeId
                                             : internBiomeId(name));
}

} // namespace tuff
