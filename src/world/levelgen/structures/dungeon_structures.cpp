#include "tuff/world/levelgen/structures/dungeon_structures.hpp"

#include "tuff/core/nbt.hpp"
#include "tuff/world/block/block_tags.hpp"
#include "tuff/world/block/random_tick.hpp"
#include "tuff/world/fluid/fluid.hpp"
#include "tuff/world/levelgen/noise_chunk_generator.hpp"
#include "tuff/world/levelgen/noise_router.hpp"
#include "tuff/world/levelgen/proto_chunk.hpp"
#include "tuff/world/levelgen/structure_pieces_common.hpp"

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdlib>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace tuff::worldgen {
namespace {

// ---------------------------------------------------------------------------
// 公共辅助（NBT / 流体计划刻 / 方块支撑判定）
// ---------------------------------------------------------------------------

nbt::Tag makeLongTag(std::int64_t v) { return nbt::Tag::makeLong(v); }

nbt::Tag makeDoubleTag(double v) { return nbt::Tag::makeDouble(v); }

nbt::Tag makeStringTag(std::string s) { return nbt::Tag::makeString(s); }

void putCompoundField(nbt::Tag &compound, std::string key, nbt::Tag value) {
  if (!compound.isCompound())
    compound = nbt::Tag::makeCompound();
  compound.put(std::move(key), std::move(value));
}

void scheduleFluidTick(WorldGenRegion &region, Pos pos, const Fluid &fluid,
                       int delay = 0) {
  if (!region.ensureCanWrite(pos.x, pos.y, pos.z))
    return;
  if (BaseChunk *chunk = region.getChunkIfAllowed(pos.x >> 4, pos.z >> 4,
                                                  ChunkStatusId::Empty)) {
    if (chunk->isProtoChunk()) {
      static_cast<ProtoChunk *>(chunk)->fluidTicks().push_back(
          terrain::SavedTick{std::string(fluid.name()), pos.x, pos.y, pos.z,
                             delay, 0});
    }
  }
}

// 对应 `StructurePiece.placeBlock`（`StructurePiece.java:194-197`）：
// 放置流体块时自动为目标位置登记 0 刻延迟的流体计划刻。
void placeBlockWithFluidTick(WorldGenRegion &region, const StructurePiece &p,
                             const BlockState &state, int x, int y, int z,
                             const BoundingBox &chunkBounds) {
  placeBlock(region, p, state, x, y, z, chunkBounds);
  if (!state.isAir() && state.block().isLiquid()) {
    const Pos pos = getWorldPos(p, x, y, z);
    if (chunkBounds.isInside(pos.x, pos.y, pos.z)) {
      const FluidState fs = region.getFluidState(pos.x, pos.y, pos.z);
      if (!fs.isEmpty()) {
        scheduleFluidTick(region, pos, fs.getType(), 0);
      }
    }
  }
}

void generateBoxWithFluidTick(WorldGenRegion &region, const StructurePiece &p,
                              const BoundingBox &chunkBounds, int x0, int y0,
                              int z0, int x1, int y1, int z1,
                              const BlockState &edgeState,
                              const BlockState &fillState, bool skipAir) {
  for (int y = y0; y <= y1; ++y) {
    for (int x = x0; x <= x1; ++x) {
      for (int z = z0; z <= z1; ++z) {
        if (!skipAir || !getBlock(region, p, x, y, z, chunkBounds).isAir()) {
          if (y != y0 && y != y1 && x != x0 && x != x1 && z != z0 && z != z1) {
            placeBlockWithFluidTick(region, p, fillState, x, y, z, chunkBounds);
          } else {
            placeBlockWithFluidTick(region, p, edgeState, x, y, z, chunkBounds);
          }
        }
      }
    }
  }
}

bool isFallingBlockState(const WorldGenRegion &region,
                         const BlockState &state) noexcept {
  return state.is(Blocks::SAND) || state.is(Blocks::RED_SAND) ||
         state.is(Blocks::GRAVEL) || state.is(Blocks::SUSPICIOUS_SAND) ||
         state.is(Blocks::SUSPICIOUS_GRAVEL) ||
         region.hasTag(state, BlockTag::Anvil) ||
         state.is(Blocks::DRAGON_EGG) ||
         state.is(Blocks::POINTED_DRIPSTONE) ||
         region.hasTag(state, BlockTag::ConcretePowder);
}

bool isFaceSturdyApprox(const BlockState &state, Direction face) noexcept {
  if (state.isAir() || state.block().isLiquid())
    return false;
  if (isSolidRenderState(state) || state.block().metadata().conductor)
    return true;
  if (state.block().isLeaves() || state.is(Blocks::FARMLAND) ||
      state.is(Blocks::SOUL_SAND) || state.is(Blocks::MUD) ||
      state.is(Blocks::ICE) || state.is(Blocks::GLASS)) {
    return true;
  }
  if (state.hasProperty("type")) {
    const std::string_view t = state.getView("type");
    if (t == "double")
      return true;
    if (t == "top" && face == Direction::Up)
      return true;
    if (t == "bottom" && face == Direction::Down)
      return true;
  }
  if (state.hasProperty("half")) {
    const std::string_view h = state.getView("half");
    if (h == "top" && face == Direction::Up)
      return true;
    if (h == "bottom" && face == Direction::Down)
      return true;
  }
  return false;
}

bool canHangChainBelowApprox(const WorldGenRegion &region,
                              const BlockState &stateAbove) noexcept {
  if (isFallingBlockState(region, stateAbove))
    return false;
  if (isFaceSturdyApprox(stateAbove, Direction::Down))
    return true;
  return stateAbove.block().isWall() || stateAbove.block().isFence() ||
         stateAbove.is(Blocks::IRON_CHAIN);
}

StructurePiece makeDungeonPiece(ProceduralPieceType type, const BoundingBox &bb,
                                Direction orientation, int genDepth) {
  StructurePiece p;
  p.kind = StructurePiece::Kind::ProceduralPiece;
  p.proceduralType = type;
  p.boundingBox = bb;
  p.orientation = orientation;
  p.genDepth = genDepth;
  p.liquidSettings = LiquidSettings::IgnoreWaterlogging;
  return p;
}

// ===========================================================================
// 1. Mineshaft（对齐 MineshaftStructure.java + MineshaftPieces.java）
// ===========================================================================

namespace mineshaft {

constexpr int kMaxDepth = 8;
constexpr int kMaxPillarHeight = 20;
constexpr int kMaxChainHeight = 50;
constexpr int kMagicStartY = 50;

constexpr std::uint32_t kFlagHasRails = 1u << 0;
constexpr std::uint32_t kFlagSpiderCorridor = 1u << 1;
constexpr std::uint32_t kFlagHasPlacedSpider = 1u << 2;
constexpr std::uint32_t kFlagTwoFloored = 1u << 0;

BlockState woodState(bool isMesa) {
  return isMesa ? Blocks::DARK_OAK_LOG.defaultState()
                : Blocks::OAK_LOG.defaultState();
}

BlockState planksState(bool isMesa) {
  return isMesa ? Blocks::DARK_OAK_PLANKS.defaultState()
                : Blocks::OAK_PLANKS.defaultState();
}

BlockState fenceState(bool isMesa) {
  return isMesa ? Blocks::DARK_OAK_FENCE.defaultState()
                : Blocks::OAK_FENCE.defaultState();
}

bool canBeReplaced(const WorldGenRegion &region, const StructurePiece &p, int x,
                   int y, int z, const BoundingBox &chunkBounds, bool isMesa) {
  const BlockState st = getBlock(region, p, x, y, z, chunkBounds);
  const Block &planks = isMesa ? Blocks::DARK_OAK_PLANKS : Blocks::OAK_PLANKS;
  const Block &wood = isMesa ? Blocks::DARK_OAK_LOG : Blocks::OAK_LOG;
  const Block &fence = isMesa ? Blocks::DARK_OAK_FENCE : Blocks::OAK_FENCE;
  return !st.is(planks) && !st.is(wood) && !st.is(fence) &&
         !st.is(Blocks::IRON_CHAIN);
}

void msPlaceBlock(WorldGenRegion &region, const StructurePiece &p,
                  const BlockState &state, int x, int y, int z,
                  const BoundingBox &chunkBounds, bool isMesa) {
  const Pos pos = getWorldPos(p, x, y, z);
  if (!chunkBounds.isInside(pos.x, pos.y, pos.z))
    return;
  if (!canBeReplaced(region, p, x, y, z, chunkBounds, isMesa))
    return;
  placeBlock(region, p, state, x, y, z, chunkBounds);
}

void msGenerateBox(WorldGenRegion &region, const StructurePiece &p,
                   const BoundingBox &chunkBounds, int x0, int y0, int z0,
                   int x1, int y1, int z1, const BlockState &edgeState,
                   const BlockState &fillState, bool skipAir, bool isMesa) {
  for (int y = y0; y <= y1; ++y) {
    for (int x = x0; x <= x1; ++x) {
      for (int z = z0; z <= z1; ++z) {
        if (!skipAir || !getBlock(region, p, x, y, z, chunkBounds).isAir()) {
          if (y != y0 && y != y1 && x != x0 && x != x1 && z != z0 && z != z1) {
            msPlaceBlock(region, p, fillState, x, y, z, chunkBounds, isMesa);
          } else {
            msPlaceBlock(region, p, edgeState, x, y, z, chunkBounds, isMesa);
          }
        }
      }
    }
  }
}

void msGenerateMaybeBox(WorldGenRegion &region, const StructurePiece &p,
                        const BoundingBox &chunkBounds, RandomSource &rng,
                        float prob, int x0, int y0, int z0, int x1, int y1,
                        int z1, const BlockState &edgeState,
                        const BlockState &fillState, bool skipAir,
                        bool requireInterior, bool isMesa) {
  for (int y = y0; y <= y1; ++y) {
    for (int x = x0; x <= x1; ++x) {
      for (int z = z0; z <= z1; ++z) {
        if (!(rng.nextFloat() > prob) &&
            (!skipAir || !getBlock(region, p, x, y, z, chunkBounds).isAir()) &&
            (!requireInterior ||
             isInterior(region, p, x, y, z, chunkBounds))) {
          if (y != y0 && y != y1 && x != x0 && x != x1 && z != z0 && z != z1) {
            msPlaceBlock(region, p, fillState, x, y, z, chunkBounds, isMesa);
          } else {
            msPlaceBlock(region, p, edgeState, x, y, z, chunkBounds, isMesa);
          }
        }
      }
    }
  }
}

void msMaybeGenerateBlock(WorldGenRegion &region, const StructurePiece &p,
                          const BoundingBox &chunkBounds, RandomSource &rng,
                          float prob, int x, int y, int z,
                          const BlockState &state, bool isMesa) {
  if (rng.nextFloat() < prob) {
    msPlaceBlock(region, p, state, x, y, z, chunkBounds, isMesa);
  }
}

void msGenerateUpperHalfSphere(WorldGenRegion &region, const StructurePiece &p,
                               const BoundingBox &chunkBounds, int x0, int y0,
                               int z0, int x1, int y1, int z1,
                               const BlockState &fillState, bool skipAir,
                               bool isMesa) {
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
            msPlaceBlock(region, p, fillState, x, y, z, chunkBounds, isMesa);
          }
        }
      }
    }
  }
}

bool isInInvalidLocation(const WorldGenRegion &region,
                         const WorldgenRegistries &registries,
                         const StructurePiece &piece,
                         const BoundingBox &chunkBounds) {
  const int x0 = std::max(piece.boundingBox.minX - 1, chunkBounds.minX);
  const int y0 = std::max(piece.boundingBox.minY - 1, chunkBounds.minY);
  const int z0 = std::max(piece.boundingBox.minZ - 1, chunkBounds.minZ);
  const int x1 = std::min(piece.boundingBox.maxX + 1, chunkBounds.maxX);
  const int y1 = std::min(piece.boundingBox.maxY + 1, chunkBounds.maxY);
  const int z1 = std::min(piece.boundingBox.maxZ + 1, chunkBounds.maxZ);
  if (x0 > x1 || y0 > y1 || z0 > z1)
    return false;

  const Pos mid{(x0 + x1) / 2, (y0 + y1) / 2, (z0 + z1) / 2};
  const std::string_view biome = region.getBiome(mid);
  if (registries.biomeMatches(biome, "#minecraft:mineshaft_blocking")) {
    return true;
  }

  for (int x = x0; x <= x1; ++x) {
    for (int z = z0; z <= z1; ++z) {
      if (region.getBlockState(x, y0, z).block().isLiquid())
        return true;
      if (region.getBlockState(x, y1, z).block().isLiquid())
        return true;
    }
  }
  for (int x = x0; x <= x1; ++x) {
    for (int y = y0; y <= y1; ++y) {
      if (region.getBlockState(x, y, z0).block().isLiquid())
        return true;
      if (region.getBlockState(x, y, z1).block().isLiquid())
        return true;
    }
  }
  for (int z = z0; z <= z1; ++z) {
    for (int y = y0; y <= y1; ++y) {
      if (region.getBlockState(x0, y, z).block().isLiquid())
        return true;
      if (region.getBlockState(x1, y, z).block().isLiquid())
        return true;
    }
  }
  return false;
}

bool isSupportingBox(const WorldGenRegion &region, const StructurePiece &p,
                     const BoundingBox &chunkBounds, int x0, int x1, int y1,
                     int z0) {
  for (int x = x0; x <= x1; ++x) {
    if (getBlock(region, p, x, y1 + 1, z0, chunkBounds).isAir())
      return false;
  }
  return true;
}

void setPlanksBlock(WorldGenRegion &region, const StructurePiece &p,
                    const BoundingBox &chunkBounds, const BlockState &planks,
                    int x, int y, int z) {
  if (isInterior(region, p, x, y, z, chunkBounds)) {
    const Pos pos = getWorldPos(p, x, y, z);
    const BlockState existing = region.getBlockState(pos.x, pos.y, pos.z);
    if (!isFaceSturdyApprox(existing, Direction::Up)) {
      region.setBlockState(pos.x, pos.y, pos.z, planks, 2);
    }
  }
}

void fillColumnBetween(WorldGenRegion &region, const BlockState &pillarState,
                       int wx, int wz, int bottomInclusive, int topExclusive) {
  for (int y = bottomInclusive; y < topExclusive; ++y) {
    if (y >= region.minY() && y <= region.maxY()) {
      region.setBlockState(wx, y, wz, pillarState, 2);
    }
  }
}

void fillPillarDownOrChainUp(WorldGenRegion &region, const StructurePiece &p,
                             const BlockState &pillarState, int x, int y, int z,
                             const BoundingBox &chunkBounds, bool isMesa) {
  const Pos origin = getWorldPos(p, x, y, z);
  if (!chunkBounds.isInside(origin.x, origin.y, origin.z))
    return;

  const int worldY = origin.y;
  bool checkBelow = true;
  bool checkAbove = true;

  for (int dist = 1; checkBelow || checkAbove; ++dist) {
    if (checkBelow) {
      const int by = worldY - dist;
      const BlockState belowState = region.getBlockState(origin.x, by, origin.z);
      const bool emptyBelow =
          isReplaceableByStructures(belowState) && !belowState.is(Blocks::LAVA);
      if (!emptyBelow && isFaceSturdyApprox(belowState, Direction::Up)) {
        fillColumnBetween(region, pillarState, origin.x, origin.z, by + 1,
                          worldY);
        return;
      }
      checkBelow = (dist <= kMaxPillarHeight) && emptyBelow &&
                   (by > region.minY() + 1);
    }

    if (checkAbove) {
      const int ay = worldY + dist;
      const BlockState aboveState = region.getBlockState(origin.x, ay, origin.z);
      const bool emptyAbove = isReplaceableByStructures(aboveState);
      if (!emptyAbove && canHangChainBelowApprox(region, aboveState)) {
        if (worldY + 1 <= region.maxY()) {
          region.setBlockState(origin.x, worldY + 1, origin.z,
                               fenceState(isMesa), 2);
        }
        fillColumnBetween(region, Blocks::IRON_CHAIN.defaultState(), origin.x,
                          origin.z, worldY + 2, ay);
        return;
      }
      checkAbove =
          (dist <= kMaxChainHeight) && emptyAbove && (ay < region.maxY());
    }
  }
}

void placeDoubleLowerOrUpperSupport(WorldGenRegion &region,
                                    const StructurePiece &p,
                                    const BoundingBox &chunkBounds, int x,
                                    int y, int z, bool isMesa) {
  const BlockState wood = woodState(isMesa);
  const Block &planks = isMesa ? Blocks::DARK_OAK_PLANKS : Blocks::OAK_PLANKS;
  if (getBlock(region, p, x, y, z, chunkBounds).is(planks)) {
    fillPillarDownOrChainUp(region, p, wood, x, y, z, chunkBounds, isMesa);
  }
  if (getBlock(region, p, x + 2, y, z, chunkBounds).is(planks)) {
    fillPillarDownOrChainUp(region, p, wood, x + 2, y, z, chunkBounds, isMesa);
  }
}

bool hasSturdyNeighbours(const WorldGenRegion &region, const StructurePiece &p,
                         const BoundingBox &chunkBounds, int x, int y, int z,
                         int count) {
  static constexpr std::array<Direction, 6> kAllDirs{
      Direction::Down,  Direction::Up,   Direction::North,
      Direction::South, Direction::West, Direction::East};
  const Pos base = getWorldPos(p, x, y, z);
  int sturdy = 0;
  for (Direction d : kAllDirs) {
    const Pos np = base.relative(d);
    if (chunkBounds.isInside(np.x, np.y, np.z) &&
        isFaceSturdyApprox(region.getBlockState(np.x, np.y, np.z),
                           opposite(d))) {
      if (++sturdy >= count)
        return true;
    }
  }
  return false;
}

void maybePlaceCobWeb(WorldGenRegion &region, const StructurePiece &p,
                      const BoundingBox &chunkBounds, RandomSource &rng,
                      float probability, int x, int y, int z, bool isMesa) {
  if (isInterior(region, p, x, y, z, chunkBounds) &&
      rng.nextFloat() < probability &&
      hasSturdyNeighbours(region, p, chunkBounds, x, y, z, 2)) {
    msPlaceBlock(region, p, Blocks::COBWEB.defaultState(), x, y, z, chunkBounds,
                 isMesa);
  }
}

void placeSupport(WorldGenRegion &region, const StructurePiece &p,
                  const BoundingBox &chunkBounds, int x0, int y0, int z, int y1,
                  int x1, RandomSource &rng, bool isMesa) {
  if (!isSupportingBox(region, p, chunkBounds, x0, x1, y1, z))
    return;
  const BlockState planks = planksState(isMesa);
  const BlockState fence = fenceState(isMesa);
  const BlockState caveAir = Blocks::CAVE_AIR.defaultState();
  msGenerateBox(region, p, chunkBounds, x0, y0, z, x0, y1 - 1, z,
                fence.with("west", "true"), caveAir, false, isMesa);
  msGenerateBox(region, p, chunkBounds, x1, y0, z, x1, y1 - 1, z,
                fence.with("east", "true"), caveAir, false, isMesa);
  if (rng.nextInt(4) == 0) {
    msGenerateBox(region, p, chunkBounds, x0, y1, z, x0, y1, z, planks, caveAir,
                  false, isMesa);
    msGenerateBox(region, p, chunkBounds, x1, y1, z, x1, y1, z, planks, caveAir,
                  false, isMesa);
  } else {
    msGenerateBox(region, p, chunkBounds, x0, y1, z, x1, y1, z, planks, caveAir,
                  false, isMesa);
    msMaybeGenerateBlock(
        region, p, chunkBounds, rng, 0.05f, x0 + 1, y1, z - 1,
        Blocks::WALL_TORCH.defaultState().with("facing", "south"), isMesa);
    msMaybeGenerateBlock(
        region, p, chunkBounds, rng, 0.05f, x0 + 1, y1, z + 1,
        Blocks::WALL_TORCH.defaultState().with("facing", "north"), isMesa);
  }
}

