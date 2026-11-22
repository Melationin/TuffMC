#pragma once
// 区块高度图（`Heightmap`）、编译期定高高度图（`FixedHeightmap<MinY, Height>`）
// 与终态高度图集合（`ChunkHeightmaps`），对齐原版 26.1 `Heightmap.java`。
// 用于维护每列最高命中方块的缓存，支撑光照、天气、生成与服务端方块放置的 O(1) 高度查询。

#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <span>
#include <stdexcept>
#include <string_view>
#include <vector>

#include "redstone/world/block/block.hpp"
#include "redstone/world/chunk/bit_storage.hpp"

namespace redstone {

namespace worldgen {
class ProtoChunk;
}

// 原版高度图类型枚举：区分世界生成期（*WG）与实时世界终态高度图。
enum class HeightmapType : std::uint8_t {
  WorldSurfaceWG = 0,
  WorldSurface = 1,
  OceanFloorWG = 2,
  OceanFloor = 3,
  MotionBlocking = 4,
  MotionBlockingNoLeaves = 5,
};

// 高度图使用阶段分类：仅世界生成期使用、实时世界保留、或同步给客户端。
enum class HeightmapUsage : std::uint8_t { Worldgen, LiveWorld, Client };

std::string_view heightmapSerializationKey(HeightmapType type);
HeightmapUsage heightmapUsage(HeightmapType type);
bool heightmapSendToClient(HeightmapType type);
bool heightmapKeepAfterWorldgen(HeightmapType type);
bool heightmapIsLive(HeightmapType type);
bool heightmapMatches(HeightmapType type, const BlockState &state);

constexpr int heightmapBitsForHeight(int height) noexcept {
  return height <= 0
             ? 1
             : static_cast<int>(std::bit_width(static_cast<unsigned>(height)));
}

using HeightmapBlockGetter = std::function<BlockState(int, int, int)>;
// 由所有需要重扫的 `FINAL_HEIGHTMAPS` 共享的单遍向下柱面扫描回调。
// 当多张高度图同时失效时，通过一次区段直读即可算出各表的 `firstAvailable`（无匹配方块时返回 `minY`），
// 避免每张高度图重复遍历区段；区段布局与直读逻辑留在 `World`，四组方块谓词留在 `ChunkHeightmaps`。
using HeightmapColumnScanner = std::function<std::array<int, 4>(
    int localX, int startY, int localZ, const std::array<bool, 4> &needed)>;

// 编译期固定最小 Y 与高度的零堆分配、零 `idiv` 高度图。
template <int MinY, int Height> class FixedHeightmap {
public:
  static_assert(Height > 0, "FixedHeightmap Height must be positive");

  static constexpr int kMinY = MinY;
  static constexpr int kHeight = Height;
  static constexpr int kMaxY = MinY + Height;
  static constexpr int kBits = heightmapBitsForHeight(Height);
  using Storage = FixedBitStorage<kBits, 256>;
  static constexpr std::size_t kWordCount = Storage::kWordCount;

  explicit constexpr FixedHeightmap(
      HeightmapType type = HeightmapType::WorldSurface) noexcept
      : type_(type) {}

  constexpr HeightmapType type() const noexcept { return type_; }
  constexpr int minY() const noexcept { return kMinY; }
  constexpr int height() const noexcept { return kHeight; }
  constexpr int bits() const noexcept { return kBits; }

  constexpr int firstAvailable(int x, int z) const noexcept {
    return storage_.get(index(x & 15, z & 15)) + kMinY;
  }
  constexpr int highestTaken(int x, int z) const noexcept {
    return firstAvailable(x, z) - 1;
  }
  constexpr std::span<const std::uint64_t> rawData() const noexcept {
    return storage_.rawData();
  }

  constexpr void setHeight(int x, int z, int firstAvailableY) {
    const int value = firstAvailableY - kMinY;
    if (value < 0 || static_cast<unsigned>(value) > Storage::kMask)
      throw std::out_of_range("heightmap value exceeds storage width");
    storage_.set(index(x & 15, z & 15), value);
  }

  constexpr bool raiseHeight(int x, int z, int firstAvailableY) {
    if (firstAvailableY <= firstAvailable(x, z))
      return false;
    setHeight(x, z, firstAvailableY);
    return true;
  }

  constexpr void reset() noexcept { storage_.clear(); }

  bool matches(const BlockState &state) const {
    return heightmapMatches(type_, state);
  }

  bool update(int localX, int localY, int localZ, const BlockState &state,
              const HeightmapBlockGetter &getBlock) {
    const int first = firstAvailable(localX, localZ);
    if (localY <= first - 2)
      return false;
    if (matches(state)) {
      if (localY >= first) {
        setHeight(localX, localZ, localY + 1);
        return true;
      }
    } else if (first - 1 == localY) {
      for (int y = localY - 1; y >= kMinY; --y) {
        if (matches(getBlock(localX, y, localZ))) {
          setHeight(localX, localZ, y + 1);
          return true;
        }
      }
      setHeight(localX, localZ, kMinY);
      return true;
    }
    return false;
  }

  bool setRawData(std::span<const std::uint64_t> data,
                  const HeightmapBlockGetter &getBlock) {
    if (data.size() == kWordCount) {
      auto dst = storage_.rawDataMut();
      for (std::size_t i = 0; i < kWordCount; ++i)
        dst[i] = data[i];
      return true;
    }
    reset();
    for (int x = 0; x < 16; ++x) {
      for (int z = 0; z < 16; ++z) {
        for (int y = kMaxY - 1; y >= kMinY; --y) {
          if (matches(getBlock(x, y, z))) {
            setHeight(x, z, y + 1);
            break;
          }
        }
      }
    }
    return false;
  }

private:
  static constexpr int index(int x, int z) noexcept { return x + z * 16; }

  HeightmapType type_ = HeightmapType::WorldSurface;
  Storage storage_{};
};

using OverworldHeightmap = FixedHeightmap<-64, 384>;
using NetherHeightmap = FixedHeightmap<0, 256>;
using EndHeightmap = FixedHeightmap<0, 256>;

// 对应 `Heightmap.java` 的终态高度图 `BitStorage`：将 16x16=256 列高度按每列
// `ceil(log2(height + 1))` 位打包到 64 位字的小端位域中（每个字独立存放整数个高度，不跨字）。
// 常规维度（height <= 511，bits <= 9）全部内联于 `inlineData_`（零堆分配、零 `idiv`），
// 仅超高自定义维度（height >= 512）回退到 `overflowData_`。
class Heightmap {
public:
  static constexpr std::size_t kInlineWordCapacity =
      FixedBitStorage<9, 256>::kWordCount;

