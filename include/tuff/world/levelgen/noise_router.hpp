#pragma once
// 对齐 Minecraft Java Edition 26.1 的 15 通道噪声路由（`NoiseRouter`）、
// 噪声生成设定（`NoiseGeneratorSettings`）、官方 JSON 资产注册表（`WorldgenRegistries`）
// 以及按世界种子完成全部噪声与随机工厂实例化的 `RandomState`。
// 之所以将资产加载与 `RandomState` 绑定分离，是因为数据包定义的噪声路由图在服务端启动后只读共享，
// 而不同世界种子（及不同维度）各自独立派生 `NormalNoise`、`BlendedNoise` 与 `EndIslands` 实例。

#include "tuff/core/json.hpp"
#include "tuff/world/block/block.hpp"
#include "tuff/core/flat_hash_map.hpp"
#include "tuff/world/levelgen/carver.hpp"
#include "tuff/world/levelgen/climate.hpp"
#include "tuff/world/levelgen/density_function.hpp"
#include "tuff/world/levelgen/jigsaw.hpp"
#include "tuff/world/levelgen/noise.hpp"
#include "tuff/world/levelgen/random_source.hpp"
#include "tuff/world/levelgen/structure.hpp"
#include "tuff/world/entity/mob_category.hpp"

#include <array>
#include <cstdint>
#include <filesystem>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>

namespace tuff::worldgen {

BlockState parseBlockStateJson(JsonVal v, std::string_view ctx);

struct SurfaceRuleNode;
using SurfaceRuleSourcePtr = std::shared_ptr<const SurfaceRuleNode>;
class SurfaceSystem;
struct PlacedFeature;
struct ConfiguredFeature;
using PlacedFeaturePtr = std::shared_ptr<const PlacedFeature>;
using ConfiguredFeaturePtr = std::shared_ptr<const ConfiguredFeature>;

// 对应 26.1 `NoiseRouter.java` 的 15 条核心密度通道（G-2 气候采样、G-3 地形/含水层/巨型矿脉共同依赖）。
struct NoiseRouter {
  DensityNodePtr barrierNoise;
  DensityNodePtr fluidLevelFloodednessNoise;
  DensityNodePtr fluidLevelSpreadNoise;
  DensityNodePtr lavaNoise;
  DensityNodePtr temperature;
  DensityNodePtr vegetation;
  DensityNodePtr continents;
  DensityNodePtr erosion;
  DensityNodePtr depth;
  DensityNodePtr ridges;
  DensityNodePtr preliminarySurfaceLevel;
  DensityNodePtr finalDensity;
  DensityNodePtr veinToggle;
  DensityNodePtr veinRidged;
  DensityNodePtr veinGap;

  NoiseRouter mapAll(
      const density_functions::NodeTransform &nodeVisitor,
      const std::function<NoiseHolder(const NoiseHolder &)> &noiseVisitor = {})
      const;
};

// 对应 `Climate.Sampler`：由已剥离 `Marker` 包装器的 6 条气候通道构成，用于 G-2 生物群系查找与出生点搜索。
struct ClimateSampler {
  DensityNodePtr temperature;
  DensityNodePtr humidity;
  DensityNodePtr continentalness;
  DensityNodePtr erosion;
  DensityNodePtr depth;
  DensityNodePtr weirdness;
  std::vector<ClimateParameterPoint> spawnTarget;
  std::uint8_t yDependentMask = 0x3F;
  // 6 条气候通道共享的扁平求值器（纯函数子图）；为空时回退到逐通道递归求值。
  std::shared_ptr<const FlatDensityFunction> flat;