bool createMinecartChest(WorldGenRegion &region, const StructurePiece &p,
                         const BoundingBox &chunkBounds, RandomSource &rng,
                         int x, int y, int z, std::string_view lootTableId,
                         bool isMesa) {
  const Pos pos = getWorldPos(p, x, y, z);
  if (chunkBounds.isInside(pos.x, pos.y, pos.z) &&
      region.getBlockState(pos.x, pos.y, pos.z).isAir() &&
      !region.getBlockState(pos.x, pos.y - 1, pos.z).isAir()) {
    const BlockState rail = Blocks::RAIL.defaultState().with(
        "shape", rng.nextBoolean() ? "north_south" : "east_west");
    msPlaceBlock(region, p, rail, x, y, z, chunkBounds, isMesa);

    const std::int64_t lootSeed = rng.nextLong();
    // 写入原版 26.1 `minecraft:chest_minecart` 实体 NBT（MinecartChest
    // 解码器会在具备 LootTableRegistry 的世界中自动物化战利品）。
    const Seed128bit uuidBits = random_support::upgradeSeedTo128bit(
        lootSeed ^ positionalSeedHash(pos.x, pos.y, pos.z));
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

    nbt::Tag posList = nbt::Tag::makeList(
        6, {makeDoubleTag(static_cast<double>(pos.x) + 0.5),
            makeDoubleTag(static_cast<double>(pos.y) + 0.5),
            makeDoubleTag(static_cast<double>(pos.z) + 0.5)});

    nbt::Tag uuidTag = nbt::Tag::makeIntArray({u0, u1, u2, u3});

    nbt::Tag entityTag = nbt::Tag::makeCompound();
    putCompoundField(entityTag, "id", makeStringTag("minecraft:chest_minecart"));
    putCompoundField(entityTag, "Pos", std::move(posList));
    putCompoundField(entityTag, "UUID", std::move(uuidTag));
    putCompoundField(entityTag, "LootTable",
                     makeStringTag(std::string(lootTableId)));
    putCompoundField(entityTag, "LootTableSeed", makeLongTag(lootSeed));
    (void)region.addFreshEntity(std::move(entityTag));
    return true;
  }
  return false;
}

// --- Mineshaft 递归生成 ---

std::optional<BoundingBox>
findCorridorSize(const std::vector<StructurePiece> &pieces, RandomSource &rng,
                 int footX, int footY, int footZ, Direction dir) {
  for (int corridorLength = rng.nextInt(3) + 2; corridorLength > 0;
       --corridorLength) {
    const int blockLength = corridorLength * 5;
    BoundingBox box{};
    switch (dir) {
    case Direction::South:
      box = BoundingBox{0, 0, 0, 2, 2, blockLength - 1};
      break;
    case Direction::West:
      box = BoundingBox{-(blockLength - 1), 0, 0, 0, 2, 2};
      break;
    case Direction::East:
      box = BoundingBox{0, 0, 0, blockLength - 1, 2, 2};
      break;
    default:
      box = BoundingBox{0, 0, -(blockLength - 1), 2, 2, 0};
      break;
    }
    box = box.moved(footX, footY, footZ);
    if (findCollisionPiece(pieces, box) == nullptr)
      return box;
  }
  return std::nullopt;
}

std::optional<BoundingBox>
findCrossing(const std::vector<StructurePiece> &pieces, RandomSource &rng,
             int footX, int footY, int footZ, Direction dir) {
  const int y1 = (rng.nextInt(4) == 0) ? 6 : 2;
  BoundingBox box{};
  switch (dir) {
  case Direction::South:
    box = BoundingBox{-1, 0, 0, 3, y1, 4};
    break;
  case Direction::West:
    box = BoundingBox{-4, 0, -1, 0, y1, 3};
    break;
  case Direction::East:
    box = BoundingBox{0, 0, -1, 4, y1, 3};
    break;
  default:
    box = BoundingBox{-1, 0, -4, 3, y1, 0};
    break;
  }
  box = box.moved(footX, footY, footZ);
  return findCollisionPiece(pieces, box) != nullptr ? std::nullopt
                                                    : std::optional(box);
}

std::optional<BoundingBox> findStairs(const std::vector<StructurePiece> &pieces,
                                      int footX, int footY, int footZ,
                                      Direction dir) {
  BoundingBox box{};
  switch (dir) {
  case Direction::South:
    box = BoundingBox{0, -5, 0, 2, 2, 8};
    break;
  case Direction::West:
    box = BoundingBox{-8, -5, 0, 0, 2, 2};
    break;
  case Direction::East:
    box = BoundingBox{0, -5, 0, 8, 2, 2};
    break;
  default:
    box = BoundingBox{0, -5, -8, 2, 2, 0};
    break;
  }
  box = box.moved(footX, footY, footZ);
  return findCollisionPiece(pieces, box) != nullptr ? std::nullopt
                                                    : std::optional(box);
}

struct GenContext {
  std::vector<StructurePiece> pieces;
  BoundingBox startBox{};
  bool isMesa = false;

  std::optional<std::size_t>
  generateAndAddPiece(RandomSource &rng, int footX, int footY, int footZ,
                      Direction dir, int depth) {
    if (depth > kMaxDepth)
      return std::nullopt;
    if (std::abs(footX - startBox.minX) > 80 ||
        std::abs(footZ - startBox.minZ) > 80) {
      return std::nullopt;
    }

    const int nextDepth = depth + 1;
    const int randomSelection = rng.nextInt(100);
    std::optional<StructurePiece> created;
    Direction childFacing = dir;

    if (randomSelection >= 80) {
      if (const auto box =
              findCrossing(pieces, rng, footX, footY, footZ, dir)) {
        // 原版 MineShaftCrossing 不调用 setOrientation（orientation == null）
        StructurePiece p = makeDungeonPiece(
            ProceduralPieceType::MineshaftCrossing, *box, Direction::Down,
            nextDepth);
        p.variant = isMesa ? 1 : 0;
        p.flags = (box->ySpan() > 3) ? kFlagTwoFloored : 0u;
        created = std::move(p);
      }
    } else if (randomSelection >= 70) {
      if (const auto box = findStairs(pieces, footX, footY, footZ, dir)) {
        StructurePiece p = makeDungeonPiece(
            ProceduralPieceType::MineshaftStairs, *box, dir, nextDepth);
        p.variant = isMesa ? 1 : 0;
        created = std::move(p);
      }
    } else {
      if (const auto box =
              findCorridorSize(pieces, rng, footX, footY, footZ, dir)) {
        StructurePiece p = makeDungeonPiece(
            ProceduralPieceType::MineshaftCorridor, *box, dir, nextDepth);
        p.variant = isMesa ? 1 : 0;
        const bool hasRails = (rng.nextInt(3) == 0);
        const bool spider = !hasRails && (rng.nextInt(23) == 0);
        p.flags = (hasRails ? kFlagHasRails : 0u) |
                  (spider ? kFlagSpiderCorridor : 0u);
        const int numSections =
            (dir == Direction::North || dir == Direction::South)
                ? (box->zSpan() / 5)
                : (box->xSpan() / 5);
        p.extraData.push_back(numSections);
        created = std::move(p);
      }
    }

    if (!created.has_value())
      return std::nullopt;

    const std::size_t idx = pieces.size();
    pieces.push_back(std::move(*created));
    addChildren(idx, childFacing, rng);
    return idx;
  }

  void addChildren(std::size_t pieceIdx, Direction crossingDir,
                   RandomSource &rng) {
    const ProceduralPieceType type = pieces[pieceIdx].proceduralType;
    const BoundingBox bb = pieces[pieceIdx].boundingBox;
    const int depth = pieces[pieceIdx].genDepth;
    const Direction orientation = pieces[pieceIdx].orientation;
    const std::uint32_t flags = pieces[pieceIdx].flags;

    if (type == ProceduralPieceType::MineshaftRoom) {
      int heightSpace = bb.ySpan() - 3 - 1;
      if (heightSpace <= 0)
        heightSpace = 1;

      std::vector<BoundingBox> entrances;

      int pos = 0;
      while (pos < bb.xSpan()) {
        pos += rng.nextInt(bb.xSpan());
        if (pos + 3 > bb.xSpan())
          break;
        if (const auto childIdx = generateAndAddPiece(
                rng, bb.minX + pos, bb.minY + rng.nextInt(heightSpace) + 1,
                bb.minZ - 1, Direction::North, depth)) {
          const BoundingBox cbb = pieces[*childIdx].boundingBox;
          entrances.push_back(BoundingBox{cbb.minX, cbb.minY, bb.minZ, cbb.maxX,
                                          cbb.maxY, bb.minZ + 1});
        }
        pos += 4;
      }

      pos = 0;
      while (pos < bb.xSpan()) {
        pos += rng.nextInt(bb.xSpan());
        if (pos + 3 > bb.xSpan())
          break;
        if (const auto childIdx = generateAndAddPiece(
                rng, bb.minX + pos, bb.minY + rng.nextInt(heightSpace) + 1,
                bb.maxZ + 1, Direction::South, depth)) {
          const BoundingBox cbb = pieces[*childIdx].boundingBox;
          entrances.push_back(BoundingBox{cbb.minX, cbb.minY, bb.maxZ - 1,
                                          cbb.maxX, cbb.maxY, bb.maxZ});
        }
        pos += 4;
      }

      pos = 0;
      while (pos < bb.zSpan()) {
        pos += rng.nextInt(bb.zSpan());
        if (pos + 3 > bb.zSpan())
          break;
        if (const auto childIdx = generateAndAddPiece(
                rng, bb.minX - 1, bb.minY + rng.nextInt(heightSpace) + 1,
                bb.minZ + pos, Direction::West, depth)) {
          const BoundingBox cbb = pieces[*childIdx].boundingBox;
          entrances.push_back(BoundingBox{bb.minX, cbb.minY, cbb.minZ,
                                          bb.minX + 1, cbb.maxY, cbb.maxZ});
        }
        pos += 4;
      }

      pos = 0;
      while (pos < bb.zSpan()) {
        pos += rng.nextInt(bb.zSpan());
        if (pos + 3 > bb.zSpan())
          break;
        if (const auto childIdx = generateAndAddPiece(
                rng, bb.maxX + 1, bb.minY + rng.nextInt(heightSpace) + 1,
                bb.minZ + pos, Direction::East, depth)) {
          const BoundingBox cbb = pieces[*childIdx].boundingBox;
          entrances.push_back(BoundingBox{bb.maxX - 1, cbb.minY, cbb.minZ,
                                          bb.maxX, cbb.maxY, cbb.maxZ});
        }
        pos += 4;
      }

      auto &extra = pieces[pieceIdx].extraData;
      extra.reserve(entrances.size() * 6);
      for (const BoundingBox &eb : entrances) {
        extra.push_back(eb.minX);
        extra.push_back(eb.minY);
        extra.push_back(eb.minZ);
        extra.push_back(eb.maxX);
        extra.push_back(eb.maxY);
        extra.push_back(eb.maxZ);
      }
      return;
    }

    if (type == ProceduralPieceType::MineshaftCorridor) {
      const int endSelection = rng.nextInt(4);
      switch (orientation) {
      case Direction::South:
        if (endSelection <= 1) {
          (void)generateAndAddPiece(rng, bb.minX, bb.minY - 1 + rng.nextInt(3),
                                    bb.maxZ + 1, orientation, depth);
        } else if (endSelection == 2) {
          (void)generateAndAddPiece(rng, bb.minX - 1,
                                    bb.minY - 1 + rng.nextInt(3), bb.maxZ - 3,
                                    Direction::West, depth);
        } else {
          (void)generateAndAddPiece(rng, bb.maxX + 1,
                                    bb.minY - 1 + rng.nextInt(3), bb.maxZ - 3,
                                    Direction::East, depth);
        }
        break;
      case Direction::West:
        if (endSelection <= 1) {
          (void)generateAndAddPiece(rng, bb.minX - 1,
                                    bb.minY - 1 + rng.nextInt(3), bb.minZ,
                                    orientation, depth);
        } else if (endSelection == 2) {
          (void)generateAndAddPiece(rng, bb.minX, bb.minY - 1 + rng.nextInt(3),
                                    bb.minZ - 1, Direction::North, depth);
        } else {
          (void)generateAndAddPiece(rng, bb.minX, bb.minY - 1 + rng.nextInt(3),
                                    bb.maxZ + 1, Direction::South, depth);
        }
        break;
      case Direction::East:
        if (endSelection <= 1) {
          (void)generateAndAddPiece(rng, bb.maxX + 1,
                                    bb.minY - 1 + rng.nextInt(3), bb.minZ,
                                    orientation, depth);
        } else if (endSelection == 2) {
          (void)generateAndAddPiece(rng, bb.maxX - 3,
                                    bb.minY - 1 + rng.nextInt(3), bb.minZ - 1,
                                    Direction::North, depth);
        } else {
          (void)generateAndAddPiece(rng, bb.maxX - 3,
                                    bb.minY - 1 + rng.nextInt(3), bb.maxZ + 1,
                                    Direction::South, depth);
        }
        break;
      default: // North
        if (endSelection <= 1) {
          (void)generateAndAddPiece(rng, bb.minX, bb.minY - 1 + rng.nextInt(3),
                                    bb.minZ - 1, orientation, depth);
        } else if (endSelection == 2) {
          (void)generateAndAddPiece(rng, bb.minX - 1,
                                    bb.minY - 1 + rng.nextInt(3), bb.minZ,
                                    Direction::West, depth);
        } else {
          (void)generateAndAddPiece(rng, bb.maxX + 1,
                                    bb.minY - 1 + rng.nextInt(3), bb.minZ,
                                    Direction::East, depth);
        }
        break;
      }

      if (depth < kMaxDepth) {
        if (orientation != Direction::North &&
            orientation != Direction::South) {
          for (int x = bb.minX + 3; x + 3 <= bb.maxX; x += 5) {
            const int selection = rng.nextInt(5);
            if (selection == 0) {
              (void)generateAndAddPiece(rng, x, bb.minY, bb.minZ - 1,
                                        Direction::North, depth + 1);
            } else if (selection == 1) {
              (void)generateAndAddPiece(rng, x, bb.minY, bb.maxZ + 1,
                                        Direction::South, depth + 1);
            }
          }
        } else {
          for (int z = bb.minZ + 3; z + 3 <= bb.maxZ; z += 5) {
            const int selection = rng.nextInt(5);
            if (selection == 0) {
              (void)generateAndAddPiece(rng, bb.minX - 1, bb.minY, z,
                                        Direction::West, depth + 1);
            } else if (selection == 1) {
              (void)generateAndAddPiece(rng, bb.maxX + 1, bb.minY, z,
                                        Direction::East, depth + 1);
            }
          }
        }
      }
      return;
    }

    if (type == ProceduralPieceType::MineshaftCrossing) {
      switch (crossingDir) {
      case Direction::South:
        (void)generateAndAddPiece(rng, bb.minX + 1, bb.minY, bb.maxZ + 1,
                                  Direction::South, depth);
        (void)generateAndAddPiece(rng, bb.minX - 1, bb.minY, bb.minZ + 1,
                                  Direction::West, depth);
        (void)generateAndAddPiece(rng, bb.maxX + 1, bb.minY, bb.minZ + 1,
                                  Direction::East, depth);
        break;
      case Direction::West:
        (void)generateAndAddPiece(rng, bb.minX + 1, bb.minY, bb.minZ - 1,
                                  Direction::North, depth);
        (void)generateAndAddPiece(rng, bb.minX + 1, bb.minY, bb.maxZ + 1,
                                  Direction::South, depth);
        (void)generateAndAddPiece(rng, bb.minX - 1, bb.minY, bb.minZ + 1,
                                  Direction::West, depth);
        break;
      case Direction::East:
        (void)generateAndAddPiece(rng, bb.minX + 1, bb.minY, bb.minZ - 1,
                                  Direction::North, depth);
        (void)generateAndAddPiece(rng, bb.minX + 1, bb.minY, bb.maxZ + 1,
                                  Direction::South, depth);
        (void)generateAndAddPiece(rng, bb.maxX + 1, bb.minY, bb.minZ + 1,
                                  Direction::East, depth);
        break;
      default: // North
        (void)generateAndAddPiece(rng, bb.minX + 1, bb.minY, bb.minZ - 1,
                                  Direction::North, depth);
        (void)generateAndAddPiece(rng, bb.minX - 1, bb.minY, bb.minZ + 1,
                                  Direction::West, depth);
        (void)generateAndAddPiece(rng, bb.maxX + 1, bb.minY, bb.minZ + 1,
                                  Direction::East, depth);
        break;
      }

      if ((flags & kFlagTwoFloored) != 0u) {
        if (rng.nextBoolean()) {
          (void)generateAndAddPiece(rng, bb.minX + 1, bb.minY + 4, bb.minZ - 1,
                                    Direction::North, depth);
        }
        if (rng.nextBoolean()) {
          (void)generateAndAddPiece(rng, bb.minX - 1, bb.minY + 4, bb.minZ + 1,
                                    Direction::West, depth);
        }
        if (rng.nextBoolean()) {
          (void)generateAndAddPiece(rng, bb.maxX + 1, bb.minY + 4, bb.minZ + 1,
                                    Direction::East, depth);
        }
        if (rng.nextBoolean()) {
          (void)generateAndAddPiece(rng, bb.minX + 1, bb.minY + 4, bb.maxZ + 1,
                                    Direction::South, depth);
        }
      }
      return;
    }

    if (type == ProceduralPieceType::MineshaftStairs) {
      switch (orientation) {
      case Direction::South:
        (void)generateAndAddPiece(rng, bb.minX, bb.minY, bb.maxZ + 1,
                                  Direction::South, depth);
        break;
      case Direction::West:
        (void)generateAndAddPiece(rng, bb.minX - 1, bb.minY, bb.minZ,
                                  Direction::West, depth);
        break;
      case Direction::East:
        (void)generateAndAddPiece(rng, bb.maxX + 1, bb.minY, bb.minZ,
                                  Direction::East, depth);
        break;
      default: // North
        (void)generateAndAddPiece(rng, bb.minX, bb.minY, bb.minZ - 1,
                                  Direction::North, depth);
        break;
      }
    }
  }
};

std::optional<StructureStart>
generate(const StructureDefinition &def, const NoiseBasedChunkGenerator &gen,
         RandomState &rs, std::int64_t worldSeed, ChunkTicketPos chunkPos,
         int minY) {
  LegacyRandomSource random(0);
  worldgen_random::setLargeFeatureSeed(random, worldSeed, chunkPos.x,
                                       chunkPos.z);
  (void)random.nextDouble(); // MineshaftStructure.java:37

  const bool isMesa = (def.mineshaftType == "mesa");
  const int west = (chunkPos.x << 4) + 2;
  const int north = (chunkPos.z << 4) + 2;
  const int roomMaxX = west + 7 + random.nextInt(6);
  const int roomMaxY = 54 + random.nextInt(6);
  const int roomMaxZ = north + 7 + random.nextInt(6);
  const BoundingBox roomBox{west, kMagicStartY, north, roomMaxX, roomMaxY,
                            roomMaxZ};

  GenContext ctx;
  ctx.isMesa = isMesa;
  ctx.startBox = roomBox;

  StructurePiece root = makeDungeonPiece(ProceduralPieceType::MineshaftRoom,
                                         roomBox, Direction::Down, 0);
  root.variant = isMesa ? 1 : 0;
  ctx.pieces.push_back(std::move(root));
  ctx.addChildren(0, Direction::Down, random);

  const int seaLevel = gen.seaLevel();
  int dy = 0;
  if (isMesa) {
    const BoundingBox bb = calculateBoundingBox(ctx.pieces);
    const int cx = bb.centerX();
    const int cy = bb.centerY();
    const int cz = bb.centerZ();
    const int surfaceHeight =
        gen.getBaseHeight(cx, cz, HeightmapType::WorldSurfaceWG, worldSeed);
    const int targetYForCenter =
        (surfaceHeight <= seaLevel)
            ? seaLevel
            : random.nextIntBetweenInclusive(seaLevel, surfaceHeight);
    dy = targetYForCenter - cy;
    offsetPiecesVertically(ctx.pieces, dy);
  } else {
    dy = moveBelowSeaLevel(ctx.pieces, seaLevel, minY, random, 10);
  }

  // MineShaftRoom.move 同步平移 childEntranceBoxes
  if (dy != 0 && !ctx.pieces.empty() &&
      ctx.pieces[0].proceduralType == ProceduralPieceType::MineshaftRoom) {
    auto &extra = ctx.pieces[0].extraData;
    for (std::size_t i = 0; i + 5 < extra.size(); i += 6) {
      extra[i + 1] += dy;
      extra[i + 4] += dy;
    }
  }

  const Pos checkPos{(chunkPos.x << 4) + 8, kMagicStartY + dy,
                     chunkPos.z << 4};
  if (!structureBiomeMatches(def, gen, rs, checkPos.x, checkPos.y, checkPos.z))
    return std::nullopt;

  StructureStart start;
  start.structureId = def.id;
  start.chunkPos = chunkPos;
  start.terrainAdjustment = def.terrainAdjustment;
  start.pieces = std::move(ctx.pieces);
  return start;
}