  Heightmap() noexcept = default;
  Heightmap(HeightmapType type, int minY, int height);

  HeightmapType type() const noexcept { return type_; }
  int minY() const noexcept { return minY_; }
  int bits() const noexcept { return bits_; }
  int firstAvailable(int x, int z) const noexcept {
    return get(index(x & 15, z & 15)) + minY_;
  }
  int highestTaken(int x, int z) const noexcept {
    return firstAvailable(x, z) - 1;
  }
  int height(int x, int z) const noexcept { return highestTaken(x, z); }
  std::span<const std::uint64_t> rawData() const noexcept {
    return {wordsPtr(), wordCount_};
  }
  std::size_t heapBytes() const noexcept {
    return overflowData_.capacity() * sizeof(std::uint64_t);
  }

  // 对应 `Heightmap.update`：`localY` 为世界绝对 Y 坐标，`getBlock` 用于移除最高方块时向下回扫当前列。
  bool update(int localX, int localY, int localZ, const BlockState &state,
              const HeightmapBlockGetter &getBlock);
  // 仅当已知新方块单调升高时直接抬升 `firstAvailable`，供 `fillFromNoise` 列扫描批量写回。
  bool raiseHeight(int x, int z, int firstAvailableY);

  // 对应 `ChunkAccess.setHeightmap`：若存档数组长度与当前位数/维度高度不匹配，则丢弃旧数据并重新全列扫描初始化。
  bool setRawData(std::span<const std::uint64_t> data, int maxY,
                  const HeightmapBlockGetter &getBlock);

  bool matches(const BlockState &state) const;

private:
  friend class ChunkHeightmaps;
  friend class worldgen::ProtoChunk;

  const std::uint64_t *wordsPtr() const noexcept {
    return overflowData_.empty() ? inlineData_.data() : overflowData_.data();
  }
  std::uint64_t *wordsPtrMut() noexcept {
    return overflowData_.empty() ? inlineData_.data() : overflowData_.data();
  }

