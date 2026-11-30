#include "tuff/world/levelgen/structures/surface_structures.hpp"

#include "tuff/core/shapes.hpp"
#include "tuff/world/block/block_tags.hpp"
#include "tuff/world/block/block_transform.hpp"
#include "tuff/world/chunk/heightmap.hpp"
#include "tuff/world/entity/entity.hpp"
#include "tuff/world/entity/entity_codec.hpp"
#include "tuff/world/entity/mob.hpp"
#include "tuff/world/fluid/fluid.hpp"
#include "tuff/world/levelgen/biome_source.hpp"
#include "tuff/world/levelgen/noise_chunk.hpp"
#include "tuff/world/levelgen/noise_chunk_generator.hpp"
#include "tuff/world/levelgen/random_source.hpp"
#include "tuff/world/levelgen/structure_pieces_common.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace tuff::worldgen {
namespace {

constexpr std::array<Direction, 4> kHorizontalDirections{
    Direction::North, Direction::East, Direction::South, Direction::West};

int directionStepX(Direction d) noexcept {
  switch (d) {
  case Direction::East:
    return 1;
  case Direction::West:
    return -1;
  default:
    return 0;
  }
}

int directionStepZ(Direction d) noexcept {
  switch (d) {
  case Direction::South:
    return 1;
  case Direction::North:
    return -1;
  default:
    return 0;
  }
}

std::int64_t blockPosAsLong(Pos p) noexcept {
  constexpr std::uint64_t kHorizontalMask = (1ULL << 26) - 1ULL;
  constexpr std::uint64_t kYMask = (1ULL << 12) - 1ULL;
  const std::uint64_t ux = static_cast<std::uint64_t>(static_cast<std::int64_t>(p.x)) & kHorizontalMask;
  const std::uint64_t uy = static_cast<std::uint64_t>(static_cast<std::int64_t>(p.y)) & kYMask;
  const std::uint64_t uz = static_cast<std::uint64_t>(static_cast<std::int64_t>(p.z)) & kHorizontalMask;
  return static_cast<std::int64_t>((ux << 38) | (uz << 12) | uy);
}

nbt::Tag makeIntTag(std::int32_t v) {
  nbt::Tag t;
  t.type = 3;
  t.number = v;
  return t;
}

nbt::Tag makeLongTag(std::int64_t v) {
  nbt::Tag t;
  t.type = 4;
  t.number = v;
  return t;
}

nbt::Tag makeStringTag(std::string s) {
  nbt::Tag t;
  t.type = 8;
  t.text = std::move(s);
  return t;
}

void putCompoundField(nbt::Tag &compound, std::string key, nbt::Tag value) {
  compound.type = 10;
  compound.compoundOrder.push_back(key);
  compound.compound.emplace(std::move(key), std::move(value));
}

nbt::Tag makeLootBlockEntityTag(std::string_view blockEntityId, Pos pos,
                                std::string_view lootTableId,
                                std::int64_t lootSeed) {
  nbt::Tag tag;
  tag.type = 10;
  putCompoundField(tag, "id", makeStringTag(std::string(blockEntityId)));
  putCompoundField(tag, "x", makeIntTag(pos.x));
  putCompoundField(tag, "y", makeIntTag(pos.y));
  putCompoundField(tag, "z", makeIntTag(pos.z));
  putCompoundField(tag, "LootTable", makeStringTag(std::string(lootTableId)));
  putCompoundField(tag, "LootTableSeed", makeLongTag(lootSeed));
  return tag;
}

template <class T> void javaShuffle(std::vector<T> &vec, RandomSource &rng) {
  for (int i = static_cast<int>(vec.size()); i > 1; --i) {
    const int j = rng.nextInt(i);
    std::swap(vec[static_cast<std::size_t>(i - 1)],
              vec[static_cast<std::size_t>(j)]);
  }
}

bool isInsideCenterChunk(const WorldGenRegion &region, Pos pos) noexcept {
  return (pos.x >> 4) == region.centerPos().x &&
         (pos.z >> 4) == region.centerPos().z && pos.y >= region.minY() &&
         pos.y < region.maxY();
}

void spawnStructureMob(WorldGenRegion &region, Pos pos, std::string_view mobId,
                       RandomSource &rng) {
  if (!isInsideCenterChunk(region, pos))
    return;
  std::shared_ptr<Mob> mob = createMob(mobId);
  if (!mob)
    return;
  mob->setPersistenceRequired();
  mob->setHealth(mob->maxHealth());
  mob->setPos(static_cast<double>(pos.x) + 0.5, static_cast<double>(pos.y),
              static_cast<double>(pos.z) + 0.5);
  mob->yaw = 0.0f;
  mob->pitch = 0.0f;
  mob->oldYaw = 0.0f;
  mob->oldPitch = 0.0f;
  mob->setYHeadRot(0.0f);
  Random spawnRng(static_cast<std::uint64_t>(rng.nextLong()));
  SpawnGroupData groupData;
  (void)mob->finalizeSpawn(spawnRng, 1.0f, groupData,
                           EntitySpawnReason::Structure);
  mob->uuid = generateEntityUuid();
  std::string error;
  nbt::Tag tag = entity_codec::encodeEntityNbt(*mob, error);
  if (tag.type == 10) {
    (void)region.addFreshEntity(std::move(tag), &error);
  }
}

StructureStart makeSinglePieceStart(const StructureDefinition &def,
                                    ChunkTicketPos chunkPos,
                                    StructurePiece piece) {
  StructureStart start;
  start.structureId = def.id;
  start.chunkPos = chunkPos;
  start.terrainAdjustment = def.terrainAdjustment;
  start.pieces.push_back(std::move(piece));
  return start;
}

bool chunkCenterBiomeMatches(const StructureDefinition &def,
                             const NoiseBasedChunkGenerator &gen,
                             RandomState &rs, std::int64_t worldSeed,
                             ChunkTicketPos chunkPos, HeightmapType hmType) {
  const int bx = (chunkPos.x << 4) + 8;
  const int bz = (chunkPos.z << 4) + 8;
  const int by = gen.getBaseHeight(bx, bz, hmType, worldSeed) - 1;
  return structureBiomeMatches(def, gen, rs, bx, by, bz);
}

// ============================================================================
// 1. DesertPyramid
// ============================================================================

std::optional<StructureStart> generateDesertPyramid(
    const StructureDefinition &def, const NoiseBasedChunkGenerator &gen,
    RandomState &rs, std::int64_t worldSeed, ChunkTicketPos chunkPos,
    RandomSource &random) {
  const int minX = chunkPos.x << 4;
  const int minZ = chunkPos.z << 4;
  if (getLowestY(gen, worldSeed, minX, minZ, 21, 21) < gen.seaLevel())
    return std::nullopt;
  if (!chunkCenterBiomeMatches(def, gen, rs, worldSeed, chunkPos,
                               HeightmapType::WorldSurfaceWG)) {
    return std::nullopt;
  }

  const Direction dir = getRandomHorizontalDirection(random);
  StructurePiece p;
  p.kind = StructurePiece::Kind::ProceduralPiece;
  p.proceduralType = ProceduralPieceType::DesertPyramid;
  p.orientation = dir;
  p.boundingBox = makePieceBoundingBox(minX, 64, minZ, dir, 21, 15, 21);
  p.position = Pos{minX, 64, minZ};
  p.liquidSettings = LiquidSettings::IgnoreWaterlogging;
  return makeSinglePieceStart(def, chunkPos, std::move(p));
}

void placeDesertPyramidSuspiciousSand(WorldGenRegion &region,
                                      const BoundingBox &chunkBounds, Pos pos) {
  if (!chunkBounds.isInside(pos.x, pos.y, pos.z))
    return;
  if (!region.setBlockState(pos.x, pos.y, pos.z,
                            Blocks::SUSPICIOUS_SAND.defaultState(), 2)) {
    return;
  }
  (void)region.addPendingBlockEntity(makeLootBlockEntityTag(
      "minecraft:brushable_block", pos, "minecraft:archaeology/desert_pyramid",
      blockPosAsLong(pos)));
}

void placeDesertPyramid(const StructurePiece &piece, WorldGenRegion &region,
                        const BoundingBox &chunkBounds, RandomSource &rng) {
  // Deterministic per-piece sink offset so multi-chunk postProcess calls align.
  LegacyRandomSource pieceRng(
      region.seed() ^
      positionalSeedHash(piece.boundingBox.minX, 64, piece.boundingBox.minZ));
  const int sinkOffset = -pieceRng.nextInt(3);

  int heightPos = 0;
  if (!updateHeightPositionToLowestGroundHeight(region, piece, sinkOffset,
                                                heightPos)) {
    return;
  }

  StructurePiece p = piece;
  p.liquidSettings = LiquidSettings::IgnoreWaterlogging;
  p.boundingBox =
      p.boundingBox.moved(0, heightPos - p.boundingBox.minY, 0);

  constexpr int kWidth = 21;
  constexpr int kDepth = 21;

  const BlockState air = Blocks::AIR.defaultState();
  const BlockState sandstone = Blocks::SANDSTONE.defaultState();
  const BlockState cutSandstone = Blocks::CUT_SANDSTONE.defaultState();
  const BlockState chiseledSandstone = Blocks::CHISELED_SANDSTONE.defaultState();
  const BlockState sandstoneSlab = Blocks::SANDSTONE_SLAB.defaultState();
  const BlockState orangeTerracotta = Blocks::ORANGE_TERRACOTTA.defaultState();
  const BlockState blueTerracotta = Blocks::BLUE_TERRACOTTA.defaultState();
  const BlockState sand = Blocks::SAND.defaultState();

  generateBox(region, p, chunkBounds, 0, -4, 0, kWidth - 1, 0, kDepth - 1,
              sandstone, sandstone, false);

  for (int pos = 1; pos <= 9; ++pos) {
    generateBox(region, p, chunkBounds, pos, pos, pos, kWidth - 1 - pos, pos,
                kDepth - 1 - pos, sandstone, sandstone, false);
    generateBox(region, p, chunkBounds, pos + 1, pos, pos + 1,
                kWidth - 2 - pos, pos, kDepth - 2 - pos, air, air, false);
  }

  for (int x = 0; x < kWidth; ++x) {
    for (int z = 0; z < kDepth; ++z) {
      fillColumnDown(region, p, sandstone, x, -5, z, chunkBounds);
    }
  }

  const BlockState northStairs =
      Blocks::SANDSTONE_STAIRS.defaultState().with("facing", "north");
  const BlockState southStairs =
      Blocks::SANDSTONE_STAIRS.defaultState().with("facing", "south");
  const BlockState eastStairs =
      Blocks::SANDSTONE_STAIRS.defaultState().with("facing", "east");
  const BlockState westStairs =
      Blocks::SANDSTONE_STAIRS.defaultState().with("facing", "west");

  // Left tower
  generateBox(region, p, chunkBounds, 0, 0, 0, 4, 9, 4, sandstone, air, false);
  generateBox(region, p, chunkBounds, 1, 10, 1, 3, 10, 3, sandstone, sandstone,
              false);
  placeBlock(region, p, northStairs, 2, 10, 0, chunkBounds);
  placeBlock(region, p, southStairs, 2, 10, 4, chunkBounds);
  placeBlock(region, p, eastStairs, 0, 10, 2, chunkBounds);
  placeBlock(region, p, westStairs, 4, 10, 2, chunkBounds);

  // Right tower
  generateBox(region, p, chunkBounds, kWidth - 5, 0, 0, kWidth - 1, 9, 4,
              sandstone, air, false);
  generateBox(region, p, chunkBounds, kWidth - 4, 10, 1, kWidth - 2, 10, 3,
              sandstone, sandstone, false);
  placeBlock(region, p, northStairs, kWidth - 3, 10, 0, chunkBounds);
  placeBlock(region, p, southStairs, kWidth - 3, 10, 4, chunkBounds);
  placeBlock(region, p, eastStairs, kWidth - 5, 10, 2, chunkBounds);
  placeBlock(region, p, westStairs, kWidth - 1, 10, 2, chunkBounds);

  // Entrance archway
  generateBox(region, p, chunkBounds, 8, 0, 0, 12, 4, 4, sandstone, air, false);
  generateBox(region, p, chunkBounds, 9, 1, 0, 11, 3, 4, air, air, false);
  placeBlock(region, p, cutSandstone, 9, 1, 1, chunkBounds);
  placeBlock(region, p, cutSandstone, 9, 2, 1, chunkBounds);
  placeBlock(region, p, cutSandstone, 9, 3, 1, chunkBounds);
  placeBlock(region, p, cutSandstone, 10, 3, 1, chunkBounds);
  placeBlock(region, p, cutSandstone, 11, 3, 1, chunkBounds);
  placeBlock(region, p, cutSandstone, 11, 2, 1, chunkBounds);
  placeBlock(region, p, cutSandstone, 11, 1, 1, chunkBounds);

  // Tower-to-entrance corridors
  generateBox(region, p, chunkBounds, 4, 1, 1, 8, 3, 3, sandstone, air, false);
  generateBox(region, p, chunkBounds, 4, 1, 2, 8, 2, 2, air, air, false);
  generateBox(region, p, chunkBounds, 12, 1, 1, 16, 3, 3, sandstone, air,
              false);
  generateBox(region, p, chunkBounds, 12, 1, 2, 16, 2, 2, air, air, false);

  // Interior pillars and galleries
  generateBox(region, p, chunkBounds, 5, 4, 5, kWidth - 6, 4, kDepth - 6,
              sandstone, sandstone, false);
  generateBox(region, p, chunkBounds, 9, 4, 9, 11, 4, 11, air, air, false);
  generateBox(region, p, chunkBounds, 8, 1, 8, 8, 3, 8, cutSandstone,
              cutSandstone, false);
  generateBox(region, p, chunkBounds, 12, 1, 8, 12, 3, 8, cutSandstone,
              cutSandstone, false);
  generateBox(region, p, chunkBounds, 8, 1, 12, 8, 3, 12, cutSandstone,
              cutSandstone, false);
  generateBox(region, p, chunkBounds, 12, 1, 12, 12, 3, 12, cutSandstone,
              cutSandstone, false);
  generateBox(region, p, chunkBounds, 1, 1, 5, 4, 4, 11, sandstone, sandstone,
              false);
  generateBox(region, p, chunkBounds, kWidth - 5, 1, 5, kWidth - 2, 4, 11,
              sandstone, sandstone, false);
  generateBox(region, p, chunkBounds, 6, 7, 9, 6, 7, 11, sandstone, sandstone,
              false);
  generateBox(region, p, chunkBounds, kWidth - 7, 7, 9, kWidth - 7, 7, 11,
              sandstone, sandstone, false);
  generateBox(region, p, chunkBounds, 5, 5, 9, 5, 7, 11, cutSandstone,
              cutSandstone, false);
  generateBox(region, p, chunkBounds, kWidth - 6, 5, 9, kWidth - 6, 7, 11,
              cutSandstone, cutSandstone, false);
  placeBlock(region, p, air, 5, 5, 10, chunkBounds);
  placeBlock(region, p, air, 5, 6, 10, chunkBounds);
  placeBlock(region, p, air, 6, 6, 10, chunkBounds);
  placeBlock(region, p, air, kWidth - 6, 5, 10, chunkBounds);
  placeBlock(region, p, air, kWidth - 6, 6, 10, chunkBounds);
  placeBlock(region, p, air, kWidth - 7, 6, 10, chunkBounds);

  // Upper tower doorways & exterior details
  generateBox(region, p, chunkBounds, 2, 4, 4, 2, 6, 4, air, air, false);
  generateBox(region, p, chunkBounds, kWidth - 3, 4, 4, kWidth - 3, 6, 4, air,
              air, false);
  placeBlock(region, p, northStairs, 2, 4, 5, chunkBounds);
  placeBlock(region, p, northStairs, 2, 3, 4, chunkBounds);
  placeBlock(region, p, northStairs, kWidth - 3, 4, 5, chunkBounds);
  placeBlock(region, p, northStairs, kWidth - 3, 3, 4, chunkBounds);
  generateBox(region, p, chunkBounds, 1, 1, 3, 2, 2, 3, sandstone, sandstone,
              false);
  generateBox(region, p, chunkBounds, kWidth - 3, 1, 3, kWidth - 2, 2, 3,
              sandstone, sandstone, false);
  placeBlock(region, p, sandstone, 1, 1, 2, chunkBounds);
  placeBlock(region, p, sandstone, kWidth - 2, 1, 2, chunkBounds);
  placeBlock(region, p, sandstoneSlab, 1, 2, 2, chunkBounds);
  placeBlock(region, p, sandstoneSlab, kWidth - 2, 2, 2, chunkBounds);
  placeBlock(region, p, westStairs, 2, 1, 2, chunkBounds);
  placeBlock(region, p, eastStairs, kWidth - 3, 1, 2, chunkBounds);

  generateBox(region, p, chunkBounds, 4, 3, 5, 4, 3, 17, sandstone, sandstone,
              false);
  generateBox(region, p, chunkBounds, kWidth - 5, 3, 5, kWidth - 5, 3, 17,
              sandstone, sandstone, false);
  generateBox(region, p, chunkBounds, 3, 1, 5, 4, 2, 16, air, air, false);
  generateBox(region, p, chunkBounds, kWidth - 6, 1, 5, kWidth - 5, 2, 16, air,
              air, false);

  for (int z = 5; z <= 17; z += 2) {
    placeBlock(region, p, cutSandstone, 4, 1, z, chunkBounds);
    placeBlock(region, p, chiseledSandstone, 4, 2, z, chunkBounds);
    placeBlock(region, p, cutSandstone, kWidth - 5, 1, z, chunkBounds);
    placeBlock(region, p, chiseledSandstone, kWidth - 5, 2, z, chunkBounds);
  }

  // Central floor terracotta emblem
  placeBlock(region, p, orangeTerracotta, 10, 0, 7, chunkBounds);
  placeBlock(region, p, orangeTerracotta, 10, 0, 8, chunkBounds);
  placeBlock(region, p, orangeTerracotta, 9, 0, 9, chunkBounds);
  placeBlock(region, p, orangeTerracotta, 11, 0, 9, chunkBounds);
  placeBlock(region, p, orangeTerracotta, 8, 0, 10, chunkBounds);
  placeBlock(region, p, orangeTerracotta, 12, 0, 10, chunkBounds);
  placeBlock(region, p, orangeTerracotta, 7, 0, 10, chunkBounds);
  placeBlock(region, p, orangeTerracotta, 13, 0, 10, chunkBounds);
  placeBlock(region, p, orangeTerracotta, 9, 0, 11, chunkBounds);
  placeBlock(region, p, orangeTerracotta, 11, 0, 11, chunkBounds);
  placeBlock(region, p, orangeTerracotta, 10, 0, 12, chunkBounds);
  placeBlock(region, p, orangeTerracotta, 10, 0, 13, chunkBounds);
  placeBlock(region, p, blueTerracotta, 10, 0, 10, chunkBounds);

  // Exterior tower terracotta glyphs
  for (int x = 0; x <= kWidth - 1; x += kWidth - 1) {
    placeBlock(region, p, cutSandstone, x, 2, 1, chunkBounds);
    placeBlock(region, p, orangeTerracotta, x, 2, 2, chunkBounds);
    placeBlock(region, p, cutSandstone, x, 2, 3, chunkBounds);
    placeBlock(region, p, cutSandstone, x, 3, 1, chunkBounds);
    placeBlock(region, p, orangeTerracotta, x, 3, 2, chunkBounds);
    placeBlock(region, p, cutSandstone, x, 3, 3, chunkBounds);
    placeBlock(region, p, orangeTerracotta, x, 4, 1, chunkBounds);
    placeBlock(region, p, chiseledSandstone, x, 4, 2, chunkBounds);
    placeBlock(region, p, orangeTerracotta, x, 4, 3, chunkBounds);
    placeBlock(region, p, cutSandstone, x, 5, 1, chunkBounds);
    placeBlock(region, p, orangeTerracotta, x, 5, 2, chunkBounds);
    placeBlock(region, p, cutSandstone, x, 5, 3, chunkBounds);
    placeBlock(region, p, orangeTerracotta, x, 6, 1, chunkBounds);
    placeBlock(region, p, chiseledSandstone, x, 6, 2, chunkBounds);
    placeBlock(region, p, orangeTerracotta, x, 6, 3, chunkBounds);
    placeBlock(region, p, orangeTerracotta, x, 7, 1, chunkBounds);
    placeBlock(region, p, orangeTerracotta, x, 7, 2, chunkBounds);
    placeBlock(region, p, orangeTerracotta, x, 7, 3, chunkBounds);
    placeBlock(region, p, cutSandstone, x, 8, 1, chunkBounds);
    placeBlock(region, p, cutSandstone, x, 8, 2, chunkBounds);
    placeBlock(region, p, cutSandstone, x, 8, 3, chunkBounds);
  }

  for (int x = 2; x <= kWidth - 3; x += kWidth - 3 - 2) {
    placeBlock(region, p, cutSandstone, x - 1, 2, 0, chunkBounds);
    placeBlock(region, p, orangeTerracotta, x, 2, 0, chunkBounds);
    placeBlock(region, p, cutSandstone, x + 1, 2, 0, chunkBounds);
    placeBlock(region, p, cutSandstone, x - 1, 3, 0, chunkBounds);
    placeBlock(region, p, orangeTerracotta, x, 3, 0, chunkBounds);
    placeBlock(region, p, cutSandstone, x + 1, 3, 0, chunkBounds);
    placeBlock(region, p, orangeTerracotta, x - 1, 4, 0, chunkBounds);
    placeBlock(region, p, chiseledSandstone, x, 4, 0, chunkBounds);
    placeBlock(region, p, orangeTerracotta, x + 1, 4, 0, chunkBounds);
    placeBlock(region, p, cutSandstone, x - 1, 5, 0, chunkBounds);
    placeBlock(region, p, orangeTerracotta, x, 5, 0, chunkBounds);
    placeBlock(region, p, cutSandstone, x + 1, 5, 0, chunkBounds);
    placeBlock(region, p, orangeTerracotta, x - 1, 6, 0, chunkBounds);
    placeBlock(region, p, chiseledSandstone, x, 6, 0, chunkBounds);
    placeBlock(region, p, orangeTerracotta, x + 1, 6, 0, chunkBounds);
    placeBlock(region, p, orangeTerracotta, x - 1, 7, 0, chunkBounds);
    placeBlock(region, p, orangeTerracotta, x, 7, 0, chunkBounds);
    placeBlock(region, p, orangeTerracotta, x + 1, 7, 0, chunkBounds);
    placeBlock(region, p, cutSandstone, x - 1, 8, 0, chunkBounds);
    placeBlock(region, p, cutSandstone, x, 8, 0, chunkBounds);
    placeBlock(region, p, cutSandstone, x + 1, 8, 0, chunkBounds);
  }

  // Front entrance facade
  generateBox(region, p, chunkBounds, 8, 4, 0, 12, 6, 0, cutSandstone,
              cutSandstone, false);
  placeBlock(region, p, air, 8, 6, 0, chunkBounds);
  placeBlock(region, p, air, 12, 6, 0, chunkBounds);
  placeBlock(region, p, orangeTerracotta, 9, 5, 0, chunkBounds);
  placeBlock(region, p, chiseledSandstone, 10, 5, 0, chunkBounds);
  placeBlock(region, p, orangeTerracotta, 11, 5, 0, chunkBounds);

  // Underground treasure chamber + TNT trap + 4 chests
  generateBox(region, p, chunkBounds, 8, -14, 8, 12, -11, 12, cutSandstone,
              cutSandstone, false);
  generateBox(region, p, chunkBounds, 8, -10, 8, 12, -10, 12, chiseledSandstone,
              chiseledSandstone, false);
  generateBox(region, p, chunkBounds, 8, -9, 8, 12, -9, 12, cutSandstone,
              cutSandstone, false);
  generateBox(region, p, chunkBounds, 8, -8, 8, 12, -1, 12, sandstone,
              sandstone, false);
  generateBox(region, p, chunkBounds, 9, -11, 9, 11, -1, 11, air, air, false);
  placeBlock(region, p, Blocks::STONE_PRESSURE_PLATE.defaultState(), 10, -11,
             10, chunkBounds);
  generateBox(region, p, chunkBounds, 9, -13, 9, 11, -13, 11,
              Blocks::TNT.defaultState(), air, false);
  placeBlock(region, p, air, 8, -11, 10, chunkBounds);
  placeBlock(region, p, air, 8, -10, 10, chunkBounds);
  placeBlock(region, p, chiseledSandstone, 7, -10, 10, chunkBounds);
  placeBlock(region, p, cutSandstone, 7, -11, 10, chunkBounds);
  placeBlock(region, p, air, 12, -11, 10, chunkBounds);
  placeBlock(region, p, air, 12, -10, 10, chunkBounds);
  placeBlock(region, p, chiseledSandstone, 13, -10, 10, chunkBounds);
  placeBlock(region, p, cutSandstone, 13, -11, 10, chunkBounds);
  placeBlock(region, p, air, 10, -11, 8, chunkBounds);
  placeBlock(region, p, air, 10, -10, 8, chunkBounds);
  placeBlock(region, p, chiseledSandstone, 10, -10, 7, chunkBounds);
  placeBlock(region, p, cutSandstone, 10, -11, 7, chunkBounds);
  placeBlock(region, p, air, 10, -11, 12, chunkBounds);
  placeBlock(region, p, air, 10, -10, 12, chunkBounds);
  placeBlock(region, p, chiseledSandstone, 10, -10, 13, chunkBounds);
  placeBlock(region, p, cutSandstone, 10, -11, 13, chunkBounds);

  for (Direction direction : kHorizontalDirections) {
    const int xo = directionStepX(direction) * 2;
    const int zo = directionStepZ(direction) * 2;
    (void)createChest(region, p, chunkBounds, rng, 10 + xo, -11, 10 + zo,
                      "minecraft:chests/desert_pyramid");
  }

  // Hidden 1.20+ archaeology cellar (addCellar + addCellarStairs + addCellarRoom)
  std::vector<Pos> potentialSuspiciousSand;
  Pos randomCollapsedRoofPos{};
  {
    const int cx = 16;
    const int cy = -4;
    const int cz = 13;

    // addCellarStairs
    const BlockState cellarStairs =
        blockTransformRotate(Blocks::SANDSTONE_STAIRS.defaultState(),
                             Rotation::Counterclockwise90);
    placeBlock(region, p, cellarStairs, 13, -1, 17, chunkBounds);
    placeBlock(region, p, cellarStairs, 14, -2, 17, chunkBounds);
    placeBlock(region, p, cellarStairs, 15, -3, 17, chunkBounds);
    const bool variant = rng.nextBoolean();
    placeBlock(region, p, sand, cx - 4, cy + 4, cz + 4, chunkBounds);
    placeBlock(region, p, sand, cx - 3, cy + 4, cz + 4, chunkBounds);
    placeBlock(region, p, sand, cx - 2, cy + 4, cz + 4, chunkBounds);
    placeBlock(region, p, sand, cx - 1, cy + 4, cz + 4, chunkBounds);
    placeBlock(region, p, sand, cx, cy + 4, cz + 4, chunkBounds);
    placeBlock(region, p, sand, cx - 2, cy + 3, cz + 4, chunkBounds);
    placeBlock(region, p, variant ? sand : sandstone, cx - 1, cy + 3, cz + 4,
               chunkBounds);
    placeBlock(region, p, !variant ? sand : sandstone, cx, cy + 3, cz + 4,
               chunkBounds);
    placeBlock(region, p, sand, cx - 1, cy + 2, cz + 4, chunkBounds);
    placeBlock(region, p, sandstone, cx, cy + 2, cz + 4, chunkBounds);
    placeBlock(region, p, sand, cx, cy + 1, cz + 4, chunkBounds);

    // addCellarRoom
    generateBox(region, p, chunkBounds, cx - 3, cy + 1, cz - 3, cx - 3, cy + 1,
                cz + 2, cutSandstone, cutSandstone, true);
    generateBox(region, p, chunkBounds, cx + 3, cy + 1, cz - 3, cx + 3, cy + 1,
                cz + 2, cutSandstone, cutSandstone, true);
    generateBox(region, p, chunkBounds, cx - 3, cy + 1, cz - 3, cx + 3, cy + 1,
                cz - 2, cutSandstone, cutSandstone, true);
    generateBox(region, p, chunkBounds, cx - 3, cy + 1, cz + 3, cx + 3, cy + 1,
                cz + 3, cutSandstone, cutSandstone, true);
    generateBox(region, p, chunkBounds, cx - 3, cy + 2, cz - 3, cx - 3, cy + 2,
                cz + 2, chiseledSandstone, chiseledSandstone, true);
    generateBox(region, p, chunkBounds, cx + 3, cy + 2, cz - 3, cx + 3, cy + 2,
                cz + 2, chiseledSandstone, chiseledSandstone, true);
    generateBox(region, p, chunkBounds, cx - 3, cy + 2, cz - 3, cx + 3, cy + 2,
                cz - 2, chiseledSandstone, chiseledSandstone, true);
    generateBox(region, p, chunkBounds, cx - 3, cy + 2, cz + 3, cx + 3, cy + 2,
                cz + 3, chiseledSandstone, chiseledSandstone, true);
    generateBox(region, p, chunkBounds, cx - 3, -1, cz - 3, cx - 3, -1, cz + 2,
                cutSandstone, cutSandstone, true);
    generateBox(region, p, chunkBounds, cx + 3, -1, cz - 3, cx + 3, -1, cz + 2,
                cutSandstone, cutSandstone, true);
    generateBox(region, p, chunkBounds, cx - 3, -1, cz - 3, cx + 3, -1, cz - 2,
                cutSandstone, cutSandstone, true);
    generateBox(region, p, chunkBounds, cx - 3, -1, cz + 3, cx + 3, -1, cz + 3,
                cutSandstone, cutSandstone, true);

    auto recordSand = [&](int lx, int ly, int lz) {
      potentialSuspiciousSand.push_back(getWorldPos(p, lx, ly, lz));
    };
    for (int ly = cy + 1; ly <= cy + 3; ++ly) {
      for (int lx = cx - 2; lx <= cx + 2; ++lx) {
        for (int lz = cz - 2; lz <= cz + 2; ++lz) {
          recordSand(lx, ly, lz);
        }
      }
    }

    // placeCollapsedRoof
    const int rx0 = cx - 2;
    const int ry0 = cy + 4;
    const int rz0 = cz - 2;
    const int rx1 = cx + 2;
    const int rz1 = cz + 2;
    for (int rx = rx0; rx <= rx1; ++rx) {
      for (int rz = rz0; rz <= rz1; ++rz) {
        placeBlock(region, p, (rng.nextFloat() < 0.33f) ? sandstone : sand, rx,
                   ry0, rz, chunkBounds);
      }
    }
    const Pos roofSeedPos = getWorldPos(p, rx0, ry0, rz0);
    auto roofRng = LegacyRandomSource(region.seed())
                       .forkPositional()
                       .at(roofSeedPos.x, roofSeedPos.y, roofSeedPos.z);
    const int roofPosX = roofRng.nextIntBetweenInclusive(rx0, rx1);
    const int roofPosZ = roofRng.nextIntBetweenInclusive(rz0, rz1);
    randomCollapsedRoofPos = getWorldPos(p, roofPosX, ry0, roofPosZ);

    placeBlock(region, p, blueTerracotta, cx, cy, cz, chunkBounds);
    placeBlock(region, p, orangeTerracotta, cx + 1, cy, cz - 1, chunkBounds);
    placeBlock(region, p, orangeTerracotta, cx + 1, cy, cz + 1, chunkBounds);
    placeBlock(region, p, orangeTerracotta, cx - 1, cy, cz - 1, chunkBounds);
    placeBlock(region, p, orangeTerracotta, cx - 1, cy, cz + 1, chunkBounds);
    placeBlock(region, p, orangeTerracotta, cx + 2, cy, cz, chunkBounds);
    placeBlock(region, p, orangeTerracotta, cx - 2, cy, cz, chunkBounds);
    placeBlock(region, p, orangeTerracotta, cx, cy, cz + 2, chunkBounds);
    placeBlock(region, p, orangeTerracotta, cx, cy, cz - 2, chunkBounds);
    placeBlock(region, p, orangeTerracotta, cx + 3, cy, cz, chunkBounds);
    recordSand(cx + 3, cy + 1, cz);
    recordSand(cx + 3, cy + 2, cz);
    placeBlock(region, p, cutSandstone, cx + 4, cy + 1, cz, chunkBounds);
    placeBlock(region, p, chiseledSandstone, cx + 4, cy + 2, cz, chunkBounds);
    placeBlock(region, p, orangeTerracotta, cx - 3, cy, cz, chunkBounds);
    recordSand(cx - 3, cy + 1, cz);
    recordSand(cx - 3, cy + 2, cz);
    placeBlock(region, p, cutSandstone, cx - 4, cy + 1, cz, chunkBounds);
    placeBlock(region, p, chiseledSandstone, cx - 4, cy + 2, cz, chunkBounds);
    placeBlock(region, p, orangeTerracotta, cx, cy, cz + 3, chunkBounds);
    recordSand(cx, cy + 1, cz + 3);
    recordSand(cx, cy + 2, cz + 3);
    placeBlock(region, p, orangeTerracotta, cx, cy, cz - 3, chunkBounds);
    recordSand(cx, cy + 1, cz - 3);
    recordSand(cx, cy + 2, cz - 3);
    placeBlock(region, p, cutSandstone, cx, cy + 1, cz - 4, chunkBounds);
    placeBlock(region, p, chiseledSandstone, cx, -2, cz - 4, chunkBounds);
  }

  // DesertPyramidStructure.afterPlace: place collapsed roof suspicious sand +
  // 5..7 shuffled cellar suspicious sand blocks + sand fill for remainder.
  placeDesertPyramidSuspiciousSand(region, chunkBounds, randomCollapsedRoofPos);
  std::sort(potentialSuspiciousSand.begin(), potentialSuspiciousSand.end(),
            [](const Pos &a, const Pos &b) {
              if (a.y != b.y)
                return a.y < b.y;
              if (a.z != b.z)
                return a.z < b.z;
              return a.x < b.x;
            });
  potentialSuspiciousSand.erase(
      std::unique(potentialSuspiciousSand.begin(),
                  potentialSuspiciousSand.end()),
      potentialSuspiciousSand.end());

  auto archyRng = LegacyRandomSource(region.seed())
                      .forkPositional()
                      .at(p.boundingBox.centerX(), p.boundingBox.centerY(),
                          p.boundingBox.centerZ());
  javaShuffle(potentialSuspiciousSand, archyRng);
  int suspiciousSandToPlace = std::min(
      static_cast<int>(potentialSuspiciousSand.size()), 5 + archyRng.nextInt(3));
  for (const Pos &spos : potentialSuspiciousSand) {
    if (suspiciousSandToPlace > 0) {
      --suspiciousSandToPlace;
      placeDesertPyramidSuspiciousSand(region, chunkBounds, spos);
    } else if (chunkBounds.isInside(spos.x, spos.y, spos.z)) {
      region.setBlockState(spos.x, spos.y, spos.z, sand, 2);
    }
  }
}

// ============================================================================
// 2. JungleTemple
// ============================================================================

std::optional<StructureStart> generateJungleTemple(
    const StructureDefinition &def, const NoiseBasedChunkGenerator &gen,
    RandomState &rs, std::int64_t worldSeed, ChunkTicketPos chunkPos,
    RandomSource &random) {
  const int minX = chunkPos.x << 4;
  const int minZ = chunkPos.z << 4;
  if (getLowestY(gen, worldSeed, minX, minZ, 12, 15) < gen.seaLevel())
    return std::nullopt;
  if (!chunkCenterBiomeMatches(def, gen, rs, worldSeed, chunkPos,
                               HeightmapType::WorldSurfaceWG)) {
    return std::nullopt;
  }

  const Direction dir = getRandomHorizontalDirection(random);
  StructurePiece p;
  p.kind = StructurePiece::Kind::ProceduralPiece;
  p.proceduralType = ProceduralPieceType::JungleTemple;
  p.orientation = dir;
  p.boundingBox = makePieceBoundingBox(minX, 64, minZ, dir, 12, 10, 15);
  p.position = Pos{minX, 64, minZ};
  p.liquidSettings = LiquidSettings::IgnoreWaterlogging;
  return makeSinglePieceStart(def, chunkPos, std::move(p));
}

void placeJungleTemple(const StructurePiece &piece, WorldGenRegion &region,
                       const BoundingBox &chunkBounds, RandomSource &rng) {
  StructurePiece p = piece;
  p.liquidSettings = LiquidSettings::IgnoreWaterlogging;
  if (!updateAverageGroundHeight(region, p, chunkBounds, 0))
    return;

  constexpr int kWidth = 12;
  constexpr int kDepth = 15;

  const BlockState cobble = Blocks::COBBLESTONE.defaultState();
  const BlockState mossy = Blocks::MOSSY_COBBLESTONE.defaultState();
  const auto stoneSelector = [&cobble, &mossy](RandomSource &r, int, int, int,
                                               bool) -> BlockState {
    return r.nextFloat() < 0.4f ? cobble : mossy;
  };

  // Foundation & 3-story shell
  generateBox(region, p, chunkBounds, 0, -4, 0, kWidth - 1, 0, kDepth - 1,
              false, rng, stoneSelector);
  generateBox(region, p, chunkBounds, 2, 1, 2, 9, 2, 2, false, rng,
              stoneSelector);
  generateBox(region, p, chunkBounds, 2, 1, 12, 9, 2, 12, false, rng,
              stoneSelector);
  generateBox(region, p, chunkBounds, 2, 1, 3, 2, 2, 11, false, rng,
              stoneSelector);
  generateBox(region, p, chunkBounds, 9, 1, 3, 9, 2, 11, false, rng,
              stoneSelector);
  generateBox(region, p, chunkBounds, 1, 3, 1, 10, 6, 1, false, rng,
              stoneSelector);
  generateBox(region, p, chunkBounds, 1, 3, 13, 10, 6, 13, false, rng,
              stoneSelector);
  generateBox(region, p, chunkBounds, 1, 3, 2, 1, 6, 12, false, rng,
              stoneSelector);
  generateBox(region, p, chunkBounds, 10, 3, 2, 10, 6, 12, false, rng,
              stoneSelector);
  generateBox(region, p, chunkBounds, 2, 3, 2, 9, 3, 12, false, rng,
              stoneSelector);
  generateBox(region, p, chunkBounds, 2, 6, 2, 9, 6, 12, false, rng,
              stoneSelector);
  generateBox(region, p, chunkBounds, 3, 7, 3, 8, 7, 11, false, rng,
              stoneSelector);
  generateBox(region, p, chunkBounds, 4, 8, 4, 7, 8, 10, false, rng,
              stoneSelector);

  generateAirBox(region, p, chunkBounds, 3, 1, 3, 8, 2, 11);
  generateAirBox(region, p, chunkBounds, 4, 3, 6, 7, 3, 9);
  generateAirBox(region, p, chunkBounds, 2, 4, 2, 9, 5, 12);
  generateAirBox(region, p, chunkBounds, 4, 6, 5, 7, 6, 9);
  generateAirBox(region, p, chunkBounds, 5, 7, 6, 6, 7, 8);
  generateAirBox(region, p, chunkBounds, 5, 1, 2, 6, 2, 2);
  generateAirBox(region, p, chunkBounds, 5, 2, 12, 6, 2, 12);
  generateAirBox(region, p, chunkBounds, 5, 5, 1, 6, 5, 1);
  generateAirBox(region, p, chunkBounds, 5, 5, 13, 6, 5, 13);

  const BlockState air = Blocks::AIR.defaultState();
  placeBlock(region, p, air, 1, 5, 5, chunkBounds);
  placeBlock(region, p, air, 10, 5, 5, chunkBounds);
  placeBlock(region, p, air, 1, 5, 9, chunkBounds);
  placeBlock(region, p, air, 10, 5, 9, chunkBounds);

  for (int z = 0; z <= 14; z += 14) {
    generateBox(region, p, chunkBounds, 2, 4, z, 2, 5, z, false, rng,
                stoneSelector);
    generateBox(region, p, chunkBounds, 4, 4, z, 4, 5, z, false, rng,
                stoneSelector);
    generateBox(region, p, chunkBounds, 7, 4, z, 7, 5, z, false, rng,
                stoneSelector);
    generateBox(region, p, chunkBounds, 9, 4, z, 9, 5, z, false, rng,
                stoneSelector);
  }
  generateBox(region, p, chunkBounds, 5, 6, 0, 6, 6, 0, false, rng,
              stoneSelector);

  for (int x = 0; x <= 11; x += 11) {
    for (int z = 2; z <= 12; z += 2) {
      generateBox(region, p, chunkBounds, x, 4, z, x, 5, z, false, rng,
                  stoneSelector);
    }
    generateBox(region, p, chunkBounds, x, 6, 5, x, 6, 5, false, rng,
                stoneSelector);
    generateBox(region, p, chunkBounds, x, 6, 9, x, 6, 9, false, rng,
                stoneSelector);
  }

  generateBox(region, p, chunkBounds, 2, 7, 2, 2, 9, 2, false, rng,
              stoneSelector);
  generateBox(region, p, chunkBounds, 9, 7, 2, 9, 9, 2, false, rng,
              stoneSelector);
  generateBox(region, p, chunkBounds, 2, 7, 12, 2, 9, 12, false, rng,
              stoneSelector);
  generateBox(region, p, chunkBounds, 9, 7, 12, 9, 9, 12, false, rng,
              stoneSelector);
  generateBox(region, p, chunkBounds, 4, 9, 4, 4, 9, 4, false, rng,
              stoneSelector);
  generateBox(region, p, chunkBounds, 7, 9, 4, 7, 9, 4, false, rng,
              stoneSelector);
  generateBox(region, p, chunkBounds, 4, 9, 10, 4, 9, 10, false, rng,
              stoneSelector);
  generateBox(region, p, chunkBounds, 7, 9, 10, 7, 9, 10, false, rng,
              stoneSelector);
  generateBox(region, p, chunkBounds, 5, 9, 7, 6, 9, 7, false, rng,
              stoneSelector);

  const BlockState eastStairs =
      Blocks::COBBLESTONE_STAIRS.defaultState().with("facing", "east");
  const BlockState westStairs =
      Blocks::COBBLESTONE_STAIRS.defaultState().with("facing", "west");
  const BlockState southStairs =
      Blocks::COBBLESTONE_STAIRS.defaultState().with("facing", "south");
  const BlockState northStairs =
      Blocks::COBBLESTONE_STAIRS.defaultState().with("facing", "north");

  placeBlock(region, p, northStairs, 5, 9, 6, chunkBounds);
  placeBlock(region, p, northStairs, 6, 9, 6, chunkBounds);
  placeBlock(region, p, southStairs, 5, 9, 8, chunkBounds);
  placeBlock(region, p, southStairs, 6, 9, 8, chunkBounds);
  placeBlock(region, p, northStairs, 4, 0, 0, chunkBounds);
  placeBlock(region, p, northStairs, 5, 0, 0, chunkBounds);
  placeBlock(region, p, northStairs, 6, 0, 0, chunkBounds);
  placeBlock(region, p, northStairs, 7, 0, 0, chunkBounds);
  placeBlock(region, p, northStairs, 4, 1, 8, chunkBounds);
  placeBlock(region, p, northStairs, 4, 2, 9, chunkBounds);
  placeBlock(region, p, northStairs, 4, 3, 10, chunkBounds);
  placeBlock(region, p, northStairs, 7, 1, 8, chunkBounds);
  placeBlock(region, p, northStairs, 7, 2, 9, chunkBounds);
  placeBlock(region, p, northStairs, 7, 3, 10, chunkBounds);

  generateBox(region, p, chunkBounds, 4, 1, 9, 4, 1, 9, false, rng,
              stoneSelector);
  generateBox(region, p, chunkBounds, 7, 1, 9, 7, 1, 9, false, rng,
              stoneSelector);
  generateBox(region, p, chunkBounds, 4, 1, 10, 7, 2, 10, false, rng,
              stoneSelector);
  generateBox(region, p, chunkBounds, 5, 4, 5, 6, 4, 5, false, rng,
              stoneSelector);
  placeBlock(region, p, eastStairs, 4, 4, 5, chunkBounds);
  placeBlock(region, p, westStairs, 7, 4, 5, chunkBounds);

  // Basement stairs
  for (int i = 0; i < 4; ++i) {
    placeBlock(region, p, southStairs, 5, 0 - i, 6 + i, chunkBounds);
    placeBlock(region, p, southStairs, 6, 0 - i, 6 + i, chunkBounds);
    generateAirBox(region, p, chunkBounds, 5, 0 - i, 7 + i, 6, 0 - i, 9 + i);
  }

  // Basement hallways
  generateAirBox(region, p, chunkBounds, 1, -3, 12, 10, -1, 13);
  generateAirBox(region, p, chunkBounds, 1, -3, 1, 3, -1, 13);
  generateAirBox(region, p, chunkBounds, 1, -3, 1, 9, -1, 5);

  for (int z = 1; z <= 13; z += 2) {
    generateBox(region, p, chunkBounds, 1, -3, z, 1, -2, z, false, rng,
                stoneSelector);
  }
  for (int z = 2; z <= 12; z += 2) {
    generateBox(region, p, chunkBounds, 1, -1, z, 3, -1, z, false, rng,
                stoneSelector);
  }
  generateBox(region, p, chunkBounds, 2, -2, 1, 5, -2, 1, false, rng,
              stoneSelector);
  generateBox(region, p, chunkBounds, 7, -2, 1, 9, -2, 1, false, rng,
              stoneSelector);
  generateBox(region, p, chunkBounds, 6, -3, 1, 6, -3, 1, false, rng,
              stoneSelector);
  generateBox(region, p, chunkBounds, 6, -1, 1, 6, -1, 1, false, rng,
              stoneSelector);

  // Tripwire trap 1
  placeBlock(region, p,
             Blocks::TRIPWIRE_HOOK.defaultState()
                 .with("facing", "east")
                 .with("attached", "true"),
             1, -3, 8, chunkBounds);
  placeBlock(region, p,
             Blocks::TRIPWIRE_HOOK.defaultState()
                 .with("facing", "west")
                 .with("attached", "true"),
             4, -3, 8, chunkBounds);
  const BlockState wireEW = Blocks::TRIPWIRE.defaultState()
                                .with("east", "true")
                                .with("west", "true")
                                .with("attached", "true");
  placeBlock(region, p, wireEW, 2, -3, 8, chunkBounds);
  placeBlock(region, p, wireEW, 3, -3, 8, chunkBounds);

  const BlockState redstoneWireNS = Blocks::REDSTONE_WIRE.defaultState()
                                        .with("north", "side")
                                        .with("south", "side");
  placeBlock(region, p, redstoneWireNS, 5, -3, 7, chunkBounds);
  placeBlock(region, p, redstoneWireNS, 5, -3, 6, chunkBounds);
  placeBlock(region, p, redstoneWireNS, 5, -3, 5, chunkBounds);
  placeBlock(region, p, redstoneWireNS, 5, -3, 4, chunkBounds);
  placeBlock(region, p, redstoneWireNS, 5, -3, 3, chunkBounds);
  placeBlock(region, p, redstoneWireNS, 5, -3, 2, chunkBounds);
  placeBlock(region, p,
             Blocks::REDSTONE_WIRE.defaultState()
                 .with("north", "side")
                 .with("west", "side"),
             5, -3, 1, chunkBounds);
  placeBlock(region, p,
             Blocks::REDSTONE_WIRE.defaultState()
                 .with("east", "side")
                 .with("west", "side"),
             4, -3, 1, chunkBounds);
  placeBlock(region, p, mossy, 3, -3, 1, chunkBounds);
  (void)createDispenser(region, p, chunkBounds, rng, 3, -2, 1, Direction::North,
                        "minecraft:chests/jungle_temple_dispenser");
  placeBlock(region, p, Blocks::VINE.defaultState().with("south", "true"), 3,
             -2, 2, chunkBounds);

  // Tripwire trap 2 & main chest
  placeBlock(region, p,
             Blocks::TRIPWIRE_HOOK.defaultState()
                 .with("facing", "north")
                 .with("attached", "true"),
             7, -3, 1, chunkBounds);
  placeBlock(region, p,
             Blocks::TRIPWIRE_HOOK.defaultState()
                 .with("facing", "south")
                 .with("attached", "true"),
             7, -3, 5, chunkBounds);
  const BlockState wireNS = Blocks::TRIPWIRE.defaultState()
                                .with("north", "true")
                                .with("south", "true")
                                .with("attached", "true");
  placeBlock(region, p, wireNS, 7, -3, 2, chunkBounds);
  placeBlock(region, p, wireNS, 7, -3, 3, chunkBounds);
  placeBlock(region, p, wireNS, 7, -3, 4, chunkBounds);
  placeBlock(region, p,
             Blocks::REDSTONE_WIRE.defaultState()
                 .with("east", "side")
                 .with("west", "side"),
             8, -3, 6, chunkBounds);
  placeBlock(region, p,
             Blocks::REDSTONE_WIRE.defaultState()
                 .with("west", "side")
                 .with("south", "side"),
             9, -3, 6, chunkBounds);
  placeBlock(region, p,
             Blocks::REDSTONE_WIRE.defaultState()
                 .with("north", "side")
                 .with("south", "up"),
             9, -3, 5, chunkBounds);
  placeBlock(region, p, mossy, 9, -3, 4, chunkBounds);
  placeBlock(region, p, redstoneWireNS, 9, -2, 4, chunkBounds);
  (void)createDispenser(region, p, chunkBounds, rng, 9, -2, 3, Direction::West,
                        "minecraft:chests/jungle_temple_dispenser");
  placeBlock(region, p, Blocks::VINE.defaultState().with("east", "true"), 8, -1,
             3, chunkBounds);
  placeBlock(region, p, Blocks::VINE.defaultState().with("east", "true"), 8, -2,
             3, chunkBounds);
  (void)createChest(region, p, chunkBounds, rng, 8, -3, 3,
                    "minecraft:chests/jungle_temple");

  // Main chest chamber wall & hidden piston room
  placeBlock(region, p, mossy, 9, -3, 2, chunkBounds);
  placeBlock(region, p, mossy, 8, -3, 1, chunkBounds);
  placeBlock(region, p, mossy, 4, -3, 5, chunkBounds);
  placeBlock(region, p, mossy, 5, -2, 5, chunkBounds);
  placeBlock(region, p, mossy, 5, -1, 5, chunkBounds);
  placeBlock(region, p, mossy, 6, -3, 5, chunkBounds);
  placeBlock(region, p, mossy, 7, -2, 5, chunkBounds);
  placeBlock(region, p, mossy, 7, -1, 5, chunkBounds);
  placeBlock(region, p, mossy, 8, -3, 5, chunkBounds);
  generateBox(region, p, chunkBounds, 9, -1, 1, 9, -1, 5, false, rng,
              stoneSelector);

  // 3-lever puzzle + sticky pistons + repeater + hidden chest
  generateAirBox(region, p, chunkBounds, 8, -3, 8, 10, -1, 10);
  const BlockState chiseledBricks = Blocks::CHISELED_STONE_BRICKS.defaultState();
  placeBlock(region, p, chiseledBricks, 8, -2, 11, chunkBounds);
  placeBlock(region, p, chiseledBricks, 9, -2, 11, chunkBounds);
  placeBlock(region, p, chiseledBricks, 10, -2, 11, chunkBounds);

  const BlockState lever = Blocks::LEVER.defaultState()
                               .with("facing", "north")
                               .with("face", "wall");
  placeBlock(region, p, lever, 8, -2, 12, chunkBounds);
  placeBlock(region, p, lever, 9, -2, 12, chunkBounds);
  placeBlock(region, p, lever, 10, -2, 12, chunkBounds);

  generateBox(region, p, chunkBounds, 8, -3, 8, 8, -3, 10, false, rng,
              stoneSelector);
  generateBox(region, p, chunkBounds, 10, -3, 8, 10, -3, 10, false, rng,
              stoneSelector);
  placeBlock(region, p, mossy, 10, -2, 9, chunkBounds);
  placeBlock(region, p, redstoneWireNS, 8, -2, 9, chunkBounds);
  placeBlock(region, p, redstoneWireNS, 8, -2, 10, chunkBounds);
  placeBlock(region, p,
             Blocks::REDSTONE_WIRE.defaultState()
                 .with("north", "side")
                 .with("south", "side")
                 .with("east", "side")
                 .with("west", "side"),
             10, -1, 9, chunkBounds);
  placeBlock(region, p, Blocks::STICKY_PISTON.defaultState().with("facing", "up"),
             9, -2, 8, chunkBounds);
  placeBlock(region, p,
             Blocks::STICKY_PISTON.defaultState().with("facing", "west"), 10,
             -2, 8, chunkBounds);
  placeBlock(region, p,
             Blocks::STICKY_PISTON.defaultState().with("facing", "west"), 10,
             -1, 8, chunkBounds);
  placeBlock(region, p, Blocks::REPEATER.defaultState().with("facing", "north"),
             10, -2, 10, chunkBounds);
  (void)createChest(region, p, chunkBounds, rng, 9, -3, 10,
                    "minecraft:chests/jungle_temple");
}

// ============================================================================
// 3. SwampHut
// ============================================================================

std::optional<StructureStart> generateSwampHut(
    const StructureDefinition &def, const NoiseBasedChunkGenerator &gen,
    RandomState &rs, std::int64_t worldSeed, ChunkTicketPos chunkPos,
    RandomSource &random) {
  if (!chunkCenterBiomeMatches(def, gen, rs, worldSeed, chunkPos,
                               HeightmapType::WorldSurfaceWG)) {
    return std::nullopt;
  }

  const int minX = chunkPos.x << 4;
  const int minZ = chunkPos.z << 4;
  const Direction dir = getRandomHorizontalDirection(random);
  StructurePiece p;
  p.kind = StructurePiece::Kind::ProceduralPiece;
  p.proceduralType = ProceduralPieceType::SwampHut;
  p.orientation = dir;
  p.boundingBox = makePieceBoundingBox(minX, 64, minZ, dir, 7, 7, 9);
  p.position = Pos{minX, 64, minZ};
  p.liquidSettings = LiquidSettings::IgnoreWaterlogging;
  return makeSinglePieceStart(def, chunkPos, std::move(p));
}

void placeSwampHut(const StructurePiece &piece, WorldGenRegion &region,
                   const BoundingBox &chunkBounds, RandomSource &rng) {
  StructurePiece p = piece;
  p.liquidSettings = LiquidSettings::IgnoreWaterlogging;
  if (!updateAverageGroundHeight(region, p, chunkBounds, 0))
    return;

  const BlockState planks = Blocks::SPRUCE_PLANKS.defaultState();
  const BlockState oakLog = Blocks::OAK_LOG.defaultState();
  const BlockState oakFence = Blocks::OAK_FENCE.defaultState();
  const BlockState air = Blocks::AIR.defaultState();

  generateBox(region, p, chunkBounds, 1, 1, 1, 5, 1, 7, planks, planks, false);
  generateBox(region, p, chunkBounds, 1, 4, 2, 5, 4, 7, planks, planks, false);
  generateBox(region, p, chunkBounds, 2, 1, 0, 4, 1, 0, planks, planks, false);
  generateBox(region, p, chunkBounds, 2, 2, 2, 3, 3, 2, planks, planks, false);
  generateBox(region, p, chunkBounds, 1, 2, 3, 1, 3, 6, planks, planks, false);
  generateBox(region, p, chunkBounds, 5, 2, 3, 5, 3, 6, planks, planks, false);
  generateBox(region, p, chunkBounds, 2, 2, 7, 4, 3, 7, planks, planks, false);

  generateBox(region, p, chunkBounds, 1, 0, 2, 1, 3, 2, oakLog, oakLog, false);
  generateBox(region, p, chunkBounds, 5, 0, 2, 5, 3, 2, oakLog, oakLog, false);
  generateBox(region, p, chunkBounds, 1, 0, 7, 1, 3, 7, oakLog, oakLog, false);
  generateBox(region, p, chunkBounds, 5, 0, 7, 5, 3, 7, oakLog, oakLog, false);

  placeBlock(region, p, oakFence, 2, 3, 2, chunkBounds);
  placeBlock(region, p, oakFence, 3, 3, 7, chunkBounds);
  placeBlock(region, p, air, 1, 3, 4, chunkBounds);
  placeBlock(region, p, air, 5, 3, 4, chunkBounds);
  placeBlock(region, p, air, 5, 3, 5, chunkBounds);
  placeBlock(region, p, Blocks::POTTED_RED_MUSHROOM.defaultState(), 1, 3, 5,
             chunkBounds);
  placeBlock(region, p, Blocks::CRAFTING_TABLE.defaultState(), 3, 2, 6,
             chunkBounds);
  placeBlock(region, p, Blocks::CAULDRON.defaultState(), 4, 2, 6, chunkBounds);
  placeBlock(region, p, oakFence, 1, 2, 1, chunkBounds);
  placeBlock(region, p, oakFence, 5, 2, 1, chunkBounds);

  const BlockState northStairs =
      Blocks::SPRUCE_STAIRS.defaultState().with("facing", "north");
  const BlockState eastStairs =
      Blocks::SPRUCE_STAIRS.defaultState().with("facing", "east");
  const BlockState westStairs =
      Blocks::SPRUCE_STAIRS.defaultState().with("facing", "west");
  const BlockState southStairs =
      Blocks::SPRUCE_STAIRS.defaultState().with("facing", "south");

  generateBox(region, p, chunkBounds, 0, 4, 1, 6, 4, 1, northStairs, northStairs,
              false);
  generateBox(region, p, chunkBounds, 0, 4, 2, 0, 4, 7, eastStairs, eastStairs,
              false);
  generateBox(region, p, chunkBounds, 6, 4, 2, 6, 4, 7, westStairs, westStairs,
              false);
  generateBox(region, p, chunkBounds, 0, 4, 8, 6, 4, 8, southStairs, southStairs,
              false);
  placeBlock(region, p, northStairs.with("shape", "outer_right"), 0, 4, 1,
             chunkBounds);
  placeBlock(region, p, northStairs.with("shape", "outer_left"), 6, 4, 1,
             chunkBounds);
  placeBlock(region, p, southStairs.with("shape", "outer_left"), 0, 4, 8,
             chunkBounds);
  placeBlock(region, p, southStairs.with("shape", "outer_right"), 6, 4, 8,
             chunkBounds);

  for (int z = 2; z <= 7; z += 5) {
    for (int x = 1; x <= 5; x += 4) {
      fillColumnDown(region, p, oakLog, x, -1, z, chunkBounds);
    }
  }

  const Pos mobPos = getWorldPos(p, 2, 2, 5);
  if (chunkBounds.isInside(mobPos.x, mobPos.y, mobPos.z)) {
    spawnStructureMob(region, mobPos, "minecraft:witch", rng);
    spawnStructureMob(region, mobPos, "minecraft:cat", rng);
  }
}

// ============================================================================
// 4. Shipwreck
// ============================================================================

constexpr std::array<std::string_view, 11> kShipwreckBeachedTemplates{
    "minecraft:shipwreck/with_mast",
    "minecraft:shipwreck/sideways_full",
    "minecraft:shipwreck/sideways_fronthalf",
    "minecraft:shipwreck/sideways_backhalf",
    "minecraft:shipwreck/rightsideup_full",
    "minecraft:shipwreck/rightsideup_fronthalf",
    "minecraft:shipwreck/rightsideup_backhalf",
    "minecraft:shipwreck/with_mast_degraded",
    "minecraft:shipwreck/rightsideup_full_degraded",
    "minecraft:shipwreck/rightsideup_fronthalf_degraded",
    "minecraft:shipwreck/rightsideup_backhalf_degraded",
};

constexpr std::array<std::string_view, 20> kShipwreckOceanTemplates{
    "minecraft:shipwreck/with_mast",
    "minecraft:shipwreck/upsidedown_full",
    "minecraft:shipwreck/upsidedown_fronthalf",
    "minecraft:shipwreck/upsidedown_backhalf",
    "minecraft:shipwreck/sideways_full",
    "minecraft:shipwreck/sideways_fronthalf",
    "minecraft:shipwreck/sideways_backhalf",
    "minecraft:shipwreck/rightsideup_full",
    "minecraft:shipwreck/rightsideup_fronthalf",
    "minecraft:shipwreck/rightsideup_backhalf",
    "minecraft:shipwreck/with_mast_degraded",
    "minecraft:shipwreck/upsidedown_full_degraded",
    "minecraft:shipwreck/upsidedown_fronthalf_degraded",
    "minecraft:shipwreck/upsidedown_backhalf_degraded",
    "minecraft:shipwreck/sideways_full_degraded",
    "minecraft:shipwreck/sideways_fronthalf_degraded",
    "minecraft:shipwreck/sideways_backhalf_degraded",
    "minecraft:shipwreck/rightsideup_full_degraded",
    "minecraft:shipwreck/rightsideup_fronthalf_degraded",
    "minecraft:shipwreck/rightsideup_backhalf_degraded",
};

std::optional<StructureStart> generateShipwreck(
    const StructureDefinition &def, const NoiseBasedChunkGenerator &gen,
    RandomState &rs, std::int64_t worldSeed, ChunkTicketPos chunkPos,
    RandomSource &random) {
  const auto *templates = gen.registries().templateCache();
  if (!templates)
    return std::nullopt;

  const HeightmapType hmType = def.isBeached ? HeightmapType::WorldSurfaceWG
                                             : HeightmapType::OceanFloorWG;
  if (!chunkCenterBiomeMatches(def, gen, rs, worldSeed, chunkPos, hmType))
    return std::nullopt;

  const Rotation rot = static_cast<Rotation>(random.nextInt(4));
  Pos offset{chunkPos.x << 4, 90, chunkPos.z << 4};
  constexpr Pos kPivot{4, 0, 15};

  std::string_view tid;
  if (def.isBeached) {
    tid = kShipwreckBeachedTemplates[static_cast<std::size_t>(
        random.nextInt(static_cast<int>(kShipwreckBeachedTemplates.size())))];
  } else {
    tid = kShipwreckOceanTemplates[static_cast<std::size_t>(
        random.nextInt(static_cast<int>(kShipwreckOceanTemplates.size())))];
  }

  const auto *tmpl = templates->getOrLoad(tid);
  if (!tmpl)
    return std::nullopt;

  BoundingBox bb = tmpl->boundingBox(offset, rot, kPivot, Mirror::None);
  bool heightAdjusted = false;
  if (tmpl->size.x > 32 || tmpl->size.y > 32) {
    int h = 90;
    if (def.isBeached) {
      const int minTerrainY =
          getLowestY(gen, worldSeed, bb.minX, bb.minZ, bb.xSpan(), bb.zSpan());
      h = minTerrainY - tmpl->size.y / 2 - random.nextInt(3);
    } else {
      h = getMeanFirstOccupiedHeight(gen, worldSeed, bb.minX, bb.xSpan(),
                                     bb.minZ, bb.zSpan());
    }
    offset.y = h;
    bb = tmpl->boundingBox(offset, rot, kPivot, Mirror::None);
    heightAdjusted = true;
  }

  StructurePiece p;
  p.kind = StructurePiece::Kind::ProceduralPiece;
  p.proceduralType = ProceduralPieceType::Shipwreck;
  p.templateId = std::string(tid);
  p.rotation = rot;
  p.mirror = Mirror::None;
  p.position = offset;
  p.pivot = kPivot;
  p.boundingBox = bb;
  p.liquidSettings = LiquidSettings::ApplyWaterlogging;
  p.variant = def.isBeached ? 1 : 0;
  p.flags = heightAdjusted ? 1u : 0u;
  return makeSinglePieceStart(def, chunkPos, std::move(p));
}

void placeShipwreck(const StructurePiece &piece,
                    const StructureTemplateCache &templates,
                    const WorldgenRegistries &registries,
                    WorldGenRegion &region, const BoundingBox &chunkBounds,
                    RandomSource &rng) {
  const auto *tmpl = templates.getOrLoad(piece.templateId);
  if (!tmpl)
    return;

  const bool isBeached = (piece.variant != 0);
  const bool alreadyAdjusted = (piece.flags & 1u) != 0u;
  const bool tooBig = (tmpl->size.x > 32 || tmpl->size.y > 32);

  Pos placementPos = piece.position;
  if (!alreadyAdjusted && !tooBig) {
    const HeightmapType hmType = isBeached ? HeightmapType::WorldSurfaceWG
                                           : HeightmapType::OceanFloorWG;
    int minTerrainY = region.maxY() + 1;
    int sum = 0;
    int count = 0;
    const int baseSize = tmpl->size.x * tmpl->size.z;
    if (baseSize == 0) {
      if (region.getChunkIfAllowed(placementPos.x >> 4, placementPos.z >> 4,
                                   ChunkStatusId::Empty) != nullptr) {
        sum = region.getHeight(hmType, placementPos.x, placementPos.z) + 1;
        minTerrainY = sum;
        count = 1;
      }
    } else {
      const int x0 = placementPos.x;
      const int z0 = placementPos.z;
      const int x1 = x0 + tmpl->size.x - 1;
      const int z1 = z0 + tmpl->size.z - 1;
      for (int z = z0; z <= z1; ++z) {
        for (int x = x0; x <= x1; ++x) {
          if (region.getChunkIfAllowed(x >> 4, z >> 4, ChunkStatusId::Empty) !=
              nullptr) {
            const int h = region.getHeight(hmType, x, z) + 1;
            sum += h;
            minTerrainY = std::min(minTerrainY, h);
            ++count;
          }
        }
      }
    }
    if (count > 0) {
      const int mean = sum / count;
      LegacyRandomSource pieceRng(
          region.seed() ^ positionalSeedHash(piece.position.x, piece.position.y,
                                             piece.position.z));
      placementPos.y = isBeached
                           ? (minTerrainY - tmpl->size.y / 2 - pieceRng.nextInt(3))
                           : mean;
    }
  }

  const std::array<StructureProcessor, 0> noInline{};
  (void)placeStructureTemplateWithCustomProcessors(
      piece.templateId, noInline, placementPos, piece.rotation, piece.mirror,
      piece.pivot, chunkBounds, LiquidSettings::ApplyWaterlogging, templates,
      registries, region, rng, /*overwriteAirOnly=*/true);

  forEachTemplateDataMarker(
      piece.templateId, placementPos, piece.rotation, piece.mirror, piece.pivot,
      chunkBounds, templates, [&](std::string_view metadata, Pos worldPos) {
        std::string_view lootTable;
        if (metadata == "map_chest") {
          lootTable = "minecraft:chests/shipwreck_map";
        } else if (metadata == "treasure_chest") {
          lootTable = "minecraft:chests/shipwreck_treasure";
        } else if (metadata == "supply_chest") {
          lootTable = "minecraft:chests/shipwreck_supply";
        } else {
          return;
        }
        const Pos chestPos{worldPos.x, worldPos.y - 1, worldPos.z};
        if (!chunkBounds.isInside(chestPos.x, chestPos.y, chestPos.z))
          return;
        if (region.getBlockState(chestPos.x, chestPos.y, chestPos.z)
                .is(Blocks::CHEST)) {
          (void)region.addPendingBlockEntity(makeLootBlockEntityTag(
              "minecraft:chest", chestPos, lootTable, rng.nextLong()));
        }
      });
}

// ============================================================================
// 5. OceanRuin
// ============================================================================

constexpr std::array<std::string_view, 8> kWarmRuins{
    "minecraft:underwater_ruin/warm_1", "minecraft:underwater_ruin/warm_2",
    "minecraft:underwater_ruin/warm_3", "minecraft:underwater_ruin/warm_4",
    "minecraft:underwater_ruin/warm_5", "minecraft:underwater_ruin/warm_6",
    "minecraft:underwater_ruin/warm_7", "minecraft:underwater_ruin/warm_8",
};

constexpr std::array<std::string_view, 4> kBigWarmRuins{
    "minecraft:underwater_ruin/big_warm_4",
    "minecraft:underwater_ruin/big_warm_5",
    "minecraft:underwater_ruin/big_warm_6",
    "minecraft:underwater_ruin/big_warm_7",
};

constexpr std::array<std::string_view, 8> kColdBrickRuins{
    "minecraft:underwater_ruin/brick_1", "minecraft:underwater_ruin/brick_2",
    "minecraft:underwater_ruin/brick_3", "minecraft:underwater_ruin/brick_4",
    "minecraft:underwater_ruin/brick_5", "minecraft:underwater_ruin/brick_6",
    "minecraft:underwater_ruin/brick_7", "minecraft:underwater_ruin/brick_8",
};

constexpr std::array<std::string_view, 8> kColdCrackedRuins{
    "minecraft:underwater_ruin/cracked_1",
    "minecraft:underwater_ruin/cracked_2",
    "minecraft:underwater_ruin/cracked_3",
    "minecraft:underwater_ruin/cracked_4",
    "minecraft:underwater_ruin/cracked_5",
    "minecraft:underwater_ruin/cracked_6",
    "minecraft:underwater_ruin/cracked_7",
    "minecraft:underwater_ruin/cracked_8",
};

constexpr std::array<std::string_view, 8> kColdMossyRuins{
    "minecraft:underwater_ruin/mossy_1", "minecraft:underwater_ruin/mossy_2",
    "minecraft:underwater_ruin/mossy_3", "minecraft:underwater_ruin/mossy_4",
    "minecraft:underwater_ruin/mossy_5", "minecraft:underwater_ruin/mossy_6",
    "minecraft:underwater_ruin/mossy_7", "minecraft:underwater_ruin/mossy_8",
};

constexpr std::array<std::string_view, 4> kBigColdBrickRuins{
    "minecraft:underwater_ruin/big_brick_1",
    "minecraft:underwater_ruin/big_brick_2",
    "minecraft:underwater_ruin/big_brick_3",
    "minecraft:underwater_ruin/big_brick_8",
};

constexpr std::array<std::string_view, 4> kBigColdCrackedRuins{
    "minecraft:underwater_ruin/big_cracked_1",
    "minecraft:underwater_ruin/big_cracked_2",
    "minecraft:underwater_ruin/big_cracked_3",
    "minecraft:underwater_ruin/big_cracked_8",
};

constexpr std::array<std::string_view, 4> kBigColdMossyRuins{
    "minecraft:underwater_ruin/big_mossy_1",
    "minecraft:underwater_ruin/big_mossy_2",
    "minecraft:underwater_ruin/big_mossy_3",
    "minecraft:underwater_ruin/big_mossy_8",
};

void addOceanRuinPiecesForPos(const StructureDefinition &def,
                              const NoiseBasedChunkGenerator &gen,
                              std::int64_t worldSeed,
                              const StructureTemplateCache &templates,
                              Pos position, Rotation rot, RandomSource &random,
                              bool isLarge, float baseIntegrity,
                              std::vector<StructurePiece> &outPieces) {
  const bool isCold = (def.oceanRuinTemp == "cold");
  const int oceanFloorY =
      gen.getBaseHeight(position.x, position.z, HeightmapType::OceanFloorWG,
                        worldSeed);

  auto pushOne = [&](std::string_view tid, float integrity) {
    const auto *tmpl = templates.getOrLoad(tid);
    if (!tmpl)
      return;
    StructurePiece p;
    p.kind = StructurePiece::Kind::ProceduralPiece;
    p.proceduralType = ProceduralPieceType::OceanRuin;
    p.templateId = std::string(tid);
    p.rotation = rot;
    p.mirror = Mirror::None;
    p.position = position;
    p.pivot = Pos{0, 0, 0};
    p.boundingBox =
        tmpl->boundingBox(position, rot, Pos{0, 0, 0}, Mirror::None);
    p.liquidSettings = LiquidSettings::ApplyWaterlogging;
    p.integrity = integrity;
    p.variant = (isCold ? 1 : 0) | (isLarge ? 2 : 0);
    p.extraData.push_back(oceanFloorY);
    outPieces.push_back(std::move(p));
  };

  if (!isCold) {
    if (isLarge) {
      pushOne(kBigWarmRuins[static_cast<std::size_t>(
                  random.nextInt(static_cast<int>(kBigWarmRuins.size())))],
              baseIntegrity);
    } else {
      pushOne(kWarmRuins[static_cast<std::size_t>(
                  random.nextInt(static_cast<int>(kWarmRuins.size())))],
              baseIntegrity);
    }
  } else if (isLarge) {
    const std::size_t idx = static_cast<std::size_t>(
        random.nextInt(static_cast<int>(kBigColdBrickRuins.size())));
    pushOne(kBigColdBrickRuins[idx], baseIntegrity);
    pushOne(kBigColdCrackedRuins[idx], 0.7f);
    pushOne(kBigColdMossyRuins[idx], 0.5f);
  } else {
    const std::size_t idx = static_cast<std::size_t>(
        random.nextInt(static_cast<int>(kColdBrickRuins.size())));
    pushOne(kColdBrickRuins[idx], baseIntegrity);
    pushOne(kColdCrackedRuins[idx], 0.7f);
    pushOne(kColdMossyRuins[idx], 0.5f);
  }
}

std::optional<StructureStart> generateOceanRuin(
    const StructureDefinition &def, const NoiseBasedChunkGenerator &gen,
    RandomState &rs, std::int64_t worldSeed, ChunkTicketPos chunkPos,
    RandomSource &random) {
  const auto *templates = gen.registries().templateCache();
  if (!templates)
    return std::nullopt;
  if (!chunkCenterBiomeMatches(def, gen, rs, worldSeed, chunkPos,
                               HeightmapType::OceanFloorWG)) {
    return std::nullopt;
  }

  const Pos offset{chunkPos.x << 4, 90, chunkPos.z << 4};
  const Rotation rot = static_cast<Rotation>(random.nextInt(4));
  const bool isLarge = random.nextFloat() <= def.largeProbability;
  const float baseIntegrity = isLarge ? 0.9f : 0.8f;

  StructureStart start;
  start.structureId = def.id;
  start.chunkPos = chunkPos;
  start.terrainAdjustment = def.terrainAdjustment;

  addOceanRuinPiecesForPos(def, gen, worldSeed, *templates, offset, rot, random,
                           isLarge, baseIntegrity, start.pieces);

  if (isLarge && random.nextFloat() <= def.clusterProbability) {
    const Pos parentPos{offset.x, 90, offset.z};
    const Pos parentDelta = StructureTemplate::transformPos(
        Pos{15, 0, 15}, Mirror::None, rot, Pos{0, 0, 0});
    const Pos parentCorner{parentPos.x + parentDelta.x,
                           parentPos.y + parentDelta.y,
                           parentPos.z + parentDelta.z};
    const BoundingBox parentBB =
        BoundingBox::fromCorners(parentPos, parentCorner);
    const Pos origin{std::min(parentPos.x, parentCorner.x), parentPos.y,
                     std::min(parentPos.z, parentCorner.z)};

    std::vector<Pos> allPositions;
    allPositions.reserve(8);
    auto addCand = [&](int dx, int dz) {
      allPositions.push_back(Pos{origin.x + dx, origin.y, origin.z + dz});
    };
    addCand(-16 + random.nextIntBetweenInclusive(1, 8),
            16 + random.nextIntBetweenInclusive(1, 7));
    addCand(-16 + random.nextIntBetweenInclusive(1, 8),
            random.nextIntBetweenInclusive(1, 7));
    addCand(-16 + random.nextIntBetweenInclusive(1, 8),
            -16 + random.nextIntBetweenInclusive(4, 8));
    addCand(random.nextIntBetweenInclusive(1, 7),
            16 + random.nextIntBetweenInclusive(1, 7));
    addCand(random.nextIntBetweenInclusive(1, 7),
            -16 + random.nextIntBetweenInclusive(4, 6));
    addCand(16 + random.nextIntBetweenInclusive(1, 7),
            16 + random.nextIntBetweenInclusive(3, 8));
    addCand(16 + random.nextIntBetweenInclusive(1, 7),
            random.nextIntBetweenInclusive(1, 7));
    addCand(16 + random.nextIntBetweenInclusive(1, 7),
            -16 + random.nextIntBetweenInclusive(4, 8));

    const int ruins = random.nextIntBetweenInclusive(4, 8);
    for (int i = 0; i < ruins && !allPositions.empty(); ++i) {
      const int idx = random.nextInt(static_cast<int>(allPositions.size()));
      const Pos pos = allPositions[static_cast<std::size_t>(idx)];
      allPositions.erase(allPositions.begin() + idx);
      const Rotation nextRot = static_cast<Rotation>(random.nextInt(4));
      const Pos nextDelta = StructureTemplate::transformPos(
          Pos{5, 0, 6}, Mirror::None, nextRot, Pos{0, 0, 0});
      const Pos nextCorner{pos.x + nextDelta.x, pos.y + nextDelta.y,
                           pos.z + nextDelta.z};
      const BoundingBox nextBB = BoundingBox::fromCorners(pos, nextCorner);
      if (!nextBB.intersects(parentBB)) {
        addOceanRuinPiecesForPos(def, gen, worldSeed, *templates, pos, nextRot,
                                 random, false, 0.8f, start.pieces);
      }
    }
  }

  if (start.pieces.empty())
    return std::nullopt;
  return start;
}

int computeOceanRuinHeight(Pos pos, Pos corner, const WorldGenRegion &region) {
  int newY = pos.y;
  int minY = 512;
  const int topY = newY - 1;
  int area = 0;

  const int x0 = std::min(pos.x, corner.x);
  const int x1 = std::max(pos.x, corner.x);
  const int z0 = std::min(pos.z, corner.z);
  const int z1 = std::max(pos.z, corner.z);

  for (int z = z0; z <= z1; ++z) {
    for (int x = x0; x <= x1; ++x) {
      if (region.getChunkIfAllowed(x >> 4, z >> 4, ChunkStatusId::Empty) ==
          nullptr) {
        continue;
      }
      int floorY = pos.y - 1;
      while (floorY > region.minY() + 1) {
        const BlockState st = region.getBlockState(x, floorY, z);
        const FluidState fl = region.getFluidState(x, floorY, z);
        const bool isWater = !fl.isEmpty() && fl.getType().is(Fluids::water());
        const bool isIce =
            blockHasTag(st, "minecraft:ice").value_or(false);
        if (!st.isAir() && !isWater && !isIce)
          break;
        --floorY;
      }
      minY = std::min(minY, floorY);
      if (floorY < topY - 2) {
        ++area;
      }
    }
  }

  const int width = std::abs(pos.x - corner.x);
  if (topY - minY > 2 && area > width - 2) {
    newY = minY + 1;
  }
  return newY;
}

void placeOceanRuin(const StructurePiece &piece,
                    const StructureTemplateCache &templates,
                    const WorldgenRegistries &registries,
                    WorldGenRegion &region, const BoundingBox &chunkBounds,
                    RandomSource &rng) {
  const auto *tmpl = templates.getOrLoad(piece.templateId);
  if (!tmpl)
    return;

  const bool isCold = (piece.variant & 1) != 0;
  const bool isLarge = (piece.variant & 2) != 0;

  Pos pos = piece.position;
  if (!piece.extraData.empty()) {
    pos.y = piece.extraData[0];
  } else if (region.getChunkIfAllowed(pos.x >> 4, pos.z >> 4,
                                      ChunkStatusId::Empty) != nullptr) {
    pos.y = region.getHeight(HeightmapType::OceanFloorWG, pos.x, pos.z) + 1;
  }

  const Pos cornerDelta = StructureTemplate::transformPos(
      Pos{tmpl->size.x - 1, 0, tmpl->size.z - 1}, Mirror::None, piece.rotation,
      Pos{0, 0, 0});
  const Pos corner{pos.x + cornerDelta.x, pos.y + cornerDelta.y,
                   pos.z + cornerDelta.z};
  pos.y = computeOceanRuinHeight(pos, corner, region);

  StructureProcessor rotProc;
  rotProc.kind = StructureProcessor::Kind::BlockRot;
  rotProc.integrity = piece.integrity;

  StructureProcessor archyRuleProc;
  archyRuleProc.kind = StructureProcessor::Kind::Rule;
  ProcessorRule archyRule;
  archyRule.inputPredicate.kind = RulePredicate::Kind::BlockMatch;
  archyRule.inputPredicate.blockOrTag =
      isCold ? "minecraft:gravel" : "minecraft:sand";
  archyRule.locationPredicate.kind = RulePredicate::Kind::AlwaysTrue;
  archyRule.outputState = isCold ? Blocks::SUSPICIOUS_GRAVEL.defaultState()
                                 : Blocks::SUSPICIOUS_SAND.defaultState();
  archyRuleProc.rules.push_back(std::move(archyRule));

  StructureProcessor cappedArchyProc;
  cappedArchyProc.kind = StructureProcessor::Kind::Capped;
  cappedArchyProc.capLimit = 5;
  cappedArchyProc.delegate.push_back(std::move(archyRuleProc));

  const std::array<StructureProcessor, 2> inlineProcs{
      std::move(rotProc), std::move(cappedArchyProc)};
  (void)placeStructureTemplateWithCustomProcessors(
      piece.templateId, inlineProcs, pos, piece.rotation, Mirror::None,
      Pos{0, 0, 0}, chunkBounds, LiquidSettings::ApplyWaterlogging, templates,
      registries, region, rng, /*overwriteAirOnly=*/true,
      /*useRngForBlockRot=*/false);

  // Attach archaeology loot table NBT to any suspicious sand/gravel placed.
  const BoundingBox placedBB =
      tmpl->boundingBox(pos, piece.rotation, Pos{0, 0, 0}, Mirror::None);
  const int ax0 = std::max(placedBB.minX, chunkBounds.minX);
  const int ay0 = std::max(placedBB.minY, chunkBounds.minY);
  const int az0 = std::max(placedBB.minZ, chunkBounds.minZ);
  const int ax1 = std::min(placedBB.maxX, chunkBounds.maxX);
  const int ay1 = std::min(placedBB.maxY, chunkBounds.maxY);
  const int az1 = std::min(placedBB.maxZ, chunkBounds.maxZ);
  const std::string_view archyLoot =
      isCold ? "minecraft:archaeology/ocean_ruin_cold"
             : "minecraft:archaeology/ocean_ruin_warm";
  for (int y = ay0; y <= ay1; ++y) {
    for (int z = az0; z <= az1; ++z) {
      for (int x = ax0; x <= ax1; ++x) {
        const BlockState st = region.getBlockState(x, y, z);
        if ((isCold && st.is(Blocks::SUSPICIOUS_GRAVEL)) ||
            (!isCold && st.is(Blocks::SUSPICIOUS_SAND))) {
          const Pos spos{x, y, z};
          (void)region.addPendingBlockEntity(makeLootBlockEntityTag(
              "minecraft:brushable_block", spos, archyLoot,
              blockPosAsLong(spos)));
        }
      }
    }
  }

  forEachTemplateDataMarker(
      piece.templateId, pos, piece.rotation, Mirror::None, Pos{0, 0, 0},
      chunkBounds, templates, [&](std::string_view metadata, Pos worldPos) {
        if (metadata == "chest") {
          const FluidState fl =
              region.getFluidState(worldPos.x, worldPos.y, worldPos.z);
          const bool inWater =
              !fl.isEmpty() && fl.getType().is(Fluids::water());
          const BlockState chestState = reorientChest(
              region, worldPos,
              Blocks::CHEST.defaultState().with("waterlogged",
                                                inWater ? "true" : "false"));
          (void)createChest(
              region, chunkBounds, rng, worldPos,
              isLarge ? "minecraft:chests/underwater_ruin_big"
                      : "minecraft:chests/underwater_ruin_small",
              chestState);
        } else if (metadata == "drowned") {
          spawnStructureMob(region, worldPos, "minecraft:drowned", rng);
          const BlockState replacement =
              (worldPos.y > region.seaLevel()) ? Blocks::AIR.defaultState()
                                               : Blocks::WATER.defaultState();
          (void)region.setBlockState(worldPos.x, worldPos.y, worldPos.z,
                                     replacement, 2);
        }
      });
}

// ============================================================================
// 6. RuinedPortal
// ============================================================================

constexpr std::array<std::string_view, 10> kNormalPortalTemplates{
    "minecraft:ruined_portal/portal_1",  "minecraft:ruined_portal/portal_2",
    "minecraft:ruined_portal/portal_3",  "minecraft:ruined_portal/portal_4",
    "minecraft:ruined_portal/portal_5",  "minecraft:ruined_portal/portal_6",
    "minecraft:ruined_portal/portal_7",  "minecraft:ruined_portal/portal_8",
    "minecraft:ruined_portal/portal_9",  "minecraft:ruined_portal/portal_10",
};

constexpr std::array<std::string_view, 3> kGiantPortalTemplates{
    "minecraft:ruined_portal/giant_portal_1",
    "minecraft:ruined_portal/giant_portal_2",
    "minecraft:ruined_portal/giant_portal_3",
};

enum class PortalVerticalPlacement : int {
  OnLandSurface = 0,
  PartlyBuried = 1,
  OnOceanFloor = 2,
  InMountain = 3,
  Underground = 4,
  InNether = 5,
};

PortalVerticalPlacement parsePortalPlacement(std::string_view name) noexcept {
  if (name == "partly_buried")
    return PortalVerticalPlacement::PartlyBuried;
  if (name == "on_ocean_floor")
    return PortalVerticalPlacement::OnOceanFloor;
  if (name == "in_mountain")
    return PortalVerticalPlacement::InMountain;
  if (name == "underground")
    return PortalVerticalPlacement::Underground;
  if (name == "in_nether")
    return PortalVerticalPlacement::InNether;
  return PortalVerticalPlacement::OnLandSurface;
}

constexpr int floorDivInt(int a, int b) noexcept {
  const int q = a / b;
  const int r = a % b;
  return (r != 0 && ((r < 0) != (b < 0))) ? (q - 1) : q;
}

std::vector<BlockState>
sampleNoiseColumnStates(const NoiseBasedChunkGenerator &gen, RandomState &rs,
                        int x, int z) {
  const auto &settings = gen.settings();
  const int cellWidth = 4 * settings.sizeHorizontal;
  const int cellHeight = 4 * settings.sizeVertical;
  const int startX = floorDivInt(x, cellWidth) * cellWidth;
  const int startZ = floorDivInt(z, cellWidth) * cellWidth;
  const int minCellY = floorDivInt(settings.minY, cellHeight);
  const int cellCountY = floorDivInt(settings.height, cellHeight);

  std::vector<BlockState> col(static_cast<std::size_t>(settings.height),
                              settings.defaultBlockState);
  NoiseChunk nc(1, rs, startX, startZ, settings.minY, settings.height,
                settings.sizeHorizontal, settings.sizeVertical, settings,
                NoiseBasedChunkGenerator::createFluidPicker(settings), {}, true,
                true);
  nc.initializeForFirstCellX();
  nc.advanceCellX(0);

  const double factorX =
      static_cast<double>(x - startX) / static_cast<double>(cellWidth);
  const double factorZ =
      static_cast<double>(z - startZ) / static_cast<double>(cellWidth);

  for (int cellYIndex = cellCountY - 1; cellYIndex >= 0; --cellYIndex) {
    nc.selectCellYZ(cellYIndex, 0);
    for (int yInCell = cellHeight - 1; yInCell >= 0; --yInCell) {
      const int posY = (minCellY + cellYIndex) * cellHeight + yInCell;
      const double factorY =
          static_cast<double>(yInCell) / static_cast<double>(cellHeight);
      nc.updateForY(posY, factorY);
      nc.updateForX(x, factorX);
      nc.updateForZ(z, factorZ);
      std::optional<BlockState> optState = nc.getInterpolatedState();
      const int idx = posY - settings.minY;
      if (idx >= 0 && idx < settings.height && optState.has_value()) {
        col[static_cast<std::size_t>(idx)] = *optState;
      }
    }
  }
  nc.stopInterpolation();
  return col;
}

int findSuitablePortalY(RandomSource &random,
                        const NoiseBasedChunkGenerator &gen, RandomState &rs,
                        PortalVerticalPlacement vp, bool airPocket,
                        int surfaceYAtCenter, int ySpan,
                        const BoundingBox &bb, int minY) {
  const int minFloorY = minY + 15;
  auto randomWithinInterval = [&](int minPref, int maxVal) -> int {
    return minPref < maxVal ? random.nextIntBetweenInclusive(minPref, maxVal)
                            : maxVal;
  };

  int newY = surfaceYAtCenter;
  if (vp == PortalVerticalPlacement::InNether) {
    if (airPocket) {
      newY = random.nextIntBetweenInclusive(32, 100);
    } else if (random.nextFloat() < 0.5f) {
      newY = random.nextIntBetweenInclusive(27, 29);
    } else {
      newY = random.nextIntBetweenInclusive(29, 100);
    }
  } else if (vp == PortalVerticalPlacement::InMountain) {
    newY = randomWithinInterval(70, surfaceYAtCenter - ySpan);
  } else if (vp == PortalVerticalPlacement::Underground) {
    newY = randomWithinInterval(minFloorY, surfaceYAtCenter - ySpan);
  } else if (vp == PortalVerticalPlacement::PartlyBuried) {
    newY = surfaceYAtCenter - ySpan + random.nextIntBetweenInclusive(2, 8);
  }

  const std::array<std::pair<int, int>, 4> corners{{
      {bb.minX, bb.minZ},
      {bb.maxX, bb.minZ},
      {bb.minX, bb.maxZ},
      {bb.maxX, bb.maxZ},
  }};
  std::array<std::vector<BlockState>, 4> columns;
  for (std::size_t i = 0; i < 4; ++i) {
    columns[i] = sampleNoiseColumnStates(gen, rs, corners[i].first,
                                         corners[i].second);
  }

  const HeightmapType hmType = (vp == PortalVerticalPlacement::OnOceanFloor)
                                   ? HeightmapType::OceanFloorWG
                                   : HeightmapType::WorldSurfaceWG;
  const int settingsMinY = gen.settings().minY;
  const int settingsHeight = gen.settings().height;

  int projectedY = newY;
  for (; projectedY > minFloorY; --projectedY) {
    int cornersOnSolidGround = 0;
    const int idx = projectedY - settingsMinY;
    for (std::size_t i = 0; i < 4; ++i) {
      const BlockState state =
          (idx >= 0 && idx < settingsHeight)
              ? columns[i][static_cast<std::size_t>(idx)]
              : Blocks::AIR.defaultState();
      if (heightmapMatches(hmType, state)) {
        if (++cornersOnSolidGround == 3)
          return projectedY;
      }
    }
  }
  return projectedY;
}

std::optional<StructureStart> generateRuinedPortal(
    const StructureDefinition &def, const NoiseBasedChunkGenerator &gen,
    RandomState &rs, std::int64_t worldSeed, ChunkTicketPos chunkPos,
    RandomSource &random, int minY) {
  const auto &regs = gen.registries();
  const auto *templates = regs.templateCache();
  if (!templates || def.portalSetups.empty())
    return std::nullopt;

  const StructureDefinition::RuinedPortalSetup *chosenSetup = nullptr;
  if (def.portalSetups.size() > 1) {
    float total = 0.0f;
    for (const auto &s : def.portalSetups)
      total += s.weight;
    float pick = random.nextFloat();
    for (const auto &s : def.portalSetups) {
      pick -= s.weight / total;
      if (pick < 0.0f) {
        chosenSetup = &s;
        break;
      }
    }
    if (!chosenSetup)
      chosenSetup = &def.portalSetups.back();
  } else {
    chosenSetup = &def.portalSetups.front();
  }

  const auto sampleProb = [&](float limit) -> bool {
    if (limit == 0.0f)
      return false;
    if (limit == 1.0f)
      return true;
    return random.nextFloat() < limit;
  };
  const bool airPocket = sampleProb(chosenSetup->airPocketProbability);

  std::string_view tid;
  if (random.nextFloat() < 0.05f) {
    tid = kGiantPortalTemplates[static_cast<std::size_t>(
        random.nextInt(static_cast<int>(kGiantPortalTemplates.size())))];
  } else {
    tid = kNormalPortalTemplates[static_cast<std::size_t>(
        random.nextInt(static_cast<int>(kNormalPortalTemplates.size())))];
  }

  const auto *tmpl = templates->getOrLoad(tid);
  if (!tmpl)
    return std::nullopt;

  const Rotation rot = static_cast<Rotation>(random.nextInt(4));
  const Mirror mirror =
      random.nextFloat() < 0.5f ? Mirror::None : Mirror::FrontBack;
  const Pos pivot{tmpl->size.x / 2, 0, tmpl->size.z / 2};
  const Pos basePos{chunkPos.x << 4, 0, chunkPos.z << 4};
  const BoundingBox bb = tmpl->boundingBox(basePos, rot, pivot, mirror);
  const PortalVerticalPlacement vp =
      parsePortalPlacement(chosenSetup->placement);
  const HeightmapType hmType = (vp == PortalVerticalPlacement::OnOceanFloor)
                                   ? HeightmapType::OceanFloorWG
                                   : HeightmapType::WorldSurfaceWG;
  const int surfaceY =
      gen.getBaseHeight(bb.centerX(), bb.centerZ(), hmType, worldSeed) - 1;
  const int projectedY = findSuitablePortalY(
      random, gen, rs, vp, airPocket, surfaceY, bb.ySpan(), bb, minY);
  const Pos origin{basePos.x, projectedY, basePos.z};

  if (!structureBiomeMatches(def, gen, rs, origin.x, origin.y, origin.z))
    return std::nullopt;

  bool cold = false;
  if (chosenSetup->canBeCold) {
    const std::string_view biomeId = gen.biomeSource().getNoiseBiome(
        origin.x >> 2, origin.y >> 2, origin.z >> 2, rs.sampler());
    if (const auto *clim = regs.findBiomeClimate(biomeId)) {
      cold = clim->coldEnoughToSnow(origin.x, origin.y, origin.z, gen.seaLevel());
    }
  }

  std::uint32_t flags = 0;
  if (airPocket)
    flags |= 1u << 0;
  if (chosenSetup->overgrown)
    flags |= 1u << 1;
  if (chosenSetup->vines)
    flags |= 1u << 2;
  if (cold)
    flags |= 1u << 3;
  if (chosenSetup->replaceWithBlackstone)
    flags |= 1u << 4;

  StructurePiece p;
  p.kind = StructurePiece::Kind::ProceduralPiece;
  p.proceduralType = ProceduralPieceType::RuinedPortal;
  p.templateId = std::string(tid);
  p.rotation = rot;
  p.mirror = mirror;
  p.position = origin;
  p.pivot = pivot;
  p.boundingBox = tmpl->boundingBox(origin, rot, pivot, mirror);
  p.liquidSettings = LiquidSettings::ApplyWaterlogging;
  p.variant = static_cast<int>(vp);
  p.flags = flags;
  p.integrity = chosenSetup->mossiness;
  return makeSinglePieceStart(def, chunkPos, std::move(p));
}

ProcessorRule makeBlockReplaceRule(std::string blockId, float probability,
                                   const BlockState &output) {
  ProcessorRule r;
  r.inputPredicate.kind = (probability >= 1.0f)
                              ? RulePredicate::Kind::BlockMatch
                              : RulePredicate::Kind::RandomBlockMatch;
  r.inputPredicate.blockOrTag = std::move(blockId);
  r.inputPredicate.probability = probability;
  r.locationPredicate.kind = RulePredicate::Kind::AlwaysTrue;
  r.outputState = output;
  return r;
}

bool canReplaceWithNetherrackOrMagma(const WorldGenRegion &region, Pos pos,
                                     PortalVerticalPlacement vp) {
  if (region.getChunkIfAllowed(pos.x >> 4, pos.z >> 4, ChunkStatusId::Empty) ==
      nullptr) {
    return false;
  }
  const BlockState st = region.getBlockState(pos.x, pos.y, pos.z);
  return !st.isAir() && !st.is(Blocks::OBSIDIAN) &&
         !blockHasTag(st, "minecraft:features_cannot_replace").value_or(false) &&
         (vp == PortalVerticalPlacement::InNether || !st.is(Blocks::LAVA));
}

void placeNetherrackOrMagma(RandomSource &rng, WorldGenRegion &region, Pos pos,
                            bool cold) {
  if (!region.ensureCanWrite(pos.x, pos.y, pos.z))
    return;
  const BlockState st = (!cold && rng.nextFloat() < 0.07f)
                            ? Blocks::MAGMA_BLOCK.defaultState()
                            : Blocks::NETHERRACK.defaultState();
  (void)region.setBlockState(pos.x, pos.y, pos.z, st, 3);
}

void maybeAddLeavesAbovePortal(RandomSource &rng, WorldGenRegion &region,
                               Pos pos) {
  if (pos.y + 1 >= region.maxY() ||
      region.getChunkIfAllowed(pos.x >> 4, pos.z >> 4, ChunkStatusId::Empty) ==
          nullptr) {
    return;
  }
  if (rng.nextFloat() < 0.5f &&
      region.getBlockState(pos.x, pos.y, pos.z).is(Blocks::NETHERRACK) &&
      region.getBlockState(pos.x, pos.y + 1, pos.z).isAir()) {
    (void)region.setBlockState(
        pos.x, pos.y + 1, pos.z,
        Blocks::JUNGLE_LEAVES.defaultState().with("persistent", "true"), 3);
  }
}

void addNetherrackDripColumn(RandomSource &rng, WorldGenRegion &region, Pos pos,
                             bool cold) {
  Pos cur = pos;
  placeNetherrackOrMagma(rng, region, cur, cold);
  int remainingCap = 8;
  while (remainingCap > 0 && rng.nextFloat() < 0.5f) {
    --cur.y;
    --remainingCap;
    placeNetherrackOrMagma(rng, region, cur, cold);
  }
}

void maybeAddVinesPortal(RandomSource &rng, WorldGenRegion &region, Pos pos) {
  if (region.getChunkIfAllowed(pos.x >> 4, pos.z >> 4, ChunkStatusId::Empty) ==
      nullptr) {
    return;
  }
  const BlockState st = region.getBlockState(pos.x, pos.y, pos.z);
  if (st.isAir() || st.is(Blocks::VINE))
    return;
  const Direction dir = getRandomHorizontalDirection(rng);
  const Pos neighborPos = pos.relative(dir);
  if (!region.ensureCanWrite(neighborPos.x, neighborPos.y, neighborPos.z) ||
      region.getChunkIfAllowed(neighborPos.x >> 4, neighborPos.z >> 4,
                               ChunkStatusId::Empty) == nullptr) {
    return;
  }
  if (region.getBlockState(neighborPos.x, neighborPos.y, neighborPos.z)
          .isAir() &&
      faceSturdy(st, dir, SupportType::Full)) {
    const std::string faceProp = directionName(opposite(dir));
    (void)region.setBlockState(neighborPos.x, neighborPos.y, neighborPos.z,
                               Blocks::VINE.defaultState().with(faceProp, "true"),
                               3);
  }
}

void placeRuinedPortal(const StructurePiece &piece,
                       const StructureTemplateCache &templates,
                       const WorldgenRegistries &registries,
                       WorldGenRegion &region, const BoundingBox &chunkBounds,
                       RandomSource &rng) {
  const auto *tmpl = templates.getOrLoad(piece.templateId);
  if (!tmpl)
    return;

  const BoundingBox bb = tmpl->boundingBox(piece.position, piece.rotation,
                                           piece.pivot, piece.mirror);
  if (!chunkBounds.isInside(bb.centerX(), bb.centerY(), bb.centerZ()))
    return;

  BoundingBox clipBounds = chunkBounds;
  clipBounds.encapsulate(bb);

  const PortalVerticalPlacement vp =
      static_cast<PortalVerticalPlacement>(piece.variant);
  const bool airPocket = (piece.flags & (1u << 0)) != 0u;
  const bool overgrown = (piece.flags & (1u << 1)) != 0u;
  const bool vines = (piece.flags & (1u << 2)) != 0u;
  const bool cold = (piece.flags & (1u << 3)) != 0u;
  const bool replaceWithBlackstone = (piece.flags & (1u << 4)) != 0u;
  const float mossiness = std::clamp(piece.integrity, 0.0f, 1.0f);

  // Build RuinedPortalPiece.makeSettings processor pipeline
  std::vector<StructureProcessor> processors;

  StructureProcessor portalRuleProc;
  portalRuleProc.kind = StructureProcessor::Kind::Rule;
  portalRuleProc.rules.push_back(makeBlockReplaceRule(
      "minecraft:gold_block", 0.3f, Blocks::AIR.defaultState()));
  if (vp == PortalVerticalPlacement::OnOceanFloor) {
    portalRuleProc.rules.push_back(makeBlockReplaceRule(
        "minecraft:lava", 1.0f, Blocks::MAGMA_BLOCK.defaultState()));
  } else if (cold) {
    portalRuleProc.rules.push_back(makeBlockReplaceRule(
        "minecraft:lava", 1.0f, Blocks::NETHERRACK.defaultState()));
  } else {
    portalRuleProc.rules.push_back(makeBlockReplaceRule(
        "minecraft:lava", 0.2f, Blocks::MAGMA_BLOCK.defaultState()));
  }
  if (!cold) {
    portalRuleProc.rules.push_back(makeBlockReplaceRule(
        "minecraft:netherrack", 0.07f, Blocks::MAGMA_BLOCK.defaultState()));
  }
  processors.push_back(std::move(portalRuleProc));

  // BlockAgeProcessor equivalent (obsidian -> crying obsidian, stone bricks/stone
  // -> mossy/cracked stone bricks weighted by mossiness).
  StructureProcessor ageProc;
  ageProc.kind = StructureProcessor::Kind::Rule;
  ageProc.rules.push_back(makeBlockReplaceRule(
      "minecraft:obsidian", 0.15f, Blocks::CRYING_OBSIDIAN.defaultState()));
  const float pMossy = 0.5f * mossiness;
  const float pCrackedGivenNotMossy =
      (pMossy < 0.9999f) ? std::clamp((0.5f * (1.0f - mossiness)) / (1.0f - pMossy),
                                      0.0f, 1.0f)
                         : 0.0f;
  for (std::string_view stoneId :
       {"minecraft:stone_bricks", "minecraft:stone",
        "minecraft:chiseled_stone_bricks"}) {
    if (pMossy > 0.0f) {
      ageProc.rules.push_back(makeBlockReplaceRule(
          std::string(stoneId), pMossy, Blocks::MOSSY_STONE_BRICKS.defaultState()));
    }
    if (pCrackedGivenNotMossy > 0.0f) {
      ageProc.rules.push_back(makeBlockReplaceRule(
          std::string(stoneId), pCrackedGivenNotMossy,
          Blocks::CRACKED_STONE_BRICKS.defaultState()));
    }
  }
  processors.push_back(std::move(ageProc));

  StructureProcessor protProc;
  protProc.kind = StructureProcessor::Kind::ProtectedBlocks;
  protProc.protectedTag = "minecraft:features_cannot_replace";
  processors.push_back(std::move(protProc));

  StructureProcessor lavaSubProc;
  lavaSubProc.kind = StructureProcessor::Kind::LavaSubmerged;
  processors.push_back(std::move(lavaSubProc));

  if (replaceWithBlackstone) {
    StructureProcessor bsProc;
    bsProc.kind = StructureProcessor::Kind::BlackstoneReplace;
    processors.push_back(std::move(bsProc));
  }

  (void)placeStructureTemplateWithCustomProcessors(
      piece.templateId, processors, piece.position, piece.rotation,
      piece.mirror, piece.pivot, clipBounds, LiquidSettings::ApplyWaterlogging,
      templates, registries, region, rng, /*overwriteAirOnly=*/!airPocket);

  // spreadNetherrack
  {
    const bool followGroundSurface =
        (vp == PortalVerticalPlacement::OnLandSurface ||
         vp == PortalVerticalPlacement::OnOceanFloor);
    const int centerX = bb.centerX();
    const int centerZ = bb.centerZ();
    static constexpr std::array<float, 14> kNetherrackProbByDist{
        1.0f, 1.0f, 1.0f, 1.0f, 1.0f, 1.0f, 1.0f,
        0.9f, 0.9f, 0.8f, 0.7f, 0.6f, 0.4f, 0.2f};
    constexpr int kMaxDist = static_cast<int>(kNetherrackProbByDist.size());
    const int averageWidth = (bb.xSpan() + bb.zSpan()) / 2;
    const int distanceAdjustment =
        rng.nextInt(std::max(1, 8 - averageWidth / 2));
    const HeightmapType hmType = (vp == PortalVerticalPlacement::OnOceanFloor)
                                     ? HeightmapType::OceanFloorWG
                                     : HeightmapType::WorldSurfaceWG;

    for (int x = centerX - kMaxDist; x <= centerX + kMaxDist; ++x) {
      for (int z = centerZ - kMaxDist; z <= centerZ + kMaxDist; ++z) {
        const int dist = std::abs(x - centerX) + std::abs(z - centerZ);
        const int adjDist = std::max(0, dist + distanceAdjustment);
        if (adjDist < kMaxDist &&
            rng.nextDouble() <
                static_cast<double>(
                    kNetherrackProbByDist[static_cast<std::size_t>(adjDist)])) {
          if (region.getChunkIfAllowed(x >> 4, z >> 4, ChunkStatusId::Empty) ==
              nullptr) {
            continue;
          }
          const int surfaceY = region.getHeight(hmType, x, z);
          const int y =
              followGroundSurface ? surfaceY : std::min(bb.minY, surfaceY);
          const Pos pos{x, y, z};
          if (std::abs(y - bb.minY) <= 3 &&
              canReplaceWithNetherrackOrMagma(region, pos, vp)) {
            placeNetherrackOrMagma(rng, region, pos, cold);
            if (overgrown) {
              maybeAddLeavesAbovePortal(rng, region, pos);
            }
            addNetherrackDripColumn(rng, region, Pos{x, y - 1, z}, cold);
          }
        }
      }
    }
  }

  // addNetherrackDripColumnsBelowPortal
  for (int x = bb.minX + 1; x < bb.maxX; ++x) {
    for (int z = bb.minZ + 1; z < bb.maxZ; ++z) {
      if (region.getChunkIfAllowed(x >> 4, z >> 4, ChunkStatusId::Empty) ==
          nullptr) {
        continue;
      }
      if (region.getBlockState(x, bb.minY, z).is(Blocks::NETHERRACK)) {
        addNetherrackDripColumn(rng, region, Pos{x, bb.minY - 1, z}, cold);
      }
    }
  }

  if (vines || overgrown) {
    for (int y = bb.minY; y <= bb.maxY; ++y) {
      for (int z = bb.minZ; z <= bb.maxZ; ++z) {
        for (int x = bb.minX; x <= bb.maxX; ++x) {
          const Pos pos{x, y, z};
          if (vines)
            maybeAddVinesPortal(rng, region, pos);
          if (overgrown)
            maybeAddLeavesAbovePortal(rng, region, pos);
        }
      }
    }
  }
}

} // namespace