void placePiece(const StructurePiece &piece,
                const WorldgenRegistries &registries, WorldGenRegion &region,
                const BoundingBox &chunkBounds, RandomSource &rng) {
  if (isInInvalidLocation(region, registries, piece, chunkBounds))
    return;

  const bool isMesa = (piece.variant == 1);
  const BlockState caveAir = Blocks::CAVE_AIR.defaultState();
  const BlockState planks = planksState(isMesa);

  switch (piece.proceduralType) {
  case ProceduralPieceType::MineshaftRoom: {
    const BoundingBox &bb = piece.boundingBox;
    msGenerateBox(region, piece, chunkBounds, bb.minX, bb.minY + 1, bb.minZ,
                  bb.maxX, std::min(bb.minY + 3, bb.maxY), bb.maxZ, caveAir,
                  caveAir, false, isMesa);
    for (std::size_t i = 0; i + 5 < piece.extraData.size(); i += 6) {
      const int ex0 = piece.extraData[i + 0];
      const int ez0 = piece.extraData[i + 2];
      const int ex1 = piece.extraData[i + 3];
      const int ey1 = piece.extraData[i + 4];
      const int ez1 = piece.extraData[i + 5];
      msGenerateBox(region, piece, chunkBounds, ex0, ey1 - 2, ez0, ex1, ey1,
                    ez1, caveAir, caveAir, false, isMesa);
    }
    msGenerateUpperHalfSphere(region, piece, chunkBounds, bb.minX, bb.minY + 4,
                              bb.minZ, bb.maxX, bb.maxY, bb.maxZ, caveAir,
                              false, isMesa);
    break;
  }

  case ProceduralPieceType::MineshaftCorridor: {
    const bool hasRails = (piece.flags & kFlagHasRails) != 0u;
    const bool spiderCorridor = (piece.flags & kFlagSpiderCorridor) != 0u;
    const int numSections =
        !piece.extraData.empty()
            ? piece.extraData[0]
            : ((piece.orientation == Direction::North ||
                piece.orientation == Direction::South)
                   ? (piece.boundingBox.zSpan() / 5)
                   : (piece.boundingBox.xSpan() / 5));
    const int length = numSections * 5 - 1;
    // Matches Java 26.1 `MineShaftCorridor.hasPlacedSpider` (`MineshaftPieces.java:113,421-432`):
    // persist across chunks via `piece.flags` (`kFlagHasPlacedSpider`, serialized in `TuffFlags`).
    bool hasPlacedSpider = (piece.flags & kFlagHasPlacedSpider) != 0u;

    msGenerateBox(region, piece, chunkBounds, 0, 0, 0, 2, 1, length, caveAir,
                  caveAir, false, isMesa);
    msGenerateMaybeBox(region, piece, chunkBounds, rng, 0.8f, 0, 2, 0, 2, 2,
                       length, caveAir, caveAir, false, false, isMesa);
    if (spiderCorridor) {
      msGenerateMaybeBox(region, piece, chunkBounds, rng, 0.6f, 0, 0, 0, 2, 1,
                         length, Blocks::COBWEB.defaultState(), caveAir, false,
                         true, isMesa);
    }

    for (int section = 0; section < numSections; ++section) {
      const int z = 2 + section * 5;
      placeSupport(region, piece, chunkBounds, 0, 0, z, 2, 2, rng, isMesa);
      maybePlaceCobWeb(region, piece, chunkBounds, rng, 0.1f, 0, 2, z - 1,
                       isMesa);
      maybePlaceCobWeb(region, piece, chunkBounds, rng, 0.1f, 2, 2, z - 1,
                       isMesa);
      maybePlaceCobWeb(region, piece, chunkBounds, rng, 0.1f, 0, 2, z + 1,
                       isMesa);
      maybePlaceCobWeb(region, piece, chunkBounds, rng, 0.1f, 2, 2, z + 1,
                       isMesa);
      maybePlaceCobWeb(region, piece, chunkBounds, rng, 0.05f, 0, 2, z - 2,
                       isMesa);
      maybePlaceCobWeb(region, piece, chunkBounds, rng, 0.05f, 2, 2, z - 2,
                       isMesa);
      maybePlaceCobWeb(region, piece, chunkBounds, rng, 0.05f, 0, 2, z + 2,
                       isMesa);
      maybePlaceCobWeb(region, piece, chunkBounds, rng, 0.05f, 2, 2, z + 2,
                       isMesa);

      if (rng.nextInt(100) == 0) {
        (void)createMinecartChest(region, piece, chunkBounds, rng, 2, 0, z - 1,
                                  "minecraft:chests/abandoned_mineshaft",
                                  isMesa);
      }
      if (rng.nextInt(100) == 0) {
        (void)createMinecartChest(region, piece, chunkBounds, rng, 0, 0, z + 1,
                                  "minecraft:chests/abandoned_mineshaft",
                                  isMesa);
      }

      if (spiderCorridor && !hasPlacedSpider) {
        const int newZ = z - 1 + rng.nextInt(3);
        const Pos pos = getWorldPos(piece, 1, 0, newZ);
        if (chunkBounds.isInside(pos.x, pos.y, pos.z) &&
            isInterior(region, piece, 1, 0, newZ, chunkBounds)) {
          hasPlacedSpider = true;
          piece.flags |= kFlagHasPlacedSpider;
          placeMobSpawner(region, piece, chunkBounds, 1, 0, newZ,
                          "minecraft:cave_spider");
        }
      }
    }

    for (int x = 0; x <= 2; ++x) {
      for (int zx = 0; zx <= length; ++zx) {
        setPlanksBlock(region, piece, chunkBounds, planks, x, -1, zx);
      }
    }

    placeDoubleLowerOrUpperSupport(region, piece, chunkBounds, 0, -1, 2,
                                   isMesa);
    if (numSections > 1) {
      placeDoubleLowerOrUpperSupport(region, piece, chunkBounds, 0, -1,
                                     length - 2, isMesa);
    }

    if (hasRails) {
      const BlockState rail =
          Blocks::RAIL.defaultState().with("shape", "north_south");
      for (int zx = 0; zx <= length; ++zx) {
        const BlockState floor = getBlock(region, piece, 1, -1, zx, chunkBounds);
        if (!floor.isAir() && isSolidRenderState(floor)) {
          const float prob =
              isInterior(region, piece, 1, 0, zx, chunkBounds) ? 0.7f : 0.9f;
          msMaybeGenerateBlock(region, piece, chunkBounds, rng, prob, 1, 0, zx,
                               rail, isMesa);
        }
      }
    }
    break;
  }

  case ProceduralPieceType::MineshaftCrossing: {
    const BoundingBox &bb = piece.boundingBox;
    const bool isTwoFloored = (piece.flags & kFlagTwoFloored) != 0u;
    if (isTwoFloored) {
      msGenerateBox(region, piece, chunkBounds, bb.minX + 1, bb.minY, bb.minZ,
                    bb.maxX - 1, bb.minY + 2, bb.maxZ, caveAir, caveAir, false,
                    isMesa);
      msGenerateBox(region, piece, chunkBounds, bb.minX, bb.minY, bb.minZ + 1,
                    bb.maxX, bb.minY + 2, bb.maxZ - 1, caveAir, caveAir, false,
                    isMesa);
      msGenerateBox(region, piece, chunkBounds, bb.minX + 1, bb.maxY - 2,
                    bb.minZ, bb.maxX - 1, bb.maxY, bb.maxZ, caveAir, caveAir,
                    false, isMesa);
      msGenerateBox(region, piece, chunkBounds, bb.minX, bb.maxY - 2,
                    bb.minZ + 1, bb.maxX, bb.maxY, bb.maxZ - 1, caveAir,
                    caveAir, false, isMesa);
      msGenerateBox(region, piece, chunkBounds, bb.minX + 1, bb.minY + 3,
                    bb.minZ + 1, bb.maxX - 1, bb.minY + 3, bb.maxZ - 1, caveAir,
                    caveAir, false, isMesa);
    } else {
      msGenerateBox(region, piece, chunkBounds, bb.minX + 1, bb.minY, bb.minZ,
                    bb.maxX - 1, bb.maxY, bb.maxZ, caveAir, caveAir, false,
                    isMesa);
      msGenerateBox(region, piece, chunkBounds, bb.minX, bb.minY, bb.minZ + 1,
                    bb.maxX, bb.maxY, bb.maxZ - 1, caveAir, caveAir, false,
                    isMesa);
    }

    auto placeSupportPillar = [&](int x, int y0, int z, int y1) {
      if (!getBlock(region, piece, x, y1 + 1, z, chunkBounds).isAir()) {
        msGenerateBox(region, piece, chunkBounds, x, y0, z, x, y1, z, planks,
                      caveAir, false, isMesa);
      }
    };
    placeSupportPillar(bb.minX + 1, bb.minY, bb.minZ + 1, bb.maxY);
    placeSupportPillar(bb.minX + 1, bb.minY, bb.maxZ - 1, bb.maxY);
    placeSupportPillar(bb.maxX - 1, bb.minY, bb.minZ + 1, bb.maxY);
    placeSupportPillar(bb.maxX - 1, bb.minY, bb.maxZ - 1, bb.maxY);

    const int floorY = bb.minY - 1;
    for (int x = bb.minX; x <= bb.maxX; ++x) {
      for (int z = bb.minZ; z <= bb.maxZ; ++z) {
        setPlanksBlock(region, piece, chunkBounds, planks, x, floorY, z);
      }
    }
    break;
  }

  case ProceduralPieceType::MineshaftStairs: {
    msGenerateBox(region, piece, chunkBounds, 0, 5, 0, 2, 7, 1, caveAir,
                  caveAir, false, isMesa);
    msGenerateBox(region, piece, chunkBounds, 0, 0, 7, 2, 2, 8, caveAir,
                  caveAir, false, isMesa);
    for (int i = 0; i < 5; ++i) {
      msGenerateBox(region, piece, chunkBounds, 0, 5 - i - (i < 4 ? 1 : 0),
                    2 + i, 2, 7 - i, 2 + i, caveAir, caveAir, false, isMesa);
    }
    break;
  }

  default:
    break;
  }
}

} // namespace mineshaft

// ===========================================================================
// 2. NetherFortress（对齐 NetherFortressStructure.java + NetherFortressPieces.java）
// ===========================================================================

namespace fortress {

constexpr int kMaxDepth = 30;
constexpr int kLowestY = 10;
constexpr int kMagicStartY = 64;
constexpr std::uint32_t kFlagNeedingChest = 1u << 0;

struct PieceWeight {
  ProceduralPieceType type;
  int weight;
  int placeCount;
  int maxPlaceCount;
  bool allowInRow;

  bool doPlace() const noexcept {
    return maxPlaceCount == 0 || placeCount < maxPlaceCount;
  }
  bool isValid() const noexcept {
    return maxPlaceCount == 0 || placeCount < maxPlaceCount;
  }
};

bool isOkBox(const BoundingBox &box) noexcept { return box.minY > kLowestY; }

int updatePieceWeight(const std::vector<PieceWeight> &currentPieces) noexcept {
  bool hasAny = false;
  int totalWeight = 0;
  for (const PieceWeight &pw : currentPieces) {
    if (pw.maxPlaceCount > 0 && pw.placeCount < pw.maxPlaceCount)
      hasAny = true;
    totalWeight += pw.weight;
  }
  return hasAny ? totalWeight : -1;
}

std::optional<StructurePiece>
createBridgeEndFiller(const std::vector<StructurePiece> &pieces,
                      RandomSource &rng, int footX, int footY, int footZ,
                      Direction dir, int genDepth) {
  const BoundingBox box =
      BoundingBox::orientBox(footX, footY, footZ, -1, -3, 0, 5, 10, 8, dir);
  if (!isOkBox(box) || findCollisionPiece(pieces, box) != nullptr)
    return std::nullopt;
  StructurePiece p = makeDungeonPiece(
      ProceduralPieceType::FortressBridgeEndFiller, box, dir, genDepth);
  p.variant = rng.nextInt(); // selfSeed
  return p;
}

std::optional<StructurePiece>
createPieceByType(ProceduralPieceType type,
                  const std::vector<StructurePiece> &pieces, RandomSource &rng,
                  int footX, int footY, int footZ, Direction dir,
                  int genDepth) {
  BoundingBox box{};
  switch (type) {
  case ProceduralPieceType::FortressBridgeStraight:
    box = BoundingBox::orientBox(footX, footY, footZ, -1, -3, 0, 5, 10, 19, dir);
    break;
  case ProceduralPieceType::FortressBridgeCrossing:
    box =
        BoundingBox::orientBox(footX, footY, footZ, -8, -3, 0, 19, 10, 19, dir);
    break;
  case ProceduralPieceType::FortressRoomCrossing:
    box = BoundingBox::orientBox(footX, footY, footZ, -2, 0, 0, 7, 9, 7, dir);
    break;
  case ProceduralPieceType::FortressStairsRoom:
    box = BoundingBox::orientBox(footX, footY, footZ, -2, 0, 0, 7, 11, 7, dir);
    break;
  case ProceduralPieceType::FortressMonsterThrone:
    box = BoundingBox::orientBox(footX, footY, footZ, -2, 0, 0, 7, 8, 9, dir);
    break;
  case ProceduralPieceType::FortressCastleEntrance:
    box =
        BoundingBox::orientBox(footX, footY, footZ, -5, -3, 0, 13, 14, 13, dir);
    break;
  case ProceduralPieceType::FortressCastleSmallCorridor:
  case ProceduralPieceType::FortressCastleSmallCorridorRightTurn:
  case ProceduralPieceType::FortressCastleSmallCorridorLeftTurn:
  case ProceduralPieceType::FortressCastleSmallCorridorCrossing:
    box = BoundingBox::orientBox(footX, footY, footZ, -1, 0, 0, 5, 7, 5, dir);
    break;
  case ProceduralPieceType::FortressCastleCorridorStairs:
    box = BoundingBox::orientBox(footX, footY, footZ, -1, -7, 0, 5, 14, 10, dir);
    break;
  case ProceduralPieceType::FortressCastleCorridorTBalcony:
    box = BoundingBox::orientBox(footX, footY, footZ, -3, 0, 0, 9, 7, 9, dir);
    break;
  case ProceduralPieceType::FortressCastleStalkRoom:
    box =
        BoundingBox::orientBox(footX, footY, footZ, -5, -3, 0, 13, 14, 13, dir);
    break;
  default:
    return std::nullopt;
  }

  if (!isOkBox(box) || findCollisionPiece(pieces, box) != nullptr)
    return std::nullopt;

  StructurePiece p = makeDungeonPiece(type, box, dir, genDepth);
  if (type == ProceduralPieceType::FortressCastleSmallCorridorLeftTurn ||
      type == ProceduralPieceType::FortressCastleSmallCorridorRightTurn) {
    if (rng.nextInt(3) == 0)
      p.flags |= kFlagNeedingChest;
  }
  return p;
}

struct GenContext {
  std::vector<StructurePiece> pieces;
  BoundingBox startBox{};
  ProceduralPieceType previousPiece = ProceduralPieceType::None;
  std::vector<PieceWeight> availableBridgePieces;
  std::vector<PieceWeight> availableCastlePieces;
  std::vector<std::size_t> pendingChildren;

  GenContext() {
    availableBridgePieces = {
        {ProceduralPieceType::FortressBridgeStraight, 30, 0, 0, true},
        {ProceduralPieceType::FortressBridgeCrossing, 10, 0, 4, false},
        {ProceduralPieceType::FortressRoomCrossing, 10, 0, 4, false},
        {ProceduralPieceType::FortressStairsRoom, 10, 0, 3, false},
        {ProceduralPieceType::FortressMonsterThrone, 5, 0, 2, false},
        {ProceduralPieceType::FortressCastleEntrance, 5, 0, 1, false},
    };
    availableCastlePieces = {
        {ProceduralPieceType::FortressCastleSmallCorridor, 25, 0, 0, true},
        {ProceduralPieceType::FortressCastleSmallCorridorCrossing, 15, 0, 5,
         false},
        {ProceduralPieceType::FortressCastleSmallCorridorRightTurn, 5, 0, 10,
         false},
        {ProceduralPieceType::FortressCastleSmallCorridorLeftTurn, 5, 0, 10,
         false},
        {ProceduralPieceType::FortressCastleCorridorStairs, 10, 0, 3, true},
        {ProceduralPieceType::FortressCastleCorridorTBalcony, 7, 0, 2, false},
        {ProceduralPieceType::FortressCastleStalkRoom, 5, 0, 2, false},
    };
  }

  std::optional<StructurePiece>
  generatePiece(std::vector<PieceWeight> &currentPieces, RandomSource &rng,
                int footX, int footY, int footZ, Direction dir, int depth) {
    const int totalWeight = updatePieceWeight(currentPieces);
    const bool doStuff = totalWeight > 0 && depth <= kMaxDepth;
    int numAttempts = 0;

    while (numAttempts < 5 && doStuff) {
      ++numAttempts;
      int weightSelection = rng.nextInt(totalWeight);

      for (std::size_t i = 0; i < currentPieces.size(); ++i) {
        PieceWeight &pw = currentPieces[i];
        weightSelection -= pw.weight;
        if (weightSelection < 0) {
          if (!pw.doPlace() || (pw.type == previousPiece && !pw.allowInRow)) {
            break;
          }
          if (auto created = createPieceByType(pw.type, pieces, rng, footX,
                                               footY, footZ, dir, depth)) {
            ++pw.placeCount;
            previousPiece = pw.type;
            if (!pw.isValid()) {
              currentPieces.erase(currentPieces.begin() +
                                  static_cast<std::ptrdiff_t>(i));
            }
            return created;
          }
        }
      }
    }

    return createBridgeEndFiller(pieces, rng, footX, footY, footZ, dir, depth);
  }

  void generateAndAddPiece(RandomSource &rng, int footX, int footY, int footZ,
                           Direction dir, int depth, bool isCastle) {
    if (std::abs(footX - startBox.minX) <= 112 &&
        std::abs(footZ - startBox.minZ) <= 112) {
      auto &available =
          isCastle ? availableCastlePieces : availableBridgePieces;
      if (auto created = generatePiece(available, rng, footX, footY, footZ, dir,
                                       depth + 1)) {
        const std::size_t idx = pieces.size();
        pieces.push_back(std::move(*created));
        pendingChildren.push_back(idx);
      }
    } else {
      // 原版 NetherFortressPieces.java:1217：越界时调用 BridgeEndFiller.createPiece
      // 但不加入 builder/pendingChildren；保留调用以维持 RNG 序列一致。
      (void)createBridgeEndFiller(pieces, rng, footX, footY, footZ, dir, depth);
    }
  }

  void generateChildForward(const StructurePiece &src, RandomSource &rng,
                            int xOff, int yOff, bool isCastle) {
    const BoundingBox bb = src.boundingBox;
    const Direction dir = src.orientation;
    const int depth = src.genDepth;
    switch (dir) {
    case Direction::North:
      generateAndAddPiece(rng, bb.minX + xOff, bb.minY + yOff, bb.minZ - 1, dir,
                          depth, isCastle);
      break;
    case Direction::South:
      generateAndAddPiece(rng, bb.minX + xOff, bb.minY + yOff, bb.maxZ + 1, dir,
                          depth, isCastle);
      break;
    case Direction::West:
      generateAndAddPiece(rng, bb.minX - 1, bb.minY + yOff, bb.minZ + xOff, dir,
                          depth, isCastle);
      break;
    case Direction::East:
      generateAndAddPiece(rng, bb.maxX + 1, bb.minY + yOff, bb.minZ + xOff, dir,
                          depth, isCastle);
      break;
    default:
      break;
    }
  }

  void generateChildLeft(const StructurePiece &src, RandomSource &rng, int yOff,
                         int zOff, bool isCastle) {
    const BoundingBox bb = src.boundingBox;
    const Direction dir = src.orientation;
    const int depth = src.genDepth;
    switch (dir) {
    case Direction::North:
    case Direction::South:
      generateAndAddPiece(rng, bb.minX - 1, bb.minY + yOff, bb.minZ + zOff,
                          Direction::West, depth, isCastle);
      break;
    case Direction::West:
    case Direction::East:
      generateAndAddPiece(rng, bb.minX + zOff, bb.minY + yOff, bb.minZ - 1,
                          Direction::North, depth, isCastle);
      break;
    default:
      break;
    }
  }

  void generateChildRight(const StructurePiece &src, RandomSource &rng,
                          int yOff, int zOff, bool isCastle) {
    const BoundingBox bb = src.boundingBox;
    const Direction dir = src.orientation;
    const int depth = src.genDepth;
    switch (dir) {
    case Direction::North:
    case Direction::South:
      generateAndAddPiece(rng, bb.maxX + 1, bb.minY + yOff, bb.minZ + zOff,
                          Direction::East, depth, isCastle);
      break;
    case Direction::West:
    case Direction::East:
      generateAndAddPiece(rng, bb.minX + zOff, bb.minY + yOff, bb.maxZ + 1,
                          Direction::South, depth, isCastle);
      break;
    default:
      break;
    }
  }