  void computeYDependentMask() noexcept;
  ClimateTargetPoint sample(int quartX, int quartY, int quartZ) const;
  Pos findSpawnPosition() const;
};

// 对应 26.1 `NoiseGeneratorSettings`（从 `assets/worldgen26_1/noise_settings/*.json` 解析）。
struct NoiseGeneratorSettings {
  std::string id;
  int minY = -64;
  int height = 384;
  int sizeHorizontal = 1;
  int sizeVertical = 2;
  int seaLevel = 63;
  std::string defaultBlockName = "minecraft:stone";
  std::string defaultFluidName = "minecraft:water";
  BlockState defaultBlockState;
  BlockState defaultFluidState;
  bool aquifersEnabled = true;
  bool oreVeinsEnabled = true;
  bool disableMobGeneration = false;
  bool legacyRandomSource = false;
  std::vector<ClimateParameterPoint> spawnTarget;
  NoiseRouter noiseRouter;
  SurfaceRuleSourcePtr surfaceRule;
};

// 对应 26.1 `MobSpawnSettings.SpawnerData`：加权刷怪表中的一个条目
//（`WeightedList<MobSpawnSettings.SpawnerData>` 的元素）。JSON 形态为扁平对象：
// `{"type": "...", "minCount": n, "maxCount": m, "weight": w}`
//（`Weighted.codec(MapCodec)` 把 `data` 与 `weight` 摊平到同一对象）。
struct MobSpawnerData {
  std::string entityType;
  int minCount = 1;
  int maxCount = 1;
  int weight = 0;
};

// 对应 26.1 `MobSpawnSettings.MobSpawnCost`：势能电荷模型的每实体参数。
struct MobSpawnCost {
  double energyBudget = 0.0;
  double charge = 0.0;
};

// 对应 26.1 `MobSpawnSettings` 中由群系 JSON 提供的部分
//（`spawners` / `spawn_costs` / `creature_spawn_probability`），按群系 id 索引。
// `spawners` 的下标是 `MobCategory` 整数值，顺序同 `MobCategory.java`；
// 缺省类别在资产中总是显式给出空数组，因此这里无需区分「缺失」与「空表」。
struct BiomeSpawnSettings {
  std::array<std::vector<MobSpawnerData>, kMobCategoryCount> spawners;
  // 键为实体资源 ID（`minecraft:enderman` 等）；只有配置了势能预算的群系才非空。
  std::map<std::string, MobSpawnCost, std::less<>> spawnCosts;
  // 字段缺省时取 `MobSpawnSettings.DEFAULT_CREATURE_SPAWN_PROBABILITY = 0.1F`。
  float creatureSpawnProbability = 0.1f;

  const std::vector<MobSpawnerData> &spawns(MobCategory category) const {
    return spawners[mobCategoryIndex(category)];
  }
  const MobSpawnCost *spawnCost(std::string_view entityType) const {
    const auto it = spawnCosts.find(entityType);
    return it == spawnCosts.end() ? nullptr : &it->second;
  }
};

// 对应 26.1 `StructureSpawnOverride.BoundingBoxType`：`piece` 匹配单个结构片段包围盒，
// `full` 匹配整个结构包围盒。
enum class StructureSpawnBoundingBox : std::uint8_t { Piece, Structure };

constexpr std::string_view
structureSpawnBoundingBoxName(StructureSpawnBoundingBox box) noexcept {
  return box == StructureSpawnBoundingBox::Piece ? "piece" : "full";
}

// 对应 26.1 `StructureSpawnOverride`（`bounding_box` + `spawns`）。
struct StructureSpawnOverride {
  StructureSpawnBoundingBox boundingBox = StructureSpawnBoundingBox::Piece;
  std::vector<MobSpawnerData> spawns;
};

// 对应 26.1 `StructureSpawnSettings`：结构可对 8 个类别分别给出覆盖表。
// 之所以用 `std::optional` 而不是「空 vector」，是为了区分原版中的两种语义：
//   * `nullopt`  —— 该类别无覆盖，`mobsAt` 回退到目标坐标的生物群系表；
//   * 空 vector —— 该类别被显式覆盖为「禁止刷怪」（`ancient_city` / `trial_chambers` 全 8 类空表）。
struct StructureSpawnSettings {
  std::array<std::optional<StructureSpawnOverride>, kMobCategoryCount> overrides;

  const StructureSpawnOverride *overrideFor(MobCategory category) const {
    const auto &slot = overrides[mobCategoryIndex(category)];
    return slot ? &*slot : nullptr;
  }
};

struct BiomeGenerationSettings {
  std::vector<std::string> carvers;
  std::array<std::vector<std::string>, 11> features;
  std::vector<const ConfiguredCarver *> resolvedCarvers;
  phmap::flat_hash_set<std::string, AnkerlStringHash, std::equal_to<>>
      allFeatureSet;
};

// 从官方导出的 `assets/worldgen26_1/` 目录加载全部只读 `biome`、`noise`、`density_function`、
// `configured_carver`、`tags/biome` 与 `noise_settings` 等世界生成注册表。
class WorldgenRegistries {
public:
  static constexpr std::uint16_t kInvalidBiomeId = 0xFFFFu;

