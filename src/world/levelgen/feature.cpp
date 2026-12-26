#include "tuff/world/levelgen/feature.hpp"

#include "tuff/core/json.hpp"
#include "tuff/core/shapes.hpp"
#include "tuff/world/block/block_tags.hpp"
#include "tuff/world/block/random_tick.hpp"
#include "tuff/world/level/chunk_map.hpp"
#include "tuff/world/levelgen/chunk_generator.hpp"
#include "tuff/world/levelgen/noise_chunk_generator.hpp"
#include "tuff/world/levelgen/noise_router.hpp"

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstdint>
#include <map>
#include <numeric>
#include <set>
#include <stdexcept>
#include <string>
#include <unordered_set>
#include <vector>

namespace tuff::worldgen {

namespace feature_detail {

BlockState regionGetBlockState(const WorldGenRegion &region, int x, int y,
                               int z) noexcept {
  if (y < region.minY() || y >= region.maxY())
    return airState();
  const BaseChunk *chunk =
      region.getChunkIfAllowed(x >> 4, z >> 4, ChunkStatusId::Empty);
  if (!chunk)
    return airState();
  if (chunk->isWorldChunk() && chunk->resizeMutex != nullptr) [[unlikely]] {
    std::shared_lock<std::shared_mutex> lock(*chunk->resizeMutex);
    return chunk->getBlockState(x, y, z);
  }
  return chunk->getBlockState(x, y, z);
}

FluidState regionGetFluidState(const WorldGenRegion &region, int x, int y,
                               int z) noexcept {
  if (y < region.minY() || y >= region.maxY())
    return FluidState{};
  const BaseChunk *chunk =
      region.getChunkIfAllowed(x >> 4, z >> 4, ChunkStatusId::Empty);
  if (!chunk)
    return FluidState{};
  if (chunk->isWorldChunk() && chunk->resizeMutex != nullptr) [[unlikely]] {
    std::shared_lock<std::shared_mutex> lock(*chunk->resizeMutex);
    return chunk->getFluidState(x, y, z);
  }
  return chunk->getFluidState(x, y, z);
}

int regionGetHeight(const WorldGenRegion &region, HeightmapType type, int x,
                    int z) noexcept {
  const BaseChunk *chunk =
      region.getChunkIfAllowed(x >> 4, z >> 4, ChunkStatusId::Empty);
  if (!chunk)
    return region.minY();
  // `chunkHeight` 返回最高占用方块 Y（`firstAvailable - 1`），
  // 而原版 `LevelReader::getHeight` / 高度图修饰器要求 `firstAvailable`（+1）。
  return chunkHeight(*const_cast<BaseChunk *>(chunk), type, x, z) + 1;
}

bool regionSetBlockState(WorldGenRegion &region, int x, int y, int z,
                         const BlockState &state, int flags) {
  if (!region.ensureCanWrite(x, y, z))
    return false;
  return region.setBlockState(x, y, z, state, flags);
}

void regionMarkPosForPostprocessing(WorldGenRegion &region, int x, int y,
                                    int z) {
  if (!region.ensureCanWrite(x, y, z))
    return;
  if (BaseChunk *chunk =
          region.getChunkIfAllowed(x >> 4, z >> 4, ChunkStatusId::Empty)) {
    if (chunk->isProtoChunk())
      static_cast<ProtoChunk *>(chunk)->markPosForPostprocessing(x, y, z);
  }
}

void regionScheduleBlockTick(WorldGenRegion &region, int x, int y, int z,
                             const Block &block, int delay) {
  if (!region.ensureCanWrite(x, y, z))
    return;
  if (BaseChunk *chunk =
          region.getChunkIfAllowed(x >> 4, z >> 4, ChunkStatusId::Empty)) {
    if (chunk->isProtoChunk()) {
      static_cast<ProtoChunk *>(chunk)->blockTicks().push_back(
          terrain::SavedTick{std::string(block.name()), x, y, z, delay, 0});
    }
  }
}

void regionScheduleFluidTick(WorldGenRegion &region, int x, int y, int z,
                             const Fluid &fluid, int delay) {
  if (!region.ensureCanWrite(x, y, z))
    return;
  if (BaseChunk *chunk =
          region.getChunkIfAllowed(x >> 4, z >> 4, ChunkStatusId::Empty)) {
    if (chunk->isProtoChunk()) {
      static_cast<ProtoChunk *>(chunk)->fluidTicks().push_back(
          terrain::SavedTick{std::string(fluid.name()), x, y, z, delay, 0});
    }
  }
}

// Matches Java 26.1 `BlockStateBase.isFaceSturdy(..., direction, type)` via
// `getBlockSupportShape` (`BlockBehaviour.java:298`, `SupportType.java:12-34`).
// `faceSturdy` already overrides LeavesBlock (empty) and MudBlock/SoulSandBlock
// (full block); here we also account for `SnowLayerBlock` (`SHAPES[layers]`
// where 8 layers is a full 16px block and 1..7 layers has a full bottom face)
// and `ChorusFlowerBlock` (`Block.column(14, 0, 15)`, never full on any face).
bool blockMatchesFaceSturdy(const BlockState &s, Direction d,
                            SupportType type) noexcept {
  if (s.is(Blocks::SNOW)) {
    const std::string_view layers = s.getView("layers");
    if (layers == "8")
      return true;
    if (d == Direction::Down)
      return true;
    if (d == Direction::Up)
      return false;
    // Horizontal faces of 1..7-layer snow have height 2..14 (< 16), never Full or Rigid.
    if (type == SupportType::Full || type == SupportType::Rigid)
      return false;
    // Center support requires y in [0, 10] -> layers >= 5.
    return layers == "5" || layers == "6" || layers == "7";
  }
  if (s.is(Blocks::CHORUS_FLOWER)) {
    if (type == SupportType::Full || type == SupportType::Rigid)
      return false;
    return d == Direction::Down;
  }
  return faceSturdy(s, d, type);
}

bool blockMatchesFaceSturdyUp(const BlockState &s) noexcept {
  return blockMatchesFaceSturdy(s, Direction::Up, SupportType::Full);
}

bool isBlockSolidState(const BlockState &state) {
  return blocksMotion(state) || state.is(Blocks::COBWEB) ||
         state.is(Blocks::BAMBOO_SAPLING);
}

} // namespace feature_detail

namespace {

constexpr double kPi = 3.14159265358979323846;

int floorInt(double v) noexcept {
  const int i = static_cast<int>(v);
  return v < static_cast<double>(i) ? i - 1 : i;
}

int ceilInt(double v) noexcept {
  const int i = static_cast<int>(v);
  return v > static_cast<double>(i) ? i + 1 : i;
}

double lerpDouble(double t, double a, double b) noexcept {
  return a + t * (b - a);
}

std::string normId(std::string_view id) {
  if (id.find(':') != std::string_view::npos)
    return std::string(id);
  return "minecraft:" + std::string(id);
}

JsonVal asObj(JsonVal v, std::string_view ctx) {
  if (!v.isObject())
    throw std::runtime_error("Expected object in " + std::string(ctx));
  return v;
}

JsonVal req(JsonVal obj, const char *key, std::string_view ctx) {
  JsonVal val = obj[key];
  if (!val)
    throw std::runtime_error("Missing '" + std::string(key) + "' in " +
                             std::string(ctx));
  return val;
}

std::string asStr(JsonVal v, std::string_view ctx) {
  if (!v.isString())
    throw std::runtime_error("Expected string in " + std::string(ctx));
  return v.asString();
}

double asNum(JsonVal v, std::string_view ctx) {
  if (!v.isNumber())
    throw std::runtime_error("Expected number in " + std::string(ctx));
  return v.asDouble();
}

int asInt(JsonVal v, std::string_view ctx) {
  return static_cast<int>(asNum(v, ctx));
}

bool asBool(JsonVal v, std::string_view ctx) {
  if (!v.isBool())
    throw std::runtime_error("Expected bool in " + std::string(ctx));
  return v.asBool();
}

const PerlinSimplexNoise &biomeInfoNoise() {
  static const PerlinSimplexNoise kNoise = []() {
    LegacyRandomSource rng(2345LL);
    const std::array<int, 1> octaves{0};
    return PerlinSimplexNoise(rng, octaves);
  }();
  return kNoise;
}

HeightmapType parseHeightmapTypeStr(std::string_view s) {
  if (s == "WORLD_SURFACE_WG")
    return HeightmapType::WorldSurfaceWG;
  if (s == "WORLD_SURFACE")
    return HeightmapType::WorldSurface;
  if (s == "OCEAN_FLOOR_WG")
    return HeightmapType::OceanFloorWG;
  if (s == "OCEAN_FLOOR")
    return HeightmapType::OceanFloor;
  if (s == "MOTION_BLOCKING")
    return HeightmapType::MotionBlocking;
  if (s == "MOTION_BLOCKING_NO_LEAVES")
    return HeightmapType::MotionBlockingNoLeaves;
  return HeightmapType::WorldSurfaceWG;
}

inline BlockState safeGetBlockState(const WorldGenRegion &region, int x, int y,
                                    int z) noexcept {
  return feature_detail::regionGetBlockState(region, x, y, z);
}

inline FluidState safeGetFluidState(const WorldGenRegion &region, int x, int y,
                                    int z) noexcept {
  return feature_detail::regionGetFluidState(region, x, y, z);
}

inline int safeGetHeight(const WorldGenRegion &region, HeightmapType type,
                         int x, int z) noexcept {
  return feature_detail::regionGetHeight(region, type, x, z);
}

inline bool safeSetBlockState(WorldGenRegion &region, int x, int y, int z,
                              const BlockState &state, int flags = 2) {
  return feature_detail::regionSetBlockState(region, x, y, z, state, flags);
}

inline bool isFaceSturdyUpApprox(const BlockState &s) noexcept {
  return feature_detail::blockMatchesFaceSturdyUp(s);
}

class ConstWorldGenRegionAccess final : public FeatureBlockAccess {
public:
  explicit ConstWorldGenRegionAccess(const WorldGenRegion &region) noexcept
      : region_(region) {}
  int minY() const noexcept override { return region_.minY(); }
  int maxLocalRawBrightness(Pos pos) const override {
    return region_.maxLocalRawBrightness(pos);
  }
  int maxY() const noexcept override { return region_.maxY(); }
  BlockState getBlockState(int x, int y, int z) const noexcept override {
    return feature_detail::regionGetBlockState(region_, x, y, z);
  }
  FluidState getFluidState(int x, int y, int z) const noexcept override {
    return feature_detail::regionGetFluidState(region_, x, y, z);
  }
  int getHeight(HeightmapType type, int x, int z) const noexcept override {
    return feature_detail::regionGetHeight(region_, type, x, z);
  }
  bool setBlockState(int, int, int, const BlockState &, int) override {
    return false;
  }
  const WorldTagBundle &tagBundle() const noexcept override {
    return region_.tagBundle();
  }

private:
  const WorldGenRegion &region_;
};

bool isDoublePlant(const BlockState &state) {
  return state.is(Blocks::TALL_GRASS) || state.is(Blocks::LARGE_FERN) ||
         state.is(Blocks::TALL_SEAGRASS) || state.is(Blocks::SMALL_DRIPLEAF) ||
         state.is(Blocks::SUNFLOWER) || state.is(Blocks::LILAC) ||
         state.is(Blocks::PEONY) || state.is(Blocks::ROSE_BUSH) ||
         state.is(Blocks::PITCHER_PLANT);
}

bool canSurvivePlacement(const FeatureBlockAccess &region,
                         const BlockState &state, Pos pos) {
  const BlockState below = region.getBlockState(pos.x, pos.y - 1, pos.z);
  if (state.is(Blocks::RED_MUSHROOM) || state.is(Blocks::BROWN_MUSHROOM)) {
    return region.hasTag(below, BlockTag::OverridesMushroomLightRequirement) ||
           (isSolidRenderState(below) && region.maxLocalRawBrightness(pos) < 13);
  }
  if (isDoublePlant(state) && state.getView("half") == "upper")
    return below.is(state.block()) && below.getView("half") == "lower";
  // Fruit blocks have no substrate requirement. Their patches use a separate
  // placement filter, unlike stems.
  if (state.is(Blocks::MELON) || state.is(Blocks::PUMPKIN))
    return true;
  if (state.is(Blocks::MOSS_CARPET))
    return !below.isAir();
  if (state.is(Blocks::LEAF_LITTER))
    return faceSturdy(below, Direction::Up, SupportType::Full);
  if (state.is(Blocks::HANGING_ROOTS))
    return faceSturdy(region.getBlockState(pos.x, pos.y + 1, pos.z),
                      Direction::Down, SupportType::Full);
  if (state.is(Blocks::BAMBOO) || state.is(Blocks::BAMBOO_SAPLING))
    return region.hasTag(below, BlockTag::SupportsBamboo);
  if (state.is(Blocks::MANGROVE_PROPAGULE)) {
    if (state.getView("hanging") == "true")
      return region.hasTag(region.getBlockState(pos.x, pos.y + 1, pos.z),
                           BlockTag::SupportsHangingMangrovePropagule);
    return region.hasTag(below, BlockTag::SupportsMangrovePropagule);
  }
  if (state.is(Blocks::BIG_DRIPLEAF))
    return below.is(Blocks::BIG_DRIPLEAF) || below.is(Blocks::BIG_DRIPLEAF_STEM) ||
           region.hasTag(below, BlockTag::SupportsBigDripleaf);
  if (state.is(Blocks::BIG_DRIPLEAF_STEM)) {
    const auto above = region.getBlockState(pos.x, pos.y + 1, pos.z);
    return (below.is(Blocks::BIG_DRIPLEAF_STEM) ||
            region.hasTag(below, BlockTag::SupportsBigDripleaf)) &&
           (above.is(Blocks::BIG_DRIPLEAF_STEM) || above.is(Blocks::BIG_DRIPLEAF));
  }
  if (state.is(Blocks::SPORE_BLOSSOM)) {
    const BlockState above = region.getBlockState(pos.x, pos.y + 1, pos.z);
    return faceSturdy(above, Direction::Down, SupportType::Center) &&
           !region.getFluidState(pos.x, pos.y, pos.z)
                .getType()
                .isSame(Fluids::water());
  }
  if (state.is(Blocks::PALE_HANGING_MOSS)) {
    const BlockState above = region.getBlockState(pos.x, pos.y + 1, pos.z);
    return above.is(Blocks::PALE_HANGING_MOSS) ||
           faceSturdy(above, Direction::Down, SupportType::Full);
  }
  if (state.is(Blocks::CAVE_VINES) || state.is(Blocks::CAVE_VINES_PLANT)) {
    const BlockState above = region.getBlockState(pos.x, pos.y + 1, pos.z);
    return above.is(Blocks::CAVE_VINES) ||
           above.is(Blocks::CAVE_VINES_PLANT) ||
           faceSturdy(above, Direction::Down, SupportType::Full);
  }
  if (state.is(Blocks::WEEPING_VINES) || state.is(Blocks::WEEPING_VINES_PLANT)) {
    const auto above = region.getBlockState(pos.x, pos.y + 1, pos.z);
    return above.is(Blocks::WEEPING_VINES) || above.is(Blocks::WEEPING_VINES_PLANT) ||
           faceSturdy(above, Direction::Down, SupportType::Full);
  }
  if (state.is(Blocks::TWISTING_VINES) || state.is(Blocks::TWISTING_VINES_PLANT))
    return below.is(Blocks::TWISTING_VINES) || below.is(Blocks::TWISTING_VINES_PLANT) ||
           faceSturdy(below, Direction::Up, SupportType::Full);
  if (state.is(Blocks::SUGAR_CANE)) {
    if (below.is(Blocks::SUGAR_CANE))
      return true;
    if (!region.hasTag(below, BlockTag::SupportsSugarCane)) {
      return false;
    }
    for (Direction d : {Direction::North, Direction::South, Direction::West,
                        Direction::East}) {
      const Pos adj = pos.relative(d);
      if (region.getFluidState(adj.x, adj.y - 1, adj.z).getType().isSame(Fluids::water()) ||
          region.hasTag(region.getBlockState(adj.x, adj.y - 1, adj.z),
                        BlockTag::SupportsSugarCaneAdjacently)) {
        return true;
      }
    }
    return false;
  }
  if (state.is(Blocks::CACTUS)) {
    for (Direction d : {Direction::North, Direction::South, Direction::West,
                        Direction::East}) {
      const Pos p = pos.relative(d);
      if (feature_detail::isBlockSolidState(region.getBlockState(p.x, p.y, p.z)) ||
          region.getFluidState(p.x, p.y, p.z).getType().isSame(Fluids::lava()))
        return false;
    }
    return (below.is(Blocks::CACTUS) ||
            region.hasTag(below, BlockTag::SupportsCactus)) &&
           !region.getBlockState(pos.x, pos.y + 1, pos.z).block().isLiquid();
  }
  if (state.is(Blocks::CACTUS_FLOWER)) {
    return region.hasTag(below, BlockTag::SupportOverrideCactusFlower) ||
           faceSturdy(below, Direction::Up, SupportType::Center);
  }
  if (state.is(Blocks::AZALEA) || state.is(Blocks::FLOWERING_AZALEA)) {
    return region.hasTag(below, BlockTag::SupportsAzalea);
  }
  if (state.is(Blocks::WITHER_ROSE)) {
    return region.hasTag(below, BlockTag::SupportsWitherRose);
  }
  if (state.is(Blocks::LILY_PAD)) {
    const FluidState belowFluid = region.getFluidState(pos.x, pos.y - 1, pos.z);
    const FluidState atFluid = region.getFluidState(pos.x, pos.y, pos.z);
    return (belowFluid.isSourceOfType(Fluids::water()) ||
            region.hasTag(below, BlockTag::SupportsLilyPad)) &&
           atFluid.isEmpty();
  }
  if (state.is(Blocks::SMALL_DRIPLEAF)) {
    return region.hasTag(below, BlockTag::SupportsSmallDripleaf) ||
           (region.getFluidState(pos.x, pos.y, pos.z)
                .isSourceOfType(Fluids::water()) &&
            region.hasTag(below, BlockTag::SupportsVegetation));
  }
  if (state.is(Blocks::PALE_MOSS_CARPET)) {
    if (state.hasProperty("bottom") && state.getView("bottom") == "false") {
      return below.is(Blocks::PALE_MOSS_CARPET) &&
             below.getView("bottom") == "true";
    }
    return !below.isAir();
  }
  if (state.is(Blocks::SEAGRASS) || state.is(Blocks::TALL_SEAGRASS)) {
    if (state.is(Blocks::TALL_SEAGRASS)) {
      const auto fluid = region.getFluidState(pos.x, pos.y, pos.z);
      if (!fluid.getType().isSame(Fluids::water()) || !fluid.isFull())
        return false;
    }
    return !region.hasTag(below, BlockTag::CannotSupportSeagrass) &&
           faceSturdy(below, Direction::Up, SupportType::Full);
  }
  if (state.is(Blocks::KELP) || state.is(Blocks::KELP_PLANT))
    return !region.hasTag(below, BlockTag::CannotSupportKelp) &&
           (below.is(Blocks::KELP) || below.is(Blocks::KELP_PLANT) ||
            faceSturdy(below, Direction::Up, SupportType::Full));
  if (state.is(Blocks::SEA_PICKLE)) {
    const auto &shape = collisionShape(below);
    return std::any_of(shape.begin(), shape.end(),
                       [](const auto &box) { return box.y1 >= 16.0; }) ||
           faceSturdy(below, Direction::Up, SupportType::Full);
  }
  if (state.is(Blocks::DEAD_BUSH) || state.is(Blocks::SHORT_DRY_GRASS) ||
      state.is(Blocks::TALL_DRY_GRASS)) {
    return region.hasTag(below, BlockTag::SupportsDryVegetation);
  }
  if (region.hasTag(state, BlockTag::Saplings) ||
      region.hasTag(state, BlockTag::Flowers) ||
      state.is(Blocks::SHORT_GRASS) || state.is(Blocks::TALL_GRASS) ||
      state.is(Blocks::FERN) || state.is(Blocks::LARGE_FERN) ||
      state.is(Blocks::SWEET_BERRY_BUSH) || state.is(Blocks::BUSH) ||
      state.is(Blocks::FIREFLY_BUSH) || state.is(Blocks::WILDFLOWERS) ||
      state.is(Blocks::PINK_PETALS)) {
    return region.hasTag(below, BlockTag::SupportsVegetation);
  }
  if (state.is(Blocks::CRIMSON_ROOTS))
    return region.hasTag(below, BlockTag::SupportsCrimsonRoots);
  if (state.is(Blocks::WARPED_ROOTS))
    return region.hasTag(below, BlockTag::SupportsWarpedRoots);
  if (state.is(Blocks::NETHER_SPROUTS))
    return region.hasTag(below, BlockTag::SupportsNetherSprouts);
  if (state.is(Blocks::CRIMSON_FUNGUS))
    return region.hasTag(below, BlockTag::SupportsCrimsonFungus);
  if (state.is(Blocks::WARPED_FUNGUS))
    return region.hasTag(below, BlockTag::SupportsWarpedFungus);
  if (state.is(Blocks::NETHER_WART))
    return region.hasTag(below, BlockTag::SupportsNetherWart);
  if (state.is(Blocks::SOUL_FIRE)) {
    return region.hasTag(below, BlockTag::SoulFireBaseBlocks);
  }
  if (state.is(Blocks::FIRE)) {
    if (faceSturdy(below, Direction::Up, SupportType::Full))
      return true;
    for (Direction d : {Direction::Down, Direction::Up, Direction::North,
                        Direction::South, Direction::West, Direction::East}) {
      const Pos np = pos.relative(d);
      if (region.getBlockState(np.x, np.y, np.z).block().metadata().ignitedByLava)
        return true;
    }
    return false;
  }
  if (state.is(Blocks::SNOW)) {
    if (region.hasTag(below, BlockTag::CannotSupportSnowLayer))
      return false;
    if (region.hasBlockTag(below, "minecraft:support_override_snow_layer")
            .value_or(false)) {
      return true;
    }
    return faceSturdy(below, Direction::Up, SupportType::Full) ||
           below.block().isLeaves() ||
           (below.is(Blocks::SNOW) && below.getView("layers") == "8");
  }
  return !below.isAir();
}

bool biomeShouldFreeze(const WorldgenRegistries &reg, std::string_view biomeId,
                       const WorldGenRegion &region, Pos pos, int seaLevel,
                       bool checkNeighbors = true) {
  const auto *bc = reg.findBiomeClimate(biomeId);
  if (bc && bc->warmEnoughToRain(pos.x, pos.y, pos.z, seaLevel))
    return false;
  if (pos.y < region.minY() || pos.y >= region.maxY())
    return false;
  if (region.blockBrightness(pos) >= 10)
    return false;
  const BlockState s = safeGetBlockState(region, pos.x, pos.y, pos.z);
  const FluidState fs = safeGetFluidState(region, pos.x, pos.y, pos.z);
  if (!(fs.is(Fluids::water()) && s.is(Blocks::WATER)))
    return false;
  if (!checkNeighbors)
    return true;
  auto isWaterAt = [&](int x, int y, int z) {
    return safeGetFluidState(region, x, y, z)
        .getType()
        .isSame(Fluids::water());
  };
  const bool surroundedByWater =
      isWaterAt(pos.x - 1, pos.y, pos.z) &&
      isWaterAt(pos.x + 1, pos.y, pos.z) &&
      isWaterAt(pos.x, pos.y, pos.z - 1) &&
      isWaterAt(pos.x, pos.y, pos.z + 1);
  return !surroundedByWater;
}

bool biomeShouldSnow(const WorldgenRegistries &reg, std::string_view biomeId,
                     const WorldGenRegion &region, Pos pos, int seaLevel) {
  const auto *bc = reg.findBiomeClimate(biomeId);
  if (bc && (!bc->hasPrecipitation ||
             bc->warmEnoughToRain(pos.x, pos.y, pos.z, seaLevel))) {
    return false;
  }
  if (pos.y < region.minY() || pos.y >= region.maxY())
    return false;
  if (region.blockBrightness(pos) >= 10)
    return false;
  const BlockState s = safeGetBlockState(region, pos.x, pos.y, pos.z);
  return (s.isAir() || s.is(Blocks::SNOW)) &&
         feature_detail::survivesPlacement(region, Blocks::SNOW.defaultState(), pos);
}

void placeMossyCarpetAt(WorldGenRegion &region, Pos pos, RandomSource &rng,
                        int flags) {
  auto canSupportAtFace = [&](Pos p, Direction d) {
    if (d == Direction::Up)
      return false;
    const Pos np = p.relative(d);
    return faceSturdy(safeGetBlockState(region, np.x, np.y, np.z),
                      opposite(d), SupportType::Full);
  };
  auto wallPropForDir = [](Direction d) -> std::string_view {
    switch (d) {
    case Direction::North:
      return "north";
    case Direction::East:
      return "east";
    case Direction::South:
      return "south";
    case Direction::West:
      return "west";
    default:
      return "";
    }
  };
  auto getUpdatedState = [&](BlockState state, Pos p, bool createSides) {
    const BlockState aboveState = safeGetBlockState(region, p.x, p.y + 1, p.z);
    const BlockState belowState = safeGetBlockState(region, p.x, p.y - 1, p.z);
    const bool isBase = state.getView("bottom") == "true";
    createSides = createSides || isBase;
    for (Direction d : {Direction::North, Direction::East,
                        Direction::South, Direction::West}) {
      const std::string_view prop = wallPropForDir(d);
      std::string_view side = "none";
      if (canSupportAtFace(p, d)) {
        side = createSides ? "low" : state.getView(prop);
        if (side == "low") {
          if (aboveState.is(Blocks::PALE_MOSS_CARPET) &&
              aboveState.getView(prop) != "none" &&
              aboveState.getView("bottom") != "true") {
            side = "tall";
          }
          if (!isBase && belowState.is(Blocks::PALE_MOSS_CARPET) &&
              belowState.getView(prop) == "none") {
            side = "none";
          }
        }
      }
      state = state.with(prop, side);
    }
    return state;
  };
  auto hasFaces = [](const BlockState &s) {
    if (s.getView("bottom") == "true")
      return true;
    for (const char *prop : {"north", "east", "south", "west"}) {
      if (s.getView(prop) != "none")
        return true;
    }
    return false;
  };

  const BlockState adjusted =
      getUpdatedState(Blocks::PALE_MOSS_CARPET.defaultState(), pos, true);
  safeSetBlockState(region, pos.x, pos.y, pos.z, adjusted, flags);

  const Pos above{pos.x, pos.y + 1, pos.z};
  const BlockState abovePrev =
      safeGetBlockState(region, above.x, above.y, above.z);
  const bool isMossAbove = abovePrev.is(Blocks::PALE_MOSS_CARPET);
  BlockState topper = airState();
  if ((!isMossAbove || abovePrev.getView("bottom") != "true") &&
      (isMossAbove || abovePrev.isAir() ||
       abovePrev.block().metadata().replaceable)) {
    BlockState aboveState = getUpdatedState(
        Blocks::PALE_MOSS_CARPET.defaultState().with("bottom", "false"), above,
        true);
    for (Direction d : {Direction::North, Direction::East,
                        Direction::South, Direction::West}) {
      const std::string_view prop = wallPropForDir(d);
      if (aboveState.getView(prop) != "none" && !rng.nextBoolean())
        aboveState = aboveState.with(prop, "none");
    }
    if (hasFaces(aboveState) && !(aboveState == abovePrev))
      topper = aboveState;
  }
  if (!topper.isAir()) {
    safeSetBlockState(region, above.x, above.y, above.z, topper, flags);
    const BlockState updatedBottom = getUpdatedState(adjusted, pos, true);
    safeSetBlockState(region, pos.x, pos.y, pos.z, updatedBottom, flags);
  }
}

Pos parseOffsetArray(JsonVal obj, std::string_view ctx) {
  if (JsonVal arr = obj["offset"]; arr && arr.isArray()) {
    if (arr.size() >= 3) {
      return Pos{asInt(arr.at(0), ctx), asInt(arr.at(1), ctx),
                 asInt(arr.at(2), ctx)};
    }
  }
  return Pos{0, 0, 0};
}

std::vector<std::string> parseStringOrArrayIds(JsonVal v,
                                               std::string_view ctx) {
  std::vector<std::string> out;
  if (v.isString()) {
    out.push_back(normId(v.asStringView()));
  } else if (v.isArray()) {
    for (JsonVal el : v.items())
      out.push_back(normId(asStr(el, ctx)));
  }
  return out;
}

RulePredicate parseOreRulePredicate(JsonVal v, std::string_view ctx) {
  const JsonVal obj = asObj(v, ctx);
  RulePredicate pred;
  const std::string type =
      normId(asStr(req(obj, "predicate_type", ctx), ctx));
  if (type == "minecraft:tag_match") {
    pred.kind = RulePredicate::Kind::TagMatch;
    pred.blockOrTag = normId(asStr(req(obj, "tag", ctx), ctx));
  } else if (type == "minecraft:block_match") {
    pred.kind = RulePredicate::Kind::BlockMatch;
    pred.blockOrTag = normId(asStr(req(obj, "block", ctx), ctx));
  } else if (type == "minecraft:blockstate_match" ||
             type == "minecraft:block_state_match") {
    pred.kind = RulePredicate::Kind::BlockStateMatch;
    pred.matchState = parseBlockStateJson(req(obj, "block_state", ctx), ctx);
  } else if (type == "minecraft:random_block_match") {
    pred.kind = RulePredicate::Kind::RandomBlockMatch;
    pred.blockOrTag = normId(asStr(req(obj, "block", ctx), ctx));
    pred.probability =
        static_cast<float>(asNum(req(obj, "probability", ctx), ctx));
  } else if (type == "minecraft:random_blockstate_match" ||
             type == "minecraft:random_block_state_match") {
    pred.kind = RulePredicate::Kind::RandomBlockStateMatch;
    pred.matchState = parseBlockStateJson(req(obj, "block_state", ctx), ctx);
    pred.probability =
        static_cast<float>(asNum(req(obj, "probability", ctx), ctx));
  }
  pred.prepare();
  return pred;
}

BlockPredicate parseBlockPredicateJson(JsonVal v, std::string_view ctx) {
  const JsonVal obj = asObj(v, ctx);
  BlockPredicate pred;
  pred.offset = parseOffsetArray(obj, ctx);
  const std::string type = normId(asStr(req(obj, "type", ctx), ctx));
  if (type == "minecraft:true") {
    pred.kind = BlockPredicate::Kind::AlwaysTrue;
  } else if (type == "minecraft:all_of") {
    pred.kind = BlockPredicate::Kind::AllOf;
    for (JsonVal c : req(obj, "predicates", ctx).items())
      pred.children.push_back(parseBlockPredicateJson(c, ctx));
  } else if (type == "minecraft:any_of") {
    pred.kind = BlockPredicate::Kind::AnyOf;
    for (JsonVal c : req(obj, "predicates", ctx).items())
      pred.children.push_back(parseBlockPredicateJson(c, ctx));
  } else if (type == "minecraft:not") {
    pred.kind = BlockPredicate::Kind::Not;
    pred.children.push_back(
        parseBlockPredicateJson(req(obj, "predicate", ctx), ctx));
  } else if (type == "minecraft:matching_blocks") {
    pred.kind = BlockPredicate::Kind::MatchingBlocks;
    pred.ids = parseStringOrArrayIds(req(obj, "blocks", ctx), ctx);
    pred.resolved = true;
    for (const auto &bid : pred.ids) {
      if (const Block *b = findBlockByName(bid))
        pred.resolvedBlocks.push_back(b);
    }
  } else if (type == "minecraft:matching_block_tag") {
    pred.kind = BlockPredicate::Kind::MatchingBlockTag;
    pred.tag = normId(asStr(req(obj, "tag", ctx), ctx));
    pred.resolvedTagId = findBlockTagId(pred.tag);
    pred.resolved = true;
  } else if (type == "minecraft:matching_fluids") {
    pred.kind = BlockPredicate::Kind::MatchingFluids;
    pred.ids = parseStringOrArrayIds(req(obj, "fluids", ctx), ctx);
    pred.resolved = true;
    for (const auto &fid : pred.ids) {
      if (const Fluid *f = findFluidByName(fid))
        pred.resolvedFluids.push_back(f);
    }
  } else if (type == "minecraft:has_sturdy_face") {
    pred.kind = BlockPredicate::Kind::HasSturdyFace;
    if (JsonVal dirVal = obj["direction"]; dirVal && dirVal.isString()) {
      pred.direction = directionFromString(dirVal.asStringView());
    }
  } else if (type == "minecraft:solid") {
    pred.kind = BlockPredicate::Kind::Solid;
  } else if (type == "minecraft:replaceable") {
    pred.kind = BlockPredicate::Kind::Replaceable;
  } else if (type == "minecraft:would_survive") {
    pred.kind = BlockPredicate::Kind::WouldSurvive;
    pred.matchState = parseBlockStateJson(req(obj, "state", ctx), ctx);
  } else if (type == "minecraft:inside_world_bounds") {
    pred.kind = BlockPredicate::Kind::InsideWorldBounds;
  } else if (type == "minecraft:unobstructed") {
    pred.kind = BlockPredicate::Kind::Unobstructed;
  }
  return pred;
}

BlockStateProvider parseBlockStateProviderJson(JsonVal v,
                                               std::string_view ctx) {
  const JsonVal obj = asObj(v, ctx);
  BlockStateProvider p;
  const std::string type = normId(asStr(req(obj, "type", ctx), ctx));
  if (type == "minecraft:simple_state_provider") {
    p.kind = BlockStateProvider::Kind::Simple;
    p.simpleState = parseBlockStateJson(req(obj, "state", ctx), ctx);
  } else if (type == "minecraft:weighted_state_provider") {
    p.kind = BlockStateProvider::Kind::Weighted;
    for (JsonVal el : req(obj, "entries", ctx).items()) {
      const JsonVal eo = asObj(el, ctx);
      BlockStateProvider::WeightedEntry we;
      we.weight = asInt(req(eo, "weight", ctx), ctx);
      we.state = parseBlockStateJson(req(eo, "data", ctx), ctx);
      p.weighted.push_back(std::move(we));
    }
  } else if (type == "minecraft:rule_based_state_provider") {
    p.kind = BlockStateProvider::Kind::RuleBased;
    if (JsonVal fb = obj["fallback"]) {
      p.fallback = std::make_shared<BlockStateProvider>(
          parseBlockStateProviderJson(fb, ctx));
    }
    if (JsonVal rules = obj["rules"]; rules && rules.isArray()) {
      for (JsonVal r : rules.items()) {
        const JsonVal ro = asObj(r, ctx);
        BlockStateProvider::RuleEntry re;
        re.ifTrue = parseBlockPredicateJson(req(ro, "if_true", ctx), ctx);
        re.thenProvider = std::make_shared<BlockStateProvider>(
            parseBlockStateProviderJson(req(ro, "then", ctx), ctx));
        p.rules.push_back(std::move(re));
      }
    }
  } else if (type == "minecraft:rotated_block_provider") {
    p.kind = BlockStateProvider::Kind::RotatedBlock;
    p.simpleState = parseBlockStateJson(req(obj, "state", ctx), ctx);
  } else if (type == "minecraft:noise_provider" ||
             type == "minecraft:noise_threshold_provider" ||
             type == "minecraft:dual_noise_provider") {
    auto parseNoiseParams = [&](JsonVal nv) {
      const JsonVal no = asObj(nv, ctx);
      NoiseParameters np;
      np.firstOctave = asInt(req(no, "firstOctave", ctx), ctx);
      for (JsonVal av : req(no, "amplitudes", ctx).items())
        np.amplitudes.push_back(asNum(av, ctx));
      return np;
    };
    auto buildNormalNoise = [&](std::int64_t seed, const NoiseParameters &np) {
      WorldgenRandom rng = WorldgenRandom::legacy(seed);
      return std::make_shared<NormalNoise>(NormalNoise::create(rng, np));
    };

    p.noiseSeed = static_cast<std::int64_t>(asNum(req(obj, "seed", ctx), ctx));
    p.scale = static_cast<double>(
        static_cast<float>(asNum(req(obj, "scale", ctx), ctx)));
    if (JsonVal nv = obj["noise"])
      p.noiseParams = parseNoiseParams(nv);
    p.normalNoise = buildNormalNoise(p.noiseSeed, p.noiseParams);

    if (type == "minecraft:noise_provider") {
      p.kind = BlockStateProvider::Kind::Noise;
      for (JsonVal s : req(obj, "states", ctx).items())
        p.states.push_back(parseBlockStateJson(s, ctx));
    } else if (type == "minecraft:noise_threshold_provider") {
      p.kind = BlockStateProvider::Kind::NoiseThreshold;
      p.threshold = static_cast<double>(
          static_cast<float>(asNum(req(obj, "threshold", ctx), ctx)));
      p.highChance = static_cast<double>(
          static_cast<float>(asNum(req(obj, "high_chance", ctx), ctx)));
      p.defaultStateVal =
          parseBlockStateJson(req(obj, "default_state", ctx), ctx);
      for (JsonVal s : req(obj, "high_states", ctx).items())
        p.highStates.push_back(parseBlockStateJson(s, ctx));
      for (JsonVal s : req(obj, "low_states", ctx).items())
        p.lowStates.push_back(parseBlockStateJson(s, ctx));
    } else {
      p.kind = BlockStateProvider::Kind::DualNoise;
      for (JsonVal s : req(obj, "states", ctx).items())
        p.states.push_back(parseBlockStateJson(s, ctx));
      if (JsonVal ss = obj["slow_scale"]) {
        p.slowScale = static_cast<double>(static_cast<float>(asNum(ss, ctx)));
      }
      if (JsonVal sn = obj["slow_noise"]) {
        p.slowNoiseParams = parseNoiseParams(sn);
      }
      p.slowNormalNoise = buildNormalNoise(p.noiseSeed, p.slowNoiseParams);
      if (JsonVal vv = obj["variety"]) {
        if (vv.isArray()) {
          if (vv.size() >= 2) {
            p.varietyMin = asInt(vv.at(0), ctx);
            p.varietyMax = asInt(vv.at(1), ctx);
          }
        } else if (vv.isObject()) {
          p.varietyMin = asInt(req(vv, "min_inclusive", ctx), ctx);
          p.varietyMax = asInt(req(vv, "max_inclusive", ctx), ctx);
        } else if (vv.isNumber()) {
          p.varietyMin = p.varietyMax = asInt(vv, ctx);
        }
      }
    }
  } else if (type == "minecraft:randomized_int_state_provider") {
    p.kind = BlockStateProvider::Kind::RandomizedInt;
    p.randomizedProperty = asStr(req(obj, "property", ctx), ctx);
    p.fallback = std::make_shared<BlockStateProvider>(
        parseBlockStateProviderJson(req(obj, "source", ctx), ctx));
    p.randomizedValues = parseIntProviderJson(req(obj, "values", ctx), ctx);
  }
  return p;
}

PlacedFeaturePtr parsePlacedRefOrInline(JsonVal v, std::string_view ctx) {
  if (v.isString()) {
    auto pf = std::make_shared<PlacedFeature>();
    pf->id = normId(v.asStringView());
    return pf;
  }
  auto pf = std::const_pointer_cast<PlacedFeature>(
      parsePlacedFeatureJson(v, ctx));
  // Inline definitions must not retain the outer feature's context id; otherwise
  // registry lookup resolves back into the enclosing PlacedFeature and recurses.
  pf->id.clear();
  return pf;
}

PlacementModifier parsePlacementModifierJson(JsonVal v, std::string_view ctx) {
  const JsonVal obj = asObj(v, ctx);
  PlacementModifier m;
  const std::string type = normId(asStr(req(obj, "type", ctx), ctx));
  if (type == "minecraft:biome") {
    m.kind = PlacementModifier::Kind::Biome;
  } else if (type == "minecraft:in_square") {
    m.kind = PlacementModifier::Kind::InSquare;
  } else if (type == "minecraft:count") {
    m.kind = PlacementModifier::Kind::Count;
    m.countProvider = parseIntProviderJson(req(obj, "count", ctx), ctx);
  } else if (type == "minecraft:count_on_every_layer") {
    m.kind = PlacementModifier::Kind::CountOnEveryLayer;
    m.countProvider = parseIntProviderJson(req(obj, "count", ctx), ctx);
  } else if (type == "minecraft:height_range") {
    m.kind = PlacementModifier::Kind::HeightRange;
    m.heightProvider = parseHeightProviderJson(req(obj, "height", ctx), ctx);
  } else if (type == "minecraft:heightmap") {
    m.kind = PlacementModifier::Kind::Heightmap;
    m.heightmap =
        parseHeightmapTypeStr(asStr(req(obj, "heightmap", ctx), ctx));
  } else if (type == "minecraft:random_offset") {
    m.kind = PlacementModifier::Kind::RandomOffset;
    m.xzSpread = parseIntProviderJson(req(obj, "xz_spread", ctx), ctx);
    m.ySpread = parseIntProviderJson(req(obj, "y_spread", ctx), ctx);
  } else if (type == "minecraft:rarity_filter") {
    m.kind = PlacementModifier::Kind::RarityFilter;
    m.rarityChance = std::max(1, asInt(req(obj, "chance", ctx), ctx));
  } else if (type == "minecraft:surface_water_depth_filter") {
    m.kind = PlacementModifier::Kind::SurfaceWaterDepthFilter;
    m.maxWaterDepth = asInt(req(obj, "max_water_depth", ctx), ctx);
  } else if (type == "minecraft:surface_relative_threshold_filter") {
    m.kind = PlacementModifier::Kind::SurfaceRelativeThresholdFilter;
    m.heightmap =
        parseHeightmapTypeStr(asStr(req(obj, "heightmap", ctx), ctx));
    if (JsonVal x = obj["min_inclusive"])
      m.minInclusive = asInt(x, ctx);
    if (JsonVal x = obj["max_inclusive"])
      m.maxInclusive = asInt(x, ctx);
  } else if (type == "minecraft:block_predicate_filter") {
    m.kind = PlacementModifier::Kind::BlockPredicateFilter;
    m.predicate =
        parseBlockPredicateJson(req(obj, "predicate", ctx), ctx);
  } else if (type == "minecraft:environment_scan") {
    m.kind = PlacementModifier::Kind::EnvironmentScan;
    m.searchDir =
        directionFromString(asStr(req(obj, "direction_of_search", ctx), ctx));
    m.targetCondition =
        parseBlockPredicateJson(req(obj, "target_condition", ctx), ctx);
    if (JsonVal x = obj["allowed_search_condition"]) {
      m.allowedSearchCondition = parseBlockPredicateJson(x, ctx);
    }
    m.maxSteps = asInt(req(obj, "max_steps", ctx), ctx);
  } else if (type == "minecraft:noise_based_count") {
    m.kind = PlacementModifier::Kind::NoiseBasedCount;
    m.noiseToCountRatio = asInt(req(obj, "noise_to_count_ratio", ctx), ctx);
    m.noiseFactor = asNum(req(obj, "noise_factor", ctx), ctx);
    if (JsonVal x = obj["noise_offset"])
      m.noiseOffset = asNum(x, ctx);
  } else if (type == "minecraft:noise_threshold_count") {
    m.kind = PlacementModifier::Kind::NoiseThresholdCount;
    m.noiseLevel = asNum(req(obj, "noise_level", ctx), ctx);
    m.belowNoise = asInt(req(obj, "below_noise", ctx), ctx);
    m.aboveNoise = asInt(req(obj, "above_noise", ctx), ctx);
  } else if (type == "minecraft:fixed_placement") {
    m.kind = PlacementModifier::Kind::FixedPlacement;
    for (JsonVal pv : req(obj, "positions", ctx).items()) {
      if (pv.isArray() && pv.size() >= 3) {
        m.fixedPositions.push_back(
            Pos{asInt(pv.at(0), ctx), asInt(pv.at(1), ctx), asInt(pv.at(2), ctx)});
      }
    }
  }
  return m;
}

bool placeOreCore(const ConfiguredFeature &feat, WorldGenRegion &region,
                  RandomSource &rng, Pos origin) {
  const float dir = rng.nextFloat() * static_cast<float>(kPi);
  const float spreadXY = static_cast<float>(feat.oreSize) / 8.0f;
  const int maxRadius =
      ceilInt((static_cast<double>(feat.oreSize) / 16.0 * 2.0 + 1.0) / 2.0);
  const double sinD = std::sin(dir);
  const double cosD = std::cos(dir);
  const double x0 = static_cast<double>(origin.x) + sinD * spreadXY;
  const double x1 = static_cast<double>(origin.x) - sinD * spreadXY;
  const double z0 = static_cast<double>(origin.z) + cosD * spreadXY;
  const double z1 = static_cast<double>(origin.z) - cosD * spreadXY;
  const double y0 = static_cast<double>(origin.y + rng.nextInt(3) - 2);
  const double y1 = static_cast<double>(origin.y + rng.nextInt(3) - 2);
  const int xStart = origin.x - ceilInt(spreadXY) - maxRadius;
  const int yStart = origin.y - 2 - maxRadius;
  const int zStart = origin.z - ceilInt(spreadXY) - maxRadius;
  const int sizeXZ = 2 * (ceilInt(spreadXY) + maxRadius);
  const int sizeY = 2 * (2 + maxRadius);

  bool reachable = false;
  {
    int hLastCx = std::numeric_limits<int>::min();
    int hLastCz = std::numeric_limits<int>::min();
    BaseChunk *hLastChunk = nullptr;
    const int minYFallback = region.minY();
    for (int px = xStart; px <= xStart + sizeXZ && !reachable; ++px) {
      const int hcx = px >> 4;
      for (int pz = zStart; pz <= zStart + sizeXZ; ++pz) {
        const int hcz = pz >> 4;
        if (hcx != hLastCx || hcz != hLastCz) {
          hLastCx = hcx;
          hLastCz = hcz;
          hLastChunk =
              region.getChunkIfAllowed(hcx, hcz, ChunkStatusId::Empty);
        }
        const int h = hLastChunk
                          ? chunkHeight(*hLastChunk,
                                        HeightmapType::OceanFloorWG, px, pz) +
                                1
                          : minYFallback;
        if (yStart <= h) {
          reachable = true;
          break;
        }
      }
    }
  }
  if (!reachable || feat.oreSize <= 0)
    return false;

  // Determine once whether any target RulePredicate could possibly match air
  // (id 0) or uses a random predicate. For all standard stone/deepslate/
  // netherrack ores both are false, enabling a 2-register target match cache.
  bool anyTargetMatchesAir = false;
  bool anyTargetIsRandom = false;
  const BlockState kAir = airState();
  for (const auto &t : feat.oreTargets) {
    switch (t.target.kind) {
    case RulePredicate::Kind::AlwaysTrue:
      anyTargetMatchesAir = true;
      break;
    case RulePredicate::Kind::RandomBlockMatch:
      anyTargetIsRandom = true;
      [[fallthrough]];
    case RulePredicate::Kind::BlockMatch:
      if (!t.target.resolved || t.target.resolvedBlock == nullptr ||
          t.target.resolvedBlock->isAirLike())
        anyTargetMatchesAir = true;
      break;
    case RulePredicate::Kind::RandomBlockStateMatch:
      anyTargetIsRandom = true;
      [[fallthrough]];
    case RulePredicate::Kind::BlockStateMatch:
      if (t.target.matchState.isAir())
        anyTargetMatchesAir = true;
      break;
    case RulePredicate::Kind::TagMatch:
      if (!t.target.resolved ||
          (t.target.resolvedTagId != kInvalidBlockTagId &&
           region.tagBundle().blocks.contains(t.target.resolvedTagId,
                                              kAir.block().index()))) {
        anyTargetMatchesAir = true;
      }
      break;
    }
  }

  thread_local std::vector<double> data;
  data.resize(static_cast<std::size_t>(feat.oreSize) * 4);
  for (int i = 0; i < feat.oreSize; ++i) {
    const float step =
        static_cast<float>(i) / static_cast<float>(feat.oreSize);
    const double xx = lerpDouble(step, x0, x1);
    const double yy = lerpDouble(step, y0, y1);
    const double zz = lerpDouble(step, z0, z1);
    const double ss = rng.nextDouble() * static_cast<double>(feat.oreSize) / 16.0;
    const double r =
        ((std::sin(static_cast<float>(kPi) * step) + 1.0f) * ss + 1.0) / 2.0;
    data[i * 4 + 0] = xx;
    data[i * 4 + 1] = yy;
    data[i * 4 + 2] = zz;
    data[i * 4 + 3] = r;
  }

  for (int i1 = 0; i1 < feat.oreSize - 1; ++i1) {
    if (data[i1 * 4 + 3] <= 0.0)
      continue;
    for (int i2 = i1 + 1; i2 < feat.oreSize; ++i2) {
      if (data[i2 * 4 + 3] <= 0.0)
        continue;
      const double dx = data[i1 * 4 + 0] - data[i2 * 4 + 0];
      const double dy = data[i1 * 4 + 1] - data[i2 * 4 + 1];
      const double dz = data[i1 * 4 + 2] - data[i2 * 4 + 2];
      const double dr = data[i1 * 4 + 3] - data[i2 * 4 + 3];
      if (dr * dr > dx * dx + dy * dy + dz * dz) {
        if (dr > 0.0)
          data[i2 * 4 + 3] = -1.0;
        else
          data[i1 * 4 + 3] = -1.0;
      }
    }
  }

  const int writeRadius = region.writeRadius();
  if (writeRadius < 0)
    return false;
  const int writeMinX = (region.centerPos().x - writeRadius) << 4;
  const int writeMaxX = ((region.centerPos().x + writeRadius) << 4) + 15;
  const int writeMinZ = (region.centerPos().z - writeRadius) << 4;
  const int writeMaxZ = ((region.centerPos().z + writeRadius) << 4) + 15;
  const int writeMinY = region.minY();
  const int writeMaxY = region.maxY() - 1;

  const std::size_t totalBits =
      static_cast<std::size_t>(std::max(1, sizeXZ)) *
      static_cast<std::size_t>(std::max(1, sizeY)) *
      static_cast<std::size_t>(std::max(1, sizeXZ));
  thread_local std::vector<std::uint64_t> testedWords;
  testedWords.assign((totalBits + 63u) >> 6u, 0ULL);
  std::uint64_t *const testedPtr = testedWords.data();
  const double *const dataPtr = data.data();

  int lastCx = std::numeric_limits<int>::min();
  int lastCz = std::numeric_limits<int>::min();
  BaseChunk *lastChunk = nullptr;
  ProtoChunk *lastProto = nullptr;
  int lastSecIdx = -1;
  BlockSection *lastSec = nullptr;
  const std::size_t sizeXZu = static_cast<std::size_t>(std::max(1, sizeXZ));
  const std::size_t sizeYu = static_cast<std::size_t>(std::max(1, sizeY));
  const std::size_t targetCount = feat.oreTargets.size();
  constexpr BlockState::Id kNoCacheId =
      std::numeric_limits<BlockState::Id>::max();
  BlockState::Id cachedHitId = kNoCacheId;
  std::size_t cachedHitIdx = 0;
  BlockState::Id cachedMissId =
      (!anyTargetIsRandom && !anyTargetMatchesAir) ? 0u : kNoCacheId;

  int placed = 0;
  for (int i = 0; i < feat.oreSize; ++i) {
    const double r = dataPtr[i * 4 + 3];
    if (r <= 0.0)
      continue;
    const double xx = dataPtr[i * 4 + 0];
    const double yy = dataPtr[i * 4 + 1];
    const double zz = dataPtr[i * 4 + 2];
    const int xMin = std::max({floorInt(xx - r), xStart, writeMinX});
    const int yMin = std::max({floorInt(yy - r), yStart, writeMinY});
    const int zMin = std::max({floorInt(zz - r), zStart, writeMinZ});
    const int xMax = std::min(std::max(floorInt(xx + r), xMin), writeMaxX);
    const int yMax = std::min(std::max(floorInt(yy + r), yMin), writeMaxY);
    const int zMax = std::min(std::max(floorInt(zz + r), zMin), writeMaxZ);
    if (xMin > xMax || yMin > yMax || zMin > zMax)
      continue;

    const double r2 = r * r;
    const double r2Lo = r2 * (1.0 - 1e-11);
    const double r2Hi = r2 * (1.0 + 1e-11);
    const bool exactFastZ = (r < 1000.0);
    const double zCenter = zz - 0.5;
    const int zLimitHi = std::min(zMax, zStart + sizeXZ - 1);
    if (zMin > zLimitHi)
      continue;

    for (int x = xMin; x <= xMax; ++x) {
      const double dx = static_cast<double>(x) + 0.5 - xx;
      const double dx2 = dx * dx;
      if (dx2 > r2Hi)
        continue;
      if (dx2 >= r2Lo) [[unlikely]] {
        const double xd = dx / r;
        if (xd * xd >= 1.0)
          continue;
      }
      const int xOff = x - xStart;
      if (static_cast<unsigned>(xOff) >= static_cast<unsigned>(sizeXZ))
          [[unlikely]]
        continue;
      const int cx = x >> 4;
      const int lx = x & 15;
      const std::size_t xBitBase = static_cast<std::size_t>(xOff) * sizeYu;
      for (int y = yMin; y <= yMax; ++y) {
        const double dy = static_cast<double>(y) + 0.5 - yy;
        const double dxy2 = dx2 + dy * dy;
        if (dxy2 > r2Hi)
          continue;
        if (dxy2 >= r2Lo) [[unlikely]] {
          const double xd = dx / r;
          const double yd = dy / r;
          if (xd * xd + yd * yd >= 1.0)
            continue;
        }
        const int yOff = y - yStart;
        if (static_cast<unsigned>(yOff) >= static_cast<unsigned>(sizeY))
            [[unlikely]]
          continue;
        const double remZ2 = r2Hi - dxy2;
        const double remZ2Lo = r2Lo - dxy2;
        int zLo = zMin;
        int zHi = zLimitHi;
        auto inSphereExact = [&](int z) noexcept -> bool {
          const double dz = static_cast<double>(z) + 0.5 - zz;
          const double dz2 = dz * dz;
          if (dz2 > remZ2)
            return false;
          if (dz2 < remZ2Lo)
            return true;
          const double xd = dx / r;
          const double yd = dy / r;
          const double zd = dz / r;
          return (xd * xd + yd * yd + zd * zd) < 1.0;
        };
        if (exactFastZ) [[likely]] {
          const double half = std::sqrt(remZ2);
          const int estLo = floorInt(zCenter - half);
          const int estHi = floorInt(zCenter + half) + 1;
          if (estLo > zLo)
            zLo = estLo;
          if (estHi < zHi)
            zHi = estHi;
          while (zLo <= zHi && !inSphereExact(zLo))
            ++zLo;
          while (zHi >= zLo && !inSphereExact(zHi))
            --zHi;
          if (zLo > zHi)
            continue;
        }
        const int ly = y & 15;
        const std::size_t cellBaseXY =
            (static_cast<std::size_t>(ly) << 8) | static_cast<std::size_t>(lx);
        std::size_t bIdx =
            (xBitBase + static_cast<std::size_t>(yOff)) * sizeXZu +
            static_cast<std::size_t>(zLo - zStart);
        for (int z = zLo; z <= zHi; ++z, ++bIdx) {
          if (!exactFastZ) [[unlikely]] {
            if (!inSphereExact(z))
              continue;
          }
          const std::size_t wIdx = bIdx >> 6u;
          const std::uint64_t bit = 1ULL << (bIdx & 63u);
          if ((testedPtr[wIdx] & bit) != 0ULL)
            continue;
          testedPtr[wIdx] |= bit;

          const int cz = z >> 4;
          if (cx != lastCx || cz != lastCz) {
            lastCx = cx;
            lastCz = cz;
            lastChunk =
                region.getChunkIfAllowed(cx, cz, ChunkStatusId::Empty);
            lastProto = (lastChunk != nullptr && lastChunk->isProtoChunk())
                            ? static_cast<ProtoChunk *>(lastChunk)
                            : nullptr;
            lastSecIdx = -1;
            lastSec = nullptr;
          }

          BlockState::Id curId = 0u;
          std::size_t cell = 0;
          if (lastProto != nullptr) [[likely]] {
            const int secIdx = lastProto->sectionIndex(y);
            if (secIdx != lastSecIdx) {
              lastSecIdx = secIdx;
              lastSec = &lastProto->section(secIdx);
            }
            if (lastSec->hasOnlyAir()) {
              if (!anyTargetMatchesAir)
                continue;
              curId = 0u;
            } else {
              cell = cellBaseXY | (static_cast<std::size_t>(z & 15) << 4);
              const SectionStorage *st = lastSec->storagePtr();
              if (!st) {
                curId = lastSec->singleValue();
              } else if (st->bits == 8 &&
                         std::endian::native == std::endian::little) [[likely]] {
                const auto *b8 =
                    reinterpret_cast<const std::uint8_t *>(st->wordsPtr);
                curId = st->palettePtr[b8[cell]];
              } else {
                curId = st->stateAt(cell);
              }
            }
          } else {
            curId = safeGetBlockState(region, x, y, z).id();
          }

          if (!anyTargetIsRandom) [[likely]] {
            if (curId == cachedMissId)
              continue;
          } else if (curId == 0u && !anyTargetMatchesAir) {
            continue;
          }

          std::size_t startTi = 0;
          bool knownFirstHit = false;
          if (!anyTargetIsRandom && curId == cachedHitId) [[likely]] {
            startTi = cachedHitIdx;
            knownFirstHit = true;
          }
          const BlockState cur = BlockState::fromId(curId);
          bool matchedAny = knownFirstHit;
          for (std::size_t ti = startTi; ti < targetCount; ++ti) {
            const auto &t = feat.oreTargets[ti];
            if (!(knownFirstHit && ti == startTi)) {
              if (!t.target.test(cur, rng))
                continue;
              if (!anyTargetIsRandom && !matchedAny) {
                cachedHitId = curId;
                cachedHitIdx = ti;
              }
              matchedAny = true;
            }
            bool skipAir = true;
            if (feat.discardChanceOnAirExposure >= 1.0f) {
              skipAir = false;
            } else if (feat.discardChanceOnAirExposure > 0.0f) {
              skipAir = rng.nextFloat() >= feat.discardChanceOnAirExposure;
            }
            if (!skipAir) {
              bool adjAir = false;
              const int lz = z & 15;
              if (lastProto != nullptr && lx > 0 && lx < 15 && lz > 0 &&
                  lz < 15 && ly > 0 && ly < 15) [[likely]] {
                if (lastSec->hasOnlyAir()) {
                  adjAir = true;
                } else {
                  const SectionStorage *st = lastSec->storagePtr();
                  auto isAirId = [](BlockState::Id id) noexcept -> bool {
                    return (blockStateFastFlags(id) &
                            tuff::detail::kStateFlagNonAir) == 0u;
                  };
                  if (!st) {
                    adjAir = isAirId(lastSec->singleValue());
                  } else if (st->bits == 8 &&
                             std::endian::native == std::endian::little)
                      [[likely]] {
                    const auto *b8 =
                        reinterpret_cast<const std::uint8_t *>(st->wordsPtr);
                    const BlockState::Id *pal = st->palettePtr;
                    adjAir = isAirId(pal[b8[cell - 256]]) ||
                             isAirId(pal[b8[cell + 256]]) ||
                             isAirId(pal[b8[cell - 16]]) ||
                             isAirId(pal[b8[cell + 16]]) ||
                             isAirId(pal[b8[cell - 1]]) ||
                             isAirId(pal[b8[cell + 1]]);
                  } else {
                    adjAir = isAirId(st->stateAt(cell - 256)) ||
                             isAirId(st->stateAt(cell + 256)) ||
                             isAirId(st->stateAt(cell - 16)) ||
                             isAirId(st->stateAt(cell + 16)) ||
                             isAirId(st->stateAt(cell - 1)) ||
                             isAirId(st->stateAt(cell + 1));
                  }
                }
              } else if (lastProto != nullptr && lx > 0 && lx < 15 && lz > 0 &&
                         lz < 15 && y > writeMinY && y < writeMaxY) {
                adjAir = lastProto->getBlockState(x, y - 1, z).isAir() ||
                         lastProto->getBlockState(x, y + 1, z).isAir() ||
                         lastProto->getBlockState(x, y, z - 1).isAir() ||
                         lastProto->getBlockState(x, y, z + 1).isAir() ||
                         lastProto->getBlockState(x - 1, y, z).isAir() ||
                         lastProto->getBlockState(x + 1, y, z).isAir();
              } else {
                for (Direction d :
                     {Direction::Down, Direction::Up, Direction::North,
                      Direction::South, Direction::West, Direction::East}) {
                  const Pos np = Pos{x, y, z}.relative(d);
                  if (safeGetBlockState(region, np.x, np.y, np.z).isAir()) {
                    adjAir = true;
                    break;
                  }
                }
              }
              if (adjAir)
                continue;
            }
            if (lastProto != nullptr) [[likely]] {
              lastProto->setBlockState(x, y, z, t.state, 2);
              if (blockStateHasFluid(t.state.id())) [[unlikely]]
                lastProto->markPosForPostprocessing(x, y, z);
            } else {
              safeSetBlockState(region, x, y, z, t.state, 2);
            }
            ++placed;
            break;
          }
          if (!anyTargetIsRandom && !matchedAny) {
            cachedMissId = curId;
          }
        }
      }
    }
  }
  return placed > 0;
}

} // namespace

bool feature_detail::survivesPlacement(const WorldGenRegion &region,
                                       const BlockState &state, Pos pos) {
  ConstWorldGenRegionAccess access(region);
  return canSurvivePlacement(access, state, pos);
}

bool BlockPredicate::test(const FeatureBlockAccess &region, Pos pos) const {
  const Pos p{pos.x + offset.x, pos.y + offset.y, pos.z + offset.z};
  switch (kind) {
  case Kind::AlwaysTrue:
    return true;
  case Kind::AllOf:
    for (const auto &c : children)
      if (!c.test(region, pos))
        return false;
    return true;
  case Kind::AnyOf:
    for (const auto &c : children)
      if (c.test(region, pos))
        return true;
    return false;
  case Kind::Not:
    return children.empty() ? false : !children.front().test(region, pos);
  case Kind::MatchingBlocks: {
    const BlockState s = region.getBlockState(p.x, p.y, p.z);
    if (resolved) [[likely]] {
      const Block *blk = s.blockOrNull();
      for (const Block *b : resolvedBlocks)
        if (blk == b)
          return true;
      return false;
    }
    for (const auto &id : ids)
      if (s.nameView() == id)
        return true;
    return false;
  }
  case Kind::MatchingBlockTag: {
    const BlockState s = region.getBlockState(p.x, p.y, p.z);
    if (resolved && resolvedTagId != kInvalidBlockTagId) [[likely]]
      return region.tagBundle().blocks.contains(resolvedTagId,
                                                s.block().index());
    return region.hasBlockTag(s, tag).value_or(false);
  }
  case Kind::MatchingFluids: {
    const FluidState fs = region.getFluidState(p.x, p.y, p.z);
    if (resolved) [[likely]] {
      const Fluid &ft = fs.getType();
      for (const Fluid *f : resolvedFluids)
        if (&ft == f)
          return true;
      return false;
    }
    const std::string_view fname = fs.getType().name();
    for (const auto &id : ids)
      if (fname == id)
        return true;
    return false;
  }
  case Kind::HasSturdyFace: {
    const BlockState s = region.getBlockState(p.x, p.y, p.z);
    return feature_detail::blockMatchesFaceSturdy(s, direction,
                                                  SupportType::Full);
  }
  case Kind::Solid: {
    const BlockState s = region.getBlockState(p.x, p.y, p.z);
    return feature_detail::isBlockSolidState(s);
  }
  case Kind::Replaceable: {
    const BlockState s = region.getBlockState(p.x, p.y, p.z);
    return s.isAir() || s.block().metadata().replaceable;
  }
  case Kind::WouldSurvive:
    return canSurvivePlacement(region, matchState, p);
  case Kind::InsideWorldBounds:
    return p.y >= region.minY() && p.y < region.maxY();
  case Kind::Unobstructed:
    return true;
  }
  return false;
}

bool BlockPredicate::test(const WorldGenRegion &region, Pos pos) const {
  ConstWorldGenRegionAccess access(region);
  return test(access, pos);
}

BlockState BlockStateProvider::getState(RandomSource &rng, Pos pos) const {
  switch (kind) {
  case Kind::Simple:
    return simpleState;
  case Kind::Weighted: {
    int total = 0;
    for (const auto &w : weighted)
      total += w.weight;
    if (total <= 0)
      return simpleState;
    int r = rng.nextInt(total);
    for (const auto &w : weighted) {
      r -= w.weight;
      if (r < 0)
        return w.state;
    }
    return weighted.back().state;
  }
  case Kind::RotatedBlock: {
    if (!simpleState.hasProperty("axis"))
      return simpleState;
    const int ax = rng.nextInt(3);
    const char *axName = (ax == 0) ? "x" : (ax == 1 ? "y" : "z");
    return simpleState.with("axis", axName);
  }
  case Kind::Noise: {
    if (states.empty())
      return simpleState;
    const double nv =
        normalNoise
            ? normalNoise->getValue(pos.x * scale, pos.y * scale, pos.z * scale)
            : 0.0;
    const double pv = std::clamp((1.0 + nv) * 0.5, 0.0, 0.9999);
    return states[static_cast<std::size_t>(pv * states.size())];
  }
  case Kind::DualNoise: {
    if (states.empty())
      return simpleState;
    auto slowAt = [&](int ox, int oy, int oz) {
      return slowNormalNoise
                 ? slowNormalNoise->getValue((pos.x + ox) * slowScale,
                                             (pos.y + oy) * slowScale,
                                             (pos.z + oz) * slowScale)
                 : 0.0;
    };
    const double varietyNoise = slowAt(0, 0, 0);
    const double t = std::clamp((varietyNoise - (-1.0)) / 2.0, 0.0, 1.0);
    const int localVariety = static_cast<int>(
        static_cast<double>(varietyMin) +
        t * static_cast<double>((varietyMax + 1) - varietyMin));
    std::vector<BlockState> possible;
    possible.reserve(static_cast<std::size_t>(std::max(1, localVariety)));
    for (int i = 0; i < localVariety; ++i) {
      const double sn = slowAt(i * 54545, 0, i * 34234);
      const double pv = std::clamp((1.0 + sn) * 0.5, 0.0, 0.9999);
      possible.push_back(states[static_cast<std::size_t>(pv * states.size())]);
    }
    if (possible.empty())
      return simpleState;
    const double nv =
        normalNoise
            ? normalNoise->getValue(pos.x * scale, pos.y * scale, pos.z * scale)
            : 0.0;
    const double pv = std::clamp((1.0 + nv) * 0.5, 0.0, 0.9999);
    return possible[static_cast<std::size_t>(pv * possible.size())];
  }
  case Kind::NoiseThreshold: {
    const double nv =
        normalNoise
            ? normalNoise->getValue(pos.x * scale, pos.y * scale, pos.z * scale)
            : 0.0;
    if (nv < threshold) {
      return lowStates.empty()
                 ? defaultStateVal
                 : lowStates[rng.nextInt(static_cast<int>(lowStates.size()))];
    }
    return (rng.nextFloat() < static_cast<float>(highChance) &&
            !highStates.empty())
               ? highStates[rng.nextInt(static_cast<int>(highStates.size()))]
               : defaultStateVal;
  }
  case Kind::RuleBased:
    return fallback ? fallback->getState(rng, pos) : simpleState;
  case Kind::RandomizedInt: {
    BlockState base = fallback ? fallback->getState(rng, pos) : simpleState;
    if (!randomizedProperty.empty() && base.hasProperty(randomizedProperty)) {
      const int val = randomizedValues.sample(rng);
      const std::string valStr = std::to_string(val);
      return base.with(randomizedProperty, valStr);
    }
    return base;
  }
  }
  return simpleState;
}

std::optional<BlockState>
BlockStateProvider::getOptionalState(const FeatureBlockAccess &region,
                                     RandomSource &rng, Pos pos) const {
  if (kind == Kind::RuleBased) {
    for (const auto &r : rules) {
      if (r.ifTrue.test(region, pos)) {
        return r.thenProvider ? r.thenProvider->getState(rng, pos)
                               : std::optional<BlockState>{};
      }
    }
    if (fallback)
      return fallback->getState(rng, pos);
    return std::nullopt;
  }
  return getState(rng, pos);
}

std::optional<BlockState>
BlockStateProvider::getOptionalState(const WorldGenRegion &region,
                                     RandomSource &rng, Pos pos) const {
  ConstWorldGenRegionAccess access(region);
  return getOptionalState(access, rng, pos);
}

namespace {

const PlacedFeature *resolvePlacedRef(const PlacedFeaturePtr &ref,
                                      const WorldgenRegistries &regs) {
  if (!ref)
    return nullptr;
  if (ref->inlineFeature != nullptr || !ref->featureRefId.empty() ||
      ref->id.empty()) {
    return ref.get();
  }
  return regs.findPlacedFeature(ref->id);
}

} // namespace

bool ConfiguredFeature::place(WorldGenRegion &region,
                              const NoiseBasedChunkGenerator &generator,
                              std::int64_t worldSeed, RandomSource &rng,
                              Pos origin) const {
  if (!region.ensureCanWrite(origin.x, origin.y, origin.z))
    return false;
  const auto &regs = generator.registries();
  switch (kind) {
  case Kind::Ore:
    return placeOreCore(*this, region, rng, origin);

  case Kind::ScatteredOre: {
    const int tries = rng.nextInt(oreSize + 1);
    auto shouldSkipAirCheck = [&]() {
      if (discardChanceOnAirExposure <= 0.0f)
        return true;
      if (discardChanceOnAirExposure >= 1.0f)
        return false;
      return rng.nextFloat() >= discardChanceOnAirExposure;
    };
    auto isAdjToAir = [&](Pos p) {
      for (Direction d : {Direction::Down, Direction::Up, Direction::North,
                          Direction::South, Direction::West, Direction::East}) {
        const Pos np = p.relative(d);
        if (safeGetBlockState(region, np.x, np.y, np.z).isAir())
          return true;
      }
      return false;
    };
    for (int i = 0; i < tries; ++i) {
      const int md = std::min(i, 7);
      auto randAxis = [&]() {
        const float a = rng.nextFloat();
        const float b = rng.nextFloat();
        const float v = (a - b) * static_cast<float>(md);
        return static_cast<int>(std::floor(static_cast<double>(v) + 0.5));
      };
      const int dx = randAxis();
      const int dy = randAxis();
      const int dz = randAxis();
      const Pos tp{origin.x + dx, origin.y + dy, origin.z + dz};
      if (!region.ensureCanWrite(tp.x, tp.y, tp.z))
        continue;
      const BlockState cur = safeGetBlockState(region, tp.x, tp.y, tp.z);
      for (const auto &t : oreTargets) {
        if (!t.target.test(cur, rng))
          continue;
        if (!shouldSkipAirCheck() && isAdjToAir(tp))
          continue;
        safeSetBlockState(region, tp.x, tp.y, tp.z, t.state, 2);
        break;
      }
    }
    return true;
  }

  case Kind::SpringFeature: {
    auto isValid = [&](const BlockState &s) {
      if (!resolvedValidBlocks.empty()) [[likely]] {
        const Block *blk = s.blockOrNull();
        for (const Block *b : resolvedValidBlocks)
          if (blk == b)
            return true;
        return false;
      }
      for (const auto &id : validBlocks)
        if (s.nameView() == id)
          return true;
      return false;
    };
    if (!isValid(safeGetBlockState(region, origin.x, origin.y + 1, origin.z)))
      return false;
    if (requiresBlockBelow &&
        !isValid(safeGetBlockState(region, origin.x, origin.y - 1, origin.z))) {
      return false;
    }
    const BlockState cur =
        safeGetBlockState(region, origin.x, origin.y, origin.z);
    if (!cur.isAir() && !isValid(cur))
      return false;
    int rocks = 0, holes = 0;
    for (Direction d : {Direction::West, Direction::East, Direction::North,
                        Direction::South, Direction::Down}) {
      const Pos np = origin.relative(d);
      const BlockState ns = safeGetBlockState(region, np.x, np.y, np.z);
      if (isValid(ns))
        ++rocks;
      if (ns.isAir())
        ++holes;
    }
    if (rocks == rockCount && holes == holeCount) {
      safeSetBlockState(region, origin.x, origin.y, origin.z, springState, 2);
      const FluidState springFluid = fluidStateOf(springState);
      if (!springFluid.isEmpty()) {
        feature_detail::regionScheduleFluidTick(region, origin.x, origin.y,
                                                origin.z, springFluid.getType(),
                                                0);
      }
      return true;
    }
    return false;
  }

  case Kind::Disk: {
    bool placedAny = false;
    const int top = origin.y + diskHalfHeight;
    const int bottom = origin.y - diskHalfHeight - 1;
    const int r = diskRadius.sample(rng);
    for (int dx = -r; dx <= r; ++dx) {
      for (int dz = -r; dz <= r; ++dz) {
        if (dx * dx + dz * dz > r * r)
          continue;
        for (int y = top; y > bottom; --y) {
          const Pos cp{origin.x + dx, y, origin.z + dz};
          if (targetPredicate.test(region, cp)) {
            if (auto st = stateProvider.getOptionalState(region, rng, cp)) {
              safeSetBlockState(region, cp.x, cp.y, cp.z, *st, 2);
              placedAny = true;
            }
          }
        }
      }
    }
    return placedAny;
  }

  case Kind::SimpleBlock: {
    const auto stOpt = stateProvider.getOptionalState(region, rng, origin);
    if (!stOpt)
      return false;
    const BlockState st = *stOpt;
    if (!feature_detail::survivesPlacement(region, st, origin))
      return false;
    auto copyWaterloggedFrom = [&](Pos p, BlockState s) {
      if (s.hasProperty("waterlogged")) {
        const bool water =
            safeGetFluidState(region, p.x, p.y, p.z).getType().isSame(Fluids::water());
        s = s.with("waterlogged", water ? "true" : "false");
      }
      return s;
    };
    if (isDoublePlant(st)) {
      if (!safeGetBlockState(region, origin.x, origin.y + 1, origin.z).isAir())
        return false;
      safeSetBlockState(region, origin.x, origin.y, origin.z,
                        copyWaterloggedFrom(origin, st.with("half", "lower")), 2);
      const Pos above{origin.x, origin.y + 1, origin.z};
      safeSetBlockState(region, above.x, above.y, above.z,
                        copyWaterloggedFrom(above, st.with("half", "upper")), 2);
    } else if (st.is(Blocks::PALE_MOSS_CARPET)) {
      placeMossyCarpetAt(region, origin, rng, 2);
    } else {
      safeSetBlockState(region, origin.x, origin.y, origin.z, st, 2);
    }
    if (scheduleTick) {
      const BlockState placed =
          safeGetBlockState(region, origin.x, origin.y, origin.z);
      feature_detail::regionScheduleBlockTick(region, origin.x, origin.y,
                                              origin.z, placed.block(), 1);
    }
    return true;
  }

  case Kind::RandomSelector: {
    for (const auto &entry : weightedFeatures) {
      if (rng.nextFloat() < entry.chance) {
        const PlacedFeature *pf = resolvePlacedRef(entry.feature, regs);
        return pf ? pf->place(region, generator, worldSeed, rng, origin, false)
                  : false;
      }
    }
    const PlacedFeature *pf = resolvePlacedRef(defaultFeature, regs);
    return pf ? pf->place(region, generator, worldSeed, rng, origin, false)
              : false;
  }

  case Kind::SimpleRandomSelector: {
    if (randomFeatures.empty())
      return false;
    const int idx = rng.nextInt(static_cast<int>(randomFeatures.size()));
    const PlacedFeature *pf =
        resolvePlacedRef(randomFeatures[static_cast<std::size_t>(idx)], regs);
    return pf ? pf->place(region, generator, worldSeed, rng, origin, false)
              : false;
  }

  case Kind::RandomBooleanSelector: {
    const bool b = rng.nextBoolean();
    const PlacedFeature *pf =
        resolvePlacedRef(b ? featureTrue : featureFalse, regs);
    return pf ? pf->place(region, generator, worldSeed, rng, origin, false)
              : false;
  }

  case Kind::BlockColumn: {
    const int n = static_cast<int>(layers.size());
    std::vector<int> heights(static_cast<std::size_t>(n), 0);
    int totalH = 0;
    for (int i = 0; i < n; ++i) {
      heights[i] = layers[i].height.sample(rng);
      totalH += heights[i];
    }
    if (totalH == 0)
      return false;
    Pos nextPos = origin.relative(columnDir);
    for (int y = 0; y < totalH; ++y) {
      if (!allowedPlacement.test(region, nextPos)) {
        int rem = totalH - y;
        const int step = prioritizeTip ? 1 : -1;
        for (int idx = prioritizeTip ? 0 : n - 1;
             idx >= 0 && idx < n && rem > 0; idx += step) {
          const int cut = std::min(heights[idx], rem);
          heights[idx] -= cut;
          rem -= cut;
        }
        break;
      }
      nextPos = nextPos.relative(columnDir);
    }
    Pos placePos = origin;
    for (int i = 0; i < n; ++i) {
      for (int y = 0; y < heights[i]; ++y) {
        safeSetBlockState(region, placePos.x, placePos.y, placePos.z,
                          layers[i].provider.getState(rng, placePos), 2);
        placePos = placePos.relative(columnDir);
      }
    }
    return true;
  }

  case Kind::BlockPile: {
    if (origin.y < region.minY() + 5)
      return false;
    const int xr = 2 + rng.nextInt(2);
    const int zr = 2 + rng.nextInt(2);
    // Match Java 26.1 `BlockPos.betweenClosed(origin.offset(-xr, 0, -zr), origin.offset(xr, 1, zr))`
    // (`BlockPos.java:406-425`): X advances fastest, then Y, then Z (`z` outer -> `y` middle -> `x` inner).
    for (int z = -zr; z <= zr; ++z) {
      for (int y = 0; y <= 1; ++y) {
        for (int x = -xr; x <= xr; ++x) {
          const Pos bp{origin.x + x, origin.y + y, origin.z + z};
          const float r1 = rng.nextFloat();
          const float r2 = rng.nextFloat();
          bool placeHere =
              static_cast<float>(x * x + z * z) <= r1 * 10.0f - r2 * 6.0f;
          if (!placeHere)
            placeHere = (static_cast<double>(rng.nextFloat()) < 0.031);
          if (placeHere && safeGetBlockState(region, bp.x, bp.y, bp.z).isAir()) {
            const BlockState below =
                safeGetBlockState(region, bp.x, bp.y - 1, bp.z);
            const bool may = below.is(Blocks::DIRT_PATH)
                                 ? rng.nextBoolean()
                                 : isFaceSturdyUpApprox(below);
            if (may) {
              safeSetBlockState(region, bp.x, bp.y, bp.z,
                                stateProvider.getState(rng, bp), 260);
            }
          }
        }
      }
    }
    return true;
  }

  case Kind::VegetationPatch:
  case Kind::WaterloggedVegetationPatch: {
    const int xRad = xzRadius.sample(rng) + 1;
    const int zRad = xzRadius.sample(rng) + 1;
    const Direction inwards = surfaceCeiling ? Direction::Up : Direction::Down;
    const Direction outwards = opposite(inwards);
    std::vector<Pos> groundSurface;
    for (int dx = -xRad; dx <= xRad; ++dx) {
      const bool xEdge = (dx == -xRad || dx == xRad);
      for (int dz = -zRad; dz <= zRad; ++dz) {
        const bool zEdge = (dz == -zRad || dz == zRad);
        const bool edge = xEdge || zEdge;
        const bool corner = xEdge && zEdge;
        if (corner ||
            (edge && (extraEdgeColumnChance == 0.0f ||
                      rng.nextFloat() > extraEdgeColumnChance))) {
          continue;
        }
        Pos p{origin.x + dx, origin.y, origin.z + dz};
        for (int off = 0; off < verticalRange &&
                          safeGetBlockState(region, p.x, p.y, p.z).isAir();
             ++off) {
          p = p.relative(inwards);
        }
        for (int off = 0; off < verticalRange &&
                          !safeGetBlockState(region, p.x, p.y, p.z).isAir();
             ++off) {
          p = p.relative(outwards);
        }
        const Pos below = p.relative(inwards);
        const BlockState belowS =
            safeGetBlockState(region, below.x, below.y, below.z);
        if (safeGetBlockState(region, p.x, p.y, p.z).isAir() &&
            faceSturdy(belowS, outwards, SupportType::Full)) {
          const int baseD = patchDepth.sample(rng);
          const int extraD =
              (extraBottomBlockChance > 0.0f &&
               rng.nextFloat() < extraBottomBlockChance)
                  ? 1
                  : 0;
          const int depth = baseD + extraD;
          bool replaced = true;
          Pos cur = below;
          for (int i = 0; i < depth; ++i) {
            const BlockState cs =
                safeGetBlockState(region, cur.x, cur.y, cur.z);
            const BlockState gs = groundState.getState(rng, cur);
            if (!gs.is(cs.block())) {
              if (!replaceableTag.empty()) {
                const bool ok =
                    resolvedReplaceableTagId != kInvalidBlockTagId
                        ? region.tagBundle().blocks.contains(
                              resolvedReplaceableTagId, cs.block().index())
                        : region.hasBlockTag(cs, replaceableTag).value_or(false);
                if (!ok) {
                  replaced = (i != 0);
                  break;
                }
              }
              safeSetBlockState(region, cur.x, cur.y, cur.z, gs, 2);
              cur = cur.relative(inwards);
            }
          }
          if (replaced)
            groundSurface.push_back(below);
        }
      }
    }

    std::vector<Pos> vegSurface = groundSurface;
    if (kind == Kind::WaterloggedVegetationPatch) {
      auto isExposedDir = [&](Pos gp, Direction d) {
        const Pos np = gp.relative(d);
        return !faceSturdy(safeGetBlockState(region, np.x, np.y, np.z),
                           opposite(d), SupportType::Full);
      };
      std::vector<Pos> waterSurface;
      for (const Pos gp : groundSurface) {
        if (!isExposedDir(gp, Direction::North) &&
            !isExposedDir(gp, Direction::East) &&
            !isExposedDir(gp, Direction::South) &&
            !isExposedDir(gp, Direction::West) &&
            !isExposedDir(gp, Direction::Down)) {
          waterSurface.push_back(gp);
        }
      }
      for (const Pos wp : waterSurface) {
        safeSetBlockState(region, wp.x, wp.y, wp.z, Blocks::WATER.defaultState(),
                          2);
      }
      vegSurface = std::move(waterSurface);
    }

    if (const PlacedFeature *vf = resolvePlacedRef(vegetationFeature, regs)) {
      for (const Pos gp : vegSurface) {
        if (vegetationChance > 0.0f && rng.nextFloat() < vegetationChance) {
          const Pos placePos = (kind == Kind::WaterloggedVegetationPatch)
                                   ? gp
                                   : gp.relative(outwards);
          if (vf->place(region, generator, worldSeed, rng, placePos, false) &&
              kind == Kind::WaterloggedVegetationPatch) {
            const BlockState placed =
                safeGetBlockState(region, placePos.x, placePos.y, placePos.z);
            if (placed.hasProperty("waterlogged") &&
                placed.getView("waterlogged") == "false") {
              safeSetBlockState(region, placePos.x, placePos.y, placePos.z,
                                placed.with("waterlogged", "true"), 2);
            }
          }
        }
      }
    }
    return !vegSurface.empty();
  }

  case Kind::Lake: {
    if (origin.y <= region.minY() + 4)
      return false;
    const Pos base{origin.x - 8, origin.y - 4, origin.z - 8};
    std::array<bool, 2048> grid{};
    const int spots = rng.nextInt(4) + 4;
    for (int i = 0; i < spots; ++i) {
      const double xr = rng.nextDouble() * 6.0 + 3.0;
      const double yr = rng.nextDouble() * 4.0 + 2.0;
      const double zr = rng.nextDouble() * 6.0 + 3.0;
      const double xp = rng.nextDouble() * (16.0 - xr - 2.0) + 1.0 + xr / 2.0;
      const double yp = rng.nextDouble() * (8.0 - yr - 4.0) + 2.0 + yr / 2.0;
      const double zp = rng.nextDouble() * (16.0 - zr - 2.0) + 1.0 + zr / 2.0;
      for (int xx = 1; xx < 15; ++xx)
        for (int zz = 1; zz < 15; ++zz)
          for (int yy = 1; yy < 7; ++yy) {
            const double xd = (xx - xp) / (xr / 2.0);
            const double yd = (yy - yp) / (yr / 2.0);
            const double zd = (zz - zp) / (zr / 2.0);
            if (xd * xd + yd * yd + zd * zd < 1.0)
              grid[(xx * 16 + zz) * 8 + yy] = true;
          }
    }
    const BlockState fluid = lakeFluid.getState(rng, base);
    for (int xx = 0; xx < 16; ++xx) {
      for (int zz = 0; zz < 16; ++zz) {
        for (int yy = 0; yy < 8; ++yy) {
          const bool border =
              !grid[(xx * 16 + zz) * 8 + yy] &&
              ((xx < 15 && grid[((xx + 1) * 16 + zz) * 8 + yy]) ||
               (xx > 0 && grid[((xx - 1) * 16 + zz) * 8 + yy]) ||
               (zz < 15 && grid[(xx * 16 + zz + 1) * 8 + yy]) ||
               (zz > 0 && grid[(xx * 16 + zz - 1) * 8 + yy]) ||
               (yy < 7 && grid[(xx * 16 + zz) * 8 + yy + 1]) ||
               (yy > 0 && grid[(xx * 16 + zz) * 8 + yy - 1]));
          if (!border)
            continue;
          const BlockState bs =
              safeGetBlockState(region, base.x + xx, base.y + yy, base.z + zz);
          if (yy >= 4 && bs.block().isLiquid())
            return false;
          if (yy < 4 && !feature_detail::isBlockSolidState(bs) && !(bs == fluid))
            return false;
        }
      }
    }
    auto markAboveForPostProcessing = [&](Pos placePos) {
      Pos p = placePos;
      for (int i = 0; i < 2; ++i) {
        p.y += 1;
        if (safeGetBlockState(region, p.x, p.y, p.z).isAir())
          return;
        feature_detail::regionMarkPosForPostprocessing(region, p.x, p.y, p.z);
      }
    };
    for (int xx = 0; xx < 16; ++xx)
      for (int zz = 0; zz < 16; ++zz)
        for (int yy = 0; yy < 8; ++yy)
          if (grid[(xx * 16 + zz) * 8 + yy]) {
            const Pos pp{base.x + xx, base.y + yy, base.z + zz};
            const BlockState cs = safeGetBlockState(region, pp.x, pp.y, pp.z);
            if (!region.hasTag(cs, BlockTag::FeaturesCannotReplace)) {
              const bool placeAir = (yy >= 4);
              safeSetBlockState(region, pp.x, pp.y, pp.z,
                                placeAir ? Blocks::CAVE_AIR.defaultState()
                                         : fluid,
                                2);
              if (placeAir) {
                feature_detail::regionScheduleBlockTick(
                    region, pp.x, pp.y, pp.z, Blocks::CAVE_AIR, 0);
                markAboveForPostProcessing(pp);
              }
            }
          }
    const BlockState barrier = lakeBarrier.getState(rng, base);
    if (!barrier.isAir()) {
      for (int xx = 0; xx < 16; ++xx)
        for (int zz = 0; zz < 16; ++zz)
          for (int yy = 0; yy < 8; ++yy) {
            const bool border =
                !grid[(xx * 16 + zz) * 8 + yy] &&
                ((xx < 15 && grid[((xx + 1) * 16 + zz) * 8 + yy]) ||
                 (xx > 0 && grid[((xx - 1) * 16 + zz) * 8 + yy]) ||
                 (zz < 15 && grid[(xx * 16 + zz + 1) * 8 + yy]) ||
                 (zz > 0 && grid[(xx * 16 + zz - 1) * 8 + yy]) ||
                 (yy < 7 && grid[(xx * 16 + zz) * 8 + yy + 1]) ||
                 (yy > 0 && grid[(xx * 16 + zz) * 8 + yy - 1]));
            if (border && (yy < 4 || rng.nextInt(2) != 0)) {
              const Pos pp{base.x + xx, base.y + yy, base.z + zz};
              const BlockState bs = safeGetBlockState(region, pp.x, pp.y, pp.z);
              if (feature_detail::isBlockSolidState(bs) &&
                  !region.hasTag(bs, BlockTag::LavaPoolStoneCannotReplace)) {
                safeSetBlockState(region, pp.x, pp.y, pp.z, barrier, 2);
                markAboveForPostProcessing(pp);
              }
            }
          }
    }
    if (fluid.is(Blocks::WATER)) {
      const int seaLevel = generator.settings().seaLevel;
      for (int xx = 0; xx < 16; ++xx) {
        for (int zz = 0; zz < 16; ++zz) {
          const Pos off{base.x + xx, base.y + 4, base.z + zz};
          const std::string_view biome = region.getBiome(off);
          const BlockState cur = safeGetBlockState(region, off.x, off.y, off.z);
          if (biomeShouldFreeze(regs, biome, region, off, seaLevel, false) &&
              !region.hasTag(cur, BlockTag::FeaturesCannotReplace)) {
            safeSetBlockState(region, off.x, off.y, off.z,
                              Blocks::ICE.defaultState(), 2);
          }
        }
      }
    }
    return true;
  }

  case Kind::NetherForestVegetation: {
    const BlockState below =
        safeGetBlockState(region, origin.x, origin.y - 1, origin.z);
    if (!region.hasTag(below, BlockTag::Nylium))
      return false;
    if (origin.y < region.minY() + 1 || origin.y + 1 > region.maxY())
      return false;
    int placed = 0;
    for (int i = 0; i < spreadWidth * spreadWidth; ++i) {
      const int dx1 = rng.nextInt(spreadWidth);
      const int dx2 = rng.nextInt(spreadWidth);
      const int dy1 = rng.nextInt(spreadHeight);
      const int dy2 = rng.nextInt(spreadHeight);
      const int dz1 = rng.nextInt(spreadWidth);
      const int dz2 = rng.nextInt(spreadWidth);
      const Pos fp{origin.x + dx1 - dx2, origin.y + dy1 - dy2,
                   origin.z + dz1 - dz2};
      const BlockState st = stateProvider.getState(rng, fp);
      if (fp.y > region.minY() &&
          safeGetBlockState(region, fp.x, fp.y, fp.z).isAir() &&
          feature_detail::survivesPlacement(region, st, fp)) {
        safeSetBlockState(region, fp.x, fp.y, fp.z, st, 2);
        ++placed;
      }
    }
    return placed > 0;
  }

  case Kind::GlowstoneBlob: {
    if (!safeGetBlockState(region, origin.x, origin.y, origin.z).isAir())
      return false;
    const BlockState above =
        safeGetBlockState(region, origin.x, origin.y + 1, origin.z);
    if (!above.is(Blocks::NETHERRACK) && !above.is(Blocks::BASALT) &&
        !above.is(Blocks::BLACKSTONE)) {
      return false;
    }
    safeSetBlockState(region, origin.x, origin.y, origin.z,
                      Blocks::GLOWSTONE.defaultState(), 2);
    for (int i = 0; i < 1500; ++i) {
      const int dx1 = rng.nextInt(8);
      const int dx2 = rng.nextInt(8);
      const int dy = -rng.nextInt(12);
      const int dz1 = rng.nextInt(8);
      const int dz2 = rng.nextInt(8);
      const Pos pp{origin.x + dx1 - dx2, origin.y + dy, origin.z + dz1 - dz2};
      if (safeGetBlockState(region, pp.x, pp.y, pp.z).isAir()) {
        int nb = 0;
        for (Direction d : {Direction::Down, Direction::Up, Direction::North,
                            Direction::South, Direction::West, Direction::East}) {
          const Pos np = pp.relative(d);
          if (safeGetBlockState(region, np.x, np.y, np.z).is(Blocks::GLOWSTONE))
            ++nb;
          if (nb > 1)
            break;
        }
        if (nb == 1) {
          safeSetBlockState(region, pp.x, pp.y, pp.z,
                            Blocks::GLOWSTONE.defaultState(), 2);
        }
      }
    }
    return true;
  }

  case Kind::NetherrackReplaceBlobs: {
    Pos cursor = origin;
    cursor.y = std::clamp(cursor.y, region.minY() + 1, region.maxY() - 1);
    bool found = false;
    while (cursor.y > region.minY() + 1) {
      if (safeGetBlockState(region, cursor.x, cursor.y, cursor.z)
              .is(replaceTarget.block())) {
        found = true;
        break;
      }
      --cursor.y;
    }
    if (!found)
      return false;
    const int rx = replaceRadius.sample(rng);
    const int ry = replaceRadius.sample(rng);
    const int rz = replaceRadius.sample(rng);
    const int maxR = std::max({rx, ry, rz});
    bool any = false;
    for (int d = 0; d <= maxR; ++d) {
      for (int dx = -std::min(rx, d); dx <= std::min(rx, d); ++dx) {
        const int rem1 = d - std::abs(dx);
        for (int dy = -std::min(ry, rem1); dy <= std::min(ry, rem1); ++dy) {
          const int adz = rem1 - std::abs(dy);
          if (adz > rz)
            continue;
          for (int sgn : (adz == 0 ? std::vector<int>{0}
                                   : std::vector<int>{-adz, adz})) {
            const Pos p{cursor.x + dx, cursor.y + dy, cursor.z + sgn};
            if (safeGetBlockState(region, p.x, p.y, p.z)
                    .is(replaceTarget.block())) {
              safeSetBlockState(region, p.x, p.y, p.z, replaceState, 2);
              any = true;
            }
          }
        }
      }
    }
    return any;
  }

  case Kind::FreezeTopLayer: {
    const int seaLevel = generator.settings().seaLevel;
    for (int dx = 0; dx < 16; ++dx) {
      for (int dz = 0; dz < 16; ++dz) {
        const int x = origin.x + dx;
        const int z = origin.z + dz;
        const int y = safeGetHeight(region, HeightmapType::MotionBlocking, x, z);
        const Pos topPos{x, y, z};
        const Pos belowPos{x, y - 1, z};
        const std::string_view biome = region.getBiome(topPos);
        if (biomeShouldFreeze(regs, biome, region, belowPos, seaLevel, false)) {
          safeSetBlockState(region, belowPos.x, belowPos.y, belowPos.z,
                            Blocks::ICE.defaultState(), 2);
        }
        if (biomeShouldSnow(regs, biome, region, topPos, seaLevel)) {
          safeSetBlockState(region, topPos.x, topPos.y, topPos.z,
                            Blocks::SNOW.defaultState(), 2);
          const BlockState bs =
              safeGetBlockState(region, belowPos.x, belowPos.y, belowPos.z);
          if (bs.hasProperty("snowy")) {
            safeSetBlockState(region, belowPos.x, belowPos.y, belowPos.z,
                              bs.with("snowy", "true"), 2);
          }
        }
      }
    }
    return true;
  }

  case Kind::EndSpike: {
    std::vector<EndSpikeDef> spikes = endSpikes;
    if (spikes.empty()) {
      LegacyRandomSource seedRng(worldSeed);
      const std::int64_t cacheKey = seedRng.nextLong() & 65535LL;
      LegacyRandomSource spikeRng(cacheKey);
      std::vector<int> sizes(10);
      std::iota(sizes.begin(), sizes.end(), 0);
      for (int i = 9; i > 0; --i) {
        const int j = spikeRng.nextInt(i + 1);
        std::swap(sizes[static_cast<std::size_t>(i)],
                  sizes[static_cast<std::size_t>(j)]);
      }
      for (int i = 0; i < 10; ++i) {
        const double ang = 2.0 * (-kPi + (kPi / 10.0) * i);
        const int sx = floorInt(42.0 * std::cos(ang));
        const int sz = floorInt(42.0 * std::sin(ang));
        const int szVal = sizes[static_cast<std::size_t>(i)];
        spikes.push_back(EndSpikeDef{sx, sz, 2 + szVal / 3, 76 + szVal * 3,
                                     szVal == 1 || szVal == 2});
      }
    }
    for (const auto &spike : spikes) {
      if ((spike.centerX >> 4) != (origin.x >> 4) ||
          (spike.centerZ >> 4) != (origin.z >> 4)) {
        continue;
      }
      const int r = spike.radius;
      for (int x = spike.centerX - r; x <= spike.centerX + r; ++x) {
        for (int z = spike.centerZ - r; z <= spike.centerZ + r; ++z) {
          for (int y = region.minY(); y <= spike.height + 10; ++y) {
            const double d2 = static_cast<double>((x - spike.centerX) *
                                                      (x - spike.centerX) +
                                                  (z - spike.centerZ) *
                                                      (z - spike.centerZ));
            if (d2 <= static_cast<double>(r * r + 1) && y < spike.height) {
              safeSetBlockState(region, x, y, z, Blocks::OBSIDIAN.defaultState(),
                                2);
            } else if (y > 65) {
              safeSetBlockState(region, x, y, z, airState(), 2);
            }
          }
        }
      }
      if (spike.guarded) {
        for (int dx = -2; dx <= 2; ++dx) {
          for (int dz = -2; dz <= 2; ++dz) {
            for (int dy = 0; dy <= 3; ++dy) {
              const bool isX = std::abs(dx) == 2;
              const bool isZ = std::abs(dz) == 2;
              const bool top = dy == 3;
              if (isX || isZ || top) {
                const bool xe = dx == -2 || dx == 2 || top;
                const bool ze = dz == -2 || dz == 2 || top;
                BlockState bars = Blocks::IRON_BARS.defaultState();
                if (bars.hasProperty("north")) {
                  bars = bars.with("north", (xe && dz != -2) ? "true" : "false")
                             .with("south", (xe && dz != 2) ? "true" : "false")
                             .with("west", (ze && dx != -2) ? "true" : "false")
                             .with("east", (ze && dx != 2) ? "true" : "false");
                }
                safeSetBlockState(region, spike.centerX + dx, spike.height + dy,
                                  spike.centerZ + dz, bars, 2);
              }
            }
          }
        }
      }
      const float yaw = rng.nextFloat() * 360.0f;
      const Pos crystalPos{spike.centerX, spike.height + 1, spike.centerZ};
      if (region.ensureCanWrite(crystalPos.x, crystalPos.y, crystalPos.z)) {
        const Seed128bit uuidBits = random_support::upgradeSeedTo128bit(
            worldSeed ^
            positionalSeedHash(crystalPos.x, crystalPos.y, crystalPos.z));
        std::int32_t u0 = static_cast<std::int32_t>(
            static_cast<std::uint64_t>(uuidBits.seedHi) >> 32);
        const std::int32_t u1 = static_cast<std::int32_t>(
            static_cast<std::uint64_t>(uuidBits.seedHi) & 0xFFFFFFFFULL);
        const std::int32_t u2 = static_cast<std::int32_t>(
            static_cast<std::uint64_t>(uuidBits.seedLo) >> 32);
        const std::int32_t u3 = static_cast<std::int32_t>(
            static_cast<std::uint64_t>(uuidBits.seedLo) & 0xFFFFFFFFULL);
        if (u0 == 0 && u1 == 0 && u2 == 0 && u3 == 0)
          u0 = 1;

        nbt::Tag crystalTag = nbt::Tag::makeCompound();
        crystalTag.put("id", nbt::Tag::makeString("minecraft:end_crystal"));
        crystalTag.put(
            "Pos",
            nbt::Tag::makeList(
                6, {nbt::Tag::makeDouble(static_cast<double>(spike.centerX) +
                                         0.5),
                    nbt::Tag::makeDouble(static_cast<double>(spike.height + 1)),
                    nbt::Tag::makeDouble(static_cast<double>(spike.centerZ) +
                                         0.5)}));
        crystalTag.put("Rotation",
                       nbt::Tag::makeList(5, {nbt::Tag::makeFloat(yaw),
                                              nbt::Tag::makeFloat(0.0f)}));
        crystalTag.put("UUID", nbt::Tag::makeIntArray({u0, u1, u2, u3}));
        crystalTag.put("Invulnerable",
                       nbt::Tag::makeByte(crystalInvulnerable ? 1 : 0));
        crystalTag.put("ShowBottom", nbt::Tag::makeByte(1));
        if (crystalBeamTarget.has_value()) {
          crystalTag.put(
              "beam_target",
              nbt::Tag::makeIntArray({crystalBeamTarget->x,
                                      crystalBeamTarget->y,
                                      crystalBeamTarget->z}));
        }
        (void)region.addFreshEntity(std::move(crystalTag));
      }
      safeSetBlockState(region, crystalPos.x, crystalPos.y - 1, crystalPos.z,
                        Blocks::BEDROCK.defaultState(), 2);
      safeSetBlockState(region, crystalPos.x, crystalPos.y, crystalPos.z,
                        Blocks::FIRE.defaultState(), 2);
    }
    return true;
  }

  case Kind::EndIsland: {
    float sz = static_cast<float>(rng.nextInt(3)) + 4.0f;
    for (int y = 0; sz > 0.5f; --y) {
      for (int x = floorInt(-sz); x <= ceilInt(sz); ++x) {
        for (int z = floorInt(-sz); z <= ceilInt(sz); ++z) {
          if (static_cast<float>(x * x + z * z) <= (sz + 1.0f) * (sz + 1.0f)) {
            safeSetBlockState(region, origin.x + x, origin.y + y, origin.z + z,
                              Blocks::END_STONE.defaultState(), 2);
          }
        }
      }
      sz -= static_cast<float>(rng.nextInt(2)) + 0.5f;
    }
    return true;
  }

  case Kind::Tree:
    return placeTreeFeature(tree, region, generator, worldSeed, rng, origin);

  case Kind::FallenTree:
    return placeFallenTreeFeature(fallenTree, region, rng, origin);

  case Kind::HugeRedMushroom:
    return placeHugeMushroomFeature(true, hugeMushroom, region, rng, origin);

  case Kind::HugeBrownMushroom:
    return placeHugeMushroomFeature(false, hugeMushroom, region, rng, origin);

  case Kind::HugeFungus:
    return placeHugeFungusFeature(hugeFungus, region, generator, rng, origin);

  case Kind::DesertWell:
  case Kind::BlockBlob:
  case Kind::BlueIce:
  case Kind::Vines:
  case Kind::Seagrass:
  case Kind::Kelp:
  case Kind::SeaPickle:
  case Kind::Bamboo:
  case Kind::BasaltColumns:
  case Kind::BasaltPillar:
  case Kind::BonusChest:
  case Kind::ChorusPlant:
  case Kind::CoralClaw:
  case Kind::CoralMushroom:
  case Kind::CoralTree:
  case Kind::DeltaFeature:
  case Kind::DripstoneCluster:
  case Kind::EndGateway:
  case Kind::EndPlatform:
  case Kind::Fossil:
  case Kind::Geode:
  case Kind::Iceberg:
  case Kind::LargeDripstone:
  case Kind::MonsterRoom:
  case Kind::MultifaceGrowth:
  case Kind::PointedDripstone:
  case Kind::RootSystem:
  case Kind::SculkPatch:
  case Kind::Spike:
  case Kind::TwistingVines:
  case Kind::UnderwaterMagma:
  case Kind::VoidStartPlatform:
  case Kind::WeepingVines:
    return placeExtraConfiguredFeature(*this, region, generator, worldSeed, rng,
                                       origin);

  default:
    return false;
  }
}

bool PlacedFeature::place(WorldGenRegion &region,
                          const NoiseBasedChunkGenerator &generator,
                          std::int64_t worldSeed, RandomSource &rng,
                          Pos origin, bool checkBiome) const {
  const auto &regs = generator.registries();
  const BiomeManager biomeMgr(region.biomeZoomSeed());

  const ConfiguredFeature *cf =
      inlineFeature ? inlineFeature.get()
                    : regs.findConfiguredFeature(featureRefId);
  if (!cf)
    return false;

  bool placedAny = false;
  auto applyModifiers = [&](auto &self, std::size_t idx, Pos p) -> void {
    if (idx == placement.size()) {
      if (cf->place(region, generator, worldSeed, rng, p))
        placedAny = true;
      return;
    }
    const PlacementModifier &mod = placement[idx];
    const std::size_t nextIdx = idx + 1;
    switch (mod.kind) {
    case PlacementModifier::Kind::Biome: {
      if (!checkBiome || id.empty()) {
        self(self, nextIdx, p);
        break;
      }
      const std::string_view biome = biomeMgr.getBiome(
          p.x, p.y, p.z, [&](int qx, int qy, int qz) {
            return region.getNoiseBiome(qx, qy, qz);
          });
      const auto *bgi = regs.findBiomeGeneration(biome);
      if (bgi && bgi->allFeatureSet.contains(id))
        self(self, nextIdx, p);
      break;
    }
    case PlacementModifier::Kind::InSquare: {
      const int rx = rng.nextInt(16);
      const int rz = rng.nextInt(16);
      self(self, nextIdx, Pos{p.x + rx, p.y, p.z + rz});
      break;
    }
    case PlacementModifier::Kind::Count: {
      const int cnt = mod.countProvider.sample(rng);
      for (int i = 0; i < cnt; ++i)
        self(self, nextIdx, p);
      break;
    }
    case PlacementModifier::Kind::CountOnEveryLayer: {
      std::vector<Pos> layerPositions;
      int layer = 0;
      bool foundAny = false;
      do {
        foundAny = false;
        for (int i = 0; i < mod.countProvider.sample(rng); ++i) {
          const int x = rng.nextInt(16) + p.x;
          const int z = rng.nextInt(16) + p.z;
          const int startY =
              safeGetHeight(region, HeightmapType::MotionBlocking, x, z);
          int currentLayer = 0;
          BlockState curBlock = safeGetBlockState(region, x, startY, z);
          auto isEmptyLayer = [](const BlockState &s) {
            return s.isAir() || s.is(Blocks::WATER) || s.is(Blocks::LAVA);
          };
          for (int y = startY; y >= region.minY() + 1; --y) {
            const BlockState below = safeGetBlockState(region, x, y - 1, z);
            if (!isEmptyLayer(below) && isEmptyLayer(curBlock) &&
                !below.is(Blocks::BEDROCK)) {
              if (currentLayer == layer) {
                layerPositions.push_back(Pos{x, y, z});
                foundAny = true;
                break;
              }
              ++currentLayer;
            }
            curBlock = below;
          }
        }
        ++layer;
      } while (foundAny);
      for (const Pos &lp : layerPositions)
        self(self, nextIdx, lp);
      break;
    }
    case PlacementModifier::Kind::HeightRange: {
      // Matches Java 26.1 `PlacementContext` -> `WorldGenerationContext(generator, level)`
      // (`WorldGenerationContext.java:10-13`): `minY = max(level.minY, gen.minY)`,
      // `height = min(level.height, gen.genDepth)`.
      const int ctxMinY = std::max(generator.minY(), region.minY());
      const int ctxHeight = std::min(generator.height(), region.height());
      const WorldGenerationContext wgCtx{ctxMinY, ctxHeight};
      const int y = mod.heightProvider.sample(rng, wgCtx);
      self(self, nextIdx, Pos{p.x, y, p.z});
      break;
    }
    case PlacementModifier::Kind::Heightmap: {
      const int y = safeGetHeight(region, mod.heightmap, p.x, p.z);
      if (y > region.minY())
        self(self, nextIdx, Pos{p.x, y, p.z});
      break;
    }
    case PlacementModifier::Kind::RandomOffset: {
      const int dx = mod.xzSpread.sample(rng);
      const int dy = mod.ySpread.sample(rng);
      const int dz = mod.xzSpread.sample(rng);
      self(self, nextIdx, Pos{p.x + dx, p.y + dy, p.z + dz});
      break;
    }
    case PlacementModifier::Kind::RarityFilter: {
      if (rng.nextFloat() < 1.0f / static_cast<float>(mod.rarityChance))
        self(self, nextIdx, p);
      break;
    }
    case PlacementModifier::Kind::SurfaceWaterDepthFilter: {
      const int yOcean =
          safeGetHeight(region, HeightmapType::OceanFloor, p.x, p.z);
      const int ySurf =
          safeGetHeight(region, HeightmapType::WorldSurface, p.x, p.z);
      if (ySurf - yOcean <= mod.maxWaterDepth)
        self(self, nextIdx, p);
      break;
    }
    case PlacementModifier::Kind::SurfaceRelativeThresholdFilter: {
      const std::int64_t surfY =
          safeGetHeight(region, mod.heightmap, p.x, p.z);
      if (surfY + mod.minInclusive <= p.y && p.y <= surfY + mod.maxInclusive)
        self(self, nextIdx, p);
      break;
    }
    case PlacementModifier::Kind::BlockPredicateFilter: {
      if (mod.predicate.test(region, p))
        self(self, nextIdx, p);
      break;
    }
    case PlacementModifier::Kind::EnvironmentScan: {
      Pos cur = p;
      if (mod.allowedSearchCondition.test(region, cur)) {
        bool aborted = false;
        for (int step = 0; step < mod.maxSteps; ++step) {
          if (mod.targetCondition.test(region, cur)) {
            self(self, nextIdx, cur);
            aborted = true;
            break;
          }
          cur = cur.relative(mod.searchDir);
          if (cur.y < region.minY() || cur.y >= region.maxY()) {
            aborted = true;
            break;
          }
          if (!mod.allowedSearchCondition.test(region, cur))
            break;
        }
        if (!aborted && mod.targetCondition.test(region, cur))
          self(self, nextIdx, cur);
      }
      break;
    }
    case PlacementModifier::Kind::NoiseBasedCount: {
      const double nv = biomeInfoNoise().getValue(
          static_cast<double>(p.x) / mod.noiseFactor,
          static_cast<double>(p.z) / mod.noiseFactor, false);
      const int cnt = static_cast<int>(
          std::ceil((nv + mod.noiseOffset) * mod.noiseToCountRatio));
      for (int i = 0; i < cnt; ++i)
        self(self, nextIdx, p);
      break;
    }
    case PlacementModifier::Kind::NoiseThresholdCount: {
      const double nv = biomeInfoNoise().getValue(
          static_cast<double>(p.x) / 200.0, static_cast<double>(p.z) / 200.0,
          false);
      const int cnt = nv < mod.noiseLevel ? mod.belowNoise : mod.aboveNoise;
      for (int i = 0; i < cnt; ++i)
        self(self, nextIdx, p);
      break;
    }
    case PlacementModifier::Kind::FixedPlacement: {
      const int cx = p.x >> 4;
      const int cz = p.z >> 4;
      for (const Pos &fp : mod.fixedPositions) {
        if ((fp.x >> 4) == cx && (fp.z >> 4) == cz)
          self(self, nextIdx, fp);
      }
      break;
    }
    }
  };
  applyModifiers(applyModifiers, 0, origin);
  return placedAny;
}

std::vector<StepFeatureData>
buildFeaturesPerStep(const WorldgenRegistries &registries,
                     const std::vector<std::string> &possibleBiomes) {
  std::map<std::string, int, std::less<>> featIndexMap;
  int nextFeatIdx = 0;
  struct Node {
    int featureIdx = 0;
    int step = 0;
    std::string id;
    bool operator<(const Node &o) const noexcept {
      if (step != o.step)
        return step < o.step;
      return featureIdx < o.featureIdx;
    }
    bool operator==(const Node &o) const noexcept {
      return step == o.step && featureIdx == o.featureIdx;
    }
  };
  std::map<Node, std::set<Node>> edges;
  int maxStep = 0;

  for (const std::string &biomeId : possibleBiomes) {
    const auto *bgi = registries.findBiomeGeneration(biomeId);
    if (!bgi)
      continue;
    std::vector<Node> biomeNodes;
    maxStep = std::max(maxStep, static_cast<int>(kDecorationStepCount));
    for (int step = 0; step < static_cast<int>(kDecorationStepCount); ++step) {
      for (const std::string &fid : bgi->features[step]) {
        auto [it, ins] = featIndexMap.emplace(fid, nextFeatIdx);
        if (ins)
          ++nextFeatIdx;
        biomeNodes.push_back(Node{it->second, step, fid});
      }
    }
    for (std::size_t i = 0; i < biomeNodes.size(); ++i) {
      auto &adj = edges[biomeNodes[i]];
      if (i + 1 < biomeNodes.size())
        adj.insert(biomeNodes[i + 1]);
    }
  }

  std::set<Node> discovered;
  std::set<Node> visiting;
  std::vector<Node> postOrder;
  auto dfs = [&](auto &self, const Node &u) -> bool {
    if (discovered.count(u))
      return false;
    if (visiting.count(u))
      return true;
    visiting.insert(u);
    if (auto it = edges.find(u); it != edges.end()) {
      for (const Node &v : it->second) {
        if (self(self, v))
          return true;
      }
    }
    visiting.erase(u);
    discovered.insert(u);
    postOrder.push_back(u);
    return false;
  };
  for (const auto &[node, _] : edges) {
    if (!discovered.count(node))
      (void)dfs(dfs, node);
  }
  std::reverse(postOrder.begin(), postOrder.end());

  std::vector<StepFeatureData> steps(static_cast<std::size_t>(maxStep));
  for (const Node &n : postOrder) {
    auto &sd = steps[static_cast<std::size_t>(n.step)];
    const int idx = static_cast<int>(sd.featureIds.size());
    sd.featureIds.push_back(n.id);
    sd.indexById.emplace(n.id, idx);
  }
  return steps;
}

PlacedFeaturePtr parsePlacedFeatureJson(JsonVal v, std::string_view id) {
  const JsonVal obj = asObj(v, id);
  auto pf = std::make_shared<PlacedFeature>();
  pf->id = std::string(id);
  const JsonVal fv = req(obj, "feature", id);
  if (fv.isString()) {
    pf->featureRefId = normId(fv.asStringView());
  } else if (fv.isObject()) {
    pf->inlineFeature = parseConfiguredFeatureJson(fv, std::string(id) + "#inline");
  }
  if (JsonVal pl = obj["placement"]; pl && pl.isArray()) {
    for (JsonVal pv : pl.items()) {
      pf->placement.push_back(parsePlacementModifierJson(pv, id));
    }
  }
  return pf;
}

std::optional<TrunkPlacerKind> parseTrunkPlacerKind(std::string_view id) noexcept {
  if (id.starts_with("minecraft:"))
    id.remove_prefix(std::string_view("minecraft:").size());
  else if (id.find(':') != std::string_view::npos)
    return std::nullopt;
  if (id == "straight_trunk_placer")
    return TrunkPlacerKind::Straight;
  if (id == "fancy_trunk_placer")
    return TrunkPlacerKind::Fancy;
  if (id == "cherry_trunk_placer")
    return TrunkPlacerKind::Cherry;
  if (id == "upwards_branching_trunk_placer")
    return TrunkPlacerKind::UpwardsBranching;
  if (id == "bending_trunk_placer")
    return TrunkPlacerKind::Bending;
  if (id == "forking_trunk_placer")
    return TrunkPlacerKind::Forking;
  if (id == "dark_oak_trunk_placer")
    return TrunkPlacerKind::DarkOak;
  if (id == "giant_trunk_placer")
    return TrunkPlacerKind::Giant;
  if (id == "mega_jungle_trunk_placer")
    return TrunkPlacerKind::MegaJungle;
  return std::nullopt;
}

std::optional<FoliagePlacerKind>
parseFoliagePlacerKind(std::string_view id) noexcept {
  if (id.starts_with("minecraft:"))
    id.remove_prefix(std::string_view("minecraft:").size());
  else if (id.find(':') != std::string_view::npos)
    return std::nullopt;
  if (id == "blob_foliage_placer")
    return FoliagePlacerKind::Blob;
  if (id == "bush_foliage_placer")
    return FoliagePlacerKind::Bush;
  if (id == "fancy_foliage_placer")
    return FoliagePlacerKind::Fancy;
  if (id == "spruce_foliage_placer")
    return FoliagePlacerKind::Spruce;
  if (id == "pine_foliage_placer")
    return FoliagePlacerKind::Pine;
  if (id == "mega_pine_foliage_placer")
    return FoliagePlacerKind::MegaPine;
  if (id == "jungle_foliage_placer")
    return FoliagePlacerKind::Jungle;
  if (id == "mega_jungle_foliage_placer")
    return FoliagePlacerKind::MegaJungle;
  if (id == "acacia_foliage_placer")
    return FoliagePlacerKind::Acacia;
  if (id == "dark_oak_foliage_placer")
    return FoliagePlacerKind::DarkOak;
  if (id == "cherry_foliage_placer")
    return FoliagePlacerKind::Cherry;
  if (id == "random_spread_foliage_placer")
    return FoliagePlacerKind::RandomSpread;
  return std::nullopt;
}

static ConfiguredFeature::TreeDecoratorConfig
parseTreeDecoratorJson(JsonVal dv, std::string_view id) {
  const JsonVal doObj = asObj(dv, id);
  ConfiguredFeature::TreeDecoratorConfig dec;
  const std::string dt = normId(asStr(req(doObj, "type", id), id));
  if (dt == "minecraft:beehive") {
    dec.kind = ConfiguredFeature::TreeDecoratorConfig::Kind::Beehive;
    dec.probability =
        static_cast<float>(asNum(req(doObj, "probability", id), id));
  } else if (dt == "minecraft:place_on_ground") {
    dec.kind = ConfiguredFeature::TreeDecoratorConfig::Kind::PlaceOnGround;
    if (JsonVal x = doObj["tries"])
      dec.tries = asInt(x, id);
    if (JsonVal x = doObj["radius"])
      dec.radius = asInt(x, id);
    if (JsonVal x = doObj["height"])
      dec.height = asInt(x, id);
    dec.blockProvider =
        parseBlockStateProviderJson(req(doObj, "block_state_provider", id), id);
  } else if (dt == "minecraft:leave_vine") {
    dec.kind = ConfiguredFeature::TreeDecoratorConfig::Kind::LeaveVine;
    dec.probability =
        static_cast<float>(asNum(req(doObj, "probability", id), id));
  } else if (dt == "minecraft:trunk_vine") {
    dec.kind = ConfiguredFeature::TreeDecoratorConfig::Kind::TrunkVine;
  } else if (dt == "minecraft:alter_ground") {
    dec.kind = ConfiguredFeature::TreeDecoratorConfig::Kind::AlterGround;
    dec.blockProvider =
        parseBlockStateProviderJson(req(doObj, "provider", id), id);
  } else if (dt == "minecraft:attached_to_leaves") {
    dec.kind = ConfiguredFeature::TreeDecoratorConfig::Kind::AttachedToLeaves;
    dec.probability =
        static_cast<float>(asNum(req(doObj, "probability", id), id));
    dec.exclusionRadiusXZ = asInt(req(doObj, "exclusion_radius_xz", id), id);
    dec.exclusionRadiusY = asInt(req(doObj, "exclusion_radius_y", id), id);
    dec.blockProvider =
        parseBlockStateProviderJson(req(doObj, "block_provider", id), id);
    dec.requiredEmptyBlocks =
        asInt(req(doObj, "required_empty_blocks", id), id);
    for (JsonVal d : req(doObj, "directions", id).items())
      dec.directions.push_back(directionFromString(asStr(d, id)));
  } else if (dt == "minecraft:attached_to_logs") {
    dec.kind = ConfiguredFeature::TreeDecoratorConfig::Kind::AttachedToLogs;
    dec.probability =
        static_cast<float>(asNum(req(doObj, "probability", id), id));
    dec.blockProvider =
        parseBlockStateProviderJson(req(doObj, "block_provider", id), id);
    for (JsonVal d : req(doObj, "directions", id).items())
      dec.directions.push_back(directionFromString(asStr(d, id)));
  } else if (dt == "minecraft:pale_moss") {
    dec.kind = ConfiguredFeature::TreeDecoratorConfig::Kind::PaleMoss;
    dec.leavesProbability =
        static_cast<float>(asNum(req(doObj, "leaves_probability", id), id));
    dec.trunkProbability =
        static_cast<float>(asNum(req(doObj, "trunk_probability", id), id));
    dec.groundProbability =
        static_cast<float>(asNum(req(doObj, "ground_probability", id), id));
  } else if (dt == "minecraft:creaking_heart") {
    dec.kind = ConfiguredFeature::TreeDecoratorConfig::Kind::CreakingHeart;
    dec.probability =
        static_cast<float>(asNum(req(doObj, "probability", id), id));
  } else if (dt == "minecraft:cocoa") {
    dec.kind = ConfiguredFeature::TreeDecoratorConfig::Kind::Cocoa;
    dec.probability =
        static_cast<float>(asNum(req(doObj, "probability", id), id));
  }
  return dec;
}

ConfiguredFeaturePtr parseConfiguredFeatureJson(JsonVal v,
                                                std::string_view id) {
  const JsonVal obj = asObj(v, id);
  auto cf = std::make_shared<ConfiguredFeature>();
  cf->id = std::string(id);
  cf->rawType = normId(asStr(req(obj, "type", id), id));
  const JsonVal cfg = asObj(req(obj, "config", id), id);

  const std::string &t = cf->rawType;
  if (t == "minecraft:ore" || t == "minecraft:scattered_ore") {
    cf->kind = (t == "minecraft:scattered_ore")
                   ? ConfiguredFeature::Kind::ScatteredOre
                   : ConfiguredFeature::Kind::Ore;
    cf->oreSize = asInt(req(cfg, "size", id), id);
    if (JsonVal x = cfg["discard_chance_on_air_exposure"]) {
      cf->discardChanceOnAirExposure = static_cast<float>(asNum(x, id));
    }
    for (JsonVal tv : req(cfg, "targets", id).items()) {
      const JsonVal to = asObj(tv, id);
      ConfiguredFeature::OreTarget ot;
      ot.target = parseOreRulePredicate(req(to, "target", id), id);
      ot.state = parseBlockStateJson(req(to, "state", id), id);
      cf->oreTargets.push_back(std::move(ot));
    }
  } else if (t == "minecraft:spring_feature") {
    cf->kind = ConfiguredFeature::Kind::SpringFeature;
    cf->springState = parseBlockStateJson(req(cfg, "state", id), id);
    if (JsonVal x = cfg["requires_block_below"])
      cf->requiresBlockBelow = asBool(x, id);
    if (JsonVal x = cfg["rock_count"])
      cf->rockCount = asInt(x, id);
    if (JsonVal x = cfg["hole_count"])
      cf->holeCount = asInt(x, id);
    cf->validBlocks = parseStringOrArrayIds(req(cfg, "valid_blocks", id), id);
    for (const auto &vb : cf->validBlocks) {
      if (const Block *b = findBlockByName(vb))
        cf->resolvedValidBlocks.push_back(b);
    }
  } else if (t == "minecraft:disk") {
    cf->kind = ConfiguredFeature::Kind::Disk;
    cf->diskHalfHeight = asInt(req(cfg, "half_height", id), id);
    cf->diskRadius = parseIntProviderJson(req(cfg, "radius", id), id);
    if (JsonVal x = cfg["state_provider"])
      cf->stateProvider = parseBlockStateProviderJson(x, id);
    cf->targetPredicate =
        parseBlockPredicateJson(req(cfg, "target", id), id);
  } else if (t == "minecraft:simple_block") {
    cf->kind = ConfiguredFeature::Kind::SimpleBlock;
    cf->stateProvider =
        parseBlockStateProviderJson(req(cfg, "to_place", id), id);
    if (JsonVal x = cfg["schedule_tick"])
      cf->scheduleTick = asBool(x, id);
  } else if (t == "minecraft:random_selector") {
    cf->kind = ConfiguredFeature::Kind::RandomSelector;
    for (JsonVal fv : req(cfg, "features", id).items()) {
      const JsonVal fo = asObj(fv, id);
      ConfiguredFeature::WeightedFeatureEntry w;
      w.chance = static_cast<float>(asNum(req(fo, "chance", id), id));
      w.feature = parsePlacedRefOrInline(req(fo, "feature", id), id);
      cf->weightedFeatures.push_back(std::move(w));
    }
    cf->defaultFeature = parsePlacedRefOrInline(req(cfg, "default", id), id);
  } else if (t == "minecraft:simple_random_selector") {
    cf->kind = ConfiguredFeature::Kind::SimpleRandomSelector;
    for (JsonVal fv : req(cfg, "features", id).items())
      cf->randomFeatures.push_back(parsePlacedRefOrInline(fv, id));
  } else if (t == "minecraft:random_boolean_selector") {
    cf->kind = ConfiguredFeature::Kind::RandomBooleanSelector;
    cf->featureTrue = parsePlacedRefOrInline(req(cfg, "feature_true", id), id);
    cf->featureFalse =
        parsePlacedRefOrInline(req(cfg, "feature_false", id), id);
  } else if (t == "minecraft:block_column") {
    cf->kind = ConfiguredFeature::Kind::BlockColumn;
    cf->columnDir = directionFromString(asStr(req(cfg, "direction", id), id));
    if (JsonVal x = cfg["prioritize_tip"])
      cf->prioritizeTip = asBool(x, id);
    if (JsonVal x = cfg["allowed_placement"])
      cf->allowedPlacement = parseBlockPredicateJson(x, id);
    for (JsonVal lv : req(cfg, "layers", id).items()) {
      const JsonVal lo = asObj(lv, id);
      ConfiguredFeature::ColumnLayer cl;
      cl.height = parseIntProviderJson(req(lo, "height", id), id);
      cl.provider = parseBlockStateProviderJson(req(lo, "provider", id), id);
      cf->layers.push_back(std::move(cl));
    }
  } else if (t == "minecraft:block_pile") {
    cf->kind = ConfiguredFeature::Kind::BlockPile;
    cf->stateProvider =
        parseBlockStateProviderJson(req(cfg, "state_provider", id), id);
  } else if (t == "minecraft:vegetation_patch" ||
             t == "minecraft:waterlogged_vegetation_patch") {
    cf->kind = (t == "minecraft:waterlogged_vegetation_patch")
                   ? ConfiguredFeature::Kind::WaterloggedVegetationPatch
                   : ConfiguredFeature::Kind::VegetationPatch;
    if (JsonVal rep = cfg["replaceable"]; rep && rep.isString()) {
      std::string r = rep.asString();
      if (!r.empty() && r.front() == '#')
        r.erase(r.begin());
      cf->replaceableTag = normId(r);
      cf->resolvedReplaceableTagId = findBlockTagId(cf->replaceableTag);
    }
    cf->groundState =
        parseBlockStateProviderJson(req(cfg, "ground_state", id), id);
    cf->vegetationFeature =
        parsePlacedRefOrInline(req(cfg, "vegetation_feature", id), id);
    if (JsonVal x = cfg["vertical_range"])
      cf->verticalRange = asInt(x, id);
    cf->patchDepth = parseIntProviderJson(req(cfg, "depth", id), id);
    cf->xzRadius = parseIntProviderJson(req(cfg, "xz_radius", id), id);
    if (JsonVal x = cfg["extra_bottom_block_chance"])
      cf->extraBottomBlockChance = static_cast<float>(asNum(x, id));
    if (JsonVal x = cfg["extra_edge_column_chance"])
      cf->extraEdgeColumnChance = static_cast<float>(asNum(x, id));
    if (JsonVal x = cfg["vegetation_chance"])
      cf->vegetationChance = static_cast<float>(asNum(x, id));
    if (JsonVal surf = cfg["surface"]; surf && surf.isString()) {
      cf->surfaceCeiling = (surf.asStringView() == "ceiling");
    }
  } else if (t == "minecraft:lake") {
    cf->kind = ConfiguredFeature::Kind::Lake;
    cf->lakeFluid = parseBlockStateProviderJson(req(cfg, "fluid", id), id);
    cf->lakeBarrier = parseBlockStateProviderJson(req(cfg, "barrier", id), id);
  } else if (t == "minecraft:nether_forest_vegetation") {
    cf->kind = ConfiguredFeature::Kind::NetherForestVegetation;
    cf->stateProvider =
        parseBlockStateProviderJson(req(cfg, "state_provider", id), id);
    cf->spreadWidth = asInt(req(cfg, "spread_width", id), id);
    cf->spreadHeight = asInt(req(cfg, "spread_height", id), id);
  } else if (t == "minecraft:glowstone_blob") {
    cf->kind = ConfiguredFeature::Kind::GlowstoneBlob;
  } else if (t == "minecraft:netherrack_replace_blobs") {
    cf->kind = ConfiguredFeature::Kind::NetherrackReplaceBlobs;
    cf->replaceTarget = parseBlockStateJson(req(cfg, "target", id), id);
    cf->replaceState = parseBlockStateJson(req(cfg, "state", id), id);
    cf->replaceRadius = parseIntProviderJson(req(cfg, "radius", id), id);
  } else if (t == "minecraft:freeze_top_layer") {
    cf->kind = ConfiguredFeature::Kind::FreezeTopLayer;
  } else if (t == "minecraft:end_spike") {
    cf->kind = ConfiguredFeature::Kind::EndSpike;
    if (JsonVal x = cfg["crystal_invulnerable"])
      cf->crystalInvulnerable = asBool(x, id);
    if (JsonVal arr = cfg["crystal_beam_target"]; arr && arr.isArray()) {
      if (arr.size() >= 3) {
        cf->crystalBeamTarget = Pos{asInt(arr.at(0), id), asInt(arr.at(1), id),
                                    asInt(arr.at(2), id)};
      }
    }
    if (JsonVal spikes = cfg["spikes"]; spikes && spikes.isArray()) {
      for (JsonVal sv : spikes.items()) {
        const JsonVal so = asObj(sv, id);
        ConfiguredFeature::EndSpikeDef sd;
        if (JsonVal x = so["centerX"])
          sd.centerX = asInt(x, id);
        if (JsonVal x = so["centerZ"])
          sd.centerZ = asInt(x, id);
        if (JsonVal x = so["radius"])
          sd.radius = asInt(x, id);
        if (JsonVal x = so["height"])
          sd.height = asInt(x, id);
        if (JsonVal x = so["guarded"])
          sd.guarded = asBool(x, id);
        cf->endSpikes.push_back(sd);
      }
    }
  } else if (t == "minecraft:end_island") {
    cf->kind = ConfiguredFeature::Kind::EndIsland;
  } else if (t == "minecraft:tree") {
    cf->kind = ConfiguredFeature::Kind::Tree;
    cf->tree.trunkProvider =
        parseBlockStateProviderJson(req(cfg, "trunk_provider", id), id);
    cf->tree.foliageProvider =
        parseBlockStateProviderJson(req(cfg, "foliage_provider", id), id);
    if (JsonVal x = cfg["dirt_provider"]) {
      cf->tree.dirtProvider = parseBlockStateProviderJson(x, id);
    } else {
      cf->tree.dirtProvider.kind = BlockStateProvider::Kind::Simple;
      cf->tree.dirtProvider.simpleState = Blocks::DIRT.defaultState();
    }
    if (JsonVal x = cfg["below_trunk_provider"]) {
      cf->tree.belowTrunkProvider = std::make_shared<BlockStateProvider>(
          parseBlockStateProviderJson(x, id));
    }
    if (JsonVal x = cfg["ignore_vines"])
      cf->tree.ignoreVines = asBool(x, id);

    auto parseHolderSet = [&](JsonVal hv, std::string &outTag,
                              std::vector<std::string> &outIds) {
      if (hv.isString()) {
        std::string s = hv.asString();
        if (!s.empty() && s.front() == '#') {
          s.erase(s.begin());
          outTag = normId(s);
        } else {
          outIds.push_back(normId(s));
        }
      } else if (hv.isArray()) {
        for (JsonVal el : hv.items()) {
          if (el.isString())
            outIds.push_back(normId(el.asStringView()));
        }
      }
    };

    const JsonVal tp = asObj(req(cfg, "trunk_placer", id), id);
    const std::string tpType = normId(asStr(req(tp, "type", id), id));
    if (const auto kind = parseTrunkPlacerKind(tpType)) {
      cf->tree.trunkPlacer = *kind;
    } else {
      throw std::runtime_error(std::string(id) + ": unsupported trunk_placer " +
                               tpType);
    }
    cf->tree.baseHeight = asInt(req(tp, "base_height", id), id);
    cf->tree.heightRandA = asInt(req(tp, "height_rand_a", id), id);
    cf->tree.heightRandB = asInt(req(tp, "height_rand_b", id), id);
    if (JsonVal x = tp["min_height_for_leaves"])
      cf->tree.minHeightForLeaves = asInt(x, id);
    if (JsonVal x = tp["bend_length"])
      cf->tree.bendLength = parseIntProviderJson(x, id);
    if (JsonVal x = tp["branch_count"])
      cf->tree.branchCount = parseIntProviderJson(x, id);
    if (JsonVal x = tp["branch_horizontal_length"])
      cf->tree.branchHorizontalLength = parseIntProviderJson(x, id);
    if (JsonVal x = tp["branch_start_offset_from_top"]) {
      const JsonVal bo = asObj(x, id);
      cf->tree.branchStartMin = asInt(req(bo, "min_inclusive", id), id);
      cf->tree.branchStartMax = asInt(req(bo, "max_inclusive", id), id);
    }
    if (JsonVal x = tp["branch_end_offset_from_top"])
      cf->tree.branchEndOffset = parseIntProviderJson(x, id);
    if (JsonVal x = tp["extra_branch_steps"])
      cf->tree.extraBranchSteps = parseIntProviderJson(x, id);
    if (JsonVal x = tp["place_branch_per_log_probability"])
      cf->tree.placeBranchPerLogProbability = static_cast<float>(asNum(x, id));
    if (JsonVal x = tp["extra_branch_length"])
      cf->tree.extraBranchLength = parseIntProviderJson(x, id);
    if (JsonVal x = tp["can_grow_through"]) {
      parseHolderSet(x, cf->tree.trunkCanGrowThroughTag,
                     cf->tree.trunkCanGrowThroughIds);
    }

    const JsonVal fp = asObj(req(cfg, "foliage_placer", id), id);
    const std::string fpType = normId(asStr(req(fp, "type", id), id));
    if (const auto kind = parseFoliagePlacerKind(fpType)) {
      cf->tree.foliagePlacer = *kind;
    } else {
      throw std::runtime_error(std::string(id) +
                               ": unsupported foliage_placer " + fpType);
    }
    cf->tree.foliageRadius = parseIntProviderJson(req(fp, "radius", id), id);
    cf->tree.foliageOffset = parseIntProviderJson(req(fp, "offset", id), id);
    if (JsonVal x = fp["height"]) {
      if (x.isNumber())
        cf->tree.foliageHeight = asInt(x, id);
      else {
        cf->tree.trunkHeightProvider = parseIntProviderJson(x, id);
        cf->tree.cherryHeight = parseIntProviderJson(x, id);
      }
    }
    if (JsonVal x = fp["trunk_height"])
      cf->tree.trunkHeightProvider = parseIntProviderJson(x, id);
    if (JsonVal x = fp["crown_height"])
      cf->tree.crownHeight = parseIntProviderJson(x, id);
    if (JsonVal x = fp["foliage_height"])
      cf->tree.trunkHeightProvider = parseIntProviderJson(x, id);
    if (JsonVal x = fp["leaf_placement_attempts"])
      cf->tree.leafPlacementAttempts = asInt(x, id);
    if (JsonVal x = fp["wide_bottom_layer_hole_chance"])
      cf->tree.wideBottomLayerHoleChance = static_cast<float>(asNum(x, id));
    if (JsonVal x = fp["corner_hole_chance"])
      cf->tree.cornerHoleChance = static_cast<float>(asNum(x, id));
    if (JsonVal x = fp["hanging_leaves_chance"])
      cf->tree.hangingLeavesChance = static_cast<float>(asNum(x, id));
    if (JsonVal x = fp["hanging_leaves_extension_chance"])
      cf->tree.hangingLeavesExtensionChance = static_cast<float>(asNum(x, id));

    const JsonVal ms = asObj(req(cfg, "minimum_size", id), id);
    if (JsonVal mt = ms["type"];
        mt && mt.isString() &&
        normId(mt.asStringView()) == "minecraft:three_layers_feature_size") {
      cf->tree.isThreeLayersSize = true;
    }
    if (JsonVal x = ms["limit"])
      cf->tree.minSizeLimit = asInt(x, id);
    if (JsonVal x = ms["upper_limit"])
      cf->tree.upperSizeLimit = asInt(x, id);
    if (JsonVal x = ms["lower_size"])
      cf->tree.lowerSize = asInt(x, id);
    if (JsonVal x = ms["middle_size"])
      cf->tree.middleSize = asInt(x, id);
    if (JsonVal x = ms["upper_size"])
      cf->tree.upperSize = asInt(x, id);
    if (JsonVal x = ms["min_clipped_height"]; x && x.isNumber()) {
      cf->tree.minClippedHeight = asInt(x, id);
    }

    if (JsonVal decs = cfg["decorators"]; decs && decs.isArray()) {
      for (JsonVal dv : decs.items())
        cf->tree.decorators.push_back(parseTreeDecoratorJson(dv, id));
    }

    if (JsonVal ro = cfg["root_placer"]; ro && ro.isObject()) {
      ConfiguredFeature::RootPlacerConfig rp;
      rp.trunkOffsetY = parseIntProviderJson(req(ro, "trunk_offset_y", id), id);
      rp.rootProvider =
          parseBlockStateProviderJson(req(ro, "root_provider", id), id);
      if (JsonVal ao = ro["above_root_placement"]; ao && ao.isObject()) {
        rp.aboveRootProvider = parseBlockStateProviderJson(
            req(ao, "above_root_provider", id), id);
        rp.aboveRootPlacementChance = static_cast<float>(
            asNum(req(ao, "above_root_placement_chance", id), id));
      }
      if (JsonVal mo = ro["mangrove_root_placement"]; mo && mo.isObject()) {
        parseHolderSet(req(mo, "can_grow_through", id), rp.canGrowThroughTag,
                       rp.canGrowThroughIds);
        parseHolderSet(req(mo, "muddy_roots_in", id), rp.muddyRootsInTag,
                       rp.muddyRootsInIds);
        rp.muddyRootsProvider =
            parseBlockStateProviderJson(req(mo, "muddy_roots_provider", id), id);
        rp.maxRootLength = asInt(req(mo, "max_root_length", id), id);
        rp.maxRootWidth = asInt(req(mo, "max_root_width", id), id);
        rp.randomSkewChance =
            static_cast<float>(asNum(req(mo, "random_skew_chance", id), id));
      }
      cf->tree.rootPlacer = std::move(rp);
    }
  } else if (t == "minecraft:fallen_tree") {
    cf->kind = ConfiguredFeature::Kind::FallenTree;
    cf->fallenTree.trunkProvider =
        parseBlockStateProviderJson(req(cfg, "trunk_provider", id), id);
    cf->fallenTree.logLength = parseIntProviderJson(req(cfg, "log_length", id), id);
    auto parseDecs = [&](const char *key,
                         std::vector<ConfiguredFeature::TreeDecoratorConfig> &out) {
      if (JsonVal arr = cfg[key]; arr && arr.isArray()) {
        for (JsonVal dv : arr.items()) {
          out.push_back(parseTreeDecoratorJson(dv, id));
        }
      }
    };
    parseDecs("stump_decorators", cf->fallenTree.stumpDecorators);
    parseDecs("log_decorators", cf->fallenTree.logDecorators);
  } else if (t == "minecraft:huge_red_mushroom" ||
             t == "minecraft:huge_brown_mushroom") {
    cf->kind = (t == "minecraft:huge_red_mushroom")
                   ? ConfiguredFeature::Kind::HugeRedMushroom
                   : ConfiguredFeature::Kind::HugeBrownMushroom;
    cf->hugeMushroom.capProvider =
        parseBlockStateProviderJson(req(cfg, "cap_provider", id), id);
    cf->hugeMushroom.stemProvider =
        parseBlockStateProviderJson(req(cfg, "stem_provider", id), id);
    if (JsonVal x = cfg["foliage_radius"])
      cf->hugeMushroom.foliageRadius = asInt(x, id);
    if (JsonVal x = cfg["can_place_on"])
      cf->hugeMushroom.canPlaceOn = parseBlockPredicateJson(x, id);
    else {
      cf->hugeMushroom.canPlaceOn.kind = BlockPredicate::Kind::AlwaysTrue;
    }
  } else if (t == "minecraft:huge_fungus") {
    cf->kind = ConfiguredFeature::Kind::HugeFungus;
    cf->hugeFungus.validBaseState =
        parseBlockStateJson(req(cfg, "valid_base_block", id), id);
    cf->hugeFungus.stemState =
        parseBlockStateJson(req(cfg, "stem_state", id), id);
    cf->hugeFungus.hatState =
        parseBlockStateJson(req(cfg, "hat_state", id), id);
    cf->hugeFungus.decorState =
        parseBlockStateJson(req(cfg, "decor_state", id), id);
    if (JsonVal x = cfg["replaceable_blocks"])
      cf->hugeFungus.replaceableBlocks = parseBlockPredicateJson(x, id);
    if (JsonVal x = cfg["planted"])
      cf->hugeFungus.planted = asBool(x, id);
  } else if (t == "minecraft:seagrass") {
    cf->kind = ConfiguredFeature::Kind::Seagrass;
    cf->probability = static_cast<float>(asNum(req(cfg, "probability", id), id));
  } else if (t == "minecraft:bamboo") {
    cf->kind = ConfiguredFeature::Kind::Bamboo;
    cf->probability = static_cast<float>(asNum(req(cfg, "probability", id), id));
  } else if (t == "minecraft:basalt_columns") {
    cf->kind = ConfiguredFeature::Kind::BasaltColumns;
    cf->basaltColumns.reach = parseIntProviderJson(req(cfg, "reach", id), id);
    cf->basaltColumns.height = parseIntProviderJson(req(cfg, "height", id), id);
  } else if (t == "minecraft:basalt_pillar") {
    cf->kind = ConfiguredFeature::Kind::BasaltPillar;
  } else if (t == "minecraft:block_blob") {
    cf->kind = ConfiguredFeature::Kind::BlockBlob;
    cf->blockBlob.state = parseBlockStateJson(req(cfg, "state", id), id);
    cf->blockBlob.canPlaceOn =
        parseBlockPredicateJson(req(cfg, "can_place_on", id), id);
  } else if (t == "minecraft:blue_ice") {
    cf->kind = ConfiguredFeature::Kind::BlueIce;
  } else if (t == "minecraft:bonus_chest") {
    cf->kind = ConfiguredFeature::Kind::BonusChest;
  } else if (t == "minecraft:chorus_plant") {
    cf->kind = ConfiguredFeature::Kind::ChorusPlant;
  } else if (t == "minecraft:coral_tree") {
    cf->kind = ConfiguredFeature::Kind::CoralTree;
  } else if (t == "minecraft:coral_claw") {
    cf->kind = ConfiguredFeature::Kind::CoralClaw;
  } else if (t == "minecraft:coral_mushroom") {
    cf->kind = ConfiguredFeature::Kind::CoralMushroom;
  } else if (t == "minecraft:pointed_dripstone") {
    cf->kind = ConfiguredFeature::Kind::PointedDripstone;
    if (JsonVal x = cfg["chance_of_taller_dripstone"])
      cf->pointedDripstone.chanceOfTallerDripstone =
          static_cast<float>(asNum(x, id));
    if (JsonVal x = cfg["chance_of_directional_spread"])
      cf->pointedDripstone.chanceOfDirectionalSpread =
          static_cast<float>(asNum(x, id));
    if (JsonVal x = cfg["chance_of_spread_radius2"])
      cf->pointedDripstone.chanceOfSpreadRadius2 =
          static_cast<float>(asNum(x, id));
    if (JsonVal x = cfg["chance_of_spread_radius3"])
      cf->pointedDripstone.chanceOfSpreadRadius3 =
          static_cast<float>(asNum(x, id));
  } else if (t == "minecraft:delta_feature") {
    cf->kind = ConfiguredFeature::Kind::DeltaFeature;
    cf->delta.contents = parseBlockStateJson(req(cfg, "contents", id), id);
    cf->delta.rim = parseBlockStateJson(req(cfg, "rim", id), id);
    cf->delta.size = parseIntProviderJson(req(cfg, "size", id), id);
    cf->delta.rimSize = parseIntProviderJson(req(cfg, "rim_size", id), id);
  } else if (t == "minecraft:desert_well") {
    cf->kind = ConfiguredFeature::Kind::DesertWell;
  } else if (t == "minecraft:dripstone_cluster") {
    cf->kind = ConfiguredFeature::Kind::DripstoneCluster;
    cf->dripstoneCluster.floorToCeilingSearchRange =
        asInt(req(cfg, "floor_to_ceiling_search_range", id), id);
    cf->dripstoneCluster.height =
        parseIntProviderJson(req(cfg, "height", id), id);
    cf->dripstoneCluster.radius =
        parseIntProviderJson(req(cfg, "radius", id), id);
    cf->dripstoneCluster.maxStalagmiteStalactiteHeightDiff =
        asInt(req(cfg, "max_stalagmite_stalactite_height_diff", id), id);
    cf->dripstoneCluster.heightDeviation =
        asInt(req(cfg, "height_deviation", id), id);
    cf->dripstoneCluster.dripstoneBlockLayerThickness =
        parseIntProviderJson(req(cfg, "dripstone_block_layer_thickness", id), id);
    cf->dripstoneCluster.density =
        parseFloatProviderJson(req(cfg, "density", id), id);
    cf->dripstoneCluster.wetness =
        parseFloatProviderJson(req(cfg, "wetness", id), id);
    cf->dripstoneCluster.chanceOfDripstoneColumnAtMaxDistanceFromCenter =
        static_cast<float>(asNum(
            req(cfg, "chance_of_dripstone_column_at_max_distance_from_center", id),
            id));
    cf->dripstoneCluster.maxDistanceFromEdgeAffectingChanceOfDripstoneColumn =
        asInt(
            req(cfg, "max_distance_from_edge_affecting_chance_of_dripstone_column",
                id),
            id);
    cf->dripstoneCluster.maxDistanceFromCenterAffectingHeightBias = asInt(
        req(cfg, "max_distance_from_center_affecting_height_bias", id), id);
  } else if (t == "minecraft:end_gateway") {
    cf->kind = ConfiguredFeature::Kind::EndGateway;
    cf->endGateway.exact = asBool(req(cfg, "exact", id), id);
    if (JsonVal arr = cfg["exit"]; arr && arr.isArray()) {
      if (arr.size() >= 3) {
        cf->endGateway.exit = Pos{asInt(arr.at(0), id), asInt(arr.at(1), id),
                                  asInt(arr.at(2), id)};
      }
    }
  } else if (t == "minecraft:end_platform") {
    cf->kind = ConfiguredFeature::Kind::EndPlatform;
  } else if (t == "minecraft:fossil") {
    cf->kind = ConfiguredFeature::Kind::Fossil;
    for (JsonVal s : req(cfg, "fossil_structures", id).items()) {
      cf->fossil.fossilStructures.push_back(normId(asStr(s, id)));
    }
    for (JsonVal s : req(cfg, "overlay_structures", id).items()) {
      cf->fossil.overlayStructures.push_back(normId(asStr(s, id)));
    }
    cf->fossil.fossilProcessors =
        normId(asStr(req(cfg, "fossil_processors", id), id));
    cf->fossil.overlayProcessors =
        normId(asStr(req(cfg, "overlay_processors", id), id));
    cf->fossil.maxEmptyCornersAllowed =
        asInt(req(cfg, "max_empty_corners_allowed", id), id);
  } else if (t == "minecraft:geode") {
    cf->kind = ConfiguredFeature::Kind::Geode;
    auto parseTagNoHash = [&](JsonVal tv) {
      std::string s = asStr(tv, id);
      if (!s.empty() && s.front() == '#')
        s.erase(s.begin());
      return normId(s);
    };
    const JsonVal blocks = asObj(req(cfg, "blocks", id), id);
    cf->geode.fillingProvider =
        parseBlockStateProviderJson(req(blocks, "filling_provider", id), id);
    cf->geode.innerLayerProvider =
        parseBlockStateProviderJson(req(blocks, "inner_layer_provider", id), id);
    cf->geode.alternateInnerLayerProvider = parseBlockStateProviderJson(
        req(blocks, "alternate_inner_layer_provider", id), id);
    cf->geode.middleLayerProvider = parseBlockStateProviderJson(
        req(blocks, "middle_layer_provider", id), id);
    cf->geode.outerLayerProvider = parseBlockStateProviderJson(
        req(blocks, "outer_layer_provider", id), id);
    for (JsonVal pv : req(blocks, "inner_placements", id).items()) {
      cf->geode.innerPlacements.push_back(parseBlockStateJson(pv, id));
    }
    cf->geode.cannotReplaceTag =
        parseTagNoHash(req(blocks, "cannot_replace", id));
    cf->geode.invalidBlocksTag =
        parseTagNoHash(req(blocks, "invalid_blocks", id));

    if (JsonVal lo = cfg["layers"]; lo && lo.isObject()) {
      if (JsonVal x = lo["filling"])
        cf->geode.filling = asNum(x, id);
      if (JsonVal x = lo["inner_layer"])
        cf->geode.innerLayer = asNum(x, id);
      if (JsonVal x = lo["middle_layer"])
        cf->geode.middleLayer = asNum(x, id);
      if (JsonVal x = lo["outer_layer"])
        cf->geode.outerLayer = asNum(x, id);
    }
    if (JsonVal co = cfg["crack"]; co && co.isObject()) {
      if (JsonVal x = co["generate_crack_chance"])
        cf->geode.generateCrackChance = asNum(x, id);
      if (JsonVal x = co["base_crack_size"])
        cf->geode.baseCrackSize = asNum(x, id);
      if (JsonVal x = co["crack_point_offset"])
        cf->geode.crackPointOffset = asInt(x, id);
    }
    if (JsonVal x = cfg["use_potential_placements_chance"])
      cf->geode.usePotentialPlacementsChance = asNum(x, id);
    if (JsonVal x = cfg["use_alternate_layer0_chance"])
      cf->geode.useAlternateLayer0Chance = asNum(x, id);
    if (JsonVal x = cfg["placements_require_layer0_alternate"])
      cf->geode.placementsRequireLayer0Alternate = asBool(x, id);
    if (JsonVal x = cfg["outer_wall_distance"]) {
      cf->geode.outerWallDistance = parseIntProviderJson(x, id);
    } else {
      cf->geode.outerWallDistance.kind = IntProviderKind::Uniform;
      cf->geode.outerWallDistance.minInclusive = 4;
      cf->geode.outerWallDistance.maxInclusive = 5;
    }
    if (JsonVal x = cfg["distribution_points"]) {
      cf->geode.distributionPoints = parseIntProviderJson(x, id);
    } else {
      cf->geode.distributionPoints.kind = IntProviderKind::Uniform;
      cf->geode.distributionPoints.minInclusive = 3;
      cf->geode.distributionPoints.maxInclusive = 4;
    }
    if (JsonVal x = cfg["point_offset"]) {
      cf->geode.pointOffset = parseIntProviderJson(x, id);
    } else {
      cf->geode.pointOffset.kind = IntProviderKind::Uniform;
      cf->geode.pointOffset.minInclusive = 1;
      cf->geode.pointOffset.maxInclusive = 2;
    }
    if (JsonVal x = cfg["min_gen_offset"])
      cf->geode.minGenOffset = asInt(x, id);
    if (JsonVal x = cfg["max_gen_offset"])
      cf->geode.maxGenOffset = asInt(x, id);
    if (JsonVal x = cfg["noise_multiplier"])
      cf->geode.noiseMultiplier = asNum(x, id);
    cf->geode.invalidBlocksThreshold =
        asInt(req(cfg, "invalid_blocks_threshold", id), id);
  } else if (t == "minecraft:iceberg") {
    cf->kind = ConfiguredFeature::Kind::Iceberg;
    cf->simpleBlockState = parseBlockStateJson(req(cfg, "state", id), id);
  } else if (t == "minecraft:kelp") {
    cf->kind = ConfiguredFeature::Kind::Kelp;
  } else if (t == "minecraft:large_dripstone") {
    cf->kind = ConfiguredFeature::Kind::LargeDripstone;
    if (JsonVal x = cfg["floor_to_ceiling_search_range"])
      cf->largeDripstone.floorToCeilingSearchRange = asInt(x, id);
    cf->largeDripstone.columnRadius =
        parseIntProviderJson(req(cfg, "column_radius", id), id);
    cf->largeDripstone.heightScale =
        parseFloatProviderJson(req(cfg, "height_scale", id), id);
    cf->largeDripstone.maxColumnRadiusToCaveHeightRatio = static_cast<float>(
        asNum(req(cfg, "max_column_radius_to_cave_height_ratio", id), id));
    cf->largeDripstone.stalactiteBluntness =
        parseFloatProviderJson(req(cfg, "stalactite_bluntness", id), id);
    cf->largeDripstone.stalagmiteBluntness =
        parseFloatProviderJson(req(cfg, "stalagmite_bluntness", id), id);
    cf->largeDripstone.windSpeed =
        parseFloatProviderJson(req(cfg, "wind_speed", id), id);
    cf->largeDripstone.minRadiusForWind =
        asInt(req(cfg, "min_radius_for_wind", id), id);
    cf->largeDripstone.minBluntnessForWind =
        static_cast<float>(asNum(req(cfg, "min_bluntness_for_wind", id), id));
  } else if (t == "minecraft:monster_room") {
    cf->kind = ConfiguredFeature::Kind::MonsterRoom;
  } else if (t == "minecraft:multiface_growth") {
    cf->kind = ConfiguredFeature::Kind::MultifaceGrowth;
    if (JsonVal x = cfg["block"])
      cf->multifaceGrowth.blockId = normId(asStr(x, id));
    if (JsonVal x = cfg["search_range"])
      cf->multifaceGrowth.searchRange = asInt(x, id);
    if (JsonVal x = cfg["can_place_on_floor"])
      cf->multifaceGrowth.canPlaceOnFloor = asBool(x, id);
    if (JsonVal x = cfg["can_place_on_ceiling"])
      cf->multifaceGrowth.canPlaceOnCeiling = asBool(x, id);
    if (JsonVal x = cfg["can_place_on_wall"])
      cf->multifaceGrowth.canPlaceOnWall = asBool(x, id);
    if (JsonVal x = cfg["chance_of_spreading"]) {
      cf->multifaceGrowth.chanceOfSpreading = static_cast<float>(asNum(x, id));
    }
    const JsonVal placedOn = req(cfg, "can_be_placed_on", id);
    if (placedOn.isString()) {
      std::string s = placedOn.asString();
      if (!s.empty() && s.front() == '#') {
        s.erase(s.begin());
        cf->multifaceGrowth.canBePlacedOnTag = normId(s);
      } else {
        cf->multifaceGrowth.canBePlacedOnIds.push_back(normId(s));
      }
    } else if (placedOn.isArray()) {
      for (JsonVal el : placedOn.items()) {
        if (el.isString())
          cf->multifaceGrowth.canBePlacedOnIds.push_back(
              normId(el.asStringView()));
      }
    }
  } else if (t == "minecraft:root_system") {
    cf->kind = ConfiguredFeature::Kind::RootSystem;
    cf->rootSystem.treeFeature =
        parsePlacedRefOrInline(req(cfg, "feature", id), id);
    cf->rootSystem.requiredVerticalSpaceForTree =
        asInt(req(cfg, "required_vertical_space_for_tree", id), id);
    cf->rootSystem.rootRadius = asInt(req(cfg, "root_radius", id), id);
    {
      std::string r = asStr(req(cfg, "root_replaceable", id), id);
      if (!r.empty() && r.front() == '#')
        r.erase(r.begin());
      cf->rootSystem.rootReplaceableTag = normId(r);
    }
    cf->rootSystem.rootStateProvider =
        parseBlockStateProviderJson(req(cfg, "root_state_provider", id), id);
    cf->rootSystem.rootPlacementAttempts =
        asInt(req(cfg, "root_placement_attempts", id), id);
    cf->rootSystem.rootColumnMaxHeight =
        asInt(req(cfg, "root_column_max_height", id), id);
    cf->rootSystem.hangingRootRadius =
        asInt(req(cfg, "hanging_root_radius", id), id);
    cf->rootSystem.hangingRootsVerticalSpan =
        asInt(req(cfg, "hanging_roots_vertical_span", id), id);
    cf->rootSystem.hangingRootStateProvider = parseBlockStateProviderJson(
        req(cfg, "hanging_root_state_provider", id), id);
    cf->rootSystem.hangingRootPlacementAttempts =
        asInt(req(cfg, "hanging_root_placement_attempts", id), id);
    cf->rootSystem.allowedVerticalWaterForTree =
        asInt(req(cfg, "allowed_vertical_water_for_tree", id), id);
    cf->rootSystem.allowedTreePosition =
        parseBlockPredicateJson(req(cfg, "allowed_tree_position", id), id);
  } else if (t == "minecraft:sculk_patch") {
    cf->kind = ConfiguredFeature::Kind::SculkPatch;
    cf->sculkPatch.chargeCount = asInt(req(cfg, "charge_count", id), id);
    cf->sculkPatch.amountPerCharge =
        asInt(req(cfg, "amount_per_charge", id), id);
    cf->sculkPatch.spreadAttempts = asInt(req(cfg, "spread_attempts", id), id);
    cf->sculkPatch.growthRounds = asInt(req(cfg, "growth_rounds", id), id);
    cf->sculkPatch.spreadRounds = asInt(req(cfg, "spread_rounds", id), id);
    cf->sculkPatch.extraRareGrowths =
        parseIntProviderJson(req(cfg, "extra_rare_growths", id), id);
    cf->sculkPatch.catalystChance =
        static_cast<float>(asNum(req(cfg, "catalyst_chance", id), id));
  } else if (t == "minecraft:sea_pickle") {
    cf->kind = ConfiguredFeature::Kind::SeaPickle;
    cf->countProvider = parseIntProviderJson(req(cfg, "count", id), id);
  } else if (t == "minecraft:spike") {
    cf->kind = ConfiguredFeature::Kind::Spike;
    cf->spike.state = parseBlockStateJson(req(cfg, "state", id), id);
    cf->spike.canPlaceOn =
        parseBlockPredicateJson(req(cfg, "can_place_on", id), id);
    cf->spike.canReplace =
        parseBlockPredicateJson(req(cfg, "can_replace", id), id);
  } else if (t == "minecraft:twisting_vines") {
    cf->kind = ConfiguredFeature::Kind::TwistingVines;
    cf->twistingVines.spreadWidth = asInt(req(cfg, "spread_width", id), id);
    cf->twistingVines.spreadHeight = asInt(req(cfg, "spread_height", id), id);
    cf->twistingVines.maxHeight = asInt(req(cfg, "max_height", id), id);
  } else if (t == "minecraft:underwater_magma") {
    cf->kind = ConfiguredFeature::Kind::UnderwaterMagma;
    cf->underwaterMagma.floorSearchRange =
        asInt(req(cfg, "floor_search_range", id), id);
    cf->underwaterMagma.placementRadiusAroundFloor =
        asInt(req(cfg, "placement_radius_around_floor", id), id);
    cf->underwaterMagma.placementProbabilityPerValidPosition =
        static_cast<float>(asNum(
            req(cfg, "placement_probability_per_valid_position", id), id));
  } else if (t == "minecraft:vines") {
    cf->kind = ConfiguredFeature::Kind::Vines;
  } else if (t == "minecraft:void_start_platform") {
    cf->kind = ConfiguredFeature::Kind::VoidStartPlatform;
  } else if (t == "minecraft:weeping_vines") {
    cf->kind = ConfiguredFeature::Kind::WeepingVines;
  } else {
    cf->kind = ConfiguredFeature::Kind::Unsupported;
  }
  return cf;
}

} // namespace tuff::worldgen