  void addChildren(std::size_t idx, RandomSource &rng) {
    const StructurePiece src = pieces[idx];
    switch (src.proceduralType) {
    case ProceduralPieceType::FortressStart:
    case ProceduralPieceType::FortressBridgeCrossing:
      generateChildForward(src, rng, 8, 3, false);
      generateChildLeft(src, rng, 3, 8, false);
      generateChildRight(src, rng, 3, 8, false);
      break;
    case ProceduralPieceType::FortressBridgeStraight:
      generateChildForward(src, rng, 1, 3, false);
      break;
    case ProceduralPieceType::FortressCastleCorridorStairs:
      generateChildForward(src, rng, 1, 0, true);
      break;
    case ProceduralPieceType::FortressCastleCorridorTBalcony: {
      int zOff = 1;
      if (src.orientation == Direction::West ||
          src.orientation == Direction::North) {
        zOff = 5;
      }
      generateChildLeft(src, rng, 0, zOff, rng.nextInt(8) > 0);
      generateChildRight(src, rng, 0, zOff, rng.nextInt(8) > 0);
      break;
    }
    case ProceduralPieceType::FortressCastleEntrance:
      generateChildForward(src, rng, 5, 3, true);
      break;
    case ProceduralPieceType::FortressCastleSmallCorridorCrossing:
      generateChildForward(src, rng, 1, 0, true);
      generateChildLeft(src, rng, 0, 1, true);
      generateChildRight(src, rng, 0, 1, true);
      break;
    case ProceduralPieceType::FortressCastleSmallCorridorLeftTurn:
      generateChildLeft(src, rng, 0, 1, true);
      break;
    case ProceduralPieceType::FortressCastleSmallCorridor:
      generateChildForward(src, rng, 1, 0, true);
      break;
    case ProceduralPieceType::FortressCastleSmallCorridorRightTurn:
      generateChildRight(src, rng, 0, 1, true);
      break;
    case ProceduralPieceType::FortressCastleStalkRoom:
      generateChildForward(src, rng, 5, 3, true);
      generateChildForward(src, rng, 5, 11, true);
      break;
    case ProceduralPieceType::FortressRoomCrossing:
      generateChildForward(src, rng, 2, 0, false);
      generateChildLeft(src, rng, 0, 2, false);
      generateChildRight(src, rng, 0, 2, false);
      break;
    case ProceduralPieceType::FortressStairsRoom:
      generateChildRight(src, rng, 6, 2, false);
      break;
    case ProceduralPieceType::FortressBridgeEndFiller:
    case ProceduralPieceType::FortressMonsterThrone:
    default:
      break;
    }
  }
};

std::optional<StructureStart>
generate(const StructureDefinition &def, const NoiseBasedChunkGenerator &gen,
         RandomState &rs, std::int64_t worldSeed, ChunkTicketPos chunkPos) {
  // NetherFortressStructure.java:35-37 + Structure.isValidBiome
  const int checkX = chunkPos.x << 4;
  const int checkZ = chunkPos.z << 4;
  if (!structureBiomeMatches(def, gen, rs, checkX, kMagicStartY, checkZ))
    return std::nullopt;

  LegacyRandomSource random(0);
  worldgen_random::setLargeFeatureSeed(random, worldSeed, chunkPos.x,
                                       chunkPos.z);

  const Direction startDir = getRandomHorizontalDirection(random);
  const BoundingBox startBB = makePieceBoundingBox(
      (chunkPos.x << 4) + 2, kMagicStartY, (chunkPos.z << 4) + 2, startDir, 19,
      10, 19);

  GenContext ctx;
  ctx.startBox = startBB;
  ctx.pieces.push_back(
      makeDungeonPiece(ProceduralPieceType::FortressStart, startBB, startDir, 0));
  ctx.addChildren(0, random);

  while (!ctx.pendingChildren.empty()) {
    const int pick =
        random.nextInt(static_cast<int>(ctx.pendingChildren.size()));
    const std::size_t idx = ctx.pendingChildren[static_cast<std::size_t>(pick)];
    ctx.pendingChildren.erase(ctx.pendingChildren.begin() + pick);
    ctx.addChildren(idx, random);
  }

  moveInsideHeights(ctx.pieces, random, 48, 70);

  StructureStart start;
  start.structureId = def.id;
  start.chunkPos = chunkPos;
  start.terrainAdjustment = def.terrainAdjustment;
  start.pieces = std::move(ctx.pieces);
  return start;
}

void placePiece(const StructurePiece &piece, WorldGenRegion &region,
                const BoundingBox &chunkBounds, RandomSource &rng) {
  const BlockState nb = Blocks::NETHER_BRICKS.defaultState();
  const BlockState air = Blocks::AIR.defaultState();
  const BlockState fence = Blocks::NETHER_BRICK_FENCE.defaultState();
  const BlockState nsFence = fence.with("north", "true").with("south", "true");
  const BlockState weFence = fence.with("west", "true").with("east", "true");
  const BlockState nseFence = nsFence.with("east", "true");
  const BlockState nswFence = nsFence.with("west", "true");

  switch (piece.proceduralType) {
  case ProceduralPieceType::FortressStart:
  case ProceduralPieceType::FortressBridgeCrossing: {
    generateBox(region, piece, chunkBounds, 7, 3, 0, 11, 4, 18, nb, nb, false);
    generateBox(region, piece, chunkBounds, 0, 3, 7, 18, 4, 11, nb, nb, false);
    generateBox(region, piece, chunkBounds, 8, 5, 0, 10, 7, 18, air, air,
                false);
    generateBox(region, piece, chunkBounds, 0, 5, 8, 18, 7, 10, air, air,
                false);
    generateBox(region, piece, chunkBounds, 7, 5, 0, 7, 5, 7, nb, nb, false);
    generateBox(region, piece, chunkBounds, 7, 5, 11, 7, 5, 18, nb, nb, false);
    generateBox(region, piece, chunkBounds, 11, 5, 0, 11, 5, 7, nb, nb, false);
    generateBox(region, piece, chunkBounds, 11, 5, 11, 11, 5, 18, nb, nb,
                false);
    generateBox(region, piece, chunkBounds, 0, 5, 7, 7, 5, 7, nb, nb, false);
    generateBox(region, piece, chunkBounds, 11, 5, 7, 18, 5, 7, nb, nb, false);
    generateBox(region, piece, chunkBounds, 0, 5, 11, 7, 5, 11, nb, nb, false);
    generateBox(region, piece, chunkBounds, 11, 5, 11, 18, 5, 11, nb, nb,
                false);
    generateBox(region, piece, chunkBounds, 7, 2, 0, 11, 2, 5, nb, nb, false);
    generateBox(region, piece, chunkBounds, 7, 2, 13, 11, 2, 18, nb, nb, false);
    generateBox(region, piece, chunkBounds, 7, 0, 0, 11, 1, 3, nb, nb, false);
    generateBox(region, piece, chunkBounds, 7, 0, 15, 11, 1, 18, nb, nb, false);

    for (int x = 7; x <= 11; ++x) {
      for (int z = 0; z <= 2; ++z) {
        fillColumnDown(region, piece, nb, x, -1, z, chunkBounds);
        fillColumnDown(region, piece, nb, x, -1, 18 - z, chunkBounds);
      }
    }

    generateBox(region, piece, chunkBounds, 0, 2, 7, 5, 2, 11, nb, nb, false);
    generateBox(region, piece, chunkBounds, 13, 2, 7, 18, 2, 11, nb, nb, false);
    generateBox(region, piece, chunkBounds, 0, 0, 7, 3, 1, 11, nb, nb, false);
    generateBox(region, piece, chunkBounds, 15, 0, 7, 18, 1, 11, nb, nb, false);

    for (int x = 0; x <= 2; ++x) {
      for (int z = 7; z <= 11; ++z) {
        fillColumnDown(region, piece, nb, x, -1, z, chunkBounds);
        fillColumnDown(region, piece, nb, 18 - x, -1, z, chunkBounds);
      }
    }
    break;
  }

  case ProceduralPieceType::FortressBridgeEndFiller: {
    LegacyRandomSource selfRandom(static_cast<std::int64_t>(piece.variant));
    for (int x = 0; x <= 4; ++x) {
      for (int y = 3; y <= 4; ++y) {
        const int z = selfRandom.nextInt(8);
        generateBox(region, piece, chunkBounds, x, y, 0, x, y, z, nb, nb,
                    false);
      }
    }
    int z = selfRandom.nextInt(8);
    generateBox(region, piece, chunkBounds, 0, 5, 0, 0, 5, z, nb, nb, false);
    z = selfRandom.nextInt(8);
    generateBox(region, piece, chunkBounds, 4, 5, 0, 4, 5, z, nb, nb, false);

    for (int x = 0; x <= 4; ++x) {
      const int zx = selfRandom.nextInt(5);
      generateBox(region, piece, chunkBounds, x, 2, 0, x, 2, zx, nb, nb, false);
    }
    for (int x = 0; x <= 4; ++x) {
      for (int y = 0; y <= 1; ++y) {
        const int zx = selfRandom.nextInt(3);
        generateBox(region, piece, chunkBounds, x, y, 0, x, y, zx, nb, nb,
                    false);
      }
    }
    break;
  }

  case ProceduralPieceType::FortressBridgeStraight: {
    generateBox(region, piece, chunkBounds, 0, 3, 0, 4, 4, 18, nb, nb, false);
    generateBox(region, piece, chunkBounds, 1, 5, 0, 3, 7, 18, air, air, false);
    generateBox(region, piece, chunkBounds, 0, 5, 0, 0, 5, 18, nb, nb, false);
    generateBox(region, piece, chunkBounds, 4, 5, 0, 4, 5, 18, nb, nb, false);
    generateBox(region, piece, chunkBounds, 0, 2, 0, 4, 2, 5, nb, nb, false);
    generateBox(region, piece, chunkBounds, 0, 2, 13, 4, 2, 18, nb, nb, false);
    generateBox(region, piece, chunkBounds, 0, 0, 0, 4, 1, 3, nb, nb, false);
    generateBox(region, piece, chunkBounds, 0, 0, 15, 4, 1, 18, nb, nb, false);

    for (int x = 0; x <= 4; ++x) {
      for (int z = 0; z <= 2; ++z) {
        fillColumnDown(region, piece, nb, x, -1, z, chunkBounds);
        fillColumnDown(region, piece, nb, x, -1, 18 - z, chunkBounds);
      }
    }

    generateBox(region, piece, chunkBounds, 0, 1, 1, 0, 4, 1, nseFence,
                nseFence, false);
    generateBox(region, piece, chunkBounds, 0, 3, 4, 0, 4, 4, nseFence,
                nseFence, false);
    generateBox(region, piece, chunkBounds, 0, 3, 14, 0, 4, 14, nseFence,
                nseFence, false);
    generateBox(region, piece, chunkBounds, 0, 1, 17, 0, 4, 17, nseFence,
                nseFence, false);
    generateBox(region, piece, chunkBounds, 4, 1, 1, 4, 4, 1, nswFence,
                nswFence, false);
    generateBox(region, piece, chunkBounds, 4, 3, 4, 4, 4, 4, nswFence,
                nswFence, false);
    generateBox(region, piece, chunkBounds, 4, 3, 14, 4, 4, 14, nswFence,
                nswFence, false);
    generateBox(region, piece, chunkBounds, 4, 1, 17, 4, 4, 17, nswFence,
                nswFence, false);
    break;
  }

  case ProceduralPieceType::FortressCastleCorridorStairs: {
    const BlockState stairs =
        Blocks::NETHER_BRICK_STAIRS.defaultState().with("facing", "south");
    for (int step = 0; step <= 9; ++step) {
      const int floor = std::max(1, 7 - step);
      const int roof = std::min(std::max(floor + 5, 14 - step), 13);
      generateBox(region, piece, chunkBounds, 0, 0, step, 4, floor, step, nb,
                  nb, false);
      generateBox(region, piece, chunkBounds, 1, floor + 1, step, 3, roof - 1,
                  step, air, air, false);
      if (step <= 6) {
        placeBlock(region, piece, stairs, 1, floor + 1, step, chunkBounds);
        placeBlock(region, piece, stairs, 2, floor + 1, step, chunkBounds);
        placeBlock(region, piece, stairs, 3, floor + 1, step, chunkBounds);
      }
      generateBox(region, piece, chunkBounds, 0, roof, step, 4, roof, step, nb,
                  nb, false);
      generateBox(region, piece, chunkBounds, 0, floor + 1, step, 0, roof - 1,
                  step, nb, nb, false);
      generateBox(region, piece, chunkBounds, 4, floor + 1, step, 4, roof - 1,
                  step, nb, nb, false);
      if ((step & 1) == 0) {
        generateBox(region, piece, chunkBounds, 0, floor + 2, step, 0,
                    floor + 3, step, nsFence, nsFence, false);
        generateBox(region, piece, chunkBounds, 4, floor + 2, step, 4,
                    floor + 3, step, nsFence, nsFence, false);
      }
      for (int x = 0; x <= 4; ++x) {
        fillColumnDown(region, piece, nb, x, -1, step, chunkBounds);
      }
    }
    break;
  }

  case ProceduralPieceType::FortressCastleCorridorTBalcony: {
    generateBox(region, piece, chunkBounds, 0, 0, 0, 8, 1, 8, nb, nb, false);
    generateBox(region, piece, chunkBounds, 0, 2, 0, 8, 5, 8, air, air, false);
    generateBox(region, piece, chunkBounds, 0, 6, 0, 8, 6, 5, nb, nb, false);
    generateBox(region, piece, chunkBounds, 0, 2, 0, 2, 5, 0, nb, nb, false);
    generateBox(region, piece, chunkBounds, 6, 2, 0, 8, 5, 0, nb, nb, false);
    generateBox(region, piece, chunkBounds, 1, 3, 0, 1, 4, 0, weFence, weFence,
                false);
    generateBox(region, piece, chunkBounds, 7, 3, 0, 7, 4, 0, weFence, weFence,
                false);
    generateBox(region, piece, chunkBounds, 0, 2, 4, 8, 2, 8, nb, nb, false);
    generateBox(region, piece, chunkBounds, 1, 1, 4, 2, 2, 4, air, air, false);
    generateBox(region, piece, chunkBounds, 6, 1, 4, 7, 2, 4, air, air, false);
    generateBox(region, piece, chunkBounds, 1, 3, 8, 7, 3, 8, weFence, weFence,
                false);
    placeBlock(region, piece, fence.with("east", "true").with("south", "true"),
               0, 3, 8, chunkBounds);
    placeBlock(region, piece, fence.with("west", "true").with("south", "true"),
               8, 3, 8, chunkBounds);
    generateBox(region, piece, chunkBounds, 0, 3, 6, 0, 3, 7, nsFence, nsFence,
                false);
    generateBox(region, piece, chunkBounds, 8, 3, 6, 8, 3, 7, nsFence, nsFence,
                false);
    generateBox(region, piece, chunkBounds, 0, 3, 4, 0, 5, 5, nb, nb, false);
    generateBox(region, piece, chunkBounds, 8, 3, 4, 8, 5, 5, nb, nb, false);
    generateBox(region, piece, chunkBounds, 1, 3, 5, 2, 5, 5, nb, nb, false);
    generateBox(region, piece, chunkBounds, 6, 3, 5, 7, 5, 5, nb, nb, false);
    generateBox(region, piece, chunkBounds, 1, 4, 5, 1, 5, 5, weFence, weFence,
                false);
    generateBox(region, piece, chunkBounds, 7, 4, 5, 7, 5, 5, weFence, weFence,
                false);

    for (int z = 0; z <= 5; ++z) {
      for (int x = 0; x <= 8; ++x) {
        fillColumnDown(region, piece, nb, x, -1, z, chunkBounds);
      }
    }
    break;
  }

  case ProceduralPieceType::FortressCastleEntrance: {
    generateBox(region, piece, chunkBounds, 0, 3, 0, 12, 4, 12, nb, nb, false);
    generateBox(region, piece, chunkBounds, 0, 5, 0, 12, 13, 12, air, air,
                false);
    generateBox(region, piece, chunkBounds, 0, 5, 0, 1, 12, 12, nb, nb, false);
    generateBox(region, piece, chunkBounds, 11, 5, 0, 12, 12, 12, nb, nb,
                false);
    generateBox(region, piece, chunkBounds, 2, 5, 11, 4, 12, 12, nb, nb, false);
    generateBox(region, piece, chunkBounds, 8, 5, 11, 10, 12, 12, nb, nb,
                false);
    generateBox(region, piece, chunkBounds, 5, 9, 11, 7, 12, 12, nb, nb, false);
    generateBox(region, piece, chunkBounds, 2, 5, 0, 4, 12, 1, nb, nb, false);
    generateBox(region, piece, chunkBounds, 8, 5, 0, 10, 12, 1, nb, nb, false);
    generateBox(region, piece, chunkBounds, 5, 9, 0, 7, 12, 1, nb, nb, false);
    generateBox(region, piece, chunkBounds, 2, 11, 2, 10, 12, 10, nb, nb,
                false);
    generateBox(region, piece, chunkBounds, 5, 8, 0, 7, 8, 0, fence, fence,
                false);

    for (int i = 1; i <= 11; i += 2) {
      generateBox(region, piece, chunkBounds, i, 10, 0, i, 11, 0, weFence,
                  weFence, false);
      generateBox(region, piece, chunkBounds, i, 10, 12, i, 11, 12, weFence,
                  weFence, false);
      generateBox(region, piece, chunkBounds, 0, 10, i, 0, 11, i, nsFence,
                  nsFence, false);
      generateBox(region, piece, chunkBounds, 12, 10, i, 12, 11, i, nsFence,
                  nsFence, false);
      placeBlock(region, piece, nb, i, 13, 0, chunkBounds);
      placeBlock(region, piece, nb, i, 13, 12, chunkBounds);
      placeBlock(region, piece, nb, 0, 13, i, chunkBounds);
      placeBlock(region, piece, nb, 12, 13, i, chunkBounds);
      if (i != 11) {
        placeBlock(region, piece, weFence, i + 1, 13, 0, chunkBounds);
        placeBlock(region, piece, weFence, i + 1, 13, 12, chunkBounds);
        placeBlock(region, piece, nsFence, 0, 13, i + 1, chunkBounds);
        placeBlock(region, piece, nsFence, 12, 13, i + 1, chunkBounds);
      }
    }

    placeBlock(region, piece, fence.with("north", "true").with("east", "true"),
               0, 13, 0, chunkBounds);
    placeBlock(region, piece, fence.with("south", "true").with("east", "true"),
               0, 13, 12, chunkBounds);
    placeBlock(region, piece, fence.with("south", "true").with("west", "true"),
               12, 13, 12, chunkBounds);
    placeBlock(region, piece, fence.with("north", "true").with("west", "true"),
               12, 13, 0, chunkBounds);

    for (int z = 3; z <= 9; z += 2) {
      generateBox(region, piece, chunkBounds, 1, 7, z, 1, 8, z, nswFence,
                  nswFence, false);
      generateBox(region, piece, chunkBounds, 11, 7, z, 11, 8, z, nseFence,
                  nseFence, false);
    }

    generateBox(region, piece, chunkBounds, 4, 2, 0, 8, 2, 12, nb, nb, false);
    generateBox(region, piece, chunkBounds, 0, 2, 4, 12, 2, 8, nb, nb, false);
    generateBox(region, piece, chunkBounds, 4, 0, 0, 8, 1, 3, nb, nb, false);
    generateBox(region, piece, chunkBounds, 4, 0, 9, 8, 1, 12, nb, nb, false);
    generateBox(region, piece, chunkBounds, 0, 0, 4, 3, 1, 8, nb, nb, false);
    generateBox(region, piece, chunkBounds, 9, 0, 4, 12, 1, 8, nb, nb, false);

    for (int x = 4; x <= 8; ++x) {
      for (int z = 0; z <= 2; ++z) {
        fillColumnDown(region, piece, nb, x, -1, z, chunkBounds);
        fillColumnDown(region, piece, nb, x, -1, 12 - z, chunkBounds);
      }
    }
    for (int x = 0; x <= 2; ++x) {
      for (int z = 4; z <= 8; ++z) {
        fillColumnDown(region, piece, nb, x, -1, z, chunkBounds);
        fillColumnDown(region, piece, nb, 12 - x, -1, z, chunkBounds);
      }
    }

    generateBox(region, piece, chunkBounds, 5, 5, 5, 7, 5, 7, nb, nb, false);
    generateBox(region, piece, chunkBounds, 6, 1, 6, 6, 4, 6, air, air, false);
    placeBlock(region, piece, nb, 6, 0, 6, chunkBounds);
    placeBlockWithFluidTick(region, piece, Blocks::LAVA.defaultState(), 6, 5, 6,
                            chunkBounds);
    break;
  }

  case ProceduralPieceType::FortressCastleSmallCorridorCrossing: {
    generateBox(region, piece, chunkBounds, 0, 0, 0, 4, 1, 4, nb, nb, false);
    generateBox(region, piece, chunkBounds, 0, 2, 0, 4, 5, 4, air, air, false);
    generateBox(region, piece, chunkBounds, 0, 2, 0, 0, 5, 0, nb, nb, false);
    generateBox(region, piece, chunkBounds, 4, 2, 0, 4, 5, 0, nb, nb, false);
    generateBox(region, piece, chunkBounds, 0, 2, 4, 0, 5, 4, nb, nb, false);
    generateBox(region, piece, chunkBounds, 4, 2, 4, 4, 5, 4, nb, nb, false);
    generateBox(region, piece, chunkBounds, 0, 6, 0, 4, 6, 4, nb, nb, false);
    for (int x = 0; x <= 4; ++x) {
      for (int z = 0; z <= 4; ++z) {
        fillColumnDown(region, piece, nb, x, -1, z, chunkBounds);
      }
    }
    break;
  }

  case ProceduralPieceType::FortressCastleSmallCorridorLeftTurn: {
    generateBox(region, piece, chunkBounds, 0, 0, 0, 4, 1, 4, nb, nb, false);
    generateBox(region, piece, chunkBounds, 0, 2, 0, 4, 5, 4, air, air, false);
    generateBox(region, piece, chunkBounds, 4, 2, 0, 4, 5, 4, nb, nb, false);
    generateBox(region, piece, chunkBounds, 4, 3, 1, 4, 4, 1, nsFence, nsFence,
                false);
    generateBox(region, piece, chunkBounds, 4, 3, 3, 4, 4, 3, nsFence, nsFence,
                false);
    generateBox(region, piece, chunkBounds, 0, 2, 0, 0, 5, 0, nb, nb, false);
    generateBox(region, piece, chunkBounds, 0, 2, 4, 3, 5, 4, nb, nb, false);
    generateBox(region, piece, chunkBounds, 1, 3, 4, 1, 4, 4, weFence, weFence,
                false);
    generateBox(region, piece, chunkBounds, 3, 3, 4, 3, 4, 4, weFence, weFence,
                false);
    if ((piece.flags & kFlagNeedingChest) != 0u) {
      const Pos chestPos = getWorldPos(piece, 3, 2, 3);
      if (chunkBounds.isInside(chestPos.x, chestPos.y, chestPos.z)) {
        (void)createChest(region, piece, chunkBounds, rng, 3, 2, 3,
                          "minecraft:chests/nether_bridge");
      }
    }
    generateBox(region, piece, chunkBounds, 0, 6, 0, 4, 6, 4, nb, nb, false);
    for (int x = 0; x <= 4; ++x) {
      for (int z = 0; z <= 4; ++z) {
        fillColumnDown(region, piece, nb, x, -1, z, chunkBounds);
      }
    }
    break;
  }

  case ProceduralPieceType::FortressCastleSmallCorridor: {
    generateBox(region, piece, chunkBounds, 0, 0, 0, 4, 1, 4, nb, nb, false);
    generateBox(region, piece, chunkBounds, 0, 2, 0, 4, 5, 4, air, air, false);
    generateBox(region, piece, chunkBounds, 0, 2, 0, 0, 5, 4, nb, nb, false);
    generateBox(region, piece, chunkBounds, 4, 2, 0, 4, 5, 4, nb, nb, false);
    generateBox(region, piece, chunkBounds, 0, 3, 1, 0, 4, 1, nsFence, nsFence,
                false);
    generateBox(region, piece, chunkBounds, 0, 3, 3, 0, 4, 3, nsFence, nsFence,
                false);
    generateBox(region, piece, chunkBounds, 4, 3, 1, 4, 4, 1, nsFence, nsFence,
                false);
    generateBox(region, piece, chunkBounds, 4, 3, 3, 4, 4, 3, nsFence, nsFence,
                false);
    generateBox(region, piece, chunkBounds, 0, 6, 0, 4, 6, 4, nb, nb, false);
    for (int x = 0; x <= 4; ++x) {
      for (int z = 0; z <= 4; ++z) {
        fillColumnDown(region, piece, nb, x, -1, z, chunkBounds);
      }
    }
    break;
  }

  case ProceduralPieceType::FortressCastleSmallCorridorRightTurn: {
    generateBox(region, piece, chunkBounds, 0, 0, 0, 4, 1, 4, nb, nb, false);
    generateBox(region, piece, chunkBounds, 0, 2, 0, 4, 5, 4, air, air, false);
    generateBox(region, piece, chunkBounds, 0, 2, 0, 0, 5, 4, nb, nb, false);
    generateBox(region, piece, chunkBounds, 0, 3, 1, 0, 4, 1, nsFence, nsFence,
                false);
    generateBox(region, piece, chunkBounds, 0, 3, 3, 0, 4, 3, nsFence, nsFence,
                false);
    generateBox(region, piece, chunkBounds, 4, 2, 0, 4, 5, 0, nb, nb, false);
    generateBox(region, piece, chunkBounds, 1, 2, 4, 4, 5, 4, nb, nb, false);
    generateBox(region, piece, chunkBounds, 1, 3, 4, 1, 4, 4, weFence, weFence,
                false);
    generateBox(region, piece, chunkBounds, 3, 3, 4, 3, 4, 4, weFence, weFence,
                false);
    if ((piece.flags & kFlagNeedingChest) != 0u) {
      const Pos chestPos = getWorldPos(piece, 1, 2, 3);
      if (chunkBounds.isInside(chestPos.x, chestPos.y, chestPos.z)) {
        (void)createChest(region, piece, chunkBounds, rng, 1, 2, 3,
                          "minecraft:chests/nether_bridge");
      }
    }
    generateBox(region, piece, chunkBounds, 0, 6, 0, 4, 6, 4, nb, nb, false);
    for (int x = 0; x <= 4; ++x) {
      for (int z = 0; z <= 4; ++z) {
        fillColumnDown(region, piece, nb, x, -1, z, chunkBounds);
      }
    }
    break;
  }

  case ProceduralPieceType::FortressCastleStalkRoom: {
    generateBox(region, piece, chunkBounds, 0, 3, 0, 12, 4, 12, nb, nb, false);
    generateBox(region, piece, chunkBounds, 0, 5, 0, 12, 13, 12, air, air,
                false);
    generateBox(region, piece, chunkBounds, 0, 5, 0, 1, 12, 12, nb, nb, false);
    generateBox(region, piece, chunkBounds, 11, 5, 0, 12, 12, 12, nb, nb,
                false);
    generateBox(region, piece, chunkBounds, 2, 5, 11, 4, 12, 12, nb, nb, false);
    generateBox(region, piece, chunkBounds, 8, 5, 11, 10, 12, 12, nb, nb,
                false);
    generateBox(region, piece, chunkBounds, 5, 9, 11, 7, 12, 12, nb, nb, false);
    generateBox(region, piece, chunkBounds, 2, 5, 0, 4, 12, 1, nb, nb, false);
    generateBox(region, piece, chunkBounds, 8, 5, 0, 10, 12, 1, nb, nb, false);
    generateBox(region, piece, chunkBounds, 5, 9, 0, 7, 12, 1, nb, nb, false);
    generateBox(region, piece, chunkBounds, 2, 11, 2, 10, 12, 10, nb, nb,
                false);

    for (int i = 1; i <= 11; i += 2) {
      generateBox(region, piece, chunkBounds, i, 10, 0, i, 11, 0, weFence,
                  weFence, false);
      generateBox(region, piece, chunkBounds, i, 10, 12, i, 11, 12, weFence,
                  weFence, false);
      generateBox(region, piece, chunkBounds, 0, 10, i, 0, 11, i, nsFence,
                  nsFence, false);
      generateBox(region, piece, chunkBounds, 12, 10, i, 12, 11, i, nsFence,
                  nsFence, false);
      placeBlock(region, piece, nb, i, 13, 0, chunkBounds);
      placeBlock(region, piece, nb, i, 13, 12, chunkBounds);
      placeBlock(region, piece, nb, 0, 13, i, chunkBounds);
      placeBlock(region, piece, nb, 12, 13, i, chunkBounds);
      if (i != 11) {
        placeBlock(region, piece, weFence, i + 1, 13, 0, chunkBounds);
        placeBlock(region, piece, weFence, i + 1, 13, 12, chunkBounds);
        placeBlock(region, piece, nsFence, 0, 13, i + 1, chunkBounds);
        placeBlock(region, piece, nsFence, 12, 13, i + 1, chunkBounds);
      }
    }

    placeBlock(region, piece, fence.with("north", "true").with("east", "true"),
               0, 13, 0, chunkBounds);
    placeBlock(region, piece, fence.with("south", "true").with("east", "true"),
               0, 13, 12, chunkBounds);
    placeBlock(region, piece, fence.with("south", "true").with("west", "true"),
               12, 13, 12, chunkBounds);
    placeBlock(region, piece, fence.with("north", "true").with("west", "true"),
               12, 13, 0, chunkBounds);

    for (int z = 3; z <= 9; z += 2) {
      generateBox(region, piece, chunkBounds, 1, 7, z, 1, 8, z, nswFence,
                  nswFence, false);
      generateBox(region, piece, chunkBounds, 11, 7, z, 11, 8, z, nseFence,
                  nseFence, false);
    }

    const BlockState stairs =
        Blocks::NETHER_BRICK_STAIRS.defaultState().with("facing", "north");
    for (int ix = 0; ix <= 6; ++ix) {
      const int z = ix + 4;
      for (int x = 5; x <= 7; ++x) {
        placeBlock(region, piece, stairs, x, 5 + ix, z, chunkBounds);
      }
      if (z >= 5 && z <= 8) {
        generateBox(region, piece, chunkBounds, 5, 5, z, 7, ix + 4, z, nb, nb,
                    false);
      } else if (z >= 9 && z <= 10) {
        generateBox(region, piece, chunkBounds, 5, 8, z, 7, ix + 4, z, nb, nb,
                    false);
      }
      if (ix >= 1) {
        generateBox(region, piece, chunkBounds, 5, 6 + ix, z, 7, 9 + ix, z, air,
                    air, false);
      }
    }

    for (int x = 5; x <= 7; ++x) {
      placeBlock(region, piece, stairs, x, 12, 11, chunkBounds);
    }

    generateBox(region, piece, chunkBounds, 5, 6, 7, 5, 7, 7, nseFence,
                nseFence, false);
    generateBox(region, piece, chunkBounds, 7, 6, 7, 7, 7, 7, nswFence,
                nswFence, false);
    generateBox(region, piece, chunkBounds, 5, 13, 12, 7, 13, 12, air, air,
                false);
    generateBox(region, piece, chunkBounds, 2, 5, 2, 3, 5, 3, nb, nb, false);
    generateBox(region, piece, chunkBounds, 2, 5, 9, 3, 5, 10, nb, nb, false);
    generateBox(region, piece, chunkBounds, 2, 5, 4, 2, 5, 8, nb, nb, false);
    generateBox(region, piece, chunkBounds, 9, 5, 2, 10, 5, 3, nb, nb, false);
    generateBox(region, piece, chunkBounds, 9, 5, 9, 10, 5, 10, nb, nb, false);
    generateBox(region, piece, chunkBounds, 10, 5, 4, 10, 5, 8, nb, nb, false);

    const BlockState eastStairs = stairs.with("facing", "east");
    const BlockState westStairs = stairs.with("facing", "west");
    placeBlock(region, piece, westStairs, 4, 5, 2, chunkBounds);
    placeBlock(region, piece, westStairs, 4, 5, 3, chunkBounds);
    placeBlock(region, piece, westStairs, 4, 5, 9, chunkBounds);
    placeBlock(region, piece, westStairs, 4, 5, 10, chunkBounds);
    placeBlock(region, piece, eastStairs, 8, 5, 2, chunkBounds);
    placeBlock(region, piece, eastStairs, 8, 5, 3, chunkBounds);
    placeBlock(region, piece, eastStairs, 8, 5, 9, chunkBounds);
    placeBlock(region, piece, eastStairs, 8, 5, 10, chunkBounds);

    const BlockState soulSand = Blocks::SOUL_SAND.defaultState();
    const BlockState netherWart = Blocks::NETHER_WART.defaultState();
    generateBox(region, piece, chunkBounds, 3, 4, 4, 4, 4, 8, soulSand,
                soulSand, false);
    generateBox(region, piece, chunkBounds, 8, 4, 4, 9, 4, 8, soulSand,
                soulSand, false);
    generateBox(region, piece, chunkBounds, 3, 5, 4, 4, 5, 8, netherWart,
                netherWart, false);
    generateBox(region, piece, chunkBounds, 8, 5, 4, 9, 5, 8, netherWart,
                netherWart, false);

    generateBox(region, piece, chunkBounds, 4, 2, 0, 8, 2, 12, nb, nb, false);
    generateBox(region, piece, chunkBounds, 0, 2, 4, 12, 2, 8, nb, nb, false);
    generateBox(region, piece, chunkBounds, 4, 0, 0, 8, 1, 3, nb, nb, false);
    generateBox(region, piece, chunkBounds, 4, 0, 9, 8, 1, 12, nb, nb, false);
    generateBox(region, piece, chunkBounds, 0, 0, 4, 3, 1, 8, nb, nb, false);
    generateBox(region, piece, chunkBounds, 9, 0, 4, 12, 1, 8, nb, nb, false);

    for (int x = 4; x <= 8; ++x) {
      for (int z = 0; z <= 2; ++z) {
        fillColumnDown(region, piece, nb, x, -1, z, chunkBounds);
        fillColumnDown(region, piece, nb, x, -1, 12 - z, chunkBounds);
      }
    }
    for (int x = 0; x <= 2; ++x) {
      for (int z = 4; z <= 8; ++z) {
        fillColumnDown(region, piece, nb, x, -1, z, chunkBounds);
        fillColumnDown(region, piece, nb, 12 - x, -1, z, chunkBounds);
      }
    }
    break;
  }

  case ProceduralPieceType::FortressMonsterThrone: {
    generateBox(region, piece, chunkBounds, 0, 2, 0, 6, 7, 7, air, air, false);
    generateBox(region, piece, chunkBounds, 1, 0, 0, 5, 1, 7, nb, nb, false);
    generateBox(region, piece, chunkBounds, 1, 2, 1, 5, 2, 7, nb, nb, false);
    generateBox(region, piece, chunkBounds, 1, 3, 2, 5, 3, 7, nb, nb, false);
    generateBox(region, piece, chunkBounds, 1, 4, 3, 5, 4, 7, nb, nb, false);
    generateBox(region, piece, chunkBounds, 1, 2, 0, 1, 4, 2, nb, nb, false);
    generateBox(region, piece, chunkBounds, 5, 2, 0, 5, 4, 2, nb, nb, false);
    generateBox(region, piece, chunkBounds, 1, 5, 2, 1, 5, 3, nb, nb, false);
    generateBox(region, piece, chunkBounds, 5, 5, 2, 5, 5, 3, nb, nb, false);
    generateBox(region, piece, chunkBounds, 0, 5, 3, 0, 5, 8, nb, nb, false);
    generateBox(region, piece, chunkBounds, 6, 5, 3, 6, 5, 8, nb, nb, false);
    generateBox(region, piece, chunkBounds, 1, 5, 8, 5, 5, 8, nb, nb, false);

    placeBlock(region, piece, fence.with("west", "true"), 1, 6, 3, chunkBounds);
    placeBlock(region, piece, fence.with("east", "true"), 5, 6, 3, chunkBounds);
    placeBlock(region, piece, fence.with("east", "true").with("north", "true"),
               0, 6, 3, chunkBounds);
    placeBlock(region, piece, fence.with("west", "true").with("north", "true"),
               6, 6, 3, chunkBounds);
    generateBox(region, piece, chunkBounds, 0, 6, 4, 0, 6, 7, nsFence, nsFence,
                false);
    generateBox(region, piece, chunkBounds, 6, 6, 4, 6, 6, 7, nsFence, nsFence,
                false);
    placeBlock(region, piece, fence.with("east", "true").with("south", "true"),
               0, 6, 8, chunkBounds);
    placeBlock(region, piece, fence.with("west", "true").with("south", "true"),
               6, 6, 8, chunkBounds);
    generateBox(region, piece, chunkBounds, 1, 6, 8, 5, 6, 8, weFence, weFence,
                false);
    placeBlock(region, piece, fence.with("east", "true"), 1, 7, 8, chunkBounds);
    generateBox(region, piece, chunkBounds, 2, 7, 8, 4, 7, 8, weFence, weFence,
                false);
    placeBlock(region, piece, fence.with("west", "true"), 5, 7, 8, chunkBounds);
    placeBlock(region, piece, fence.with("east", "true"), 2, 8, 8, chunkBounds);
    placeBlock(region, piece, weFence, 3, 8, 8, chunkBounds);
    placeBlock(region, piece, fence.with("west", "true"), 4, 8, 8, chunkBounds);

    placeMobSpawner(region, piece, chunkBounds, 3, 5, 5, "minecraft:blaze");

    for (int x = 0; x <= 6; ++x) {
      for (int z = 0; z <= 6; ++z) {
        fillColumnDown(region, piece, nb, x, -1, z, chunkBounds);
      }
    }
    break;
  }

  case ProceduralPieceType::FortressRoomCrossing: {
    generateBox(region, piece, chunkBounds, 0, 0, 0, 6, 1, 6, nb, nb, false);
    generateBox(region, piece, chunkBounds, 0, 2, 0, 6, 7, 6, air, air, false);
    generateBox(region, piece, chunkBounds, 0, 2, 0, 1, 6, 0, nb, nb, false);
    generateBox(region, piece, chunkBounds, 0, 2, 6, 1, 6, 6, nb, nb, false);
    generateBox(region, piece, chunkBounds, 5, 2, 0, 6, 6, 0, nb, nb, false);
    generateBox(region, piece, chunkBounds, 5, 2, 6, 6, 6, 6, nb, nb, false);
    generateBox(region, piece, chunkBounds, 0, 2, 0, 0, 6, 1, nb, nb, false);
    generateBox(region, piece, chunkBounds, 0, 2, 5, 0, 6, 6, nb, nb, false);
    generateBox(region, piece, chunkBounds, 6, 2, 0, 6, 6, 1, nb, nb, false);
    generateBox(region, piece, chunkBounds, 6, 2, 5, 6, 6, 6, nb, nb, false);
    generateBox(region, piece, chunkBounds, 2, 6, 0, 4, 6, 0, nb, nb, false);
    generateBox(region, piece, chunkBounds, 2, 5, 0, 4, 5, 0, weFence, weFence,
                false);
    generateBox(region, piece, chunkBounds, 2, 6, 6, 4, 6, 6, nb, nb, false);
    generateBox(region, piece, chunkBounds, 2, 5, 6, 4, 5, 6, weFence, weFence,
                false);
    generateBox(region, piece, chunkBounds, 0, 6, 2, 0, 6, 4, nb, nb, false);
    generateBox(region, piece, chunkBounds, 0, 5, 2, 0, 5, 4, nsFence, nsFence,
                false);
    generateBox(region, piece, chunkBounds, 6, 6, 2, 6, 6, 4, nb, nb, false);
    generateBox(region, piece, chunkBounds, 6, 5, 2, 6, 5, 4, nsFence, nsFence,
                false);
    for (int x = 0; x <= 6; ++x) {
      for (int z = 0; z <= 6; ++z) {
        fillColumnDown(region, piece, nb, x, -1, z, chunkBounds);
      }
    }
    break;
  }

  case ProceduralPieceType::FortressStairsRoom: {
    generateBox(region, piece, chunkBounds, 0, 0, 0, 6, 1, 6, nb, nb, false);
    generateBox(region, piece, chunkBounds, 0, 2, 0, 6, 10, 6, air, air, false);
    generateBox(region, piece, chunkBounds, 0, 2, 0, 1, 8, 0, nb, nb, false);
    generateBox(region, piece, chunkBounds, 5, 2, 0, 6, 8, 0, nb, nb, false);
    generateBox(region, piece, chunkBounds, 0, 2, 1, 0, 8, 6, nb, nb, false);
    generateBox(region, piece, chunkBounds, 6, 2, 1, 6, 8, 6, nb, nb, false);
    generateBox(region, piece, chunkBounds, 1, 2, 6, 5, 8, 6, nb, nb, false);
    generateBox(region, piece, chunkBounds, 0, 3, 2, 0, 5, 4, nsFence, nsFence,
                false);
    generateBox(region, piece, chunkBounds, 6, 3, 2, 6, 5, 2, nsFence, nsFence,
                false);
    generateBox(region, piece, chunkBounds, 6, 3, 4, 6, 5, 4, nsFence, nsFence,
                false);
    placeBlock(region, piece, nb, 5, 2, 5, chunkBounds);
    generateBox(region, piece, chunkBounds, 4, 2, 5, 4, 3, 5, nb, nb, false);
    generateBox(region, piece, chunkBounds, 3, 2, 5, 3, 4, 5, nb, nb, false);
    generateBox(region, piece, chunkBounds, 2, 2, 5, 2, 5, 5, nb, nb, false);
    generateBox(region, piece, chunkBounds, 1, 2, 5, 1, 6, 5, nb, nb, false);
    generateBox(region, piece, chunkBounds, 1, 7, 1, 5, 7, 4, nb, nb, false);
    generateBox(region, piece, chunkBounds, 6, 8, 2, 6, 8, 4, air, air, false);
    generateBox(region, piece, chunkBounds, 2, 6, 0, 4, 8, 0, nb, nb, false);
    generateBox(region, piece, chunkBounds, 2, 5, 0, 4, 5, 0, weFence, weFence,
                false);
    for (int x = 0; x <= 6; ++x) {
      for (int z = 0; z <= 6; ++z) {
        fillColumnDown(region, piece, nb, x, -1, z, chunkBounds);
      }
    }
    break;
  }

  default:
    break;
  }
}

} // namespace fortress

