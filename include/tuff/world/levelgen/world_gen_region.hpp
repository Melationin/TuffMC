#pragma once

#include "tuff/world/level/world_border.hpp"
#include "tuff/world/levelgen/chunk_generator.hpp"

#include <cstddef>
#include <cstdint>

namespace tuff::worldgen {

// Capture the live border before dispatching generation to a worker.
class WorldGenRegionBorder {
public:
  WorldGenRegionBorder() = default;
  explicit WorldGenRegionBorder(const WorldBorder &border) noexcept
      : minX_(border.minX()), maxX_(border.maxX()),
        minZ_(border.minZ()), maxZ_(border.maxZ()) {}

  bool isWithinBounds(Pos pos) const noexcept {
    return pos.x >= minX_ && pos.x < maxX_ &&
           pos.z >= minZ_ && pos.z < maxZ_;
  }

private:
  double minX_ = -WorldBorder::kDefaultAbsoluteMaxSize;
  double maxX_ = WorldBorder::kDefaultAbsoluteMaxSize;
  double minZ_ = -WorldBorder::kDefaultAbsoluteMaxSize;
  double maxZ_ = WorldBorder::kDefaultAbsoluteMaxSize;
};

class RandomSource;
class WorldgenRegistries;
struct BiomeSpawnSettings;

std::size_t spawnMobsForChunkGeneration(
    WorldGenRegion &region, const WorldgenRegistries *registries,
    const BiomeSpawnSettings &settings, ChunkTicketPos chunkPos,
    RandomSource &random, bool spawnMobs, const WorldGenRegionBorder &border);

} // namespace tuff::worldgen

namespace tuff {

enum class EntitySpawnReason : std::uint8_t;

bool isSpawnPositionOkInRegion(const worldgen::WorldGenRegion &region, Pos pos,
                               const EntityType &type,
                               const worldgen::WorldGenRegionBorder &border);
bool spawnCheckSpawnRulesInRegion(
    const EntityType &type, const worldgen::WorldGenRegion &region,
    const worldgen::WorldgenRegistries *registries, EntitySpawnReason reason,
    Pos pos, worldgen::RandomSource &random);

} // namespace tuff