  WorldgenRegistries() = default;
  WorldgenRegistries(const WorldgenRegistries &other);
  WorldgenRegistries &operator=(const WorldgenRegistries &other);
  WorldgenRegistries(WorldgenRegistries &&) noexcept = default;
  WorldgenRegistries &operator=(WorldgenRegistries &&) noexcept = default;

  static WorldgenRegistries loadFromDirectory(
      const std::filesystem::path &worldgenDir);

  const NoiseParameters *findNoise(std::string_view id) const;
  const DensityNodePtr *findDensityFunction(std::string_view id) const;
  const NoiseGeneratorSettings *findNoiseSettings(std::string_view id) const;
  const BiomeClimateProperties *findBiomeClimate(std::string_view id) const;
  const BiomeGenerationSettings *findBiomeGeneration(std::string_view id) const;
  const ConfiguredCarver *findCarver(std::string_view id) const;
  const std::vector<std::string> *findCarverTag(std::string_view tagId) const;
  const std::vector<std::string> *findBiomeTag(std::string_view tagId) const;
  const StructureDefinition *findStructure(std::string_view id) const;
  const StructureSetDefinition *findStructureSet(std::string_view id) const;
  const StructureProcessorList *findProcessorList(std::string_view id) const;
  const StructureTemplatePool *findTemplatePool(std::string_view id) const;
  const StructureTemplateCache *templateCache() const noexcept {
    return templateCache_.get();
  }
  const PlacedFeature *findPlacedFeature(std::string_view id) const;
  const ConfiguredFeature *findConfiguredFeature(std::string_view id) const;
  // 26.1 `MobSpawnSettings` / `StructureSpawnSettings` 查询（S-0）。
  // S-2 的 `mobsAt` / S-3 的区块生成期生成 / S-4 的 `PotentialCalculator` 直接使用这些指针。
  const BiomeSpawnSettings *findBiomeSpawnSettings(std::string_view biomeId) const;
  const BiomeSpawnSettings *
  biomeSpawnSettingsById(std::uint16_t id) const noexcept {
    return id < biomeSpawnsById_.size() ? biomeSpawnsById_[id] : nullptr;
  }
  const StructureSpawnSettings *
  findStructureSpawnSettings(std::string_view structureId) const;
  bool biomeMatches(std::string_view biomeId,
                    std::string_view biomeOrTagSelector) const;

  std::uint16_t findBiomeId(std::string_view id) const noexcept;
  std::size_t biomeCount() const noexcept { return biomeNames_.size(); }
  std::string_view biomeName(std::uint16_t id) const noexcept {
    return id < biomeNames_.size() ? biomeNames_[id] : std::string_view{};
  }
  const BiomeClimateProperties *
  biomeClimateById(std::uint16_t id) const noexcept {
    return id < biomeClimatesById_.size() ? biomeClimatesById_[id] : nullptr;
  }
  const BiomeGenerationSettings *
  biomeGenerationById(std::uint16_t id) const noexcept {
    return id < biomeGenerationsById_.size() ? biomeGenerationsById_[id]
                                             : nullptr;
  }
  bool buildBiomeSelectorMask(std::span<const std::string> selectors,
                              std::vector<std::uint64_t> &outWords) const;
  const std::vector<std::uint64_t> *findBiomeTagMask(std::string_view tagId) const;
  static bool biomeMatchesMask(std::uint16_t biomeId,
                               std::span<const std::uint64_t> maskWords) noexcept {
    if (biomeId == kInvalidBiomeId)
      return false;
    const std::size_t word = static_cast<std::size_t>(biomeId) >> 6u;
    return word < maskWords.size() &&
           ((maskWords[word] >> (biomeId & 63u)) & 1ULL) != 0ULL;
  }