// ===========================================================================
// 3. Stronghold（对齐 StrongholdStructure.java + StrongholdPieces.java）
// ===========================================================================

namespace stronghold {

constexpr int kMaxDepth = 50;
constexpr int kLowestY = 10;
constexpr int kMagicStartY = 64;

enum SmallDoorType : int {
  kDoorOpening = 0,
  kDoorWood = 1,
  kDoorGrates = 2,
  kDoorIron = 3,
};

// Piece flags
constexpr std::uint32_t kFlagSource = 1u << 0;       // StairsDown / Start
constexpr std::uint32_t kFlagLeftChild = 1u << 0;    // Straight
constexpr std::uint32_t kFlagRightChild = 1u << 1;   // Straight
constexpr std::uint32_t kFlagLeftLow = 1u << 0;      // FiveCrossing
constexpr std::uint32_t kFlagLeftHigh = 1u << 1;     // FiveCrossing
constexpr std::uint32_t kFlagRightLow = 1u << 2;     // FiveCrossing
constexpr std::uint32_t kFlagRightHigh = 1u << 3;    // FiveCrossing
constexpr std::uint32_t kFlagTallLibrary = 1u << 0;  // Library

struct PieceWeight {
  ProceduralPieceType type;
  int weight;
  int placeCount;
  int maxPlaceCount;
  int minDepthExclusive; // 0 = no depth limit; 4 => depth > 4; 5 => depth > 5

