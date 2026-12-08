#pragma once
// 对齐 Minecraft Java Edition 26.1 的结构放置、结构生成、边界盒与地形适应系统：
// 包含 `BoundingBox`、`StructurePlacement`（`RandomSpread` / `ConcentricRings` / 频率衰减 / 互斥区）、
// `StructureSet`、`StructureDefinition`、`ChunkGeneratorStructureState`、
// `StructureStart`、`StructurePiece` 与 24×24×24 高斯核地形适应节点 `Beardifier`。
// 全部结构与结构集参数均从游戏资源文件（`assets/worldgen26_1/structure*`）加载，不硬编码配置表。

#include "tuff/core/json.hpp"
#include "tuff/core/nbt.hpp"
#include "tuff/world/block/block.hpp"
#include "tuff/world/level/chunk_lifecycle.hpp"
#include "tuff/world/level/engine_types.hpp"
#include "tuff/world/levelgen/density_function.hpp"
#include "tuff/world/levelgen/random_source.hpp"
#include "tuff/world/levelgen/value_providers.hpp"

#include <array>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace tuff {
// 结构缓存挂在 BaseChunk::structureStartsRaw() 的不透明指针上；此处只前置声明，
// 避免世界生成头反向包含区块存储头（chunk_section.hpp）。
class BaseChunk;
struct WorldTagBundle;
} // namespace tuff

namespace tuff::worldgen {

class BiomeSource;
struct ClimateSampler;
class ChunkGenerator;
class NoiseChunk;
class ProtoChunk;
class RandomState;
class WorldGenRegion;
class WorldgenRegistries;
struct NoiseGeneratorSettings;
struct StructureTemplate;

enum class DecorationStep : std::uint8_t {
  RawGeneration = 0,
  Lakes = 1,
  LocalModifications = 2,
  UndergroundStructures = 3,
  SurfaceStructures = 4,
  Strongholds = 5,
  UndergroundOres = 6,
  UndergroundDecoration = 7,
  FluidSprings = 8,
  VegetalDecoration = 9,
  TopLayerModification = 10,
};

inline constexpr std::size_t kDecorationStepCount = 11;

DecorationStep parseDecorationStep(std::string_view name);

enum class TerrainAdjustment : std::uint8_t {
  None,
  Bury,
  BeardThin,
  BeardBox,
  Encapsulate,
};

TerrainAdjustment parseTerrainAdjustment(std::string_view name);

enum class StructureType : std::uint8_t {
  Jigsaw,
  BuriedTreasure,
  DesertPyramid,
  EndCity,
  Fortress,
  Igloo,
  JungleTemple,
  Mineshaft,
  NetherFossil,
  OceanMonument,
  OceanRuin,
  RuinedPortal,
  Shipwreck,
  Stronghold,
  SwampHut,
  WoodlandMansion,
};

enum class SpreadType : std::uint8_t {
  Linear,
  Triangular,
};

enum class FrequencyReductionMethod : std::uint8_t {
  Default,
  LegacyType1,
  LegacyType2,
  LegacyType3,
};

enum class LiquidSettings : std::uint8_t {
  IgnoreWaterlogging,
  ApplyWaterlogging,
};

struct BoundingBox {
  int minX = 0;
  int minY = 0;
  int minZ = 0;
  int maxX = 0;
  int maxY = 0;
  int maxZ = 0;

  static BoundingBox fromCorners(Pos a, Pos b) noexcept;
  static BoundingBox orientBox(int footX, int footY, int footZ, int offX,
                               int offY, int offZ, int width, int height,
                               int depth, Direction dir) noexcept;

  int xSpan() const noexcept { return maxX - minX + 1; }
  int ySpan() const noexcept { return maxY - minY + 1; }
  int zSpan() const noexcept { return maxZ - minZ + 1; }
  int centerX() const noexcept { return minX + (xSpan() / 2); }
  int centerY() const noexcept { return minY + (ySpan() / 2); }
  int centerZ() const noexcept { return minZ + (zSpan() / 2); }

