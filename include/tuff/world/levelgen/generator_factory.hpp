#pragma once
// 26.1 世界生成器与维度生成器工厂：支持 `minecraft:noise`、`minecraft:flat`、
// `minecraft:debug` 以及 `LevelStem.generator` / `biome_source` 的解析与实例化。

#include "tuff/core/nbt.hpp"
#include "tuff/world/block/block.hpp"
#include "tuff/world/level/dimension.hpp"
#include "tuff/world/levelgen/biome_source.hpp"
#include "tuff/world/levelgen/chunk_generator.hpp"
#include "tuff/world/levelgen/climate.hpp"
#include "tuff/world/levelgen/structure.hpp"

#include <array>
#include <cstdint>
#include <filesystem>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace tuff::worldgen {

class NoiseBasedChunkGenerator;
struct NoiseGeneratorSettings;
class WorldgenRegistries;

struct FlatLayerInfo {
  int height = 1;
  std::string blockId = "minecraft:air";
  BlockState state;
};

struct FlatLevelGeneratorSettings {
  std::vector<FlatLayerInfo> layersInfo;
  std::string biomeId = "minecraft:plains";
  bool lakes = false;
  bool features = false;
  // `nullopt` 表示允许全部匹配群系的结构集；空数组表示禁用全部结构。
  std::optional<std::vector<std::string>> structureOverrides;

  // 按自底向上顺序展开每一层对应的方块状态。
  std::vector<BlockState> expandedLayers() const;
};

// 对齐 `net.minecraft.world.level.levelgen.FlatLevelSource`。
class FlatLevelSource final : public ChunkGenerator {
public:
  FlatLevelSource(FlatLevelGeneratorSettings settings,
                  int levelMinY = -64,
                  int levelHeight = 384,
                  const WorldgenRegistries *registries = nullptr);
  ~FlatLevelSource() override;

  int minY() const noexcept override { return levelMinY_; }
  int height() const noexcept override { return levelHeight_; }
  int chunkMinY() const noexcept override { return levelMinY_; }
  int chunkHeight() const noexcept override { return levelHeight_; }
  int seaLevel() const noexcept override { return -63; }

  const FlatLevelGeneratorSettings &settings() const noexcept {
    return settings_;
  }
  int getSpawnHeight(int levelMinY, int levelHeight) const noexcept;
  // 对齐 Java 26.1 `FlatLevelSource.getBaseHeight` (lines 93-105)：
  // 自顶向下扫描平坦层栈（`fillNoiseLayers_`），返回首个满足 `heightmapMatches(type, state)`
  // 的层顶部 `levelMinY_ + layerIdx + 1`，未命中返回 `levelMinY_`。
  int getBaseHeight(int x, int z, HeightmapType type) const noexcept;
  // 对齐 `FlatLevelSource.createState` -> `ChunkGeneratorStructureState.createForFlat`：
  // 固定使用 `concentricRingsSeed = 0`（同时保留 `levelSeed = worldSeed` 用于非同心圆结构）。
  ChunkGeneratorStructureState &
  structureStateForSeed(std::int64_t worldSeed) const;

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

private:
  using StructureStartsMap =
      std::map<std::string, StructureStart, std::less<>>;

  std::shared_ptr<const StructureStartsMap>
  structureStartsAt(ChunkTicketPos chunkPos, std::int64_t worldSeed) const;

  FlatLevelGeneratorSettings settings_;
  int levelMinY_ = -64;
  int levelHeight_ = 384;
  const WorldgenRegistries *registries_ = nullptr;
  std::shared_ptr<const BiomeSource> biomeSource_;
  std::shared_ptr<NoiseBasedChunkGenerator> helperGen_;
  std::vector<std::optional<BlockState>> fillNoiseLayers_;
  std::vector<std::pair<int, BlockState>> fillLayerPlacements_;