  bool doPlace(int depth) const noexcept {
    if (minDepthExclusive > 0 && depth <= minDepthExclusive)
      return false;
    return maxPlaceCount == 0 || placeCount < maxPlaceCount;
  }
  bool isValid() const noexcept {
    return maxPlaceCount == 0 || placeCount < maxPlaceCount;
  }
};

bool isOkBox(const BoundingBox &box) noexcept { return box.minY > kLowestY; }

int randomSmallDoor(RandomSource &rng) {
  switch (rng.nextInt(5)) {
  case 2:
    return kDoorWood;
  case 3:
    return kDoorGrates;
  case 4:
    return kDoorIron;
  default:
    return kDoorOpening;
  }
}

BlockState smoothStoneSelector(RandomSource &rng, int, int, int, bool isEdge) {
  if (!isEdge)
    return Blocks::CAVE_AIR.defaultState();
  const float selection = rng.nextFloat();
  if (selection < 0.2f)
    return Blocks::CRACKED_STONE_BRICKS.defaultState();
  if (selection < 0.5f)
    return Blocks::MOSSY_STONE_BRICKS.defaultState();
  if (selection < 0.55f)
    return Blocks::INFESTED_STONE_BRICKS.defaultState();
  return Blocks::STONE_BRICKS.defaultState();
}

void generateSmallDoor(WorldGenRegion &region, const StructurePiece &p,
                       const BoundingBox &chunkBounds, int doorType, int footX,
                       int footY, int footZ) {
  const BlockState caveAir = Blocks::CAVE_AIR.defaultState();
  const BlockState sb = Blocks::STONE_BRICKS.defaultState();
  switch (doorType) {
  case kDoorOpening:
    generateBox(region, p, chunkBounds, footX, footY, footZ, footX + 2,
                footY + 2, footZ, caveAir, caveAir, false);
    break;
  case kDoorWood:
    placeBlock(region, p, sb, footX, footY, footZ, chunkBounds);
    placeBlock(region, p, sb, footX, footY + 1, footZ, chunkBounds);
    placeBlock(region, p, sb, footX, footY + 2, footZ, chunkBounds);
    placeBlock(region, p, sb, footX + 1, footY + 2, footZ, chunkBounds);
    placeBlock(region, p, sb, footX + 2, footY + 2, footZ, chunkBounds);
    placeBlock(region, p, sb, footX + 2, footY + 1, footZ, chunkBounds);
    placeBlock(region, p, sb, footX + 2, footY, footZ, chunkBounds);
    placeBlock(region, p, Blocks::OAK_DOOR.defaultState(), footX + 1, footY,
               footZ, chunkBounds);
    placeBlock(region, p, Blocks::OAK_DOOR.defaultState().with("half", "upper"),
               footX + 1, footY + 1, footZ, chunkBounds);
    break;
  case kDoorGrates: {
    const BlockState bars = Blocks::IRON_BARS.defaultState();
    const BlockState wBars = bars.with("west", "true");
    const BlockState eBars = bars.with("east", "true");
    const BlockState ewBars = bars.with("east", "true").with("west", "true");
    placeBlock(region, p, caveAir, footX + 1, footY, footZ, chunkBounds);
    placeBlock(region, p, caveAir, footX + 1, footY + 1, footZ, chunkBounds);
    placeBlock(region, p, wBars, footX, footY, footZ, chunkBounds);
    placeBlock(region, p, wBars, footX, footY + 1, footZ, chunkBounds);
    placeBlock(region, p, ewBars, footX, footY + 2, footZ, chunkBounds);
    placeBlock(region, p, ewBars, footX + 1, footY + 2, footZ, chunkBounds);
    placeBlock(region, p, ewBars, footX + 2, footY + 2, footZ, chunkBounds);
    placeBlock(region, p, eBars, footX + 2, footY + 1, footZ, chunkBounds);
    placeBlock(region, p, eBars, footX + 2, footY, footZ, chunkBounds);
    break;
  }
  case kDoorIron:
    placeBlock(region, p, sb, footX, footY, footZ, chunkBounds);
    placeBlock(region, p, sb, footX, footY + 1, footZ, chunkBounds);
    placeBlock(region, p, sb, footX, footY + 2, footZ, chunkBounds);
    placeBlock(region, p, sb, footX + 1, footY + 2, footZ, chunkBounds);
    placeBlock(region, p, sb, footX + 2, footY + 2, footZ, chunkBounds);
    placeBlock(region, p, sb, footX + 2, footY + 1, footZ, chunkBounds);
    placeBlock(region, p, sb, footX + 2, footY, footZ, chunkBounds);
    placeBlock(region, p, Blocks::IRON_DOOR.defaultState(), footX + 1, footY,
               footZ, chunkBounds);
    placeBlock(region, p,
               Blocks::IRON_DOOR.defaultState().with("half", "upper"),
               footX + 1, footY + 1, footZ, chunkBounds);
    placeBlock(region, p,
               Blocks::STONE_BUTTON.defaultState().with("facing", "north"),
               footX + 2, footY + 1, footZ + 1, chunkBounds);
    placeBlock(region, p,
               Blocks::STONE_BUTTON.defaultState().with("facing", "south"),
               footX + 2, footY + 1, footZ - 1, chunkBounds);
    break;
  default:
    break;
  }
}

std::optional<BoundingBox>
findFillerCorridorBox(const std::vector<StructurePiece> &pieces, int footX,
                      int footY, int footZ, Direction dir) {
  BoundingBox box =
      BoundingBox::orientBox(footX, footY, footZ, -1, -1, 0, 5, 5, 4, dir);
  const StructurePiece *collision = findCollisionPiece(pieces, box);
  if (collision == nullptr)
    return std::nullopt;
  if (collision->boundingBox.minY == box.minY) {
    for (int depth = 2; depth >= 1; --depth) {
      box = BoundingBox::orientBox(footX, footY, footZ, -1, -1, 0, 5, 5, depth,
                                   dir);
      if (!collision->boundingBox.intersects(box)) {
        return BoundingBox::orientBox(footX, footY, footZ, -1, -1, 0, 5, 5,
                                      depth + 1, dir);
      }
    }
  }
  return std::nullopt;
}

std::optional<StructurePiece>
createPieceByType(ProceduralPieceType type,
                  const std::vector<StructurePiece> &pieces, RandomSource &rng,
                  int footX, int footY, int footZ, Direction dir,
                  int genDepth) {
  if (type == ProceduralPieceType::StrongholdLibrary) {
    BoundingBox box = BoundingBox::orientBox(footX, footY, footZ, -4, -1, 0, 14,
                                             11, 15, dir);
    if (!isOkBox(box) || findCollisionPiece(pieces, box) != nullptr) {
      box = BoundingBox::orientBox(footX, footY, footZ, -4, -1, 0, 14, 6, 15,
                                   dir);
      if (!isOkBox(box) || findCollisionPiece(pieces, box) != nullptr) {
        return std::nullopt;
      }
    }
    StructurePiece p = makeDungeonPiece(type, box, dir, genDepth);
    p.variant = randomSmallDoor(rng);
    if (box.ySpan() > 6)
      p.flags |= kFlagTallLibrary;
    return p;
  }

  BoundingBox box{};
  switch (type) {
  case ProceduralPieceType::StrongholdStraight:
  case ProceduralPieceType::StrongholdChestCorridor:
    box = BoundingBox::orientBox(footX, footY, footZ, -1, -1, 0, 5, 5, 7, dir);
    break;
  case ProceduralPieceType::StrongholdPrisonHall:
    box = BoundingBox::orientBox(footX, footY, footZ, -1, -1, 0, 9, 5, 11, dir);
    break;
  case ProceduralPieceType::StrongholdLeftTurn:
  case ProceduralPieceType::StrongholdRightTurn:
    box = BoundingBox::orientBox(footX, footY, footZ, -1, -1, 0, 5, 5, 5, dir);
    break;
  case ProceduralPieceType::StrongholdRoomCrossing:
    box =
        BoundingBox::orientBox(footX, footY, footZ, -4, -1, 0, 11, 7, 11, dir);
    break;
  case ProceduralPieceType::StrongholdStraightStairsDown:
    box = BoundingBox::orientBox(footX, footY, footZ, -1, -7, 0, 5, 11, 8, dir);
    break;
  case ProceduralPieceType::StrongholdStairsDown:
    box = BoundingBox::orientBox(footX, footY, footZ, -1, -7, 0, 5, 11, 5, dir);
    break;
  case ProceduralPieceType::StrongholdFiveCrossing:
    box =
        BoundingBox::orientBox(footX, footY, footZ, -4, -3, 0, 10, 9, 11, dir);
    break;
  case ProceduralPieceType::StrongholdPortalRoom:
    box =
        BoundingBox::orientBox(footX, footY, footZ, -4, -1, 0, 11, 8, 16, dir);
    break;
  default:
    return std::nullopt;
  }

  if (!isOkBox(box) || findCollisionPiece(pieces, box) != nullptr)
    return std::nullopt;

  StructurePiece p = makeDungeonPiece(type, box, dir, genDepth);
  if (type != ProceduralPieceType::StrongholdPortalRoom) {
    p.variant = randomSmallDoor(rng);
  }

  if (type == ProceduralPieceType::StrongholdStraight) {
    if (rng.nextInt(2) == 0)
      p.flags |= kFlagLeftChild;
    if (rng.nextInt(2) == 0)
      p.flags |= kFlagRightChild;
  } else if (type == ProceduralPieceType::StrongholdFiveCrossing) {
    if (rng.nextBoolean())
      p.flags |= kFlagLeftLow;
    if (rng.nextBoolean())
      p.flags |= kFlagLeftHigh;
    if (rng.nextBoolean())
      p.flags |= kFlagRightLow;
    if (rng.nextInt(3) > 0)
      p.flags |= kFlagRightHigh;
  } else if (type == ProceduralPieceType::StrongholdRoomCrossing) {
    p.extraData.push_back(rng.nextInt(5));
  }
  return p;
}

struct GenContext {
  std::vector<StructurePiece> pieces;
  BoundingBox startBox{};
  std::vector<PieceWeight> currentPieces;
  ProceduralPieceType imposedPiece = ProceduralPieceType::None;
  ProceduralPieceType previousPiece = ProceduralPieceType::None;
  int totalWeight = 0;
  bool hasPortalRoom = false;
  std::vector<std::size_t> pendingChildren;

  void resetPieces() {
    pieces.clear();
    pendingChildren.clear();
    imposedPiece = ProceduralPieceType::None;
    previousPiece = ProceduralPieceType::None;
    totalWeight = 0;
    hasPortalRoom = false;
    currentPieces = {
        {ProceduralPieceType::StrongholdStraight, 40, 0, 0, 0},
        {ProceduralPieceType::StrongholdPrisonHall, 5, 0, 5, 0},
        {ProceduralPieceType::StrongholdLeftTurn, 20, 0, 0, 0},
        {ProceduralPieceType::StrongholdRightTurn, 20, 0, 0, 0},
        {ProceduralPieceType::StrongholdRoomCrossing, 10, 0, 6, 0},
        {ProceduralPieceType::StrongholdStraightStairsDown, 5, 0, 5, 0},
        {ProceduralPieceType::StrongholdStairsDown, 5, 0, 5, 0},
        {ProceduralPieceType::StrongholdFiveCrossing, 5, 0, 4, 0},
        {ProceduralPieceType::StrongholdChestCorridor, 5, 0, 4, 0},
        {ProceduralPieceType::StrongholdLibrary, 10, 0, 2, 4},
        {ProceduralPieceType::StrongholdPortalRoom, 20, 0, 1, 5},
    };
  }

  bool updatePieceWeight() noexcept {
    bool hasAny = false;
    totalWeight = 0;
    for (const PieceWeight &pw : currentPieces) {
      if (pw.maxPlaceCount > 0 && pw.placeCount < pw.maxPlaceCount)
        hasAny = true;
      totalWeight += pw.weight;
    }
    return hasAny;
  }

  std::optional<StructurePiece>
  generatePieceFromSmallDoor(RandomSource &rng, int footX, int footY, int footZ,
                             Direction dir, int depth) {
    if (!updatePieceWeight())
      return std::nullopt;

    if (imposedPiece != ProceduralPieceType::None) {
      const ProceduralPieceType target = imposedPiece;
      imposedPiece = ProceduralPieceType::None;
      if (auto created = createPieceByType(target, pieces, rng, footX, footY,
                                           footZ, dir, depth)) {
        return created;
      }
    }

    int numAttempts = 0;
    while (numAttempts < 5) {
      ++numAttempts;
      int weightSelection = rng.nextInt(totalWeight);

      for (std::size_t i = 0; i < currentPieces.size(); ++i) {
        PieceWeight &pw = currentPieces[i];
        weightSelection -= pw.weight;
        if (weightSelection < 0) {
          if (!pw.doPlace(depth) || pw.type == previousPiece) {
            break;
          }
          if (auto created = createPieceByType(pw.type, pieces, rng, footX,
                                               footY, footZ, dir, depth)) {
            ++pw.placeCount;
            previousPiece = pw.type;
            if (!pw.isValid()) {
              currentPieces.erase(currentPieces.begin() +
                                  static_cast<std::ptrdiff_t>(i));
            }
            return created;
          }
        }
      }
    }

    if (const auto box =
            findFillerCorridorBox(pieces, footX, footY, footZ, dir)) {
      if (box->minY > 1) {
        StructurePiece filler = makeDungeonPiece(
            ProceduralPieceType::StrongholdFillerCorridor, *box, dir, depth);
        filler.variant = (dir != Direction::North && dir != Direction::South)
                             ? box->xSpan()
                             : box->zSpan();
        return filler;
      }
    }
    return std::nullopt;
  }

  void generateAndAddPiece(RandomSource &rng, int footX, int footY, int footZ,
                           Direction dir, int depth) {
    if (depth > kMaxDepth)
      return;
    if (std::abs(footX - startBox.minX) > 112 ||
        std::abs(footZ - startBox.minZ) > 112) {
      return;
    }
    if (auto created = generatePieceFromSmallDoor(rng, footX, footY, footZ, dir,
                                                  depth + 1)) {
      const std::size_t idx = pieces.size();
      pieces.push_back(std::move(*created));
      pendingChildren.push_back(idx);
    }
  }

  void generateSmallDoorChildForward(const StructurePiece &src,
                                     RandomSource &rng, int xOff, int yOff) {
    const BoundingBox bb = src.boundingBox;
    const Direction dir = src.orientation;
    const int depth = src.genDepth;
    switch (dir) {
    case Direction::North:
      generateAndAddPiece(rng, bb.minX + xOff, bb.minY + yOff, bb.minZ - 1, dir,
                          depth);
      break;
    case Direction::South:
      generateAndAddPiece(rng, bb.minX + xOff, bb.minY + yOff, bb.maxZ + 1, dir,
                          depth);
      break;
    case Direction::West:
      generateAndAddPiece(rng, bb.minX - 1, bb.minY + yOff, bb.minZ + xOff, dir,
                          depth);
      break;
    case Direction::East:
      generateAndAddPiece(rng, bb.maxX + 1, bb.minY + yOff, bb.minZ + xOff, dir,
                          depth);
      break;
    default:
      break;
    }
  }

  void generateSmallDoorChildLeft(const StructurePiece &src, RandomSource &rng,
                                  int yOff, int zOff) {
    const BoundingBox bb = src.boundingBox;
    const Direction dir = src.orientation;
    const int depth = src.genDepth;
    switch (dir) {
    case Direction::North:
    case Direction::South:
      generateAndAddPiece(rng, bb.minX - 1, bb.minY + yOff, bb.minZ + zOff,
                          Direction::West, depth);
      break;
    case Direction::West:
    case Direction::East:
      generateAndAddPiece(rng, bb.minX + zOff, bb.minY + yOff, bb.minZ - 1,
                          Direction::North, depth);
      break;
    default:
      break;
    }
  }

  void generateSmallDoorChildRight(const StructurePiece &src, RandomSource &rng,
                                   int yOff, int zOff) {
    const BoundingBox bb = src.boundingBox;
    const Direction dir = src.orientation;
    const int depth = src.genDepth;
    switch (dir) {
    case Direction::North:
    case Direction::South:
      generateAndAddPiece(rng, bb.maxX + 1, bb.minY + yOff, bb.minZ + zOff,
                          Direction::East, depth);
      break;
    case Direction::West:
    case Direction::East:
      generateAndAddPiece(rng, bb.minX + zOff, bb.minY + yOff, bb.maxZ + 1,
                          Direction::South, depth);
      break;
    default:
      break;
    }
  }