  const std::map<std::string, NoiseParameters, std::less<>> &noises() const {
    return noises_;
  }
  const std::map<std::string, DensityNodePtr, std::less<>> &
  densityFunctions() const {
    return densityFunctions_;
  }
  const std::map<std::string, NoiseGeneratorSettings, std::less<>> &
  noiseSettings() const {
    return noiseSettings_;
  }
  const std::map<std::string, BiomeClimateProperties, std::less<>> &
  biomeClimates() const {
    return biomeClimates_;
  }
  const std::map<std::string, BiomeGenerationSettings, std::less<>> &
  biomeGenerations() const {
    return biomeGenerations_;
  }
  const std::map<std::string, ConfiguredCarver, std::less<>> &carvers() const {
    return carvers_;
  }
  const std::map<std::string, std::vector<std::string>, std::less<>> &
  carverTags() const {
    return carverTags_;
  }
  const std::map<std::string, std::vector<std::string>, std::less<>> &
  biomeTags() const {
    return biomeTags_;
  }
  const std::map<std::string, StructureDefinition, std::less<>> &
  structures() const {
    return structures_;
  }
  const std::map<std::string, StructureSetDefinition, std::less<>> &
  structureSets() const {
    return structureSets_;
  }
  const std::map<std::string, StructureProcessorList, std::less<>> &
  processorLists() const {
    return processorLists_;
  }
  const std::map<std::string, StructureTemplatePool, std::less<>> &
  templatePools() const {
    return templatePools_;
  }
  const std::map<std::string, PlacedFeaturePtr, std::less<>> &
  placedFeatures() const {
    return placedFeatures_;
  }
  const std::map<std::string, ConfiguredFeaturePtr, std::less<>> &
  configuredFeatures() const {
    return configuredFeatures_;
  }
  const std::map<std::string, BiomeSpawnSettings, std::less<>> &
  biomeSpawnSettings() const {
    return biomeSpawns_;
  }
  const std::map<std::string, StructureSpawnSettings, std::less<>> &
  structureSpawnSettings() const {
    return structureSpawns_;
  }

private:
  template <class T>
  using StringHashMap =
      FlatHashMap<std::string_view, T, TransparentStringHash, std::equal_to<>>;

  void rebuildLookupIndices();

  std::map<std::string, NoiseParameters, std::less<>> noises_;
  std::map<std::string, DensityNodePtr, std::less<>> densityFunctions_;
  std::map<std::string, NoiseGeneratorSettings, std::less<>> noiseSettings_;
  std::map<std::string, BiomeClimateProperties, std::less<>> biomeClimates_;
  std::map<std::string, BiomeGenerationSettings, std::less<>> biomeGenerations_;
  std::map<std::string, ConfiguredCarver, std::less<>> carvers_;
  std::map<std::string, std::vector<std::string>, std::less<>> carverTags_;
  std::map<std::string, std::vector<std::string>, std::less<>> biomeTags_;
  std::map<std::string, StructureDefinition, std::less<>> structures_;
  std::map<std::string, StructureSetDefinition, std::less<>> structureSets_;
  std::map<std::string, StructureProcessorList, std::less<>> processorLists_;
  std::map<std::string, StructureTemplatePool, std::less<>> templatePools_;
  std::shared_ptr<const StructureTemplateCache> templateCache_;
  std::map<std::string, PlacedFeaturePtr, std::less<>> placedFeatures_;
  std::map<std::string, ConfiguredFeaturePtr, std::less<>> configuredFeatures_;
  std::map<std::string, BiomeSpawnSettings, std::less<>> biomeSpawns_;
  std::map<std::string, StructureSpawnSettings, std::less<>> structureSpawns_;

  StringHashMap<const NoiseParameters *> noiseIdx_;
  StringHashMap<const DensityNodePtr *> densityFunctionIdx_;
  StringHashMap<const NoiseGeneratorSettings *> noiseSettingsIdx_;
  StringHashMap<const BiomeClimateProperties *> biomeClimateIdx_;
  StringHashMap<const BiomeGenerationSettings *> biomeGenerationIdx_;
  StringHashMap<const ConfiguredCarver *> carverIdx_;
  StringHashMap<const std::vector<std::string> *> carverTagIdx_;
  StringHashMap<const std::vector<std::string> *> biomeTagIdx_;
  StringHashMap<const StructureDefinition *> structureIdx_;
  StringHashMap<const StructureSetDefinition *> structureSetIdx_;
  StringHashMap<const StructureProcessorList *> processorListIdx_;
  StringHashMap<const StructureTemplatePool *> templatePoolIdx_;
  StringHashMap<const PlacedFeature *> placedFeatureIdx_;
  StringHashMap<const ConfiguredFeature *> configuredFeatureIdx_;
  StringHashMap<const BiomeSpawnSettings *> biomeSpawnIdx_;
  StringHashMap<const StructureSpawnSettings *> structureSpawnIdx_;

