#pragma once
// 对齐 Minecraft Java Edition 26.1 的 `NoiseBasedChunkGenerator.java`：
// 将 `NoiseChunk` 缓存气候采样器、`Aquifer` 含水层、`OreVeinifier` 巨型矿脉、
// 三线性噪声网格插值与 `SurfaceSystem` 地表规则串联为可按世界种子驱动的 `ChunkGenerator` 实现。

#include "tuff/core/hash.hpp"
#include "tuff/world/levelgen/biome_source.hpp"
#include "tuff/world/levelgen/chunk_generator.hpp"
#include "tuff/world/levelgen/feature.hpp"
#include "tuff/world/levelgen/noise_chunk.hpp"
#include "tuff/world/levelgen/structure.hpp"
#include "tuff/world/levelgen/surface_rules.hpp"

#include <array>
#include <atomic>
#include <cstdint>
#include <deque>
#include <functional>
#include <future>
#include <limits>
#include <cstddef>
#include <memory>
#include <mutex>
#include <string_view>
#include <vector>

namespace tuff::worldgen {

class NoiseBasedChunkGenerator final : public ChunkGenerator {
public:
  NoiseBasedChunkGenerator(const WorldgenRegistries &registries,
                           NoiseGeneratorSettings settings,
                           std::shared_ptr<const BiomeSource> biomeSource,
                           int levelMinY = std::numeric_limits<int>::min(),
                           int levelHeight = 0);

  ~NoiseBasedChunkGenerator() override;

  int minY() const noexcept override { return settings_.minY; }
  int height() const noexcept override { return settings_.height; }
  int chunkMinY() const noexcept override { return levelMinY_; }
  int chunkHeight() const noexcept override { return levelHeight_; }
  // 对应 `NoiseBasedChunkGenerator.getSeaLevel()` = `settings.seaLevel()`：
  // S-3 的生成期刷怪谓词（Turtle 等）通过 `WorldGenRegion::seaLevel()` 读取它。
  int seaLevel() const noexcept override { return settings_.seaLevel; }

  const NoiseGeneratorSettings &settings() const noexcept { return settings_; }
  const BiomeSource &biomeSource() const noexcept { return *biomeSource_; }
  const WorldgenRegistries &registries() const noexcept { return registries_; }

  static FluidPicker createFluidPicker(const NoiseGeneratorSettings &settings);

  RandomState &randomStateForSeed(std::int64_t worldSeed) const;
  ChunkGeneratorStructureState &
  structureStateForSeed(std::int64_t worldSeed) const;

  // 基准/测试用：关闭同心圆结构（当前仅要塞）。默认开启，正常生成路径不受影响。
  void setConcentricRingsEnabled(bool enabled);
  // 供超平坦等包装生成器覆盖 `getBaseHeight`（例如 `FlatLevelSource` 的平坦层栈高度），
  // 避免内部结构生成辅助器误采主世界噪声山地高度。
  void setBaseHeightOverride(std::function<int(int, int, HeightmapType)> fn);
  // 供超平坦等包装生成器覆盖 `getBaseColumn`（例如 `FlatLevelSource` 的平坦层栈列），
  // 避免废弃传送门 / 下界化石等结构采样器误读主世界噪声列。
  void setBaseColumnOverride(
      std::function<std::vector<BlockState>(int, int)> fn);

  void createStructures(ProtoChunk &chunk, std::int64_t worldSeed) override;
  void createReferences(WorldGenRegion &region, ProtoChunk &chunk) override;
  void createBiomes(WorldGenRegion &region, ProtoChunk &chunk,
                    std::int64_t worldSeed) override;
  void fillFromNoise(WorldGenRegion &region, ProtoChunk &chunk,
                     std::int64_t worldSeed) override;
  void buildSurface(WorldGenRegion &region, ProtoChunk &chunk,
                    std::int64_t worldSeed) override;
  void applyCarvers(WorldGenRegion &region, ProtoChunk &chunk,
                    std::int64_t worldSeed) override;
  void applyBiomeDecoration(WorldGenRegion &region, ProtoChunk &chunk,
                            std::int64_t worldSeed) override;
  void spawnOriginalMobs(WorldGenRegion &region, ProtoChunk &chunk,
                         std::int64_t worldSeed) override;