std::optional<StructureStart> generateSurfaceStructureStart(
    const StructureDefinition &def, const NoiseBasedChunkGenerator &gen,
    RandomState &rs, const ChunkGeneratorStructureState &structState,
    std::int64_t worldSeed, ChunkTicketPos chunkPos, int minY, int height) {
  (void)structState;
  (void)height;

  LegacyRandomSource random(0);
  worldgen_random::setLargeFeatureSeed(random, worldSeed, chunkPos.x,
                                       chunkPos.z);

  switch (def.type) {
  case StructureType::DesertPyramid:
    return generateDesertPyramid(def, gen, rs, worldSeed, chunkPos, random);
  case StructureType::JungleTemple:
    return generateJungleTemple(def, gen, rs, worldSeed, chunkPos, random);
  case StructureType::SwampHut:
    return generateSwampHut(def, gen, rs, worldSeed, chunkPos, random);
  case StructureType::Shipwreck:
    return generateShipwreck(def, gen, rs, worldSeed, chunkPos, random);
  case StructureType::OceanRuin:
    return generateOceanRuin(def, gen, rs, worldSeed, chunkPos, random);
  case StructureType::RuinedPortal:
    return generateRuinedPortal(def, gen, rs, worldSeed, chunkPos, random,
                                minY);
  default:
    return std::nullopt;
  }
}

void placeSurfaceStructurePiece(const StructurePiece &piece,
                                const StructureTemplateCache &templates,
                                const WorldgenRegistries &registries,
                                WorldGenRegion &region,
                                const BoundingBox &chunkBounds,
                                RandomSource &rng) {
  switch (piece.proceduralType) {
  case ProceduralPieceType::DesertPyramid:
    placeDesertPyramid(piece, region, chunkBounds, rng);
    return;
  case ProceduralPieceType::JungleTemple:
    placeJungleTemple(piece, region, chunkBounds, rng);
    return;
  case ProceduralPieceType::SwampHut:
    placeSwampHut(piece, region, chunkBounds, rng);
    return;
  case ProceduralPieceType::Shipwreck:
    placeShipwreck(piece, templates, registries, region, chunkBounds, rng);
    return;
  case ProceduralPieceType::OceanRuin:
    placeOceanRuin(piece, templates, registries, region, chunkBounds, rng);
    return;
  case ProceduralPieceType::RuinedPortal:
    placeRuinedPortal(piece, templates, registries, region, chunkBounds, rng);
    return;
  default:
    return;
  }
}

} // namespace tuff::worldgen