  void addChildren(std::size_t idx, RandomSource &rng) {
    const StructurePiece src = pieces[idx];
    switch (src.proceduralType) {
    case ProceduralPieceType::StrongholdStart:
    case ProceduralPieceType::StrongholdStairsDown:
      if ((src.flags & kFlagSource) != 0u) {
        imposedPiece = ProceduralPieceType::StrongholdFiveCrossing;
      }
      generateSmallDoorChildForward(src, rng, 1, 1);
      break;

    case ProceduralPieceType::StrongholdChestCorridor:
    case ProceduralPieceType::StrongholdPrisonHall:
    case ProceduralPieceType::StrongholdStraightStairsDown:
      generateSmallDoorChildForward(src, rng, 1, 1);
      break;

    case ProceduralPieceType::StrongholdStraight:
      generateSmallDoorChildForward(src, rng, 1, 1);
      if ((src.flags & kFlagLeftChild) != 0u) {
        generateSmallDoorChildLeft(src, rng, 1, 2);
      }
      if ((src.flags & kFlagRightChild) != 0u) {
        generateSmallDoorChildRight(src, rng, 1, 2);
      }
      break;

    case ProceduralPieceType::StrongholdLeftTurn:
      if (src.orientation != Direction::North &&
          src.orientation != Direction::East) {
        generateSmallDoorChildRight(src, rng, 1, 1);
      } else {
        generateSmallDoorChildLeft(src, rng, 1, 1);
      }
      break;

    case ProceduralPieceType::StrongholdRightTurn:
      if (src.orientation != Direction::North &&
          src.orientation != Direction::East) {
        generateSmallDoorChildLeft(src, rng, 1, 1);
      } else {
        generateSmallDoorChildRight(src, rng, 1, 1);
      }
      break;

    case ProceduralPieceType::StrongholdRoomCrossing:
      generateSmallDoorChildForward(src, rng, 4, 1);
      generateSmallDoorChildLeft(src, rng, 1, 4);
      generateSmallDoorChildRight(src, rng, 1, 4);
      break;

    case ProceduralPieceType::StrongholdFiveCrossing: {
      int zOffA = 3;
      int zOffB = 5;
      if (src.orientation == Direction::West ||
          src.orientation == Direction::North) {
        zOffA = 8 - zOffA;
        zOffB = 8 - zOffB;
      }
      generateSmallDoorChildForward(src, rng, 5, 1);
      if ((src.flags & kFlagLeftLow) != 0u)
        generateSmallDoorChildLeft(src, rng, zOffA, 1);
      if ((src.flags & kFlagLeftHigh) != 0u)
        generateSmallDoorChildLeft(src, rng, zOffB, 7);
      if ((src.flags & kFlagRightLow) != 0u)
        generateSmallDoorChildRight(src, rng, zOffA, 1);
      if ((src.flags & kFlagRightHigh) != 0u)
        generateSmallDoorChildRight(src, rng, zOffB, 7);
      break;
    }

    case ProceduralPieceType::StrongholdPortalRoom:
      hasPortalRoom = true;
      break;

    case ProceduralPieceType::StrongholdLibrary:
    case ProceduralPieceType::StrongholdFillerCorridor:
    default:
      break;
    }
  }
};

std::optional<StructureStart>
generate(const StructureDefinition &def, const NoiseBasedChunkGenerator &gen,
         RandomState &rs, std::int64_t worldSeed, ChunkTicketPos chunkPos,
         int minY) {
  // StrongholdStructure.java:19-21 + Structure.isValidBiome
  const int checkX = chunkPos.x << 4;
  const int checkZ = chunkPos.z << 4;
  if (!structureBiomeMatches(def, gen, rs, checkX, 0, checkZ))
    return std::nullopt;

  GenContext ctx;
  int tries = 0;
  LegacyRandomSource random(0);

  do {
    ctx.resetPieces();
    worldgen_random::setLargeFeatureSeed(random, worldSeed + tries++,
                                         chunkPos.x, chunkPos.z);

    const Direction startDir = getRandomHorizontalDirection(random);
    const BoundingBox startBB = makePieceBoundingBox(
        (chunkPos.x << 4) + 2, kMagicStartY, (chunkPos.z << 4) + 2, startDir, 5,
        11, 5);
    ctx.startBox = startBB;

    StructurePiece startRoom = makeDungeonPiece(
        ProceduralPieceType::StrongholdStart, startBB, startDir, 0);
    startRoom.variant = kDoorOpening;
    startRoom.flags = kFlagSource;
    ctx.pieces.push_back(std::move(startRoom));
    ctx.addChildren(0, random);

    while (!ctx.pendingChildren.empty()) {
      const int pick =
          random.nextInt(static_cast<int>(ctx.pendingChildren.size()));
      const std::size_t idx =
          ctx.pendingChildren[static_cast<std::size_t>(pick)];
      ctx.pendingChildren.erase(ctx.pendingChildren.begin() + pick);
      ctx.addChildren(idx, random);
    }

    (void)moveBelowSeaLevel(ctx.pieces, gen.seaLevel(), minY, random, 10);
  } while ((ctx.pieces.empty() || !ctx.hasPortalRoom) && tries < 10000);

  if (ctx.pieces.empty() || !ctx.hasPortalRoom)
    return std::nullopt;

  StructureStart start;
  start.structureId = def.id;
  start.chunkPos = chunkPos;
  start.terrainAdjustment = def.terrainAdjustment;
  start.pieces = std::move(ctx.pieces);
  return start;
}

void placePiece(const StructurePiece &piece, WorldGenRegion &region,
                const BoundingBox &chunkBounds, RandomSource &rng) {
  const BlockState caveAir = Blocks::CAVE_AIR.defaultState();
  const BlockState sb = Blocks::STONE_BRICKS.defaultState();
  const BlockState smoothSlab = Blocks::SMOOTH_STONE_SLAB.defaultState();
  const BlockState doubleSmoothSlab = smoothSlab.with("type", "double");
  const BlockState sbSlab = Blocks::STONE_BRICK_SLAB.defaultState();
  const int entryDoor = piece.variant;

  switch (piece.proceduralType) {
  case ProceduralPieceType::StrongholdChestCorridor: {
    generateBox(region, piece, chunkBounds, 0, 0, 0, 4, 4, 6, true, rng,
                smoothStoneSelector);
    generateSmallDoor(region, piece, chunkBounds, entryDoor, 1, 1, 0);
    generateSmallDoor(region, piece, chunkBounds, kDoorOpening, 1, 1, 6);
    generateBox(region, piece, chunkBounds, 3, 1, 2, 3, 1, 4, sb, sb, false);
    placeBlock(region, piece, sbSlab, 3, 1, 1, chunkBounds);
    placeBlock(region, piece, sbSlab, 3, 1, 5, chunkBounds);
    placeBlock(region, piece, sbSlab, 3, 2, 2, chunkBounds);
    placeBlock(region, piece, sbSlab, 3, 2, 4, chunkBounds);
    for (int z = 2; z <= 4; ++z) {
      placeBlock(region, piece, sbSlab, 2, 1, z, chunkBounds);
    }
    const Pos chestPos = getWorldPos(piece, 3, 2, 3);
    if (chunkBounds.isInside(chestPos.x, chestPos.y, chestPos.z)) {
      (void)createChest(region, piece, chunkBounds, rng, 3, 2, 3,
                        "minecraft:chests/stronghold_corridor");
    }
    break;
  }

  case ProceduralPieceType::StrongholdFillerCorridor: {
    const int steps = piece.variant;
    for (int i = 0; i < steps; ++i) {
      placeBlock(region, piece, sb, 0, 0, i, chunkBounds);
      placeBlock(region, piece, sb, 1, 0, i, chunkBounds);
      placeBlock(region, piece, sb, 2, 0, i, chunkBounds);
      placeBlock(region, piece, sb, 3, 0, i, chunkBounds);
      placeBlock(region, piece, sb, 4, 0, i, chunkBounds);
      for (int y = 1; y <= 3; ++y) {
        placeBlock(region, piece, sb, 0, y, i, chunkBounds);
        placeBlock(region, piece, caveAir, 1, y, i, chunkBounds);
        placeBlock(region, piece, caveAir, 2, y, i, chunkBounds);
        placeBlock(region, piece, caveAir, 3, y, i, chunkBounds);
        placeBlock(region, piece, sb, 4, y, i, chunkBounds);
      }
      placeBlock(region, piece, sb, 0, 4, i, chunkBounds);
      placeBlock(region, piece, sb, 1, 4, i, chunkBounds);
      placeBlock(region, piece, sb, 2, 4, i, chunkBounds);
      placeBlock(region, piece, sb, 3, 4, i, chunkBounds);
      placeBlock(region, piece, sb, 4, 4, i, chunkBounds);
    }
    break;
  }

  case ProceduralPieceType::StrongholdFiveCrossing: {
    const bool leftLow = (piece.flags & kFlagLeftLow) != 0u;
    const bool leftHigh = (piece.flags & kFlagLeftHigh) != 0u;
    const bool rightLow = (piece.flags & kFlagRightLow) != 0u;
    const bool rightHigh = (piece.flags & kFlagRightHigh) != 0u;

    generateBox(region, piece, chunkBounds, 0, 0, 0, 9, 8, 10, true, rng,
                smoothStoneSelector);
    generateSmallDoor(region, piece, chunkBounds, entryDoor, 4, 3, 0);
    if (leftLow) {
      generateBox(region, piece, chunkBounds, 0, 3, 1, 0, 5, 3, caveAir,
                  caveAir, false);
    }
    if (rightLow) {
      generateBox(region, piece, chunkBounds, 9, 3, 1, 9, 5, 3, caveAir,
                  caveAir, false);
    }
    if (leftHigh) {
      generateBox(region, piece, chunkBounds, 0, 5, 7, 0, 7, 9, caveAir,
                  caveAir, false);
    }
    if (rightHigh) {
      generateBox(region, piece, chunkBounds, 9, 5, 7, 9, 7, 9, caveAir,
                  caveAir, false);
    }
    generateBox(region, piece, chunkBounds, 5, 1, 10, 7, 3, 10, caveAir,
                caveAir, false);
    generateBox(region, piece, chunkBounds, 1, 2, 1, 8, 2, 6, false, rng,
                smoothStoneSelector);
    generateBox(region, piece, chunkBounds, 4, 1, 5, 4, 4, 9, false, rng,
                smoothStoneSelector);
    generateBox(region, piece, chunkBounds, 8, 1, 5, 8, 4, 9, false, rng,
                smoothStoneSelector);
    generateBox(region, piece, chunkBounds, 1, 4, 7, 3, 4, 9, false, rng,
                smoothStoneSelector);
    generateBox(region, piece, chunkBounds, 1, 3, 5, 3, 3, 6, false, rng,
                smoothStoneSelector);
    generateBox(region, piece, chunkBounds, 1, 3, 4, 3, 3, 4, smoothSlab,
                smoothSlab, false);
    generateBox(region, piece, chunkBounds, 1, 4, 6, 3, 4, 6, smoothSlab,
                smoothSlab, false);
    generateBox(region, piece, chunkBounds, 5, 1, 7, 7, 1, 8, false, rng,
                smoothStoneSelector);
    generateBox(region, piece, chunkBounds, 5, 1, 9, 7, 1, 9, smoothSlab,
                smoothSlab, false);
    generateBox(region, piece, chunkBounds, 5, 2, 7, 7, 2, 7, smoothSlab,
                smoothSlab, false);
    generateBox(region, piece, chunkBounds, 4, 5, 7, 4, 5, 9, smoothSlab,
                smoothSlab, false);
    generateBox(region, piece, chunkBounds, 8, 5, 7, 8, 5, 9, smoothSlab,
                smoothSlab, false);
    generateBox(region, piece, chunkBounds, 5, 5, 7, 7, 5, 9, doubleSmoothSlab,
                doubleSmoothSlab, false);
    placeBlock(region, piece,
               Blocks::WALL_TORCH.defaultState().with("facing", "south"), 6, 5,
               6, chunkBounds);
    break;
  }

  case ProceduralPieceType::StrongholdLeftTurn: {
    generateBox(region, piece, chunkBounds, 0, 0, 0, 4, 4, 4, true, rng,
                smoothStoneSelector);
    generateSmallDoor(region, piece, chunkBounds, entryDoor, 1, 1, 0);
    if (piece.orientation != Direction::North &&
        piece.orientation != Direction::East) {
      generateBox(region, piece, chunkBounds, 4, 1, 1, 4, 3, 3, caveAir,
                  caveAir, false);
    } else {
      generateBox(region, piece, chunkBounds, 0, 1, 1, 0, 3, 3, caveAir,
                  caveAir, false);
    }
    break;
  }

  case ProceduralPieceType::StrongholdRightTurn: {
    generateBox(region, piece, chunkBounds, 0, 0, 0, 4, 4, 4, true, rng,
                smoothStoneSelector);
    generateSmallDoor(region, piece, chunkBounds, entryDoor, 1, 1, 0);
    if (piece.orientation != Direction::North &&
        piece.orientation != Direction::East) {
      generateBox(region, piece, chunkBounds, 0, 1, 1, 0, 3, 3, caveAir,
                  caveAir, false);
    } else {
      generateBox(region, piece, chunkBounds, 4, 1, 1, 4, 3, 3, caveAir,
                  caveAir, false);
    }
    break;
  }

  case ProceduralPieceType::StrongholdLibrary: {
    const bool isTall = (piece.flags & kFlagTallLibrary) != 0u;
    const int currentHeight = isTall ? 11 : 6;
    const BlockState planks = Blocks::OAK_PLANKS.defaultState();
    const BlockState bookshelf = Blocks::BOOKSHELF.defaultState();

    generateBox(region, piece, chunkBounds, 0, 0, 0, 13, currentHeight - 1, 14,
                true, rng, smoothStoneSelector);
    generateSmallDoor(region, piece, chunkBounds, entryDoor, 4, 1, 0);
    generateMaybeBox(region, piece, chunkBounds, rng, 0.07f, 2, 1, 1, 11, 4, 13,
                     Blocks::COBWEB.defaultState(),
                     Blocks::COBWEB.defaultState(), false, false);

    for (int d = 1; d <= 13; ++d) {
      if ((d - 1) % 4 == 0) {
        generateBox(region, piece, chunkBounds, 1, 1, d, 1, 4, d, planks,
                    planks, false);
        generateBox(region, piece, chunkBounds, 12, 1, d, 12, 4, d, planks,
                    planks, false);
        placeBlock(region, piece,
                   Blocks::WALL_TORCH.defaultState().with("facing", "east"), 2,
                   3, d, chunkBounds);
        placeBlock(region, piece,
                   Blocks::WALL_TORCH.defaultState().with("facing", "west"), 11,
                   3, d, chunkBounds);
        if (isTall) {
          generateBox(region, piece, chunkBounds, 1, 6, d, 1, 9, d, planks,
                      planks, false);
          generateBox(region, piece, chunkBounds, 12, 6, d, 12, 9, d, planks,
                      planks, false);
        }
      } else {
        generateBox(region, piece, chunkBounds, 1, 1, d, 1, 4, d, bookshelf,
                    bookshelf, false);
        generateBox(region, piece, chunkBounds, 12, 1, d, 12, 4, d, bookshelf,
                    bookshelf, false);
        if (isTall) {
          generateBox(region, piece, chunkBounds, 1, 6, d, 1, 9, d, bookshelf,
                      bookshelf, false);
          generateBox(region, piece, chunkBounds, 12, 6, d, 12, 9, d, bookshelf,
                      bookshelf, false);
        }
      }
    }

    for (int dx = 3; dx < 12; dx += 2) {
      generateBox(region, piece, chunkBounds, 3, 1, dx, 4, 3, dx, bookshelf,
                  bookshelf, false);
      generateBox(region, piece, chunkBounds, 6, 1, dx, 7, 3, dx, bookshelf,
                  bookshelf, false);
      generateBox(region, piece, chunkBounds, 9, 1, dx, 10, 3, dx, bookshelf,
                  bookshelf, false);
    }

    if (isTall) {
      generateBox(region, piece, chunkBounds, 1, 5, 1, 3, 5, 13, planks, planks,
                  false);
      generateBox(region, piece, chunkBounds, 10, 5, 1, 12, 5, 13, planks,
                  planks, false);
      generateBox(region, piece, chunkBounds, 4, 5, 1, 9, 5, 2, planks, planks,
                  false);
      generateBox(region, piece, chunkBounds, 4, 5, 12, 9, 5, 13, planks,
                  planks, false);
      placeBlock(region, piece, planks, 9, 5, 11, chunkBounds);
      placeBlock(region, piece, planks, 8, 5, 11, chunkBounds);
      placeBlock(region, piece, planks, 9, 5, 10, chunkBounds);

      const BlockState oakFence = Blocks::OAK_FENCE.defaultState();
      const BlockState weFence =
          oakFence.with("west", "true").with("east", "true");
      const BlockState nsFence =
          oakFence.with("north", "true").with("south", "true");
      generateBox(region, piece, chunkBounds, 3, 6, 3, 3, 6, 11, nsFence,
                  nsFence, false);
      generateBox(region, piece, chunkBounds, 10, 6, 3, 10, 6, 9, nsFence,
                  nsFence, false);
      generateBox(region, piece, chunkBounds, 4, 6, 2, 9, 6, 2, weFence,
                  weFence, false);
      generateBox(region, piece, chunkBounds, 4, 6, 12, 7, 6, 12, weFence,
                  weFence, false);
      placeBlock(region, piece,
                 oakFence.with("north", "true").with("east", "true"), 3, 6, 2,
                 chunkBounds);
      placeBlock(region, piece,
                 oakFence.with("south", "true").with("east", "true"), 3, 6, 12,
                 chunkBounds);
      placeBlock(region, piece,
                 oakFence.with("north", "true").with("west", "true"), 10, 6, 2,
                 chunkBounds);

      for (int i = 0; i <= 2; ++i) {
        placeBlock(region, piece,
                   oakFence.with("south", "true").with("west", "true"), 8 + i,
                   6, 12 - i, chunkBounds);
        if (i != 2) {
          placeBlock(region, piece,
                     oakFence.with("north", "true").with("east", "true"), 8 + i,
                     6, 11 - i, chunkBounds);
        }
      }

      const BlockState ladder =
          Blocks::LADDER.defaultState().with("facing", "south");
      for (int y = 1; y <= 7; ++y) {
        placeBlock(region, piece, ladder, 10, y, 13, chunkBounds);
      }

      const BlockState eFence = oakFence.with("east", "true");
      const BlockState wFence = oakFence.with("west", "true");
      const BlockState nsweFence =
          nsFence.with("west", "true").with("east", "true");
      placeBlock(region, piece, eFence, 6, 9, 7, chunkBounds);
      placeBlock(region, piece, wFence, 7, 9, 7, chunkBounds);
      placeBlock(region, piece, eFence, 6, 8, 7, chunkBounds);
      placeBlock(region, piece, wFence, 7, 8, 7, chunkBounds);
      placeBlock(region, piece, nsweFence, 6, 7, 7, chunkBounds);
      placeBlock(region, piece, nsweFence, 7, 7, 7, chunkBounds);
      placeBlock(region, piece, eFence, 5, 7, 7, chunkBounds);
      placeBlock(region, piece, wFence, 8, 7, 7, chunkBounds);
      placeBlock(region, piece, eFence.with("north", "true"), 6, 7, 6,
                 chunkBounds);
      placeBlock(region, piece, eFence.with("south", "true"), 6, 7, 8,
                 chunkBounds);
      placeBlock(region, piece, wFence.with("north", "true"), 7, 7, 6,
                 chunkBounds);
      placeBlock(region, piece, wFence.with("south", "true"), 7, 7, 8,
                 chunkBounds);

      const BlockState torch = Blocks::TORCH.defaultState();
      placeBlock(region, piece, torch, 5, 8, 7, chunkBounds);
      placeBlock(region, piece, torch, 8, 8, 7, chunkBounds);
      placeBlock(region, piece, torch, 6, 8, 6, chunkBounds);
      placeBlock(region, piece, torch, 6, 8, 8, chunkBounds);
      placeBlock(region, piece, torch, 7, 8, 6, chunkBounds);
      placeBlock(region, piece, torch, 7, 8, 8, chunkBounds);
    }

    (void)createChest(region, piece, chunkBounds, rng, 3, 3, 5,
                      "minecraft:chests/stronghold_library");
    if (isTall) {
      placeBlock(region, piece, caveAir, 12, 9, 1, chunkBounds);
      (void)createChest(region, piece, chunkBounds, rng, 12, 8, 1,
                        "minecraft:chests/stronghold_library");
    }
    break;
  }

  case ProceduralPieceType::StrongholdPortalRoom: {
    generateBox(region, piece, chunkBounds, 0, 0, 0, 10, 7, 15, false, rng,
                smoothStoneSelector);
    generateSmallDoor(region, piece, chunkBounds, kDoorGrates, 4, 1, 0);
    generateBox(region, piece, chunkBounds, 1, 6, 1, 1, 6, 14, false, rng,
                smoothStoneSelector);
    generateBox(region, piece, chunkBounds, 9, 6, 1, 9, 6, 14, false, rng,
                smoothStoneSelector);
    generateBox(region, piece, chunkBounds, 2, 6, 1, 8, 6, 2, false, rng,
                smoothStoneSelector);
    generateBox(region, piece, chunkBounds, 2, 6, 14, 8, 6, 14, false, rng,
                smoothStoneSelector);
    generateBox(region, piece, chunkBounds, 1, 1, 1, 2, 1, 4, false, rng,
                smoothStoneSelector);
    generateBox(region, piece, chunkBounds, 8, 1, 1, 9, 1, 4, false, rng,
                smoothStoneSelector);
    const BlockState lava = Blocks::LAVA.defaultState();
    generateBoxWithFluidTick(region, piece, chunkBounds, 1, 1, 1, 1, 1, 3, lava,
                             lava, false);
    generateBoxWithFluidTick(region, piece, chunkBounds, 9, 1, 1, 9, 1, 3, lava,
                             lava, false);
    generateBox(region, piece, chunkBounds, 3, 1, 8, 7, 1, 12, false, rng,
                smoothStoneSelector);
    generateBoxWithFluidTick(region, piece, chunkBounds, 4, 1, 9, 6, 1, 11,
                             lava, lava, false);

    const BlockState bars = Blocks::IRON_BARS.defaultState();
    const BlockState nsBars = bars.with("north", "true").with("south", "true");
    const BlockState weBars = bars.with("west", "true").with("east", "true");
    for (int z = 3; z < 14; z += 2) {
      generateBox(region, piece, chunkBounds, 0, 3, z, 0, 4, z, nsBars, nsBars,
                  false);
      generateBox(region, piece, chunkBounds, 10, 3, z, 10, 4, z, nsBars,
                  nsBars, false);
    }
    for (int x = 2; x < 9; x += 2) {
      generateBox(region, piece, chunkBounds, x, 3, 15, x, 4, 15, weBars,
                  weBars, false);
    }

    const BlockState stairs =
        Blocks::STONE_BRICK_STAIRS.defaultState().with("facing", "north");
    generateBox(region, piece, chunkBounds, 4, 1, 5, 6, 1, 7, false, rng,
                smoothStoneSelector);
    generateBox(region, piece, chunkBounds, 4, 2, 6, 6, 2, 7, false, rng,
                smoothStoneSelector);
    generateBox(region, piece, chunkBounds, 4, 3, 7, 6, 3, 7, false, rng,
                smoothStoneSelector);
    for (int x = 4; x <= 6; ++x) {
      placeBlock(region, piece, stairs, x, 1, 4, chunkBounds);
      placeBlock(region, piece, stairs, x, 2, 5, chunkBounds);
      placeBlock(region, piece, stairs, x, 3, 6, chunkBounds);
    }

    const BlockState frame = Blocks::END_PORTAL_FRAME.defaultState();
    const BlockState northFrame = frame.with("facing", "north");
    const BlockState southFrame = frame.with("facing", "south");
    const BlockState eastFrame = frame.with("facing", "east");
    const BlockState westFrame = frame.with("facing", "west");

    bool allEyes = true;
    std::array<bool, 12> eyes{};
    for (std::size_t i = 0; i < eyes.size(); ++i) {
      eyes[i] = rng.nextFloat() > 0.9f;
      allEyes = allEyes && eyes[i];
    }

    auto eyeStr = [](bool b) noexcept -> std::string_view {
      return b ? "true" : "false";
    };
    placeBlock(region, piece, northFrame.with("eye", eyeStr(eyes[0])), 4, 3, 8,
               chunkBounds);
    placeBlock(region, piece, northFrame.with("eye", eyeStr(eyes[1])), 5, 3, 8,
               chunkBounds);
    placeBlock(region, piece, northFrame.with("eye", eyeStr(eyes[2])), 6, 3, 8,
               chunkBounds);
    placeBlock(region, piece, southFrame.with("eye", eyeStr(eyes[3])), 4, 3, 12,
               chunkBounds);
    placeBlock(region, piece, southFrame.with("eye", eyeStr(eyes[4])), 5, 3, 12,
               chunkBounds);
    placeBlock(region, piece, southFrame.with("eye", eyeStr(eyes[5])), 6, 3, 12,
               chunkBounds);
    placeBlock(region, piece, eastFrame.with("eye", eyeStr(eyes[6])), 3, 3, 9,
               chunkBounds);
    placeBlock(region, piece, eastFrame.with("eye", eyeStr(eyes[7])), 3, 3, 10,
               chunkBounds);
    placeBlock(region, piece, eastFrame.with("eye", eyeStr(eyes[8])), 3, 3, 11,
               chunkBounds);
    placeBlock(region, piece, westFrame.with("eye", eyeStr(eyes[9])), 7, 3, 9,
               chunkBounds);
    placeBlock(region, piece, westFrame.with("eye", eyeStr(eyes[10])), 7, 3, 10,
               chunkBounds);
    placeBlock(region, piece, westFrame.with("eye", eyeStr(eyes[11])), 7, 3, 11,
               chunkBounds);

    if (allEyes) {
      const BlockState portal = Blocks::END_PORTAL.defaultState();
      for (int z = 9; z <= 11; ++z) {
        for (int x = 4; x <= 6; ++x) {
          placeBlock(region, piece, portal, x, 3, z, chunkBounds);
        }
      }
    }

    placeMobSpawner(region, piece, chunkBounds, 5, 3, 6,
                    "minecraft:silverfish");
    break;
  }

  case ProceduralPieceType::StrongholdPrisonHall: {
    generateBox(region, piece, chunkBounds, 0, 0, 0, 8, 4, 10, true, rng,
                smoothStoneSelector);
    generateSmallDoor(region, piece, chunkBounds, entryDoor, 1, 1, 0);
    generateBox(region, piece, chunkBounds, 1, 1, 10, 3, 3, 10, caveAir,
                caveAir, false);
    generateBox(region, piece, chunkBounds, 4, 1, 1, 4, 3, 1, false, rng,
                smoothStoneSelector);
    generateBox(region, piece, chunkBounds, 4, 1, 3, 4, 3, 3, false, rng,
                smoothStoneSelector);
    generateBox(region, piece, chunkBounds, 4, 1, 7, 4, 3, 7, false, rng,
                smoothStoneSelector);
    generateBox(region, piece, chunkBounds, 4, 1, 9, 4, 3, 9, false, rng,
                smoothStoneSelector);

    const BlockState bars = Blocks::IRON_BARS.defaultState();
    const BlockState nsBars = bars.with("north", "true").with("south", "true");
    const BlockState nseBars = nsBars.with("east", "true");
    const BlockState weBars = bars.with("west", "true").with("east", "true");
    for (int y = 1; y <= 3; ++y) {
      placeBlock(region, piece, nsBars, 4, y, 4, chunkBounds);
      placeBlock(region, piece, nseBars, 4, y, 5, chunkBounds);
      placeBlock(region, piece, nsBars, 4, y, 6, chunkBounds);
      placeBlock(region, piece, weBars, 5, y, 5, chunkBounds);
      placeBlock(region, piece, weBars, 6, y, 5, chunkBounds);
      placeBlock(region, piece, weBars, 7, y, 5, chunkBounds);
    }
    placeBlock(region, piece, nsBars, 4, 3, 2, chunkBounds);
    placeBlock(region, piece, nsBars, 4, 3, 8, chunkBounds);

    const BlockState doorBottom =
        Blocks::IRON_DOOR.defaultState().with("facing", "west");
    const BlockState doorTop = doorBottom.with("half", "upper");
    placeBlock(region, piece, doorBottom, 4, 1, 2, chunkBounds);
    placeBlock(region, piece, doorTop, 4, 2, 2, chunkBounds);
    placeBlock(region, piece, doorBottom, 4, 1, 8, chunkBounds);
    placeBlock(region, piece, doorTop, 4, 2, 8, chunkBounds);
    break;
  }

  case ProceduralPieceType::StrongholdRoomCrossing: {
    generateBox(region, piece, chunkBounds, 0, 0, 0, 10, 6, 10, true, rng,
                smoothStoneSelector);
    generateSmallDoor(region, piece, chunkBounds, entryDoor, 4, 1, 0);
    generateBox(region, piece, chunkBounds, 4, 1, 10, 6, 3, 10, caveAir,
                caveAir, false);
    generateBox(region, piece, chunkBounds, 0, 1, 4, 0, 3, 6, caveAir, caveAir,
                false);
    generateBox(region, piece, chunkBounds, 10, 1, 4, 10, 3, 6, caveAir,
                caveAir, false);

    const int roomType = !piece.extraData.empty() ? piece.extraData[0] : 0;
    switch (roomType) {
    case 0:
      placeBlock(region, piece, sb, 5, 1, 5, chunkBounds);
      placeBlock(region, piece, sb, 5, 2, 5, chunkBounds);
      placeBlock(region, piece, sb, 5, 3, 5, chunkBounds);
      placeBlock(region, piece,
                 Blocks::WALL_TORCH.defaultState().with("facing", "west"), 4, 3,
                 5, chunkBounds);
      placeBlock(region, piece,
                 Blocks::WALL_TORCH.defaultState().with("facing", "east"), 6, 3,
                 5, chunkBounds);
      placeBlock(region, piece,
                 Blocks::WALL_TORCH.defaultState().with("facing", "south"), 5,
                 3, 4, chunkBounds);
      placeBlock(region, piece,
                 Blocks::WALL_TORCH.defaultState().with("facing", "north"), 5,
                 3, 6, chunkBounds);
      placeBlock(region, piece, smoothSlab, 4, 1, 4, chunkBounds);
      placeBlock(region, piece, smoothSlab, 4, 1, 5, chunkBounds);
      placeBlock(region, piece, smoothSlab, 4, 1, 6, chunkBounds);
      placeBlock(region, piece, smoothSlab, 6, 1, 4, chunkBounds);
      placeBlock(region, piece, smoothSlab, 6, 1, 5, chunkBounds);
      placeBlock(region, piece, smoothSlab, 6, 1, 6, chunkBounds);
      placeBlock(region, piece, smoothSlab, 5, 1, 4, chunkBounds);
      placeBlock(region, piece, smoothSlab, 5, 1, 6, chunkBounds);
      break;
    case 1:
      for (int i = 0; i < 5; ++i) {
        placeBlock(region, piece, sb, 3, 1, 3 + i, chunkBounds);
        placeBlock(region, piece, sb, 7, 1, 3 + i, chunkBounds);
        placeBlock(region, piece, sb, 3 + i, 1, 3, chunkBounds);
        placeBlock(region, piece, sb, 3 + i, 1, 7, chunkBounds);
      }
      placeBlock(region, piece, sb, 5, 1, 5, chunkBounds);
      placeBlock(region, piece, sb, 5, 2, 5, chunkBounds);
      placeBlock(region, piece, sb, 5, 3, 5, chunkBounds);
      placeBlockWithFluidTick(region, piece, Blocks::WATER.defaultState(), 5, 4,
                              5, chunkBounds);
      break;
    case 2: {
      const BlockState cobble = Blocks::COBBLESTONE.defaultState();
      const BlockState planks = Blocks::OAK_PLANKS.defaultState();
      for (int z = 1; z <= 9; ++z) {
        placeBlock(region, piece, cobble, 1, 3, z, chunkBounds);
        placeBlock(region, piece, cobble, 9, 3, z, chunkBounds);
      }
      for (int x = 1; x <= 9; ++x) {
        placeBlock(region, piece, cobble, x, 3, 1, chunkBounds);
        placeBlock(region, piece, cobble, x, 3, 9, chunkBounds);
      }
      placeBlock(region, piece, cobble, 5, 1, 4, chunkBounds);
      placeBlock(region, piece, cobble, 5, 1, 6, chunkBounds);
      placeBlock(region, piece, cobble, 5, 3, 4, chunkBounds);
      placeBlock(region, piece, cobble, 5, 3, 6, chunkBounds);
      placeBlock(region, piece, cobble, 4, 1, 5, chunkBounds);
      placeBlock(region, piece, cobble, 6, 1, 5, chunkBounds);
      placeBlock(region, piece, cobble, 4, 3, 5, chunkBounds);
      placeBlock(region, piece, cobble, 6, 3, 5, chunkBounds);
      for (int y = 1; y <= 3; ++y) {
        placeBlock(region, piece, cobble, 4, y, 4, chunkBounds);
        placeBlock(region, piece, cobble, 6, y, 4, chunkBounds);
        placeBlock(region, piece, cobble, 4, y, 6, chunkBounds);
        placeBlock(region, piece, cobble, 6, y, 6, chunkBounds);
      }
      placeBlock(region, piece, Blocks::WALL_TORCH.defaultState(), 5, 3, 5,
                 chunkBounds);
      for (int z = 2; z <= 8; ++z) {
        placeBlock(region, piece, planks, 2, 3, z, chunkBounds);
        placeBlock(region, piece, planks, 3, 3, z, chunkBounds);
        if (z <= 3 || z >= 7) {
          placeBlock(region, piece, planks, 4, 3, z, chunkBounds);
          placeBlock(region, piece, planks, 5, 3, z, chunkBounds);
          placeBlock(region, piece, planks, 6, 3, z, chunkBounds);
        }
        placeBlock(region, piece, planks, 7, 3, z, chunkBounds);
        placeBlock(region, piece, planks, 8, 3, z, chunkBounds);
      }
      const BlockState ladder =
          Blocks::LADDER.defaultState().with("facing", "west");
      placeBlock(region, piece, ladder, 9, 1, 3, chunkBounds);
      placeBlock(region, piece, ladder, 9, 2, 3, chunkBounds);
      placeBlock(region, piece, ladder, 9, 3, 3, chunkBounds);
      (void)createChest(region, piece, chunkBounds, rng, 3, 4, 8,
                        "minecraft:chests/stronghold_crossing");
      break;
    }
    default:
      break;
    }
    break;
  }

  case ProceduralPieceType::StrongholdStart:
  case ProceduralPieceType::StrongholdStairsDown: {
    generateBox(region, piece, chunkBounds, 0, 0, 0, 4, 10, 4, true, rng,
                smoothStoneSelector);
    generateSmallDoor(region, piece, chunkBounds, entryDoor, 1, 7, 0);
    generateSmallDoor(region, piece, chunkBounds, kDoorOpening, 1, 1, 4);
    placeBlock(region, piece, sb, 2, 6, 1, chunkBounds);
    placeBlock(region, piece, sb, 1, 5, 1, chunkBounds);
    placeBlock(region, piece, smoothSlab, 1, 6, 1, chunkBounds);
    placeBlock(region, piece, sb, 1, 5, 2, chunkBounds);
    placeBlock(region, piece, sb, 1, 4, 3, chunkBounds);
    placeBlock(region, piece, smoothSlab, 1, 5, 3, chunkBounds);
    placeBlock(region, piece, sb, 2, 4, 3, chunkBounds);
    placeBlock(region, piece, sb, 3, 3, 3, chunkBounds);
    placeBlock(region, piece, smoothSlab, 3, 4, 3, chunkBounds);
    placeBlock(region, piece, sb, 3, 3, 2, chunkBounds);
    placeBlock(region, piece, sb, 3, 2, 1, chunkBounds);
    placeBlock(region, piece, smoothSlab, 3, 3, 1, chunkBounds);
    placeBlock(region, piece, sb, 2, 2, 1, chunkBounds);
    placeBlock(region, piece, sb, 1, 1, 1, chunkBounds);
    placeBlock(region, piece, smoothSlab, 1, 2, 1, chunkBounds);
    placeBlock(region, piece, sb, 1, 1, 2, chunkBounds);
    placeBlock(region, piece, smoothSlab, 1, 1, 3, chunkBounds);
    break;
  }

  case ProceduralPieceType::StrongholdStraight: {
    generateBox(region, piece, chunkBounds, 0, 0, 0, 4, 4, 6, true, rng,
                smoothStoneSelector);
    generateSmallDoor(region, piece, chunkBounds, entryDoor, 1, 1, 0);
    generateSmallDoor(region, piece, chunkBounds, kDoorOpening, 1, 1, 6);
    const BlockState eastTorch =
        Blocks::WALL_TORCH.defaultState().with("facing", "east");
    const BlockState westTorch =
        Blocks::WALL_TORCH.defaultState().with("facing", "west");
    maybeGenerateBlock(region, piece, chunkBounds, rng, 0.1f, 1, 2, 1,
                       eastTorch);
    maybeGenerateBlock(region, piece, chunkBounds, rng, 0.1f, 3, 2, 1,
                       westTorch);
    maybeGenerateBlock(region, piece, chunkBounds, rng, 0.1f, 1, 2, 5,
                       eastTorch);
    maybeGenerateBlock(region, piece, chunkBounds, rng, 0.1f, 3, 2, 5,
                       westTorch);
    if ((piece.flags & kFlagLeftChild) != 0u) {
      generateBox(region, piece, chunkBounds, 0, 1, 2, 0, 3, 4, caveAir,
                  caveAir, false);
    }
    if ((piece.flags & kFlagRightChild) != 0u) {
      generateBox(region, piece, chunkBounds, 4, 1, 2, 4, 3, 4, caveAir,
                  caveAir, false);
    }
    break;
  }

  case ProceduralPieceType::StrongholdStraightStairsDown: {
    generateBox(region, piece, chunkBounds, 0, 0, 0, 4, 10, 7, true, rng,
                smoothStoneSelector);
    generateSmallDoor(region, piece, chunkBounds, entryDoor, 1, 7, 0);
    generateSmallDoor(region, piece, chunkBounds, kDoorOpening, 1, 1, 7);
    const BlockState stairs =
        Blocks::COBBLESTONE_STAIRS.defaultState().with("facing", "south");
    for (int i = 0; i < 6; ++i) {
      placeBlock(region, piece, stairs, 1, 6 - i, 1 + i, chunkBounds);
      placeBlock(region, piece, stairs, 2, 6 - i, 1 + i, chunkBounds);
      placeBlock(region, piece, stairs, 3, 6 - i, 1 + i, chunkBounds);
      if (i < 5) {
        placeBlock(region, piece, sb, 1, 5 - i, 1 + i, chunkBounds);
        placeBlock(region, piece, sb, 2, 5 - i, 1 + i, chunkBounds);
        placeBlock(region, piece, sb, 3, 5 - i, 1 + i, chunkBounds);
      }
    }
    break;
  }

  default:
    break;
  }
}

} // namespace stronghold

} // namespace