  bool isInside(int x, int y, int z) const noexcept {
    return x >= minX && x <= maxX && y >= minY && y <= maxY && z >= minZ &&
           z <= maxZ;
  }
  bool intersects(const BoundingBox &o) const noexcept {
    return maxX >= o.minX && minX <= o.maxX && maxZ >= o.minZ &&
           minZ <= o.maxZ && maxY >= o.minY && minY <= o.maxY;
  }
  bool intersectsXZ(int x0, int z0, int x1, int z1) const noexcept {
    return maxX >= x0 && minX <= x1 && maxZ >= z0 && minZ <= z1;
  }
  BoundingBox moved(int dx, int dy, int dz) const noexcept {
    return {minX + dx, minY + dy, minZ + dz, maxX + dx, maxY + dy, maxZ + dz};
  }
  BoundingBox inflatedBy(int amount) const noexcept {
    return {minX - amount, minY - amount, minZ - amount,
            maxX + amount, maxY + amount, maxZ + amount};
  }
  void encapsulate(const BoundingBox &o) noexcept;
  void encapsulate(Pos p) noexcept;
};

struct JigsawJunction {
  int sourceX = 0;
  int sourceGroundY = 0;
  int sourceZ = 0;
  int deltaY = 0;
  bool destProjectionRigid = true;
};

enum class ProceduralPieceType : std::uint8_t {
  None = 0,

  // Surface / template-assisted
  DesertPyramid,
  JungleTemple,
  SwampHut,
  Shipwreck,
  OceanRuin,
  RuinedPortal,
  EndCity,
  WoodlandMansion,

  // Mineshaft (4)
  MineshaftRoom,
  MineshaftCorridor,
  MineshaftCrossing,
  MineshaftStairs,

  // NetherFortress (15)
  FortressBridgeCrossing,
  FortressBridgeEndFiller,
  FortressBridgeStraight,
  FortressCastleCorridorStairs,
  FortressCastleCorridorTBalcony,
  FortressCastleEntrance,
  FortressCastleSmallCorridor,
  FortressCastleSmallCorridorCrossing,
  FortressCastleSmallCorridorLeftTurn,
  FortressCastleSmallCorridorRightTurn,
  FortressCastleStalkRoom,
  FortressMonsterThrone,
  FortressRoomCrossing,
  FortressStairsRoom,
  FortressStart,

  // Stronghold (13)
  StrongholdChestCorridor,
  StrongholdFillerCorridor,
  StrongholdFiveCrossing,
  StrongholdLeftTurn,
  StrongholdLibrary,
  StrongholdPortalRoom,
  StrongholdPrisonHall,
  StrongholdRightTurn,
  StrongholdRoomCrossing,
  StrongholdStairsDown,
  StrongholdStart,
  StrongholdStraight,
  StrongholdStraightStairsDown,

  // OceanMonument (12)
  MonumentBuilding,
  MonumentCoreRoom,
  MonumentDoubleXRoom,
  MonumentDoubleXYRoom,
  MonumentDoubleYRoom,
  MonumentDoubleYZRoom,
  MonumentDoubleZRoom,
  MonumentEntryRoom,
  MonumentPenthouse,
  MonumentSimpleRoom,
  MonumentSimpleTopRoom,
  MonumentWingRoom,

  // Template-assisted surface/underground structures
  BuriedTreasure,
  Igloo,
  NetherFossil,
};

struct RulePredicate {
  enum class Kind : std::uint8_t {
    AlwaysTrue,
    BlockMatch,
    BlockStateMatch,
    TagMatch,
    RandomBlockMatch,
    RandomBlockStateMatch,
  };
  Kind kind = Kind::AlwaysTrue;
  std::string blockOrTag;
  BlockState matchState;
  float probability = 1.0f;
  const Block *resolvedBlock = nullptr;
  std::uint16_t resolvedTagId = 0xFFFFu;
  bool resolved = false;