  int get(int valueIndex) const noexcept {
    if (bits_ == 9) [[likely]]
      return FixedBitStorage<9, 256>::getFromWords(inlineData_.data(),
                                                   valueIndex);
    switch (bits_) {
    case 1:
      return FixedBitStorage<1, 256>::getFromWords(inlineData_.data(),
                                                   valueIndex);
    case 2:
      return FixedBitStorage<2, 256>::getFromWords(inlineData_.data(),
                                                   valueIndex);
    case 3:
      return FixedBitStorage<3, 256>::getFromWords(inlineData_.data(),
                                                   valueIndex);
    case 4:
      return FixedBitStorage<4, 256>::getFromWords(inlineData_.data(),
                                                   valueIndex);
    case 5:
      return FixedBitStorage<5, 256>::getFromWords(inlineData_.data(),
                                                   valueIndex);
    case 6:
      return FixedBitStorage<6, 256>::getFromWords(inlineData_.data(),
                                                   valueIndex);
    case 7:
      return FixedBitStorage<7, 256>::getFromWords(inlineData_.data(),
                                                   valueIndex);
    case 8:
      return FixedBitStorage<8, 256>::getFromWords(inlineData_.data(),
                                                   valueIndex);
    default:
      break;
    }
    const std::uint64_t *words = wordsPtr();
    const int cell = valueIndex / valuesPerLong_;
    const int bit = (valueIndex % valuesPerLong_) * bits_;
    return static_cast<int>((words[static_cast<std::size_t>(cell)] >> bit) &
                            mask_);
  }
  void set(int index, int value);
  void setHeight(int x, int z, int height);
  void reset();
  static constexpr int index(int x, int z) noexcept { return x + z * 16; }

  HeightmapType type_ = HeightmapType::WorldSurface;
  int minY_ = 0;
  int height_ = 0;
  int bits_ = 0;
  int valuesPerLong_ = 64;
  std::uint16_t wordCount_ = 0;
  std::uint64_t mask_ = 0;
  std::array<std::uint64_t, kInlineWordCapacity> inlineData_{};
  std::vector<std::uint64_t> overflowData_;
};

// `LevelChunk` 持有的四张 `ChunkStatus.FINAL_HEIGHTMAPS`（按枚举顺序存储），
// 统一协调单次方块写入对四张实时高度图的增量更新与联合向下扫描。
class ChunkHeightmaps {
public:
  ChunkHeightmaps() noexcept = default;
  ChunkHeightmaps(int minY, int height);
  explicit ChunkHeightmaps(std::array<Heightmap, 4> &&maps);

  void init(int minY, int height);
  void assign(std::array<Heightmap, 4> &&maps);
  bool initialized() const noexcept { return initialized_; }
  explicit operator bool() const noexcept { return initialized_; }

  Heightmap *find(HeightmapType type) noexcept {
    if (!initialized_)
      return nullptr;
    const int idx = finalMapIndex(type);
    return idx >= 0 ? &maps_[static_cast<std::size_t>(idx)] : nullptr;
  }
  const Heightmap *find(HeightmapType type) const noexcept {
    if (!initialized_)
      return nullptr;
    const int idx = finalMapIndex(type);
    return idx >= 0 ? &maps_[static_cast<std::size_t>(idx)] : nullptr;
  }
  Heightmap &get(HeightmapType type) {
    Heightmap *map = find(type);
    if (!map)
      throw std::out_of_range("heightmap is not present on a final chunk");
    return *map;
  }
  const Heightmap &get(HeightmapType type) const {
    const Heightmap *map = find(type);
    if (!map)
      throw std::out_of_range("heightmap is not present on a final chunk");
    return *map;
  }

  void prime(int maxY, const HeightmapBlockGetter &getBlock);
  bool update(int localX, int localY, int localZ, const BlockState &state,
              const HeightmapBlockGetter &getBlock);
  bool updateFromColumn(int localX, int localY, int localZ,
                        const BlockState &state,
                        const HeightmapColumnScanner &scanColumn);
  static std::array<bool, 4> matchesFinalMaps(const BlockState &state);

private:
  static constexpr int finalMapIndex(HeightmapType type) noexcept {
    switch (type) {
    case HeightmapType::WorldSurface:
      return 0;
    case HeightmapType::OceanFloor:
      return 1;
    case HeightmapType::MotionBlocking:
      return 2;
    case HeightmapType::MotionBlockingNoLeaves:
      return 3;
    case HeightmapType::WorldSurfaceWG:
    case HeightmapType::OceanFloorWG:
      return -1;
    }
    return -1;
  }
  bool applyUpdate(int localX, int localY, int localZ,
                   const BlockState &state, std::array<bool, 4> &rescan);
  void refreshMinimum(int localX, int localZ);
  std::array<Heightmap, 4> maps_{};
  // `LevelChunk.setBlockState` 热路径上的快速负向过滤表，记录每列四张高度图的最小 `firstAvailable`。
  // 采用保守下界的原因：即使某张表表面更高，另一张高度较低的表仍可能因放置新方块而被抬高；
  // 只有当修改高度严格低于四张表的最小值时，才可确保无需更新任何高度图。
  std::array<std::int16_t, 256> minFirstAvailable_{};
  bool initialized_ = false;
};

} // namespace redstone