// ===========================================================================
// 公共入口
// ===========================================================================

std::optional<StructureStart> generateDungeonStructureStart(
    const StructureDefinition &def, const NoiseBasedChunkGenerator &gen,
    RandomState &rs, const ChunkGeneratorStructureState &structState,
    std::int64_t worldSeed, ChunkTicketPos chunkPos, int minY, int height) {
  (void)structState;
  (void)height;

  switch (def.type) {
  case StructureType::Mineshaft:
    return mineshaft::generate(def, gen, rs, worldSeed, chunkPos, minY);
  case StructureType::Fortress:
    return fortress::generate(def, gen, rs, worldSeed, chunkPos);
  case StructureType::Stronghold:
    return stronghold::generate(def, gen, rs, worldSeed, chunkPos, minY);
  default:
    return std::nullopt;
  }
}

void placeDungeonStructurePiece(const StructurePiece &piece,
                                const StructureTemplateCache &templates,
                                const WorldgenRegistries &registries,
                                WorldGenRegion &region,
                                const BoundingBox &chunkBounds,
                                RandomSource &rng) {
  (void)templates;

  switch (piece.proceduralType) {
  case ProceduralPieceType::MineshaftRoom:
  case ProceduralPieceType::MineshaftCorridor:
  case ProceduralPieceType::MineshaftCrossing:
  case ProceduralPieceType::MineshaftStairs:
    mineshaft::placePiece(piece, registries, region, chunkBounds, rng);
    return;

  case ProceduralPieceType::FortressBridgeCrossing:
  case ProceduralPieceType::FortressBridgeEndFiller:
  case ProceduralPieceType::FortressBridgeStraight:
  case ProceduralPieceType::FortressCastleCorridorStairs:
  case ProceduralPieceType::FortressCastleCorridorTBalcony:
  case ProceduralPieceType::FortressCastleEntrance:
  case ProceduralPieceType::FortressCastleSmallCorridor:
  case ProceduralPieceType::FortressCastleSmallCorridorCrossing:
  case ProceduralPieceType::FortressCastleSmallCorridorLeftTurn:
  case ProceduralPieceType::FortressCastleSmallCorridorRightTurn:
  case ProceduralPieceType::FortressCastleStalkRoom:
  case ProceduralPieceType::FortressMonsterThrone:
  case ProceduralPieceType::FortressRoomCrossing:
  case ProceduralPieceType::FortressStairsRoom:
  case ProceduralPieceType::FortressStart:
    fortress::placePiece(piece, region, chunkBounds, rng);
    return;

  case ProceduralPieceType::StrongholdChestCorridor:
  case ProceduralPieceType::StrongholdFillerCorridor:
  case ProceduralPieceType::StrongholdFiveCrossing:
  case ProceduralPieceType::StrongholdLeftTurn:
  case ProceduralPieceType::StrongholdLibrary:
  case ProceduralPieceType::StrongholdPortalRoom:
  case ProceduralPieceType::StrongholdPrisonHall:
  case ProceduralPieceType::StrongholdRightTurn:
  case ProceduralPieceType::StrongholdRoomCrossing:
  case ProceduralPieceType::StrongholdStairsDown:
  case ProceduralPieceType::StrongholdStart:
  case ProceduralPieceType::StrongholdStraight:
  case ProceduralPieceType::StrongholdStraightStairsDown:
    stronghold::placePiece(piece, region, chunkBounds, rng);
    return;

  default:
    return;
  }
}

} // namespace tuff::worldgen