  void prepare() noexcept;
  bool test(const BlockState &state, RandomSource &rng,
            const WorldTagBundle *tags = nullptr) const;
};

struct PosRulePredicate {
  enum class Kind : std::uint8_t {
    AlwaysTrue,
    LinearPos,
    AxisAlignedLinearPos,
  };
  Kind kind = Kind::AlwaysTrue;
  float minChance = 0.0f;
  float maxChance = 0.0f;
  int minDist = 0;
  int maxDist = 0;
  std::uint8_t axis = 1; // 0 = x, 1 = y, 2 = z

  bool test(Pos inTemplatePos, Pos worldPos, Pos worldRef,
            RandomSource &rng) const noexcept;
};

struct BlockEntityModifier {
  enum class Kind : std::uint8_t {
    Passthrough,
    Clear,
    AppendStatic,
    AppendLoot,
  };
  Kind kind = Kind::Passthrough;
  std::string lootTable;
  std::optional<nbt::Tag> staticData;

  void apply(RandomSource &rng, std::optional<nbt::Tag> &nbt) const;
};

struct ProcessorRule {
  RulePredicate inputPredicate;
  RulePredicate locationPredicate;
  PosRulePredicate positionPredicate;
  BlockState outputState;
  BlockEntityModifier blockEntityModifier;
};

struct StructureProcessor {
  enum class Kind : std::uint8_t {
    Rule,
    BlockRot,
    ProtectedBlocks,
    Capped,
    BlackstoneReplace,
    LavaSubmerged,
    BlockAge,
    Nop,
  };
  Kind kind = Kind::Nop;
  std::vector<ProcessorRule> rules;
  float integrity = 1.0f;
  float mossiness = 0.0f;
  std::string rotTag;
  std::string protectedTag;
  int capLimit = 0;
  IntProvider capLimitProvider = IntProvider::constant(0);
  bool hasCapLimitProvider = false;
  std::vector<StructureProcessor> delegate;
};

struct StructureProcessorList {
  std::string id;
  std::vector<StructureProcessor> processors;
};

struct StructurePiece {
  enum class Kind : std::uint8_t {
    PoolElement,
    SimpleBoxFill,
    TemplatePlacement,
    ProceduralPiece,
  };

  struct PoolChildElement {
    bool isFeature = false;
    bool overwriteAirOnly = false;
    std::string templateId;
    std::string processorListId;
    std::vector<StructureProcessor> inlineProcessors;
    std::optional<LiquidSettings> overrideLiquidSettings;
  };

  Kind kind = Kind::PoolElement;
  mutable BoundingBox boundingBox;
  int groundLevelDelta = 0;
  bool rigidProjection = true;
  Rotation rotation = Rotation::None;
  Mirror mirror = Mirror::None;
  Pos position{};
  Pos pivot{};
  std::optional<Pos> referencePos;
  LiquidSettings liquidSettings = LiquidSettings::ApplyWaterlogging;
  bool overwriteAirOnly = false;
  bool ignoreEntities = false;
  std::string templateId;
  std::string processorListId;
  std::vector<StructureProcessor> inlineProcessors;
  std::vector<PoolChildElement> poolChildren;
  BlockState fillBlock; // used when kind == SimpleBoxFill
  std::vector<JigsawJunction> junctions;

  // Procedural piece fields (used when kind == ProceduralPiece)
  ProceduralPieceType proceduralType = ProceduralPieceType::None;
  Direction orientation = Direction::North;
  int genDepth = 0;
  int variant = 0;
  mutable std::uint32_t flags = 0;
  float integrity = 1.0f;
  std::string lootTable;
  std::vector<int> extraData;
  struct PieceStateMutex {
    mutable std::mutex mtx;
    PieceStateMutex() noexcept = default;
    PieceStateMutex(const PieceStateMutex &) noexcept {}
    PieceStateMutex &operator=(const PieceStateMutex &) noexcept {
      return *this;
    }
    PieceStateMutex(PieceStateMutex &&) noexcept {}
    PieceStateMutex &operator=(PieceStateMutex &&) noexcept { return *this; }
  };

  mutable int cachedHeightPosition = -1;
  mutable bool hasCachedHeightPosition = false;
  mutable PieceStateMutex mutableStateMutex_{};

