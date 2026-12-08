#pragma once
// 对齐 Minecraft Java Edition 26.1 的程序结构件公共基础设施：
// 对应 `StructurePiece.java`、`ScatteredFeaturePiece.java`、`Structure.java` 高度采样工具、
// 以及 `pieces/StructurePiecesBuilder.java` 几何与竖向偏移工具。
// 供 surface / dungeon / monument / mansion_endcity 四个结构模块共用。

#include "tuff/world/block/block.hpp"
#include "tuff/world/level/engine_types.hpp"
#include "tuff/world/levelgen/chunk_generator.hpp"
#include "tuff/world/levelgen/jigsaw.hpp"
#include "tuff/world/levelgen/random_source.hpp"
#include "tuff/world/levelgen/structure.hpp"

#include <array>
#include <cstdint>
#include <functional>
#include <optional>
#include <string_view>
#include <vector>

namespace tuff::worldgen {

class NoiseBasedChunkGenerator;
class RandomState;

// ---------------------------------------------------------------------------
// 1. 局部坐标 <-> 世界坐标变换（对应 StructurePiece.java）
//    约定：水平方向（North/South/West/East）按原版 `StructurePiece` 映射；
//    非水平方向（Down/Up）等价于原版 `orientation == null`（直接返回局部坐标）。
// ---------------------------------------------------------------------------
int getWorldX(const StructurePiece &p, int x, int z) noexcept;
int getWorldY(const StructurePiece &p, int y) noexcept;
int getWorldZ(const StructurePiece &p, int x, int z) noexcept;
Pos getWorldPos(const StructurePiece &p, int x, int y, int z) noexcept;

// 对应 `StructurePiece.makeBoundingBox(x, y, z, direction, width, height, depth)`。
BoundingBox makePieceBoundingBox(int x, int y, int z, Direction dir, int width,
                                 int height, int depth) noexcept;

// 对应 `Direction.Plane.HORIZONTAL.getRandomDirection(random)`（顺序：N, E, S, W）。
Direction getRandomHorizontalDirection(RandomSource &rng) noexcept;

// 对应 `StructurePiece.setOrientation` 推导出的 mirror + rotation 组合变换：
//   North / null: mirror=None,      rotation=None
//   South:        mirror=LeftRight, rotation=None
//   West:         mirror=LeftRight, rotation=Clockwise90
//   East:         mirror=None,      rotation=Clockwise90
BlockState orientBlockForPiece(const BlockState &state, Direction orientation);

// ---------------------------------------------------------------------------
// 2. 块级放置、读取与填充工具（对应 StructurePiece.java）
// ---------------------------------------------------------------------------
bool isReplaceableByStructures(const BlockState &state) noexcept;

void placeBlock(WorldGenRegion &region, const StructurePiece &p,
                const BlockState &state, int x, int y, int z,
                const BoundingBox &chunkBounds);

BlockState getBlock(const WorldGenRegion &region, const StructurePiece &p,
                    int x, int y, int z, const BoundingBox &chunkBounds);

bool isInterior(const WorldGenRegion &region, const StructurePiece &p, int x,
                int y, int z, const BoundingBox &chunkBounds);

void generateBox(WorldGenRegion &region, const StructurePiece &p,
                 const BoundingBox &chunkBounds, int x0, int y0, int z0, int x1,
                 int y1, int z1, const BlockState &edgeState,
                 const BlockState &fillState, bool skipAir);

void generateBox(
    WorldGenRegion &region, const StructurePiece &p,
    const BoundingBox &chunkBounds, int x0, int y0, int z0, int x1, int y1,
    int z1, bool skipAir, RandomSource &rng,
    const std::function<BlockState(RandomSource &, int, int, int, bool)>
        &selector);

void generateMaybeBox(WorldGenRegion &region, const StructurePiece &p,
                      const BoundingBox &chunkBounds, RandomSource &rng,
                      float prob, int x0, int y0, int z0, int x1, int y1,
                      int z1, const BlockState &edgeState,
                      const BlockState &fillState, bool skipAir,
                      bool requireInterior);

void maybeGenerateBlock(WorldGenRegion &region, const StructurePiece &p,
                        const BoundingBox &chunkBounds, RandomSource &rng,
                        float prob, int x, int y, int z,
                        const BlockState &state);

void generateAirBox(WorldGenRegion &region, const StructurePiece &p,
                    const BoundingBox &chunkBounds, int x0, int y0, int z0,
                    int x1, int y1, int z1);

void generateUpperHalfSphere(WorldGenRegion &region, const StructurePiece &p,
                             const BoundingBox &chunkBounds, int x0, int y0,
                             int z0, int x1, int y1, int z1,
                             const BlockState &fillState, bool skipAir);

void fillColumnDown(WorldGenRegion &region, const StructurePiece &p,
                    const BlockState &state, int x, int y, int z,
                    const BoundingBox &chunkBounds);

// ---------------------------------------------------------------------------
// 3. 容器与刷怪笼放置（附带生成期 pendingBlockEntities NBT）
// ---------------------------------------------------------------------------
BlockState reorientChest(const WorldGenRegion &region, Pos blockPos,
                         BlockState blockState);

bool createChest(WorldGenRegion &region, const StructurePiece &p,
                 const BoundingBox &chunkBounds, RandomSource &rng, int x,
                 int y, int z, std::string_view lootTableId);

bool createChest(WorldGenRegion &region, const BoundingBox &chunkBounds,
                 RandomSource &rng, Pos worldPos, std::string_view lootTableId,
                 std::optional<BlockState> stateOverride = std::nullopt);

bool createDispenser(WorldGenRegion &region, const StructurePiece &p,
                     const BoundingBox &chunkBounds, RandomSource &rng, int x,
                     int y, int z, Direction facing,
                     std::string_view lootTableId);

void placeMobSpawner(WorldGenRegion &region, const StructurePiece &p,
                     const BoundingBox &chunkBounds, int x, int y, int z,
                     std::string_view entityId);

// ---------------------------------------------------------------------------
// 4. Structure / ScatteredFeaturePiece 高度与群系辅助
// ---------------------------------------------------------------------------
bool structureBiomeMatches(const StructureDefinition &def,
                           const NoiseBasedChunkGenerator &gen, RandomState &rs,
                           int blockX, int blockY, int blockZ);

std::array<int, 4> getCornerHeights(const NoiseBasedChunkGenerator &gen,
                                    std::int64_t worldSeed, int x, int width,
                                    int z, int depth);

int getMeanFirstOccupiedHeight(const NoiseBasedChunkGenerator &gen,
                               std::int64_t worldSeed, int x, int width, int z,
                               int depth);

int getLowestY(const NoiseBasedChunkGenerator &gen, std::int64_t worldSeed,
               int x, int z, int width, int depth);

int getLowestYIn5by5BoxOffset7(const NoiseBasedChunkGenerator &gen,
                               std::int64_t worldSeed, ChunkTicketPos chunkPos,
                               Rotation rot);

// 对应 `ScatteredFeaturePiece.updateAverageGroundHeight`：
// 会在 `piece.extraData` 首槽缓存计算得到的 `heightPosition` 并垂直平移 `piece.boundingBox`。
bool updateAverageGroundHeight(WorldGenRegion &region, StructurePiece &piece,
                               const BoundingBox &chunkBounds, int offset);

// 对应 `ScatteredFeaturePiece.updateHeightPositionToLowestGroundHeight`：
// 首次调用时扫描 `piece.boundingBox` 全部 XZ 的 `MotionBlockingNoLeaves` 最低地表高，
// 将平移后的目标 `minY`（`lowestGroundHeight + offset`）缓存于 `piece.cachedHeightPosition`
// 及 `piece.extraData[0]` 并平移 `piece.boundingBox`；后续跨区块调用直接复用缓存高度。
bool updateHeightPositionToLowestGroundHeight(WorldGenRegion &region,
                                              StructurePiece &piece,
                                              int offset);

// 兼容只读 `StructurePiece` 重载：复用/写入 `piece.cachedHeightPosition` 并将目标 `minY` 写入 `heightPosOut`。
bool updateHeightPositionToLowestGroundHeight(WorldGenRegion &region,
                                              const StructurePiece &piece,
                                              int offset, int &heightPosOut);

// ---------------------------------------------------------------------------
// 5. StructurePiecesBuilder 集合工具（对应 StructurePiecesBuilder.java）
// ---------------------------------------------------------------------------
const StructurePiece *
findCollisionPiece(const std::vector<StructurePiece> &pieces,
                   const BoundingBox &box) noexcept;

BoundingBox
calculateBoundingBox(const std::vector<StructurePiece> &pieces) noexcept;

void offsetPiecesVertically(std::vector<StructurePiece> &pieces,
                            int dy) noexcept;

int moveBelowSeaLevel(std::vector<StructurePiece> &pieces, int seaLevel,
                      int minY, RandomSource &rng, int offset);

void moveInsideHeights(std::vector<StructurePiece> &pieces, RandomSource &rng,
                       int lowestAllowed, int highestAllowed);

} // namespace tuff::worldgen