  struct StartCacheKey {
    std::int64_t seed = 0;
    std::int32_t x = 0;
    std::int32_t z = 0;
    bool operator==(const StartCacheKey &) const = default;
  };
  struct StartCacheKeyHash {
    std::size_t operator()(const StartCacheKey &k) const noexcept;
  };
  struct StartCacheKeyLess {
    bool operator()(const StartCacheKey &a,
                    const StartCacheKey &b) const noexcept {
      if (a.seed != b.seed)
        return a.seed < b.seed;
      if (a.x != b.x)
        return a.x < b.x;
      return a.z < b.z;
    }
  };
  struct StartCacheShard {
    mutable std::mutex mutex;
    std::map<StartCacheKey, std::shared_ptr<const StructureStartsMap>,
             StartCacheKeyLess>
        map;
  };
  static constexpr std::size_t kStartCacheShards = 16;
  mutable std::array<StartCacheShard, kStartCacheShards> startShards_{};
  mutable std::mutex structureStateMutex_;
  mutable std::map<std::int64_t, std::unique_ptr<ChunkGeneratorStructureState>>
      structureStates_;
};

// 对齐 `net.minecraft.world.level.levelgen.DebugLevelSource`。
class DebugLevelSource final : public ChunkGenerator {
public:
  DebugLevelSource(int levelMinY = 0, int levelHeight = 384,
                   std::string biomeId = "minecraft:plains");

  int minY() const noexcept override { return levelMinY_; }
  int height() const noexcept override { return levelHeight_; }
  int chunkMinY() const noexcept override { return levelMinY_; }
  int chunkHeight() const noexcept override { return levelHeight_; }
  int seaLevel() const noexcept override { return 63; }

  static constexpr int kHeight = 70;
  static constexpr int kBarrierHeight = 60;

  static const std::vector<BlockState> &allStates();
  static int gridWidth() noexcept;
  static int gridHeight() noexcept;
  static BlockState getBlockStateFor(int worldX, int worldZ);

  void createBiomes(WorldGenRegion &region, ProtoChunk &chunk,
                    std::int64_t worldSeed) override;
  void fillFromNoise(WorldGenRegion &region, ProtoChunk &chunk,
                     std::int64_t worldSeed) override;
  void applyBiomeDecoration(WorldGenRegion &region, ProtoChunk &chunk,
                            std::int64_t worldSeed) override;

private:
  int levelMinY_ = 0;
  int levelHeight_ = 384;
  std::string biomeId_ = "minecraft:plains";
};

struct BiomeSourceSpec {
  std::string type;
  std::string fixedBiome;
  std::vector<std::string> checkerboardBiomes;
  int checkerboardScale = 2;
  std::string multiNoisePreset;
  std::vector<std::pair<ClimateParameterPoint, std::string>> multiNoiseEntries;
};

struct LevelStemGeneratorSpec {
  std::string type;
  std::string noiseSettingsId;
  std::optional<nbt::Tag> inlineNoiseSettingsTag;
  std::optional<BiomeSourceSpec> biomeSource;
  std::optional<FlatLevelGeneratorSettings> flatSettings;
};

struct WorldGenSettingsSpec {
  bool generateFeatures = true;
  std::map<std::string, LevelStemGeneratorSpec, std::less<>>
      dimensionGenerators;
};

std::optional<BiomeSourceSpec> parseBiomeSourceCompound(const nbt::Tag &tag);
std::optional<LevelStemGeneratorSpec> parseGeneratorCompound(const nbt::Tag &tag);
// 对齐 26.1 `NoiseGeneratorSettings.DIRECT_CODEC`：解析内联复合 NBT 噪声设定。
NoiseGeneratorSettings
parseNoiseGeneratorSettingsTag(const nbt::Tag &tag,
                               const WorldgenRegistries &registries,
                               std::string_view ctx = "inline");

std::shared_ptr<const BiomeSource>
createBiomeSource(const BiomeSourceSpec &spec);

std::shared_ptr<ChunkGenerator> createChunkGenerator(
    const WorldgenRegistries *registries, std::string_view dimensionId,
    const DimensionTypeSpec &type, const LevelStemGeneratorSpec &spec,
    bool generateFeatures = true);

// 为 26.1 内置维度（overworld / overworld_caves / the_nether / the_end）构造噪声生成器。
// 自定义维度或无法解析的维度返回 nullptr；调用方必须显式报告并保持“缺失区块不生成”。
std::shared_ptr<ChunkGenerator>
createVanillaChunkGenerator(const WorldgenRegistries &registries,
                            std::string_view dimensionId,
                            const DimensionTypeSpec &type);

void registerParsedWorldGenSettings(const std::filesystem::path &worldDir,
                                    WorldGenSettingsSpec spec);
std::optional<WorldGenSettingsSpec>
findParsedWorldGenSettings(const std::filesystem::path &worldDir);

} // namespace tuff::worldgen
