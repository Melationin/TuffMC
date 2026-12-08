#pragma once
// 对齐 Minecraft Java Edition 26.1 的 `DensityFunction` AST 节点与扁平计算引擎：
// 支持 26.1 数据包中的全部密度算子（常量、单目映射、`Clamp`、`Add`/`Mul`/`Min`/`Max`、
// `YClampedGradient`、`RangeChoice`、`Noise`/`ShiftedNoise`/`ShiftA/B`/`Shift`、
// `WeirdScaledSampler`、`OldBlendedNoise`、`Spline`、`EndIslands`、`FindTopSurface`、
// `Blend*`/`Beardifier` 与 `Marker` 缓存/插值包装器）。
// 采用不可变共享节点 `DensityNodePtr` 保留 DAG 共享结构（避免深层噪声图反复拷贝展开），
// 供 `NoiseRouter` / `RandomState` 快速完成噪声注入及 `G-2/G-3` 噪声区块插值替换。

#include "tuff/world/levelgen/cubic_spline.hpp"
#include "tuff/world/levelgen/noise.hpp"

#include <algorithm>
#include <array>
#include <cstdint>
#include <functional>
#include <limits>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace tuff::worldgen {

enum class DensityNodeKind : std::uint8_t {
  Constant = 0,
  Mapped,
  Clamp,
  TwoArg,
  YClampedGradient,
  RangeChoice,
  Noise,
  ShiftedNoise,
  ShiftA,
  ShiftB,
  Shift,
  WeirdScaledSampler,
  OldBlendedNoise,
  Spline,
  EndIslands,
  FindTopSurface,
  BlendAlpha,
  BlendOffset,
  BlendDensity,
  Beardifier,
  Marker,
  Custom,
};

struct DensityNode;

// 单次采样内的共享子图求值 memo。Java 的 Climate.Sampler 会剥离所有 Marker，
// 因此同一次 sample 中 continents/erosion/ridges 等共享子树会被重复求值；
// 这里按节点指针记忆（值完全相同，只消除重复计算）。
struct DensityEvalCache {
  static constexpr std::size_t kCapacity = 32;
  struct Slot {
    const DensityNode *node = nullptr;
    double value = 0.0;
  };
  std::array<Slot, kCapacity> slots{};

  const double *find(const DensityNode *node) const noexcept {
    std::size_t index =
        (reinterpret_cast<std::uintptr_t>(node) >> 4) & (kCapacity - 1);
    for (std::size_t probe = 0; probe < kCapacity; ++probe) {
      const Slot &slot = slots[index];
      if (slot.node == node)
        return &slot.value;
      if (slot.node == nullptr)
        return nullptr;
      index = (index + 1) & (kCapacity - 1);
    }
    return nullptr;
  }

  void insert(const DensityNode *node, double value) noexcept {
    std::size_t index =
        (reinterpret_cast<std::uintptr_t>(node) >> 4) & (kCapacity - 1);
    for (std::size_t probe = 0; probe < kCapacity; ++probe) {
      Slot &slot = slots[index];
      if (slot.node == node) {
        slot.value = value;
        return;
      }
      if (slot.node == nullptr) {
        slot.node = node;
        slot.value = value;
        return;
      }
      index = (index + 1) & (kCapacity - 1);
    }
  }
};

class Blender;
class WorldGenRegion;
class ProtoChunk;

struct DensityFunctionContext {
  int blockX = 0;
  int blockY = 0;
  int blockZ = 0;
  const void *activeToken = nullptr;
  DensityEvalCache *evalCache = nullptr;
  const Blender *blender = nullptr;
};

struct DensityContextProvider {
  virtual ~DensityContextProvider() = default;
  virtual DensityFunctionContext forIndex(int index) = 0;
  virtual void fillAllDirectly(double *output, std::size_t count,
                               const DensityNode &node) = 0;
  virtual const void *noiseChunkToken() const noexcept { return nullptr; }
  virtual const Blender *blender() const noexcept { return nullptr; }
  virtual bool cellBounds(int &minX, int &minY, int &minZ, int &maxX,
                          int &maxY, int &maxZ) const noexcept {
    (void)minX;
    (void)minY;
    (void)minZ;
    (void)maxX;
    (void)maxY;
    (void)maxZ;
    return false;
  }
  virtual bool sliceColumnParams(int &blockX, int &blockZ, int &baseY,
                                 int &stepY) const noexcept {
    (void)blockX;
    (void)blockZ;
    (void)baseY;
    (void)stepY;
    return false;
  }
  virtual std::size_t sliceOffset() const noexcept { return 0; }
};