  std::unique_lock<std::mutex> lockMutableState() const {
    return std::unique_lock<std::mutex>(mutableStateMutex_.mtx);
  }

  BoundingBox readBoundingBox() const noexcept {
    std::lock_guard<std::mutex> lock(mutableStateMutex_.mtx);
    return boundingBox;
  }

  StructurePiece lockedCopy() const {
    std::lock_guard<std::mutex> lock(mutableStateMutex_.mtx);
    return *this;
  }

  bool tryCommitSettledHeight(const BoundingBox &newBox,
                              int newCachedHeight) const noexcept {
    std::lock_guard<std::mutex> lock(mutableStateMutex_.mtx);
    if (hasCachedHeightPosition)
      return false;
    boundingBox = newBox;
    cachedHeightPosition = newCachedHeight;
    hasCachedHeightPosition = true;
    return true;
  }

  bool isCloseToChunk(ChunkTicketPos pos, int padding) const noexcept {
    const int minBlockX = pos.x * 16 - padding;
    const int minBlockZ = pos.z * 16 - padding;
    const BoundingBox bb = readBoundingBox();
    return bb.intersectsXZ(minBlockX, minBlockZ, minBlockX + 15 + 2 * padding,
                           minBlockZ + 15 + 2 * padding);
  }
};

struct StructureStart {
  std::string structureId;
  ChunkTicketPos chunkPos{};
  TerrainAdjustment terrainAdjustment = TerrainAdjustment::None;
  std::vector<StructurePiece> pieces;
  int references = 0;

  bool isValid() const noexcept { return !pieces.empty(); }
  BoundingBox calculateBoundingBox() const noexcept;
};

// 对应 26.1 ChunkAccess.structureStarts / structureReferences：StructureManager 的底层容器。
// 它原本匿名在 src/worldgen/noise_chunk_generator.cpp 中；提升为公共类型后，
// ProtoChunk 与 WorldChunk 仍共享同一个 opaque 缓存（BaseChunk::structureStartsRaw()，
// 晋升时只做一次深拷贝，不复制几何），而运行期结构查询（StructureManager.getStructureAt
// 与 NaturalSpawner.mobsAt）可以按真实类型只读访问，不需要「永远返回空」的镜像实现。
struct ChunkStructureData {
  // 键是结构资源 ID（minecraft:fortress 等），与 StructureStart::structureId 一致。
  std::map<std::string, StructureStart, std::less<>> starts;
  // 键是结构资源 ID，值是「本区块引用了哪些区块的结构起点」（StructureReferences）。
  // 对应 26.1 StructureStart 的 references 语义：只有在被引用区块里读取起点，
  // 才能避免把邻区结构误判为落在本区块。
  std::map<std::string, std::vector<ChunkTicketPos>, std::less<>> references;
  bool startsPopulated = false;
  bool referencesPopulated = false;
};

// 与 BaseChunk::OpaqueUniquePtr 完全等价的删除器类型（见 chunk_section.hpp）。
using ChunkStructureDataPtr = std::unique_ptr<void, void (*)(void *)>;

void deleteChunkStructureData(void *ptr) noexcept;
// 取得（必要时创建）区块的结构缓存，对应 ChunkAccess.getStartForStructure 的写入前置
// 与结构生成期的 ensureChunkStructureData。
ChunkStructureData &chunkStructureData(tuff::BaseChunk &chunk);
// 只读查询；区块没有结构缓存时返回 nullptr（绝不创建）。
const ChunkStructureData *findChunkStructureData(const tuff::BaseChunk &chunk);
// 写入结构起点，对应 StructureManager.setStartForStructure。
// 无效起点（无 pieces，即 StructureStart.INVALID_START）与原版一样不写入。
bool setStructureStart(tuff::BaseChunk &chunk, StructureStart start);
// 追加结构引用，对应 StructureManager.addReferenceForStructure；重复引用按原版 LongSet 去重。
void addStructureReference(tuff::BaseChunk &chunk, std::string_view structureId,
                           ChunkTicketPos source);
// 序列化/反序列化区块 `"structures"` NBT 复合标签（`starts` + `References`），
// 供 ProtoChunk、WorldChunkManager 与离线 Anvil 导入共用。
nbt::Tag encodeChunkStructureDataTag(
    const ChunkStructureData *data,
    const std::map<std::string, std::vector<std::int64_t>, std::less<>>
        *legacyReferences = nullptr);
ChunkStructureData decodeChunkStructureDataTag(const nbt::Tag &structuresTag);

// 对齐 `Beardifier.java`：使用 24×24×24 预计算高斯核与快速平方根倒数 (`6910469410427058090LL`)
// 调整结构件周围地形密度。
class Beardifier final : public CustomDensityFunction {
public:
  struct Rigid {
    BoundingBox box;
    TerrainAdjustment terrainAdjustment = TerrainAdjustment::None;
    int groundLevelDelta = 0;
  };

