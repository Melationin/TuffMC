#pragma once
// 共享区块数据层：BlockSection 是 ProtoChunk 与 World::Chunk 共用的区段存储，
// BaseChunk 是两者共用的非虚基类（位置/高度、区段数组、生物群系、加载与光照代次）。
// 世界生成、模拟、光照与存档不再各自维护一套方块/群系容器。

#include "tuff/world/block/block.hpp"
#include "tuff/world/chunk/paletted_container.hpp"
#include "tuff/world/chunk/world_height_config.hpp"
#include "tuff/world/level/engine_types.hpp"
#include "tuff/world/fluid/fluid.hpp"
#include "tuff/world/light/types.hpp"
#include "tuff/world/level/tickets.hpp"

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <shared_mutex>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace tuff {

inline constexpr int kRandomTickMinisectionSize = 248;
inline constexpr int kRandomTickMinisectionCount =
    (kLightVolume + kRandomTickMinisectionSize - 1) /
    kRandomTickMinisectionSize;
inline constexpr std::uint16_t kRandomTickExactLimit = 8;
static_assert(kSectionCapacity <= 64,
              "randomTickingSectionMask requires <= 64 sections");

// 16 字节内联细粒度随机刻过滤器（与 `tickingBlockCount` 协同解释）：
// - `1 <= tickingBlockCount <= kRandomTickExactLimit` (8)：`exactCells[0..count-1]`
//   存精确格子下标（0% 误报，未命中零访问 `SectionStorage`）；
// - `tickingBlockCount > kRandomTickExactLimit`：`occupancyBits` 为 128-bit 位图
//   （每 bit 覆盖 32 格，`bucket = blockIndex >> 5`，纯移位无除法，比 248 格分桶精细 8 倍）。
union RandomTickFilter {
  std::array<std::uint16_t, kRandomTickExactLimit> exactCells;
  std::array<std::uint64_t, 2> occupancyBits;
  constexpr RandomTickFilter() noexcept : occupancyBits{0, 0} {}
};

// 世界生成期/存档期区段的两个光照层。按需分配 2 KiB，World 模拟路径不使用这两层。
class LightLayerStorage {
public:
  using Array = std::array<std::uint8_t, 2048>;

  LightLayerStorage() noexcept = default;
  LightLayerStorage(const LightLayerStorage &other) {
    if (other.data_)
      data_ = std::make_unique<Array>(*other.data_);
  }
  LightLayerStorage(LightLayerStorage &&other) noexcept = default;
  LightLayerStorage &operator=(const LightLayerStorage &other) {
    if (this != &other) {
      if (other.data_)
        data_ = std::make_unique<Array>(*other.data_);
      else
        data_.reset();
    }
    return *this;
  }
  LightLayerStorage &operator=(LightLayerStorage &&other) noexcept = default;
  ~LightLayerStorage() = default;

  bool has_value() const noexcept { return data_ != nullptr; }
  explicit operator bool() const noexcept { return data_ != nullptr; }
  void reset() noexcept { data_.reset(); }
  Array &emplace() {
    if (!data_)
      data_ = std::make_unique<Array>();
    return *data_;
  }
  Array &operator*() noexcept { return *data_; }
  const Array &operator*() const noexcept { return *data_; }
  Array *operator->() noexcept { return data_.get(); }
  const Array *operator->() const noexcept { return data_.get(); }

  std::optional<Array> copy() const {
    return data_ ? std::optional<Array>(*data_) : std::nullopt;
  }
  std::optional<Array> take() {
    std::optional<Array> out = copy();
    data_.reset();
    return out;
  }
  std::size_t heapBytes() const noexcept {
    return data_ ? sizeof(Array) : std::size_t{0};
  }

private:
  std::unique_ptr<Array> data_;
};

// 4x4x4 Quart 生物群系容器的非拥有视图。底层由 `BiomePalettedContainer` 承载：
// 单群系区段为 `bits == 0`（0 B 堆内存，零原子引用计数）；多群系区段按 1/2/4-bit 位打包或 Direct16 存储，
// 写入共享存储前自动执行写时复制（CoW）。
class BiomePaletteContainer {
public:
  static constexpr std::size_t kCellCount = 64;

  explicit BiomePaletteContainer(BiomePalettedContainer &storage,
                                 BiomeId defaultBiome = kDefaultBiomeId) noexcept;
  BiomePaletteContainer(BiomePalettedContainer &storage,
                        std::string_view defaultBiome);

  static constexpr std::size_t index(int qx, int qy, int qz) noexcept {
    return static_cast<std::size_t>(((qy & 3) << 4) | ((qz & 3) << 2) |
                                    (qx & 3));
  }

  BiomeId getId(int qx, int qy, int qz) const noexcept;
  std::string_view get(int qx, int qy, int qz) const noexcept;
  void set(int qx, int qy, int qz, BiomeId biomeId);
  void set(int qx, int qy, int qz, std::string_view biomeId);
  void fill(BiomeId biomeId);
  void fill(std::string_view biomeId);

  bool isUniform() const noexcept;

  void pack(std::vector<std::string> &outPalette,
            std::vector<std::uint64_t> &outData, int &outBits) const;
  static void packStorage(const BiomePalettedContainer &storage,
                          std::vector<std::string> &outPalette,
                          std::vector<std::uint64_t> &outData, int &outBits);
  bool unpack(std::span<const std::string> palette,
              std::span<const std::uint64_t> data, std::string &error);

private:
  BiomePalettedContainer &storage_;
  BiomeId defaultBiome_ = kDefaultBiomeId;
};

// 统一调色板存储类型别名（底层实现位于 `tuff/world/chunk/paletted_container.hpp`）。
using SectionStorage = BlockPalettedContainer::StorageBase;
template <std::uint8_t Bits>
using SectionStoragePacked =
    PalettedStoragePacked<BlockState::Id, kLightVolume, Bits, BlockPaletteExtra>;
using SectionStorage8 = BlockPalettedContainer::Storage8;
using SectionStorage16 = BlockPalettedContainer::StorageDirect;

inline std::uint8_t minBitsForPaletteSize(std::size_t paletteSize) noexcept {
  if (paletteSize <= 2)
    return 1;
  if (paletteSize <= 4)
    return 2;
  if (paletteSize <= 16)
    return 4;
  if (paletteSize <= 256)
    return 8;
  return 16;
}

inline std::shared_ptr<SectionStorage>
makeSectionStorageForBits(std::uint8_t bits) {
  return BlockPalettedContainer::makeStorageForBits(bits);
}

template <typename StoragePtr, typename Fn>
decltype(auto) visitSectionStorage(StoragePtr *base, Fn &&fn) {
  return BlockPalettedContainer::visitStorage(base, std::forward<Fn>(fn));
}

// 统一区段：World 与 ProtoChunk 共用同一份 `BlockPalettedContainer` 存储与同一套计数。
struct BlockSection {
  std::uint16_t nonEmpty = 0;
  std::uint16_t tickingBlockCount = 0;
  std::uint16_t fluidCount = 0;

private:
  std::int8_t sectionY_ = 0;

public:
  // 紧贴 7 字节头部（offset 7）零填充存放，与随后的 8 字节对齐 RandomTickFilter 紧凑拼接。
  bool randomTickFilterValid = true;
  RandomTickFilter randomTickFilter{};
  std::int8_t sectionY() const noexcept { return sectionY_; }
  void setSectionY(std::int8_t y) noexcept { sectionY_ = y; }
  // The cached index is verified against the palette on every hit; use the
  // former duplicate state id's four bytes for exact collision shell counts.
  std::uint16_t oversizedCount = 0;
  std::uint16_t movingPistonCount = 0;
  bool needsCollisionShell() const noexcept {
    return oversizedCount != 0 || movingPistonCount != 0;
  }
  void resetCollisionCounts() noexcept {
    oversizedCount = movingPistonCount = 0;
  }
  static bool isMovingPistonId(BlockState::Id id) noexcept {
    return id - Blocks::MOVING_PISTON.firstState() <
           Blocks::MOVING_PISTON.stateCount();
  }
  void noteImportedCollisionCell(BlockState::Id id) {
    oversizedCount += stateCollisionKindId(id) == BlockCollisionKind::Oversized;
    movingPistonCount += isMovingPistonId(id);
  }
  std::uint16_t lastPaletteIndex = 0;
  bool lastPaletteValid = false;
  BlockPalettedContainer blocks;
  LightLayerStorage blockLight;
  LightLayerStorage skyLight;

  BlockSection() = default;
  BlockSection(const BlockSection &) = delete;
  BlockSection &operator=(const BlockSection &) = delete;
  BlockSection(BlockSection &&) noexcept = default;
  BlockSection &operator=(BlockSection &&) noexcept = default;

  BlockState::Id singleValue() const noexcept { return blocks.singleValue(); }
  void setSingleValue(BlockState::Id id) {
    blocks.setSingleValue(id);
    oversizedCount = stateCollisionKindId(id) == BlockCollisionKind::Oversized
                         ? kLightVolume : 0;
    movingPistonCount = isMovingPistonId(id) ? kLightVolume : 0;
  }
  const SectionStorage *storagePtr() const noexcept { return blocks.storage(); }
  SectionStorage *storagePtrMut() noexcept { return blocks.storageMut(); }
  const std::shared_ptr<SectionStorage> &storageShared() const noexcept {
    return blocks.storageShared();
  }
  std::shared_ptr<SectionStorage> &storageSharedMut() noexcept {
    return blocks.storageSharedMut();
  }

  std::uint8_t bits() const noexcept { return blocks.bits(); }
  bool hasOnlyAir() const noexcept { return nonEmpty == 0; }
  bool isRandomlyTicking() const noexcept { return tickingBlockCount > 0; }
  bool hasFluid() const noexcept { return fluidCount > 0; }

  // 共享底层存储的浅拷贝：复制计数、单值、随机刻分桶与区段号，`blocks` 保持同一份。
  // Proto -> World 晋升用它把区段交给 World，同时让仍持有 ProtoChunk 指针的光照
  // 工作线程可以继续读到同一份方块数据（不会把源对象掏空）。
  BlockSection share() const;

  // 压缩调色板：回收死条目并降级位宽（含全单值释放回 0 B 堆内存）。
  bool compact(std::shared_mutex *resizeMutex = nullptr) {
    const bool changed = blocks.compact(resizeMutex);
    if (changed)
      lastPaletteValid = false;
    return changed;
  }

  inline BlockState::Id get(int index) const noexcept {
    return blocks.get(static_cast<std::size_t>(index));
  }
  bool isRandomTickFilterValid() const noexcept {
    return randomTickFilterValid;
  }
  void resetRandomTickFilter(bool valid = true) noexcept {
    randomTickFilter.occupancyBits = {0, 0};
    randomTickFilterValid = valid;
  }
  void invalidateRandomTickFilter() noexcept { randomTickFilterValid = false; }
  // 批量导入路径（Anvil/区块解码）逐格追加随机刻索引时就地维护过滤器（无除法、无二次扫描）。
  inline void noteImportedRandomTickCell(int index,
                                         std::uint16_t prevCount) noexcept {
    if (prevCount < kRandomTickExactLimit) {
      randomTickFilter.exactCells[prevCount] = static_cast<std::uint16_t>(index);
    } else if (prevCount == kRandomTickExactLimit) {
      const auto prev = randomTickFilter.exactCells;
      std::array<std::uint64_t, 2> bits{0, 0};
      for (const std::uint16_t c : prev) {
        const unsigned b = static_cast<unsigned>(c) >> 5u;
        bits[b >> 6u] |= std::uint64_t{1} << (b & 63u);
      }
      const unsigned b = static_cast<unsigned>(index) >> 5u;
      bits[b >> 6u] |= std::uint64_t{1} << (b & 63u);
      randomTickFilter.occupancyBits = bits;
    } else {
      const unsigned b = static_cast<unsigned>(index) >> 5u;
      randomTickFilter.occupancyBits[b >> 6u] |= std::uint64_t{1} << (b & 63u);
    }
  }
  void rebuildRandomTickFilter();
  inline bool tryGetRandomlyTicking(const SectionStorage *base, int index,
                                    BlockState::Id &outId) const {
    if (!base) [[unlikely]] {
      const BlockState::Id sid = blocks.singleValue();
      if (!stateIsRandomlyTickingId(sid))
        return false;
      outId = sid;
      return true;
    }
    if (base->isDirect()) [[unlikely]] {
      const BlockState::Id sid = base->valueAt(static_cast<std::size_t>(index));
      if (!stateIsRandomlyTickingId(sid))
        return false;
      outId = sid;
      return true;
    }
    const std::uint16_t idx = base->indexAt(static_cast<std::size_t>(index));
    if (!base->extra.isTickingIndex(idx))
      return false;
    outId = base->palettePtr[idx];
    return true;
  }
  inline bool tryGetRandomlyTicking(int index, BlockState::Id &outId) const {
    return tryGetRandomlyTicking(blocks.storage(), index, outId);
  }
  void initSingleRandomTick(BlockState::Id state);
  BlockState::Id set(int index, BlockState::Id state, bool compact = false,
                     std::shared_mutex *resizeMutex = nullptr);

private:
  bool hasTickingInBucket32(int bucketBase) const;
  void onRandomTickCellChanged(int index, bool becameTicking);
  void updateCounters(int index, BlockState::Id previous, BlockState::Id state);

public:

  static constexpr std::size_t cellIndex(int localX, int localY,
                                         int localZ) noexcept {
    return (static_cast<std::size_t>(localY & 15) << 8) |
           (static_cast<std::size_t>(localZ & 15) << 4) |
           static_cast<std::size_t>(localX & 15);
  }
  BlockState getBlockState(int localX, int localY, int localZ) const {
    return BlockState::fromId(
        get(static_cast<int>(cellIndex(localX, localY, localZ))));
  }
  BlockState setBlockState(int localX, int localY, int localZ,
                           const BlockState &state) {
    return BlockState::fromId(
        set(static_cast<int>(cellIndex(localX, localY, localZ)), state.id()));
  }
  FluidState getFluidState(int localX, int localY, int localZ) const {
    return fluidStateOf(getBlockState(localX, localY, localZ));
  }
};

enum class ChunkKind : std::uint8_t {
  Proto = 0,
  World = 1,
};

// ProtoChunk 与 WorldChunk 共用的非虚基类。方块区段、生物群系、结构缓存、
// 失效标志与加载/光照生命周期代次都放在这里；两种 chunk 只追加各自阶段/模拟字段。
class BaseChunk {
public:
  using OpaqueUniquePtr = std::unique_ptr<void, void (*)(void *)>;

  BaseChunk() = default;
  explicit BaseChunk(ChunkKind kind) noexcept : kind_(kind) {}
  BaseChunk(const BaseChunk &) = delete;
  BaseChunk &operator=(const BaseChunk &) = delete;
  BaseChunk(BaseChunk &&) noexcept = default;
  BaseChunk &operator=(BaseChunk &&) noexcept = default;
  ~BaseChunk() = default;

  ChunkKind kind() const noexcept { return kind_; }
  bool isProtoChunk() const noexcept { return kind_ == ChunkKind::Proto; }
  bool isWorldChunk() const noexcept { return kind_ == ChunkKind::World; }

  bool isInvalidated() const noexcept {
    return invalidated_.value.load(std::memory_order_acquire);
  }
  void markInvalidated() noexcept {
    invalidated_.value.store(true, std::memory_order_release);
  }
  void clearInvalidated() noexcept {
    invalidated_.value.store(false, std::memory_order_release);
  }

  int generationUserCount() const noexcept {
    return generationUsers_.value.load(std::memory_order_acquire);
  }
  void addGenerationUser() noexcept {
    generationUsers_.value.fetch_add(1, std::memory_order_acq_rel);
  }
  void releaseGenerationUser() noexcept {
    generationUsers_.value.fetch_sub(1, std::memory_order_acq_rel);
  }

  ChunkTicketPos pos() const noexcept { return pos_; }
  int minY() const noexcept { return minY_; }
  int height() const noexcept { return height_; }
  int maxY() const noexcept { return minY_ + height_; }
  int minSectionY() const noexcept { return minY_ >> 4; }
  int sectionCount() const noexcept { return height_ >> 4; }
  int sectionIndex(int y) const noexcept { return (y - minY_) >> 4; }
  bool isOutsideBuildHeight(int y) const noexcept {
    return y < minY_ || y >= maxY();
  }

  // 设置区块坐标/高度并初始化每个区段的 sectionY。World 在创建区块时调用，
  // ProtoChunk 在构造函数里调用。
  void initialize(ChunkTicketPos position, int minY, int height) {
    pos_ = position;
    minY_ = minY;
    height_ = height;
    for (int i = 0; i < sectionCount(); ++i)
      sections[static_cast<std::size_t>(i)].setSectionY(
          static_cast<std::int8_t>((minY_ >> 4) + i));
  }

  BlockSection &section(int index) {
    return sections[static_cast<std::size_t>(index)];
  }
  const BlockSection &section(int index) const {
    return sections[static_cast<std::size_t>(index)];
  }
  std::span<BlockSection> sectionSpan() {
    return std::span<BlockSection>(sections.data(),
                                   static_cast<std::size_t>(sectionCount()));
  }
  std::span<const BlockSection> sectionSpan() const {
    return std::span<const BlockSection>(
        sections.data(), static_cast<std::size_t>(sectionCount()));
  }

  BiomeId defaultBiomeId() const noexcept { return defaultBiome_; }
  std::string_view defaultBiome() const noexcept {
    return biomeName(defaultBiome_);
  }
  void setDefaultBiomeId(BiomeId id) noexcept {
    defaultBiome_ = (id == kInvalidBiomeId) ? kDefaultBiomeId : id;
  }
  void setDefaultBiome(std::string_view biome) {
    defaultBiome_ = biome.empty() ? kDefaultBiomeId : internBiomeId(biome);
  }

  BiomePaletteContainer biomes(int sectionIndex,
                               std::string_view defaultBiome = {});
  BiomePaletteContainer biomes(int sectionIndex,
                               std::string_view defaultBiome = {}) const {
    const int index =
        sectionIndex >= 0 && sectionIndex < sectionCount() ? sectionIndex : 0;
    const BiomeId defId =
        defaultBiome.empty() ? defaultBiome_ : internBiomeId(defaultBiome);
    return BiomePaletteContainer(
        const_cast<BiomePalettedContainer &>(
            biomeSections[static_cast<std::size_t>(index)]),
        defId);
  }

  BiomeId getNoiseBiomeId(int quartX, int quartY, int quartZ) const noexcept;
  std::string_view getNoiseBiome(int quartX, int quartY, int quartZ) const;

  bool isLightCorrect() const noexcept { return lightCorrect_; }
  void setLightCorrect(bool correct) noexcept { lightCorrect_ = correct; }
  // 标记本区块由哪一个 `LightService` 实例及其精确 `lifecycleEpoch` 在生成期 `Light` 阶段算光登记；
  // 晋升为 `WorldChunk` 时仅在实例 ID 与 epoch 精确匹配时才复用同一槽位登记，逐出时按该 epoch 条件卸载。
  std::uint64_t litLightServiceId() const noexcept {
    return litLightServiceId_;
  }
  std::uint64_t litLightEpoch() const noexcept { return litLightEpoch_; }
  std::uint64_t litLightGen() const noexcept { return litLightGen_; }
  bool hasLitLightIdentity() const noexcept {
    return litLightServiceId_ != 0 && litLightEpoch_ != 0;
  }
  void setLitLightIdentity(std::uint64_t serviceId,
                           std::uint64_t epoch,
                           std::uint64_t generation = 0) noexcept {
    litLightServiceId_ = serviceId;
    litLightEpoch_ = epoch;
    litLightGen_ = generation;
  }
  void clearLitLightIdentity() noexcept {
    litLightServiceId_ = 0;
    litLightEpoch_ = 0;
    litLightGen_ = 0;
  }

  BlockState getBlock(int x, int y, int z) const noexcept {
    if (isOutsideBuildHeight(y))
      return airState();
    const BlockSection &sec =
        sections[static_cast<std::size_t>(sectionIndex(y))];
    if (sec.hasOnlyAir())
      return airState();
    return BlockState::fromId(
        sec.get(((y & 15) << 8) | ((z & 15) << 4) | (x & 15)));
  }
  BlockState getBlock(Pos pos) const noexcept {
    return getBlock(pos.x, pos.y, pos.z);
  }
  BlockState getBlockState(int x, int y, int z) const noexcept {
    if (isOutsideBuildHeight(y)) [[unlikely]]
      return voidAirStateSlow();
    const BlockSection &sec =
        sections[static_cast<std::size_t>(sectionIndex(y))];
    if (sec.hasOnlyAir())
      return BlockState{};
    return BlockState::fromId(
        sec.get(((y & 15) << 8) | ((z & 15) << 4) | (x & 15)));
  }
  FluidState getFluidState(int x, int y, int z) const;

private:
  static BlockState voidAirStateSlow() noexcept;

public:

  // 独占结构缓存（替代原本每格原子拷贝的 shared_ptr<void>），Proto 与 WorldChunk 共用。
  void *structureStartsRaw() const noexcept { return structureData_.get(); }
  void setStructureStartsRaw(OpaqueUniquePtr data) noexcept {
    structureData_ = std::move(data);
  }
  OpaqueUniquePtr takeStructureStartsRaw() noexcept {
    return std::move(structureData_);
  }

  // 旧世界接缝混合数据（实际类型为 `std::shared_ptr<const worldgen::BlendingData>`），
  // 仅当区块携带 `blending_data` 时非空，常规区块保持零开销 nullptr。
  const std::shared_ptr<const void> &blendingDataRaw() const noexcept {
    return blendingData_;
  }
  void setBlendingDataRaw(std::shared_ptr<const void> data) noexcept {
    blendingData_ = std::move(data);
  }
  bool hasBlendingData() const noexcept { return blendingData_ != nullptr; }

protected:
  template <typename T> struct MovableAtomic {
    std::atomic<T> value{};
    MovableAtomic() noexcept = default;
    explicit MovableAtomic(T init) noexcept : value(init) {}
    MovableAtomic(const MovableAtomic &o) noexcept
        : value(o.value.load(std::memory_order_acquire)) {}
    MovableAtomic &operator=(const MovableAtomic &o) noexcept {
      value.store(o.value.load(std::memory_order_acquire),
                  std::memory_order_release);
      return *this;
    }
    MovableAtomic(MovableAtomic &&o) noexcept
        : value(o.value.load(std::memory_order_acquire)) {}
    MovableAtomic &operator=(MovableAtomic &&o) noexcept {
      value.store(o.value.load(std::memory_order_acquire),
                  std::memory_order_release);
      return *this;
    }
  };

  ChunkKind kind_ = ChunkKind::World;
  MovableAtomic<bool> invalidated_{false};
  MovableAtomic<int> generationUsers_{0};
  ChunkTicketPos pos_{};
  int minY_ = -64;
  int height_ = 384;
  bool lightCorrect_ = false;
  std::uint64_t litLightServiceId_ = 0;
  std::uint64_t litLightEpoch_ = 0;
  std::uint64_t litLightGen_ = 0;
  BiomeId defaultBiome_ = kDefaultBiomeId;
  OpaqueUniquePtr structureData_{nullptr, +[](void *) {}};
  std::shared_ptr<const void> blendingData_;

public:
  std::array<BlockSection, kSectionCapacity> sections;
  std::array<BiomePalettedContainer, kSectionCapacity> biomeSections;
  // 指向所属 ChunkHolder 的数据护栏锁（非空时区段扩容加写锁、并发直读加共享锁）。
  std::shared_mutex *resizeMutex = nullptr;
};

} // namespace tuff