struct CustomDensityFunction {
  virtual ~CustomDensityFunction() = default;
  virtual double compute(const DensityFunctionContext &ctx) = 0;
  virtual void fillArray(double *output, std::size_t count,
                         DensityContextProvider &provider) = 0;
  virtual DensityNodePtr wrapped() const { return nullptr; }
  virtual bool isYIndependent() const noexcept { return false; }
  virtual bool intersectsBox(int /*minX*/, int /*minY*/, int /*minZ*/,
                             int /*maxX*/, int /*maxY*/,
                             int /*maxZ*/) const noexcept {
    return true;
  }
  virtual bool cellValueBounds(double & /*outMin*/,
                               double & /*outMax*/) const noexcept {
    return false;
  }
};

enum class MappedOp : std::uint8_t {
  Abs = 0,
  Square = 1,
  Cube = 2,
  HalfNegative = 3,
  QuarterNegative = 4,
  Invert = 5,
  Squeeze = 6,
};

enum class TwoArgOp : std::uint8_t {
  Add = 0,
  Mul = 1,
  Min = 2,
  Max = 3,
};

enum class RarityMapperKind : std::uint8_t {
  Type1 = 0, // 对应 3D 意大利面洞穴 `getSpaghettiRarity3D`（最大倍率 2.0）
  Type2 = 1, // 对应 2D 意大利面洞穴 `getSpaghettiRarity2D`（最大倍率 3.0）
};

enum class MarkerKind : std::uint8_t {
  Interpolated = 0,
  FlatCache = 1,
  Cache2D = 2,
  CacheOnce = 3,
  CacheAllInCell = 4,
};

// 绑定到噪声参数键与（经 `RandomState` 注入后的）共享 `NormalNoise` 实例。
struct NoiseHolder {
  std::string noiseId;
  std::shared_ptr<const NormalNoise> noise;

  double getValue(double x, double y, double z) const noexcept {
    return noise ? noise->getValue(x, y, z) : 0.0;
  }
  double getValueXZ(double x, double z) const noexcept {
    return noise ? noise->getValueXZ(x, z) : 0.0;
  }
  double getValueXY(double x, double y) const noexcept {
    return noise ? noise->getValueXY(x, y) : 0.0;
  }
  void getValueColumn(double x, const double *ys, std::size_t count, double z,
                      double *out) const noexcept {
    if (noise)
      noise->getValueColumn(x, ys, count, z, out);
    else
      std::fill_n(out, count, 0.0);
  }
  double maxValue() const noexcept {
    return noise ? noise->maxValue() : 2.0;
  }
};

struct DensityNode {
  DensityNodeKind kind = DensityNodeKind::Constant;
  double minValue = 0.0;
  double maxValue = 0.0;

  // Constant
  double constantValue = 0.0;

  // Mapped / Clamp / TwoArg / RangeChoice / WeirdScaledSampler / BlendDensity / Marker
  DensityNodePtr arg1;
  DensityNodePtr arg2;
  DensityNodePtr arg3;
  MappedOp mappedOp = MappedOp::Abs;
  TwoArgOp twoArgOp = TwoArgOp::Add;
  double param1 = 0.0; // Clamp min / RangeChoice minInclusive / OldBlended xzScale / MulOrAdd value
  double param2 = 0.0; // Clamp max / RangeChoice maxExclusive / OldBlended yScale

  // YClampedGradient / FindTopSurface
  int intParam1 = 0; // fromY / lowerBound
  int intParam2 = 0; // toY / cellHeight

  // Noise / ShiftedNoise / ShiftA / ShiftB / Shift / WeirdScaledSampler
  NoiseHolder noiseHolder;
  double xzScale = 1.0;
  double yScale = 1.0;
  RarityMapperKind rarityMapper = RarityMapperKind::Type1;

  // OldBlendedNoise
  double xzFactor = 80.0;
  double yFactor = 160.0;
  double smearScaleMultiplier = 8.0;
  std::shared_ptr<const BlendedNoise> blendedNoise;

  // Spline
  CubicSplinePtr spline;

  // EndIslands
  std::int64_t endSeed = 0;
  std::shared_ptr<const SimplexNoise> endIslandNoise;

  // Marker
  MarkerKind markerKind = MarkerKind::CacheOnce;

  // Custom (`NoiseChunk` stateful cache / interpolator / blender nodes)
  std::shared_ptr<CustomDensityFunction> custom;

  double compute(int blockX, int blockY, int blockZ) const;
  double compute(const DensityFunctionContext &ctx) const;
  double computeUncached(const DensityFunctionContext &ctx) const;
  void fillArray(double *output, std::size_t count,
                 DensityContextProvider &provider) const;
};