  static std::shared_ptr<Beardifier> empty();
  static std::shared_ptr<Beardifier>
  forChunk(const std::vector<const StructureStart *> &starts,
           ChunkTicketPos chunkPos);

  Beardifier(std::vector<Rigid> pieces, std::vector<JigsawJunction> junctions,
             std::optional<BoundingBox> affectedBox);

  double compute(const DensityFunctionContext &ctx) override;
  void fillArray(double *output, std::size_t count,
                 DensityContextProvider &provider) override;
  bool intersectsBox(int minX, int minY, int minZ, int maxX, int maxY,
                     int maxZ) const noexcept override {
    if (!affectedBox_)
      return false;
    return !(maxX < affectedBox_->minX || minX > affectedBox_->maxX ||
             maxY < affectedBox_->minY || minY > affectedBox_->maxY ||
             maxZ < affectedBox_->minZ || minZ > affectedBox_->maxZ);
  }

  bool isEmpty() const noexcept { return !affectedBox_.has_value(); }
  const std::vector<Rigid> &pieces() const noexcept { return pieces_; }
  const std::vector<JigsawJunction> &junctions() const noexcept {
    return junctions_;
  }

private:
  std::vector<Rigid> pieces_;
  std::vector<JigsawJunction> junctions_;
  std::optional<BoundingBox> affectedBox_;
};

// 从 `assets/worldgen26_1/structure/*.json` 解析的结构定义。
struct StructureDefinition {
  std::string id;
  StructureType type = StructureType::Jigsaw;
  std::vector<std::string> biomeSelectors; // biome IDs or "#tag"
  DecorationStep step = DecorationStep::SurfaceStructures;
  TerrainAdjustment terrainAdjustment = TerrainAdjustment::None;

  // Jigsaw fields
  std::string startPool;
  std::string startJigsawName;
  int size = 0;
  HeightProvider startHeight;
  bool useExpansionHack = false;
  std::optional<HeightmapType> projectStartToHeightmap;
  int maxDistanceHorizontal = 80;
  int maxDistanceVertical = 2048;
  int dimensionPaddingBottom = 0;
  int dimensionPaddingTop = 0;
  LiquidSettings liquidSettings = LiquidSettings::ApplyWaterlogging;

  // Non-jigsaw data-driven fields (nether_fossil / ocean_ruin / shipwreck / ruined_portal / mineshaft)
  HeightProvider fossilHeight;
  bool isBeached = false;
  float largeProbability = 0.3f;
  float clusterProbability = 0.9f;
  std::string oceanRuinTemp = "cold";
  std::string mineshaftType = "normal";
  struct RuinedPortalSetup {
    std::string placement = "on_land_surface";
    float airPocketProbability = 0.5f;
    float mossiness = 0.2f;
    bool overgrown = false;
    bool vines = false;
    bool canBeCold = true;
    bool replaceWithBlackstone = false;
    float weight = 1.0f;
  };
  std::vector<RuinedPortalSetup> portalSetups;

