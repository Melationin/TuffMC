#include "tuff/world/levelgen/structure_pieces_common.hpp"

#include "tuff/world/block/block_transform.hpp"
#include "tuff/world/block/random_tick.hpp"
#include "tuff/world/fluid/fluid.hpp"
#include "tuff/world/levelgen/biome_source.hpp"
#include "tuff/world/levelgen/noise_chunk_generator.hpp"
#include "tuff/world/levelgen/noise_router.hpp"
#include "tuff/world/levelgen/surface_rules.hpp"

#include <algorithm>
#include <array>
#include <limits>
#include <string>

namespace tuff::worldgen {
namespace {

constexpr std::array<Direction, 4> kHorizontalDirections{
    Direction::North, Direction::East, Direction::South, Direction::West};

bool isShapeCheckBlock(const BlockState &state) noexcept {
  return state.is(Blocks::NETHER_BRICK_FENCE) || state.is(Blocks::TORCH) ||
         state.is(Blocks::WALL_TORCH) || state.is(Blocks::OAK_FENCE) ||
         state.is(Blocks::SPRUCE_FENCE) || state.is(Blocks::DARK_OAK_FENCE) ||
         state.is(Blocks::PALE_OAK_FENCE) || state.is(Blocks::ACACIA_FENCE) ||
         state.is(Blocks::BIRCH_FENCE) || state.is(Blocks::JUNGLE_FENCE) ||
         state.is(Blocks::LADDER) || state.is(Blocks::IRON_BARS);
}

std::string normResourceId(std::string_view id) {
  if (id.find(':') != std::string_view::npos)
    return std::string(id);
  return "minecraft:" + std::string(id);
}

nbt::Tag makeIntTag(std::int32_t v) { return nbt::Tag::makeInt(v); }

nbt::Tag makeShortTag(std::int16_t v) { return nbt::Tag::makeShort(v); }

nbt::Tag makeLongTag(std::int64_t v) { return nbt::Tag::makeLong(v); }

nbt::Tag makeStringTag(std::string s) { return nbt::Tag::makeString(s); }

void putCompoundField(nbt::Tag &compound, std::string key, nbt::Tag value) {
  if (!compound.isCompound())
    compound = nbt::Tag::makeCompound();
  compound.put(std::move(key), std::move(value));
}

Direction horizontalClockWise(Direction d) noexcept {
  switch (d) {
  case Direction::North:
    return Direction::East;
  case Direction::East:
    return Direction::South;
  case Direction::South:
    return Direction::West;
  case Direction::West:
    return Direction::North;
  default:
    return d;
  }
}

BlockState safeGetBlock(const WorldGenRegion &region, Pos pos) {
  if (region.getChunkIfAllowed(pos.x >> 4, pos.z >> 4, ChunkStatusId::Empty) ==
      nullptr) {
    return Blocks::AIR.defaultState();
  }
  return region.getBlockState(pos.x, pos.y, pos.z);
}

} // namespace

int getWorldX(const StructurePiece &p, int x, int z) noexcept {
  switch (p.orientation) {
  case Direction::North:
  case Direction::South:
    return p.boundingBox.minX + x;
  case Direction::West:
    return p.boundingBox.maxX - z;
  case Direction::East:
    return p.boundingBox.minX + z;
  default:
    return x;
  }
}

int getWorldY(const StructurePiece &p, int y) noexcept {
  if (p.orientation == Direction::Down || p.orientation == Direction::Up)
    return y;
  return y + p.boundingBox.minY;
}

int getWorldZ(const StructurePiece &p, int x, int z) noexcept {
  switch (p.orientation) {
  case Direction::North:
    return p.boundingBox.maxZ - z;
  case Direction::South:
    return p.boundingBox.minZ + z;
  case Direction::West:
  case Direction::East:
    return p.boundingBox.minZ + x;
  default:
    return z;
  }
}

Pos getWorldPos(const StructurePiece &p, int x, int y, int z) noexcept {
  return Pos{getWorldX(p, x, z), getWorldY(p, y), getWorldZ(p, x, z)};
}

BoundingBox makePieceBoundingBox(int x, int y, int z, Direction dir, int width,
                                 int height, int depth) noexcept {
  if (dir == Direction::North || dir == Direction::South) {
    return BoundingBox{x, y, z, x + width - 1, y + height - 1, z + depth - 1};
  }
  return BoundingBox{x, y, z, x + depth - 1, y + height - 1, z + width - 1};
}

Direction getRandomHorizontalDirection(RandomSource &rng) noexcept {
  return kHorizontalDirections[static_cast<std::size_t>(rng.nextInt(4))];
}

BlockState orientBlockForPiece(const BlockState &state, Direction orientation) {
  if (state.isAir())
    return state;
  Mirror mirror = Mirror::None;
  Rotation rotation = Rotation::None;
  switch (orientation) {
  case Direction::South:
    mirror = Mirror::LeftRight;
    rotation = Rotation::None;
    break;
  case Direction::West:
    mirror = Mirror::LeftRight;
    rotation = Rotation::Clockwise90;
    break;
  case Direction::East:
    mirror = Mirror::None;
    rotation = Rotation::Clockwise90;
    break;
  default:
    return state;
  }
  BlockState result = state;
  if (mirror != Mirror::None)
    result = result.block().mirror(result, mirror);
  if (rotation != Rotation::None)
    result = result.block().rotate(result, rotation);
  return result;
}

bool isReplaceableByStructures(const BlockState &state) noexcept {
  return state.isAir() || state.block().isLiquid() ||
         state.is(Blocks::GLOW_LICHEN) || state.is(Blocks::SEAGRASS) ||
         state.is(Blocks::TALL_SEAGRASS);
}

void placeBlock(WorldGenRegion &region, const StructurePiece &p,
                const BlockState &state, int x, int y, int z,
                const BoundingBox &chunkBounds) {
  const Pos pos = getWorldPos(p, x, y, z);
  if (!chunkBounds.isInside(pos.x, pos.y, pos.z))
    return;
  BlockState placed = orientBlockForPiece(state, p.orientation);
  if (p.liquidSettings == LiquidSettings::ApplyWaterlogging &&
      placed.hasProperty("waterlogged") &&
      placed.getView("waterlogged") != "true") {
    const FluidState prevFluid = region.getFluidState(pos.x, pos.y, pos.z);
    if (prevFluid.isSourceOfType(Fluids::water())) {
      placed = placed.with("waterlogged", "true");
    }
  }
  if (!region.setBlockState(pos.x, pos.y, pos.z, placed, 2))
    return;
  if (isShapeCheckBlock(placed)) {
    if (BaseChunk *chunk =
            region.getChunkIfAllowed(pos.x >> 4, pos.z >> 4, ChunkStatusId::Empty);
        chunk && chunk->isProtoChunk()) {
      static_cast<ProtoChunk *>(chunk)->markPosForPostprocessing(pos.x, pos.y,
                                                                 pos.z);
    }
  }
}

BlockState getBlock(const WorldGenRegion &region, const StructurePiece &p,
                    int x, int y, int z, const BoundingBox &chunkBounds) {
  const Pos pos = getWorldPos(p, x, y, z);
  if (!chunkBounds.isInside(pos.x, pos.y, pos.z))
    return Blocks::AIR.defaultState();
  return region.getBlockState(pos.x, pos.y, pos.z);
}

bool isInterior(const WorldGenRegion &region, const StructurePiece &p, int x,
                int y, int z, const BoundingBox &chunkBounds) {
  const Pos pos = getWorldPos(p, x, y + 1, z);
  if (!chunkBounds.isInside(pos.x, pos.y, pos.z))
    return false;
  // `WorldGenRegion::getHeight` 返回最高占用方块 Y（firstAvailable - 1），
  // 对齐原版 `pos.getY() < level.getHeight(OCEAN_FLOOR_WG, x, z)` 需加 1。
  return pos.y <
         region.getHeight(HeightmapType::OceanFloorWG, pos.x, pos.z) + 1;
}

void generateBox(WorldGenRegion &region, const StructurePiece &p,
                 const BoundingBox &chunkBounds, int x0, int y0, int z0, int x1,
                 int y1, int z1, const BlockState &edgeState,
                 const BlockState &fillState, bool skipAir) {
  for (int y = y0; y <= y1; ++y) {
    for (int x = x0; x <= x1; ++x) {
      for (int z = z0; z <= z1; ++z) {
        if (!skipAir || !getBlock(region, p, x, y, z, chunkBounds).isAir()) {
          if (y != y0 && y != y1 && x != x0 && x != x1 && z != z0 && z != z1) {
            placeBlock(region, p, fillState, x, y, z, chunkBounds);
          } else {
            placeBlock(region, p, edgeState, x, y, z, chunkBounds);
          }
        }
      }
    }
  }
}

void generateBox(
    WorldGenRegion &region, const StructurePiece &p,
    const BoundingBox &chunkBounds, int x0, int y0, int z0, int x1, int y1,
    int z1, bool skipAir, RandomSource &rng,
    const std::function<BlockState(RandomSource &, int, int, int, bool)>
        &selector) {
  for (int y = y0; y <= y1; ++y) {
    for (int x = x0; x <= x1; ++x) {
      for (int z = z0; z <= z1; ++z) {
        if (!skipAir || !getBlock(region, p, x, y, z, chunkBounds).isAir()) {
          const bool isEdge =
              (y == y0 || y == y1 || x == x0 || x == x1 || z == z0 || z == z1);
          placeBlock(region, p, selector(rng, x, y, z, isEdge), x, y, z,
                     chunkBounds);
        }
      }
    }
  }
}

void generateMaybeBox(WorldGenRegion &region, const StructurePiece &p,
                      const BoundingBox &chunkBounds, RandomSource &rng,
                      float prob, int x0, int y0, int z0, int x1, int y1,
                      int z1, const BlockState &edgeState,
                      const BlockState &fillState, bool skipAir,
                      bool requireInterior) {
  for (int y = y0; y <= y1; ++y) {
    for (int x = x0; x <= x1; ++x) {
      for (int z = z0; z <= z1; ++z) {
        if (!(rng.nextFloat() > prob) &&
            (!skipAir || !getBlock(region, p, x, y, z, chunkBounds).isAir()) &&
            (!requireInterior || isInterior(region, p, x, y, z, chunkBounds))) {
          if (y != y0 && y != y1 && x != x0 && x != x1 && z != z0 && z != z1) {
            placeBlock(region, p, fillState, x, y, z, chunkBounds);
          } else {
            placeBlock(region, p, edgeState, x, y, z, chunkBounds);
          }
        }
      }
    }
  }
}

void maybeGenerateBlock(WorldGenRegion &region, const StructurePiece &p,
                        const BoundingBox &chunkBounds, RandomSource &rng,
                        float prob, int x, int y, int z,
                        const BlockState &state) {
  if (rng.nextFloat() < prob) {
    placeBlock(region, p, state, x, y, z, chunkBounds);
  }
}

void generateAirBox(WorldGenRegion &region, const StructurePiece &p,
                    const BoundingBox &chunkBounds, int x0, int y0, int z0,
                    int x1, int y1, int z1) {
  const BlockState air = Blocks::AIR.defaultState();
  for (int y = y0; y <= y1; ++y) {
    for (int x = x0; x <= x1; ++x) {
      for (int z = z0; z <= z1; ++z) {
        placeBlock(region, p, air, x, y, z, chunkBounds);
      }
    }
  }
}

void generateUpperHalfSphere(WorldGenRegion &region, const StructurePiece &p,
                             const BoundingBox &chunkBounds, int x0, int y0,
                             int z0, int x1, int y1, int z1,
                             const BlockState &fillState, bool skipAir) {
  const float diagX = static_cast<float>(x1 - x0 + 1);
  const float diagY = static_cast<float>(y1 - y0 + 1);
  const float diagZ = static_cast<float>(z1 - z0 + 1);
  const float cx = static_cast<float>(x0) + diagX / 2.0f;
  const float cz = static_cast<float>(z0) + diagZ / 2.0f;
  for (int y = y0; y <= y1; ++y) {
    const float ny = static_cast<float>(y - y0) / diagY;
    for (int x = x0; x <= x1; ++x) {
      const float nx = (static_cast<float>(x) - cx) / (diagX * 0.5f);
      for (int z = z0; z <= z1; ++z) {
        const float nz = (static_cast<float>(z) - cz) / (diagZ * 0.5f);
        if (!skipAir || !getBlock(region, p, x, y, z, chunkBounds).isAir()) {
          const float dist = nx * nx + ny * ny + nz * nz;
          if (dist <= 1.05f) {
            placeBlock(region, p, fillState, x, y, z, chunkBounds);
          }
        }
      }
    }
  }
}

void fillColumnDown(WorldGenRegion &region, const StructurePiece &p,
                    const BlockState &state, int x, int y, int z,
                    const BoundingBox &chunkBounds) {
  Pos pos = getWorldPos(p, x, y, z);
  if (!chunkBounds.isInside(pos.x, pos.y, pos.z))
    return;
  while (isReplaceableByStructures(region.getBlockState(pos.x, pos.y, pos.z)) &&
         pos.y > region.minY() + 1) {
    region.setBlockState(pos.x, pos.y, pos.z, state, 2);
    --pos.y;
  }
}

BlockState reorientChest(const WorldGenRegion &region, Pos blockPos,
                         BlockState blockState) {
  std::optional<Direction> solidNeighbor;
  for (Direction dir : kHorizontalDirections) {
    const BlockState st = safeGetBlock(region, blockPos.relative(dir));
    if (st.is(Blocks::CHEST))
      return blockState;
    if (isSolidRenderState(st)) {
      if (solidNeighbor.has_value()) {
        solidNeighbor.reset();
        break;
      }
      solidNeighbor = dir;
    }
  }
  if (solidNeighbor.has_value()) {
    return blockState.with("facing", directionName(opposite(*solidNeighbor)));
  }

  Direction lockDir =
      directionFromString(blockState.getView("facing", "north"));
  Pos rel = blockPos.relative(lockDir);
  if (isSolidRenderState(safeGetBlock(region, rel))) {
    lockDir = opposite(lockDir);
    rel = blockPos.relative(lockDir);
  }
  if (isSolidRenderState(safeGetBlock(region, rel))) {
    lockDir = horizontalClockWise(lockDir);
    rel = blockPos.relative(lockDir);
  }
  if (isSolidRenderState(safeGetBlock(region, rel))) {
    lockDir = opposite(lockDir);
  }
  return blockState.with("facing", directionName(lockDir));
}

bool createChest(WorldGenRegion &region, const BoundingBox &chunkBounds,
                 RandomSource &rng, Pos worldPos, std::string_view lootTableId,
                 std::optional<BlockState> stateOverride) {
  if (!chunkBounds.isInside(worldPos.x, worldPos.y, worldPos.z) ||
      region.getBlockState(worldPos.x, worldPos.y, worldPos.z)
          .is(Blocks::CHEST)) {
    return false;
  }
  BlockState chestState =
      stateOverride.has_value()
          ? *stateOverride
          : reorientChest(region, worldPos, Blocks::CHEST.defaultState());
  if (!region.setBlockState(worldPos.x, worldPos.y, worldPos.z, chestState, 2))
    return false;

  if (!lootTableId.empty()) {
    nbt::Tag chestTag = nbt::Tag::makeCompound();
    putCompoundField(chestTag, "id", makeStringTag("minecraft:chest"));
    putCompoundField(chestTag, "x", makeIntTag(worldPos.x));
    putCompoundField(chestTag, "y", makeIntTag(worldPos.y));
    putCompoundField(chestTag, "z", makeIntTag(worldPos.z));
    putCompoundField(chestTag, "LootTable",
                     makeStringTag(normResourceId(lootTableId)));
    putCompoundField(chestTag, "LootTableSeed", makeLongTag(rng.nextLong()));
    (void)region.addPendingBlockEntity(std::move(chestTag));
  }
  return true;
}

bool createChest(WorldGenRegion &region, const StructurePiece &p,
                 const BoundingBox &chunkBounds, RandomSource &rng, int x,
                 int y, int z, std::string_view lootTableId) {
  return createChest(region, chunkBounds, rng, getWorldPos(p, x, y, z),
                     lootTableId, std::nullopt);
}

bool createDispenser(WorldGenRegion &region, const StructurePiece &p,
                     const BoundingBox &chunkBounds, RandomSource &rng, int x,
                     int y, int z, Direction facing,
                     std::string_view lootTableId) {
  const Pos pos = getWorldPos(p, x, y, z);
  if (!chunkBounds.isInside(pos.x, pos.y, pos.z) ||
      region.getBlockState(pos.x, pos.y, pos.z).is(Blocks::DISPENSER)) {
    return false;
  }
  placeBlock(region, p,
             Blocks::DISPENSER.defaultState().with("facing",
                                                   directionName(facing)),
             x, y, z, chunkBounds);

  if (!lootTableId.empty()) {
    nbt::Tag dispTag = nbt::Tag::makeCompound();
    putCompoundField(dispTag, "id", makeStringTag("minecraft:dispenser"));
    putCompoundField(dispTag, "x", makeIntTag(pos.x));
    putCompoundField(dispTag, "y", makeIntTag(pos.y));
    putCompoundField(dispTag, "z", makeIntTag(pos.z));
    putCompoundField(dispTag, "LootTable",
                     makeStringTag(normResourceId(lootTableId)));
    putCompoundField(dispTag, "LootTableSeed", makeLongTag(rng.nextLong()));
    (void)region.addPendingBlockEntity(std::move(dispTag));
  }
  return true;
}

void placeMobSpawner(WorldGenRegion &region, const StructurePiece &p,
                     const BoundingBox &chunkBounds, int x, int y, int z,
                     std::string_view entityId) {
  const Pos pos = getWorldPos(p, x, y, z);
  if (!chunkBounds.isInside(pos.x, pos.y, pos.z))
    return;
  placeBlock(region, p, Blocks::SPAWNER.defaultState(), x, y, z, chunkBounds);

  nbt::Tag entityTag = nbt::Tag::makeCompound();
  putCompoundField(entityTag, "id", makeStringTag(normResourceId(entityId)));

  nbt::Tag spawnData = nbt::Tag::makeCompound();
  putCompoundField(spawnData, "entity", std::move(entityTag));

  nbt::Tag spawnerTag = nbt::Tag::makeCompound();
  putCompoundField(spawnerTag, "id", makeStringTag("minecraft:mob_spawner"));
  putCompoundField(spawnerTag, "x", makeIntTag(pos.x));
  putCompoundField(spawnerTag, "y", makeIntTag(pos.y));
  putCompoundField(spawnerTag, "z", makeIntTag(pos.z));
  putCompoundField(spawnerTag, "Delay", makeShortTag(20));
  putCompoundField(spawnerTag, "MinSpawnDelay", makeShortTag(200));
  putCompoundField(spawnerTag, "MaxSpawnDelay", makeShortTag(800));
  putCompoundField(spawnerTag, "SpawnCount", makeShortTag(4));
  putCompoundField(spawnerTag, "MaxNearbyEntities", makeShortTag(6));
  putCompoundField(spawnerTag, "RequiredPlayerRange", makeShortTag(16));
  putCompoundField(spawnerTag, "SpawnRange", makeShortTag(4));
  putCompoundField(spawnerTag, "SpawnData", std::move(spawnData));
  (void)region.addPendingBlockEntity(std::move(spawnerTag));
}

bool structureBiomeMatches(const StructureDefinition &def,
                           const NoiseBasedChunkGenerator &gen, RandomState &rs,
                           int blockX, int blockY, int blockZ) {
  if (def.biomeSelectors.empty())
    return true;
  const auto biome = gen.biomeSource().getNoiseBiome(
      blockX >> 2, blockY >> 2, blockZ >> 2, rs.sampler());
  const auto &regs = gen.registries();
  for (const auto &sel : def.biomeSelectors) {
    if (regs.biomeMatches(biome, sel))
      return true;
  }
  return false;
}

std::array<int, 4> getCornerHeights(const NoiseBasedChunkGenerator &gen,
                                    std::int64_t worldSeed, int x, int width,
                                    int z, int depth) {
  return {
      gen.getBaseHeight(x, z, HeightmapType::WorldSurfaceWG, worldSeed) - 1,
      gen.getBaseHeight(x, z + depth, HeightmapType::WorldSurfaceWG,
                        worldSeed) -
          1,
      gen.getBaseHeight(x + width, z, HeightmapType::WorldSurfaceWG,
                        worldSeed) -
          1,
      gen.getBaseHeight(x + width, z + depth, HeightmapType::WorldSurfaceWG,
                        worldSeed) -
          1,
  };
}

int getMeanFirstOccupiedHeight(const NoiseBasedChunkGenerator &gen,
                               std::int64_t worldSeed, int x, int width, int z,
                               int depth) {
  const auto h = getCornerHeights(gen, worldSeed, x, width, z, depth);
  return (h[0] + h[1] + h[2] + h[3]) / 4;
}

int getLowestY(const NoiseBasedChunkGenerator &gen, std::int64_t worldSeed,
               int x, int z, int width, int depth) {
  const auto h = getCornerHeights(gen, worldSeed, x, width, z, depth);
  return std::min(std::min(h[0], h[1]), std::min(h[2], h[3]));
}

int getLowestYIn5by5BoxOffset7(const NoiseBasedChunkGenerator &gen,
                               std::int64_t worldSeed, ChunkTicketPos chunkPos,
                               Rotation rot) {
  int offsetX = 5;
  int offsetZ = 5;
  if (rot == Rotation::Clockwise90) {
    offsetX = -5;
  } else if (rot == Rotation::Clockwise180) {
    offsetX = -5;
    offsetZ = -5;
  } else if (rot == Rotation::Counterclockwise90) {
    offsetZ = -5;
  }
  const int blockX = (chunkPos.x << 4) + 7;
  const int blockZ = (chunkPos.z << 4) + 7;
  return getLowestY(gen, worldSeed, blockX, blockZ, offsetX, offsetZ);
}

bool updateAverageGroundHeight(WorldGenRegion &region, StructurePiece &piece,
                               const BoundingBox &chunkBounds, int offset) {
  if (piece.hasCachedHeightPosition)
    return true;
  if (!piece.extraData.empty() && piece.extraData[0] >= 0) {
    piece.cachedHeightPosition = piece.extraData[0];
    piece.hasCachedHeightPosition = true;
    return true;
  }
  // 兼容旧存档（仅含 `TuffCachedH >= 0` 而未平移规范 `BB`）。
  if (piece.cachedHeightPosition >= 0) {
    const int heightPos = piece.cachedHeightPosition;
    piece.hasCachedHeightPosition = true;
    const int dy = heightPos - piece.boundingBox.minY + offset;
    piece.boundingBox = piece.boundingBox.moved(0, dy, 0);
    return true;
  }
  int total = 0;
  int count = 0;
  for (int z = piece.boundingBox.minZ; z <= piece.boundingBox.maxZ; ++z) {
    for (int x = piece.boundingBox.minX; x <= piece.boundingBox.maxX; ++x) {
      if (x >= chunkBounds.minX && x <= chunkBounds.maxX &&
          z >= chunkBounds.minZ && z <= chunkBounds.maxZ) {
        if (region.getChunkIfAllowed(x >> 4, z >> 4, ChunkStatusId::Empty) !=
            nullptr) {
          total +=
              region.getHeight(HeightmapType::MotionBlockingNoLeaves, x, z) + 1;
          ++count;
        }
      }
    }
  }
  if (count == 0)
    return false;
  const int heightPos = total / count;
  piece.cachedHeightPosition = heightPos;
  piece.hasCachedHeightPosition = true;
  const int dy = heightPos - piece.boundingBox.minY + offset;
  piece.boundingBox = piece.boundingBox.moved(0, dy, 0);
  return true;
}

bool updateHeightPositionToLowestGroundHeight(WorldGenRegion &region,
                                              StructurePiece &piece,
                                              int offset) {
  // 对齐 Java 26.1 `ScatteredFeaturePiece.updateHeightPositionToLowestGroundHeight` (lines 78-102)：
  // 以显式 `hasCachedHeightPosition` 追踪是否已完成贴地（不依赖高度正负号），
  // 首次贴地时记录下沉前地面高度并平移 `piece.boundingBox`，后续区块直接复用已平移包围盒。
  if (piece.hasCachedHeightPosition)
    return true;
  // 兼容旧存档（仅含 `extraData[0] >= 0` 或 `TuffCachedH >= 0` 而未平移规范 `BB`）。
  if (!piece.extraData.empty() && piece.extraData[0] >= 0) {
    const int settledMinY = piece.extraData[0];
    piece.cachedHeightPosition = settledMinY;
    piece.hasCachedHeightPosition = true;
    piece.boundingBox =
        piece.boundingBox.moved(0, settledMinY - piece.boundingBox.minY, 0);
    return true;
  }
  if (piece.cachedHeightPosition >= 0) {
    const int settledMinY = piece.cachedHeightPosition;
    piece.hasCachedHeightPosition = true;
    piece.boundingBox =
        piece.boundingBox.moved(0, settledMinY - piece.boundingBox.minY, 0);
    return true;
  }
  int lowestGroundHeight = region.maxY() + 1;
  bool found = false;
  for (int z = piece.boundingBox.minZ; z <= piece.boundingBox.maxZ; ++z) {
    for (int x = piece.boundingBox.minX; x <= piece.boundingBox.maxX; ++x) {
      if (region.getChunkIfAllowed(x >> 4, z >> 4, ChunkStatusId::Empty) !=
          nullptr) {
        lowestGroundHeight = std::min(
            lowestGroundHeight,
            region.getHeight(HeightmapType::MotionBlockingNoLeaves, x, z) + 1);
        found = true;
      }
    }
  }
  if (!found)
    return false;
  piece.cachedHeightPosition = lowestGroundHeight;
  piece.hasCachedHeightPosition = true;
  piece.boundingBox = piece.boundingBox.moved(
      0, lowestGroundHeight - piece.boundingBox.minY + offset, 0);
  return true;
}

bool updateHeightPositionToLowestGroundHeight(WorldGenRegion &region,
                                              const StructurePiece &piece,
                                              int offset, int &heightPosOut) {
  if (piece.hasCachedHeightPosition) {
    heightPosOut = piece.boundingBox.minY;
    return true;
  }
  if (!piece.extraData.empty() && piece.extraData[0] >= 0) {
    const int settledMinY = piece.extraData[0];
    piece.cachedHeightPosition = settledMinY;
    piece.hasCachedHeightPosition = true;
    piece.boundingBox =
        piece.boundingBox.moved(0, settledMinY - piece.boundingBox.minY, 0);
    heightPosOut = piece.boundingBox.minY;
    return true;
  }
  if (piece.cachedHeightPosition >= 0) {
    const int settledMinY = piece.cachedHeightPosition;
    piece.hasCachedHeightPosition = true;
    piece.boundingBox =
        piece.boundingBox.moved(0, settledMinY - piece.boundingBox.minY, 0);
    heightPosOut = piece.boundingBox.minY;
    return true;
  }
  int lowestGroundHeight = region.maxY() + 1;
  bool found = false;
  for (int z = piece.boundingBox.minZ; z <= piece.boundingBox.maxZ; ++z) {
    for (int x = piece.boundingBox.minX; x <= piece.boundingBox.maxX; ++x) {
      if (region.getChunkIfAllowed(x >> 4, z >> 4, ChunkStatusId::Empty) !=
          nullptr) {
        lowestGroundHeight = std::min(
            lowestGroundHeight,
            region.getHeight(HeightmapType::MotionBlockingNoLeaves, x, z) + 1);
        found = true;
      }
    }
  }
  if (!found)
    return false;
  piece.cachedHeightPosition = lowestGroundHeight;
  piece.hasCachedHeightPosition = true;
  piece.boundingBox = piece.boundingBox.moved(
      0, lowestGroundHeight - piece.boundingBox.minY + offset, 0);
  heightPosOut = piece.boundingBox.minY;
  return true;
}

const StructurePiece *
findCollisionPiece(const std::vector<StructurePiece> &pieces,
                   const BoundingBox &box) noexcept {
  for (const StructurePiece &piece : pieces) {
    if (piece.boundingBox.intersects(box))
      return &piece;
  }
  return nullptr;
}

BoundingBox
calculateBoundingBox(const std::vector<StructurePiece> &pieces) noexcept {
  if (pieces.empty())
    return {};
  BoundingBox box = pieces.front().boundingBox;
  for (std::size_t i = 1; i < pieces.size(); ++i)
    box.encapsulate(pieces[i].boundingBox);
  return box;
}

void offsetPiecesVertically(std::vector<StructurePiece> &pieces,
                            int dy) noexcept {
  for (StructurePiece &piece : pieces) {
    piece.boundingBox = piece.boundingBox.moved(0, dy, 0);
    piece.position.y += dy;
  }
}

int moveBelowSeaLevel(std::vector<StructurePiece> &pieces, int seaLevel,
                      int minY, RandomSource &rng, int offset) {
  if (pieces.empty())
    return 0;
  const int maxY = seaLevel - offset;
  const BoundingBox bb = calculateBoundingBox(pieces);
  int y1Pos = bb.ySpan() + minY + 1;
  if (y1Pos < maxY) {
    y1Pos += rng.nextInt(maxY - y1Pos);
  }
  const int dy = y1Pos - bb.maxY;
  offsetPiecesVertically(pieces, dy);
  return dy;
}

void moveInsideHeights(std::vector<StructurePiece> &pieces, RandomSource &rng,
                       int lowestAllowed, int highestAllowed) {
  if (pieces.empty())
    return;
  const BoundingBox bb = calculateBoundingBox(pieces);
  const int heightSpan = highestAllowed - lowestAllowed + 1 - bb.ySpan();
  int y0Pos = lowestAllowed;
  if (heightSpan > 1) {
    y0Pos = lowestAllowed + rng.nextInt(heightSpan);
  }
  const int dy = y0Pos - bb.minY;
  offsetPiecesVertically(pieces, dy);
}

} // namespace tuff::worldgen