// 扁平密度函数求值器：把共享 DAG 按后序编译为连续指令表（操作数用索引而非 shared_ptr），
// 求值时顺序写 slots 数组，消除递归、指针跳转与每节点缓存查找。参考 cubiomes 的
// SplineStack 做法（预分配连续节点），但这里直接面向 26.1 DensityFunction 图。
// 仅编译纯函数子图；遇到 Custom/FindTopSurface 这类需要节点身份或额外上下文的节点时返回 nullptr。
class FlatDensityFunction {
public:
  static std::shared_ptr<const FlatDensityFunction>
  compile(std::span<const DensityNodePtr> roots);

  std::size_t opCount() const noexcept { return ops_.size(); }

  // 按 compile 传入的 roots 顺序写出结果；null root 写 0。
  void evaluate(const DensityFunctionContext &ctx, double *out) const;

private:
  friend struct FlatDensityCompiler;

  enum class OpKind : std::uint8_t {
    Constant,
    Mapped,
    Clamp,
    TwoArg,
    YClampedGradient,
    RangeChoice,
    Noise,
    ShiftedNoise,
    ShiftA,
    ShiftB,
    Shift,
    WeirdScaled,
    OldBlended,
    Spline,
    EndIslands,
    BlendAlpha,
    BlendOffset,
    BlendDensity,
    Beardifier,
    PassThrough,
  };

  struct Op {
    OpKind kind = OpKind::Constant;
    std::uint8_t aux = 0;
    std::uint32_t a = 0;
    std::uint32_t b = 0;
    std::uint32_t c = 0;
    double p1 = 0.0;
    double p2 = 0.0;
    int i1 = 0;
    int i2 = 0;
    const void *ptr = nullptr;
    double s1 = 1.0;
    double s2 = 1.0;
  };

  struct FlatSpline {
    bool isConstant = true;
    float constant = 0.0f;
    std::uint32_t coordOp = 0;
    std::vector<float> locations;
    std::vector<float> derivatives;
    std::vector<std::uint32_t> values;
  };

  float evaluateSpline(std::uint32_t index, const double *slots) const;

  std::vector<Op> ops_;
  std::vector<FlatSpline> splines_;
  std::vector<std::uint32_t> roots_;
};

// 对齐 26.1 `BlendingData` 与 `Blender`：在旧版区块边界处提供地形高度、密度与 Alpha 混合。
struct BlendingData {
  static constexpr int kCellWidth = 4;
  static constexpr int kCellHeight = 8;
  static constexpr double kBlendingDensityFactor = 0.1;
  static constexpr int kQuartsPerSection = 4;
  static constexpr int kCellHorizontalMaxInside = kQuartsPerSection - 1;
  static constexpr int kCellHorizontalMaxOutside = kQuartsPerSection;
  static constexpr int kCellColumnInsideCount =
      2 * kCellHorizontalMaxInside + 1;
  static constexpr int kCellColumnOutsideCount =
      2 * kCellHorizontalMaxOutside + 1;
  static constexpr int kCellColumnCount =
      kCellColumnInsideCount + kCellColumnOutsideCount;
  static constexpr double kNoValue = std::numeric_limits<double>::max();

  int minSectionY = -4;
  int sectionCount = 24;
  bool hasCalculatedData = false;
  std::array<double, kCellColumnCount> heights;
  std::array<std::vector<double>, kCellColumnCount> densities;
  std::array<std::vector<std::string>, kCellColumnCount> biomes;

  explicit BlendingData(int minSecY = -4, int secCount = 24)
      : minSectionY(minSecY), sectionCount(secCount) {
    heights.fill(kNoValue);
  }

  static int getInsideIndex(int x, int z) noexcept {
    return kCellHorizontalMaxInside - x + z;
  }
  static int getOutsideIndex(int x, int z) noexcept {
    return kCellColumnInsideCount + x + kCellHorizontalMaxOutside - z;
  }
  static int zeroIfNegative(int value) noexcept {
    return value & ~(value >> 31);
  }
  static int getX(int index) noexcept {
    if (index < kCellColumnInsideCount)
      return zeroIfNegative(kCellHorizontalMaxInside - index);
    const int offsetIndex = index - kCellColumnInsideCount;
    return kCellHorizontalMaxOutside -
           zeroIfNegative(kCellHorizontalMaxOutside - offsetIndex);
  }
  static int getZ(int index) noexcept {
    if (index < kCellColumnInsideCount)
      return zeroIfNegative(index - kCellHorizontalMaxInside);
    const int offsetIndex = index - kCellColumnInsideCount;
    return kCellHorizontalMaxOutside -
           zeroIfNegative(offsetIndex - kCellHorizontalMaxOutside);
  }