  // Pool aliases (`random`, `direct`, `random_group`) parsed cleanly in jigsaw.
  struct PoolAliasEntry {
    enum class Kind : std::uint8_t { Direct, Random, RandomGroup };
    Kind kind = Kind::Direct;
    std::string alias;
    std::string target;
    struct WeightedTarget {
      std::string target;
      int weight = 1;
    };
    std::vector<WeightedTarget> weighted;
    struct GroupEntry {
      std::vector<PoolAliasEntry> entries;
      int weight = 1;
    };
    std::vector<GroupEntry> groups;
  };
  std::vector<PoolAliasEntry> poolAliases;
};

struct ExclusionZoneConfig {
  std::string otherSetId;
  int chunkCount = 1;
};

enum class StructurePlacementKind : std::uint8_t {
  RandomSpread,
  ConcentricRings,
};

struct StructurePlacementConfig {
  StructurePlacementKind kind = StructurePlacementKind::RandomSpread;
  Pos locateOffset{0, 0, 0};
  FrequencyReductionMethod frequencyReductionMethod =
      FrequencyReductionMethod::Default;
  float frequency = 1.0f;
  int salt = 0;
  std::optional<ExclusionZoneConfig> exclusionZone;

  // RandomSpread
  int spacing = 1;
  int separation = 0;
  SpreadType spreadType = SpreadType::Linear;

  // ConcentricRings
  int distance = 32;
  int spread = 3;
  int count = 128;
  std::string preferredBiomesSelector;

  ChunkTicketPos getPotentialStructureChunk(std::int64_t worldSeed, int sourceX,
                                            int sourceZ) const noexcept;
  bool applyAdditionalChunkRestrictions(int sourceX, int sourceZ,
                                        std::int64_t worldSeed) const noexcept;
  Pos getLocatePos(ChunkTicketPos chunkPos) const noexcept {
    return Pos{(chunkPos.x << 4) + locateOffset.x, locateOffset.y,
               (chunkPos.z << 4) + locateOffset.z};
  }
};

struct StructureSelectionEntry {
  std::string structureId;
  int weight = 1;
};

struct StructureSetDefinition {
  std::string id;
  std::vector<StructureSelectionEntry> structures;
  StructurePlacementConfig placement;
};

// 对齐 `ChunkGeneratorStructureState.java`：负责筛选与维度 `BiomeSource` 匹配的 `StructureSet`，
// 计算 `ConcentricRings` 要塞同心圆环坐标表与结构互斥判定。
class ChunkGeneratorStructureState {
public:
  ChunkGeneratorStructureState(std::int64_t levelSeed,
                               std::int64_t concentricRingsSeed,
                               const WorldgenRegistries &registries,
                               const BiomeSource &biomeSource,
                               const ClimateSampler &sampler,
                               bool includeConcentricRings = true);

  std::int64_t levelSeed() const noexcept { return levelSeed_; }
  const std::vector<const StructureSetDefinition *> &
  possibleStructureSets() const noexcept {
    return possibleStructureSets_;
  }

  void ensureStructuresGenerated() const;
  bool isStructureChunk(const StructureSetDefinition &set, int chunkX,
                        int chunkZ) const;
  bool hasStructureChunkInRange(std::string_view structureSetId, int chunkX,
                                int chunkZ, int range) const;
  const std::vector<ChunkTicketPos> *
  getRingPositionsFor(const StructureSetDefinition &set) const;

private:
  std::vector<ChunkTicketPos>
  generateRingPositions(const StructurePlacementConfig &placement) const;

  std::int64_t levelSeed_ = 0;
  std::int64_t concentricRingsSeed_ = 0;
  bool includeConcentricRings_ = true;
  const WorldgenRegistries &registries_;
  const BiomeSource &biomeSource_;
  const ClimateSampler &sampler_;
  std::vector<const StructureSetDefinition *> possibleStructureSets_;
  mutable std::mutex mutex_;
  mutable bool generated_ = false;
  mutable std::map<std::string, std::vector<ChunkTicketPos>, std::less<>>
      ringPositions_;
};

StructureDefinition parseStructureDefinitionJson(JsonVal v,
                                                 std::string_view id);
StructureSetDefinition parseStructureSetJson(JsonVal v, std::string_view id);

} // namespace tuff::worldgen