  std::vector<std::string_view> biomeNames_;
  StringHashMap<std::uint16_t> biomeIdByName_;
  std::vector<const BiomeClimateProperties *> biomeClimatesById_;
  std::vector<const BiomeGenerationSettings *> biomeGenerationsById_;
  std::vector<const BiomeSpawnSettings *> biomeSpawnsById_;
  std::size_t biomeTagStrideWords_ = 0;
  StringHashMap<std::vector<std::uint64_t>> biomeTagMasks_;
};

// 按世界种子绑定全部噪声与派生随机工厂（对齐 26.1 `RandomState.java`）。
class RandomState {
public:
  static RandomState create(const NoiseGeneratorSettings &settings,
                            const WorldgenRegistries &registries,
                            std::int64_t seed);
  ~RandomState();
  RandomState(RandomState &&) noexcept;
  RandomState &operator=(RandomState &&) noexcept;
  RandomState(const RandomState &) = delete;
  RandomState &operator=(const RandomState &) = delete;

  std::shared_ptr<const NormalNoise> getOrCreateNoise(std::string_view noiseId);
  PositionalRandomFactory getOrCreateRandomFactory(std::string_view name);
  SurfaceSystem &surfaceSystem(const NoiseGeneratorSettings &settings);

  const NoiseRouter &router() const noexcept { return router_; }
  const ClimateSampler &sampler() const noexcept { return sampler_; }
  const PositionalRandomFactory &aquiferRandom() const noexcept {
    return aquiferRandom_;
  }
  const PositionalRandomFactory &oreRandom() const noexcept {
    return oreRandom_;
  }
  const PositionalRandomFactory &positionalRandom() const noexcept {
    return random_;
  }
  std::int64_t seed() const noexcept { return seed_; }
  bool isPreliminarySurfacePure() const noexcept {
    return preliminarySurfacePure_;
  }
  bool tryGetPreliminarySurface(int quartX, int quartZ,
                                int &outLevel) const noexcept;
  void putPreliminarySurface(int quartX, int quartZ, int level) const noexcept;

  struct CornerColumnKey {
    std::int32_t cellX = 0;
    std::int32_t cellZ = 0;
    std::int16_t cellNoiseMinY = 0;
    std::uint16_t cellCountY = 0;
    std::uint16_t cellWidth = 0;
    std::uint16_t cellHeight = 0;
    std::uint16_t interpCount = 0;

    friend bool operator==(const CornerColumnKey &,
                           const CornerColumnKey &) = default;
  };

  bool areInterpolatedSubtreesPure() const noexcept {
    return interpolatedSubtreesPure_;
  }
  bool tryConsumeCornerColumn(const CornerColumnKey &key,
                              std::span<double> outValues) const;
  void produceCornerColumn(const CornerColumnKey &key, std::uint8_t users,
                           std::span<const double> values) const;

private:
  RandomState(const NoiseGeneratorSettings &settings,
              const WorldgenRegistries &registries, std::int64_t seed);

  std::int64_t seed_ = 0;
  bool preliminarySurfacePure_ = false;
  bool interpolatedSubtreesPure_ = false;
  const WorldgenRegistries *registries_ = nullptr;
  PositionalRandomFactory random_;
  PositionalRandomFactory aquiferRandom_;
  PositionalRandomFactory oreRandom_;
  FlatHashMap<std::string, std::shared_ptr<const NormalNoise>,
              TransparentStringHash, std::equal_to<>>
      noiseInstances_;
  FlatHashMap<std::string, PositionalRandomFactory, TransparentStringHash,
              std::equal_to<>>
      positionalRandoms_;
  NoiseRouter router_;
  ClimateSampler sampler_;
  std::unique_ptr<SurfaceSystem> surfaceSystem_;
  struct CacheMutexes;
  mutable std::unique_ptr<CacheMutexes> cacheMutexes_;
};

} // namespace tuff::worldgen