  // 按 26.1 `getBaseHeight` / `iterateNoiseColumn`（单个 1×1 cell 列的 `NoiseChunk::forColumn`）
  // 查询指定 `(x, z)` 处满足高度图谓词的最大 `firstAvailable` Y 值（即最高命中方块 y+1，未命中返回 `minY`）。
  int getBaseHeight(int x, int z, HeightmapType type,
                    std::int64_t worldSeed) const;
  // 按 26.1 `getBaseColumn` / `iterateNoiseColumn` 返回覆盖 `[clampedMinY, clampedMinY + clampedHeight)`
  // 的方块状态列；若设置了 `baseColumnOverride_`（如 `FlatLevelSource`），直接返回覆盖列。
  std::vector<BlockState> getBaseColumn(int x, int z,
                                        RandomState &rs) const;
  std::vector<BlockState> getBaseColumn(int x, int z,
                                        std::int64_t worldSeed) const;

private:
  using StructureStartsMap =
      std::map<std::string, StructureStart, std::less<>>;

  NoiseChunk &
  getOrCreateNoiseChunk(ProtoChunk &chunk, RandomState &rs,
                        std::int64_t worldSeed,
                        const WorldGenRegion *region = nullptr,
                        bool requireTerrain = true) const;

  // applyCarvers 的源区块群系与 StructureStarts 都只依赖 (worldSeed, chunkX, chunkZ)，
  // 按 32 分片做有界 memoization。
  struct CarverBiomeKey {
    std::int64_t seed = 0;
    std::int32_t x = 0;
    std::int32_t z = 0;
    bool operator==(const CarverBiomeKey &) const = default;
  };
  struct CarverBiomeKeyHash {
    std::size_t operator()(const CarverBiomeKey &key) const noexcept;
  };
  struct CarverBiomeShard {
    mutable std::mutex mutex;
    phmap::flat_hash_map<CarverBiomeKey, std::uint16_t, CarverBiomeKeyHash> map;
  };
  struct StructureStartsShard {
    mutable std::mutex mutex;
    std::deque<CarverBiomeKey> order;
    phmap::flat_hash_map<CarverBiomeKey,
                         std::shared_ptr<const StructureStartsMap>,
                         CarverBiomeKeyHash>
        map;
    phmap::flat_hash_map<
        CarverBiomeKey,
        std::shared_future<std::shared_ptr<const StructureStartsMap>>,
        CarverBiomeKeyHash>
        inFlight;
  };
  std::string_view carverBiomeAt(ChunkTicketPos pos, std::int64_t worldSeed,
                                 RandomState &rs) const;
  std::uint16_t carverBiomeIdAt(ChunkTicketPos pos, std::int64_t worldSeed,
                                RandomState &rs) const;
  std::shared_ptr<const StructureStartsMap>
  structureStartsAt(ChunkTicketPos pos, std::int64_t worldSeed) const;

  const WorldgenRegistries &registries_;
  NoiseGeneratorSettings settings_;
  std::shared_ptr<const BiomeSource> biomeSource_;
  FluidPicker globalFluidPicker_;
  mutable std::mutex mutex_;
  mutable std::atomic<RandomState *> fastRandomState_{nullptr};
  mutable std::int64_t fastRandomSeed_ = 0;
  mutable std::atomic<ChunkGeneratorStructureState *> fastStructureState_{
      nullptr};
  mutable std::int64_t fastStructureSeed_ = 0;
  mutable phmap::flat_hash_map<std::int64_t, std::unique_ptr<RandomState>>
      randomStates_;
  mutable phmap::flat_hash_map<std::int64_t,
                               std::unique_ptr<ChunkGeneratorStructureState>>
      structureStates_;
  bool concentricRingsEnabled_ = true;
  int levelMinY_ = 0;
  int levelHeight_ = 0;
  mutable std::array<CarverBiomeShard, 32> carverBiomeCache_;
  mutable std::array<StructureStartsShard, 32> structureStartsCache_;
  std::vector<StepFeatureData> featuresPerStep_;
  std::vector<std::vector<const PlacedFeature *>> resolvedFeaturesPerStep_;
  std::vector<std::uint8_t> allowedBiomeMask_;
  std::vector<std::array<std::vector<int>, kDecorationStepCount>>
      biomeStepFeatureIndices_;
  bool hasUniformCarvers_ = false;
  std::vector<const ConfiguredCarver *> uniformCarvers_;
  std::function<int(int, int, HeightmapType)> baseHeightOverride_;
  std::function<std::vector<BlockState>(int, int)> baseColumnOverride_;
};

BaseChunk::OpaqueUniquePtr cloneChunkStructureDataRaw(const void *raw);

} // namespace tuff::worldgen
