#pragma once
// 海底神殿结构模块：
// 覆盖 OceanMonument（12 类房间与主建筑程序件）。

#include "tuff/world/levelgen/jigsaw.hpp"
#include "tuff/world/levelgen/structure.hpp"

#include <cstdint>
#include <optional>

namespace tuff::worldgen {

class NoiseBasedChunkGenerator;
class RandomState;
class WorldGenRegion;
class WorldgenRegistries;

std::optional<StructureStart> generateOceanMonumentStart(
    const StructureDefinition &def, const NoiseBasedChunkGenerator &gen,
    RandomState &rs, const ChunkGeneratorStructureState &structState,
    std::int64_t worldSeed, ChunkTicketPos chunkPos, int minY, int height);

void placeOceanMonumentPiece(const StructurePiece &piece,
                             const StructureTemplateCache &templates,
                             const WorldgenRegistries &registries,
                             WorldGenRegion &region,
                             const BoundingBox &chunkBounds,
                             RandomSource &rng);

} // namespace tuff::worldgen