  int minCellY() const noexcept { return minSectionY * 2; }
  int columnMinY() const noexcept { return minCellY() + 1; }
  int cellCountPerColumn() const noexcept { return sectionCount * 2; }
  int quartCountPerColumn() const noexcept {
    return sectionCount * kQuartsPerSection;
  }

  void setColumnHeight(int localCellX, int localCellZ, double height) noexcept;
  void setColumnDensities(int localCellX, int localCellZ,
                          std::vector<double> rawColumn);
  void setColumnBiomes(int localCellX, int localCellZ,
                       std::vector<std::string> columnBiomes);

  double getHeight(int cellX, int cellY, int cellZ) const noexcept;
  double getDensity(int cellX, int cellY, int cellZ) const noexcept;

  template <typename Fn>
  void iterateBiomes(int minCellX, int quartY, int minCellZ, Fn &&fn) const {
    const int quartIndex = quartY - (minSectionY * kQuartsPerSection);
    if (quartIndex < 0 || quartIndex >= quartCountPerColumn())
      return;
    for (int i = 0; i < kCellColumnCount; ++i) {
      const auto &col = biomes[static_cast<std::size_t>(i)];
      if (static_cast<std::size_t>(quartIndex) < col.size() &&
          !col[static_cast<std::size_t>(quartIndex)].empty()) {
        fn(minCellX + getX(i), minCellZ + getZ(i),
           std::string_view(col[static_cast<std::size_t>(quartIndex)]));
      }
    }
  }

  template <typename Fn>
  void iterateHeights(int minCellX, int minCellZ, Fn &&fn) const {
    for (int i = 0; i < kCellColumnCount; ++i) {
      const double value = heights[static_cast<std::size_t>(i)];
      if (value != kNoValue)
        fn(minCellX + getX(i), minCellZ + getZ(i), value);
    }
  }

  template <typename Fn>
  void iterateDensities(int minCellX, int minCellZ, int fromCellY, int toCellY,
                        Fn &&fn) const {
    const int minCy = columnMinY();
    const int minYIndex = std::max(0, fromCellY - minCy);
    const int maxYIndex = std::min(cellCountPerColumn(), toCellY - minCy);
    for (int i = 0; i < kCellColumnCount; ++i) {
      const auto &col = densities[static_cast<std::size_t>(i)];
      if (!col.empty()) {
        const int testCellX = minCellX + getX(i);
        const int testCellZ = minCellZ + getZ(i);
        for (int yIdx = minYIndex; yIdx < maxYIndex &&
                                  yIdx < static_cast<int>(col.size());
             ++yIdx) {
          fn(testCellX, yIdx + minCy, testCellZ,
             col[static_cast<std::size_t>(yIdx)] * kBlendingDensityFactor);
        }
      }
    }
  }
};

class Blender {
public:
  struct BlendingOutput {
    double alpha = 1.0;
    double blendingOffset = 0.0;
  };

  static constexpr int kHeightBlendingRangeCells = 27; // QuartPos.fromSection(7) - 1
  static constexpr int kHeightBlendingRangeChunks = 7; // QuartPos.toSection(27 + 3)
  static constexpr int kDensityBlendingRangeCells = 2;
  static constexpr int kDensityBlendingRangeChunks = 1; // QuartPos.toSection(5)

  static const Blender &empty() noexcept;

  bool isEmpty() const noexcept {
    return heightAndBiomeBlendingData_.empty() && densityBlendingData_.empty();
  }

  void addChunkData(int chunkX, int chunkZ,
                    std::shared_ptr<const BlendingData> data,
                    bool includeDensity = true);

  BlendingOutput blendOffsetAndFactor(int blockX, int blockZ) const;
  double blendDensity(const DensityFunctionContext &ctx,
                      double noiseValue) const;
  // 对齐 26.1 `Blender.blendBiome` / `Blender.getBiomeResolver`（`Blender.java:233-264`）：
  // 当 quart 坐标落在旧世界群系混合半径内且 `alpha <= 0.5` 时返回混合后的群系 ID，否则返回 nullopt。
  std::optional<std::string_view> blendBiome(int quartX, int quartY,
                                             int quartZ) const;

  template <typename Resolver>
  auto getBiomeResolver(Resolver &&fallback) const {
    return [this, fb = std::forward<Resolver>(fallback)](
               int quartX, int quartY, int quartZ,
               const auto &sampler) -> std::string_view {
      if (auto blended = blendBiome(quartX, quartY, quartZ);
          blended.has_value()) {
        return *blended;
      }
      return fb(quartX, quartY, quartZ, sampler);
    };
  }

  static double heightToOffset(double height) noexcept;
  // 对齐 Java 26.1 `Blender.generateBorderTicks(WorldGenRegion, ChunkAccess)`：
  // 在 Features 阶段结束时，为旧区块上下边界与新旧区块水平交界处的树叶与流体标记后处理。
  static void generateBorderTicks(const WorldGenRegion &region,
                                  ProtoChunk &chunk);

private:
  static std::int64_t packChunkPos(int chunkX, int chunkZ) noexcept {
    return (static_cast<std::int64_t>(static_cast<std::uint32_t>(chunkZ)) << 32) |
           static_cast<std::int64_t>(static_cast<std::uint32_t>(chunkX));
  }
  static int unpackChunkX(std::int64_t packed) noexcept {
    return static_cast<int>(static_cast<std::int32_t>(packed & 0xffffffff));
  }
  static int unpackChunkZ(std::int64_t packed) noexcept {
    return static_cast<int>(
        static_cast<std::int32_t>((packed >> 32) & 0xffffffff));
  }

  double getBlendingDataHeight(int cellX, int cellY, int cellZ) const noexcept;
  double getBlendingDataDensity(int cellX, int cellY, int cellZ) const noexcept;

  std::unordered_map<std::int64_t, std::shared_ptr<const BlendingData>>
      heightAndBiomeBlendingData_;
  std::unordered_map<std::int64_t, std::shared_ptr<const BlendingData>>
      densityBlendingData_;
};

namespace density_functions {

DensityNodePtr constant(double value);
DensityNodePtr mapped(MappedOp op, DensityNodePtr input);
DensityNodePtr clamp(DensityNodePtr input, double minVal, double maxVal);
DensityNodePtr twoArg(TwoArgOp op, DensityNodePtr a, DensityNodePtr b);
DensityNodePtr yClampedGradient(int fromY, int toY, double fromVal,
                                double toVal);
DensityNodePtr rangeChoice(DensityNodePtr input, double minInclusive,
                           double maxExclusive, DensityNodePtr whenInRange,
                           DensityNodePtr whenOutOfRange);
DensityNodePtr noise(std::string noiseId, double xzScale, double yScale,
                     std::shared_ptr<const NormalNoise> resolved = {});
DensityNodePtr shiftedNoise(DensityNodePtr shiftX, DensityNodePtr shiftY,
                            DensityNodePtr shiftZ, double xzScale,
                            double yScale, std::string noiseId,
                            std::shared_ptr<const NormalNoise> resolved = {});
DensityNodePtr shiftA(std::string noiseId,
                      std::shared_ptr<const NormalNoise> resolved = {});
DensityNodePtr shiftB(std::string noiseId,
                      std::shared_ptr<const NormalNoise> resolved = {});
DensityNodePtr shift(std::string noiseId,
                     std::shared_ptr<const NormalNoise> resolved = {});
DensityNodePtr
weirdScaledSampler(DensityNodePtr input, std::string noiseId,
                   RarityMapperKind mapper,
                   std::shared_ptr<const NormalNoise> resolved = {});
DensityNodePtr oldBlendedNoise(double xzScale, double yScale, double xzFactor,
                               double yFactor, double smearScaleMultiplier,
                               std::shared_ptr<const BlendedNoise> resolved = {});
DensityNodePtr spline(CubicSplinePtr sp);
DensityNodePtr endIslands(std::int64_t seed = 0);
DensityNodePtr findTopSurface(DensityNodePtr density, DensityNodePtr upperBound,
                              int lowerBound, int cellHeight);
DensityNodePtr blendAlpha();
DensityNodePtr blendOffset();
DensityNodePtr blendDensity(DensityNodePtr input);
DensityNodePtr beardifier();
DensityNodePtr marker(MarkerKind kind, DensityNodePtr wrapped);
DensityNodePtr custom(std::shared_ptr<CustomDensityFunction> fn,
                      double minVal, double maxVal);

// 保持子图共享语义的深度访问重写器（用于 `RandomState` 噪声实例绑定与平坦化）。
using NodeTransform =
    std::function<DensityNodePtr(const DensityNodePtr &)>;
DensityNodePtr mapAll(const DensityNodePtr &root,
                      const NodeTransform &nodeVisitor,
                      const std::function<NoiseHolder(const NoiseHolder &)>
                          &noiseVisitor = {});

// 判断密度子图是否可能随 Y 变化；可用于 `ClimateSampler` 剔除 Y 无关通道的逐层重算。
bool dependsOnY(const DensityNode *node) noexcept;

} // namespace density_functions

} // namespace tuff::worldgen
