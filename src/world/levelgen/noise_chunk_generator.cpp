#include "tuff/world/levelgen/noise_chunk_generator.hpp"

#include "tuff/world/level/world.hpp"
#include "tuff/world/levelgen/jigsaw.hpp"
#include "tuff/world/level/spawning/natural_spawner.hpp"
#include "tuff/world/levelgen/random_source.hpp"

#include <algorithm>
#include <bit>
#include <cmath>
#include <iostream>
#include <set>
#include <stdexcept>

namespace tuff::worldgen {
namespace {

// 结构缓存类型 ChunkStructureData 已提升到 worldgen/structure.hpp（S-2），
// Proto/World 继续共享同一个 opaque 缓存，本文件只负责噪声生成侧的读写。

void deleteNoiseChunk(void *ptr) {
  delete static_cast<NoiseChunk *>(ptr);
}

int floorDivInt(int a, int b) noexcept {
  int d = a / b;
  int r = a % b;
  if (r != 0 && ((r ^ b) < 0))
    --d;
  return d;
}

struct ClampedHeightRange {
  int minY = 0;
  int height = 0;
};

// Mirrors NoiseSettings.clampToHeightAccessor(LevelHeightAccessor).
ClampedHeightRange clampHeightRange(int settingsMinY, int settingsHeight,
                                    int boundMinY, int boundHeight) noexcept {
  const int newMinY = std::max(settingsMinY, boundMinY);
  const int newTop =
      std::min(settingsMinY + settingsHeight, boundMinY + boundHeight);
  return ClampedHeightRange{newMinY, std::max(0, newTop - newMinY)};
}

// Mirrors Java 26.1 `WorldGenerationContext(ChunkGenerator, LevelHeightAccessor)`:
// `minY = max(heightAccessor.getMinY(), generator.getMinY())` and
// `genDepth = min(heightAccessor.getHeight(), generator.getGenDepth())` independently.
WorldGenerationContext makeWorldGenerationContext(int generatorMinY,
                                                  int generatorGenDepth,
                                                  int accessorMinY,
                                                  int accessorHeight) noexcept {
  return WorldGenerationContext{
      std::max(accessorMinY, generatorMinY),
      std::max(0, std::min(accessorHeight, generatorGenDepth)),
  };
}

bool isBlendingSurfaceBlock(const Block &block) noexcept {
  return &block == &Blocks::PODZOL || &block == &Blocks::GRAVEL ||
         &block == &Blocks::GRASS_BLOCK || &block == &Blocks::STONE ||
         &block == &Blocks::COARSE_DIRT || &block == &Blocks::SAND ||
         &block == &Blocks::RED_SAND || &block == &Blocks::MYCELIUM ||
         &block == &Blocks::SNOW_BLOCK || &block == &Blocks::TERRACOTTA ||
         &block == &Blocks::DIRT;
}

bool isBlendingGroundBlock(const WorldGenRegion &region,
                           const BlockState &state) noexcept {
  if (state.isAir())
    return false;
  if (region.hasTag(state, BlockTag::Leaves) ||
      region.hasTag(state, BlockTag::Logs))
    return false;
  const Block &b = state.block();
  if (&b == &Blocks::BROWN_MUSHROOM_BLOCK || &b == &Blocks::RED_MUSHROOM_BLOCK)
    return false;
  return blocksMotion(state);
}

// Mirrors 26.1 `BlendingData.calculateData(ChunkAccess, Set<Direction8>)`:
// computes heights (when missing), 8-block density columns, and 4-block biome
// columns on a thread-local copy when a chunk carries NBT-decoded BlendingData
// whose transient density/biome arrays haven't been calculated yet.
std::shared_ptr<const BlendingData>
calculateBlendingDataFromChunk(const BaseChunk &chunk,
                               const BlendingData &raw,
                               const WorldGenRegion &region) {
  auto out = std::make_shared<BlendingData>(raw);
  const int oldMinY = out->minSectionY * 16;
  const int oldMaxYInclusive = (out->minSectionY + out->sectionCount) * 16 - 1;
  const int cellCount = out->cellCountPerColumn();
  const int quartCount = out->quartCountPerColumn();
  const int minQuartY = out->minSectionY * BlendingData::kQuartsPerSection;
  const int chunkMinBlockX = chunk.pos().x * 16;
  const int chunkMinBlockZ = chunk.pos().z * 16;

  auto getHeightAtXZ = [&](int localX, int localZ) -> int {
    const int startY = std::min(oldMaxYInclusive, chunk.maxY() - 1);
    const int stopY = std::max(oldMinY, chunk.minY());
    for (int y = startY; y > stopY; --y) {
      const BlockState st =
          chunk.getBlockState(chunkMinBlockX + localX, y, chunkMinBlockZ + localZ);
      if (isBlendingSurfaceBlock(st.block()))
        return y;
    }
    return oldMinY;
  };

  auto read1 = [&](int localX, int &y, int localZ) -> double {
    --y;
    if (y < chunk.minY() || y >= chunk.maxY())
      return -1.0;
    const BlockState st =
        chunk.getBlockState(chunkMinBlockX + localX, y, chunkMinBlockZ + localZ);
    return isBlendingGroundBlock(region, st) ? 1.0 : -1.0;
  };

  auto read7 = [&](int localX, int &y, int localZ) -> double {
    double sum = 0.0;
    for (int i = 0; i < 7; ++i)
      sum += read1(localX, y, localZ);
    return sum;
  };

  auto computeDensityColumn = [&](int localX, int localZ,
                                  int height) -> std::vector<double> {
    std::vector<double> col(static_cast<std::size_t>(std::max(0, cellCount)),
                            -1.0);
    if (cellCount <= 0)
      return col;
    int y = oldMaxYInclusive + 1;
    double last7 = read7(localX, y, localZ);
    for (int cellIndex = cellCount - 2; cellIndex >= 0; --cellIndex) {
      const double one = read1(localX, y, localZ);
      const double current7 = read7(localX, y, localZ);
      col[static_cast<std::size_t>(cellIndex)] = (last7 + one + current7) / 15.0;
      last7 = current7;
    }
    const int highestCellWithSurfaceIndex =
        floorDivInt(height, 8) - out->columnMinY();
    if (highestCellWithSurfaceIndex >= 0 &&
        highestCellWithSurfaceIndex < cellCount - 1) {
      // 对齐 Java 26.1 `BlendingData.getDensityColumn` (lines 228-235)：
      // 保留 Java 浮点取余 `(height + 0.5) % 8.0` 的有符号语义，负高度不做 +8 归一化。
      const double mod = std::fmod(static_cast<double>(height) + 0.5, 8.0);
      const double inCellIndex = mod / 8.0;
      const double ampAbove = (1.0 - inCellIndex) / inCellIndex;
      const double scale = std::max(ampAbove, 1.0) * 0.25;
      col[static_cast<std::size_t>(highestCellWithSurfaceIndex + 1)] =
          -ampAbove / scale;
      col[static_cast<std::size_t>(highestCellWithSurfaceIndex)] = 1.0 / scale;
    }
    return col;
  };

  auto computeBiomeColumn = [&](int localX,
                                int localZ) -> std::vector<std::string> {
    std::vector<std::string> col(
        static_cast<std::size_t>(std::max(0, quartCount)));
    const int qx = (chunkMinBlockX + localX) >> 2;
    const int qz = (chunkMinBlockZ + localZ) >> 2;
    for (int qi = 0; qi < quartCount; ++qi) {
      col[static_cast<std::size_t>(qi)] =
          std::string(chunk.getNoiseBiome(qx, minQuartY + qi, qz));
    }
    return col;
  };

  auto addValuesForColumn = [&](int index, int localX, int localZ) {
    if (out->heights[static_cast<std::size_t>(index)] == BlendingData::kNoValue) {
      out->heights[static_cast<std::size_t>(index)] =
          static_cast<double>(getHeightAtXZ(localX, localZ));
    }
    const int hFloor = static_cast<int>(
        std::floor(out->heights[static_cast<std::size_t>(index)]));
    out->densities[static_cast<std::size_t>(index)] =
        computeDensityColumn(localX, localZ, hFloor);
    out->biomes[static_cast<std::size_t>(index)] =
        computeBiomeColumn(localX, localZ);
  };

  auto isNewGenSide = [&](int dx, int dz) -> bool {
    const BaseChunk *sideChunk = region.getChunkIfAllowed(
        chunk.pos().x + dx, chunk.pos().z + dz, ChunkStatusId::Empty);
    return sideChunk == nullptr || !sideChunk->hasBlendingData();
  };

  const bool north = isNewGenSide(0, -1);
  const bool south = isNewGenSide(0, 1);
  const bool west = isNewGenSide(-1, 0);
  const bool east = isNewGenSide(1, 0);
  const bool northWest = isNewGenSide(-1, -1);
  const bool northEast = isNewGenSide(1, -1);
  const bool southEast = isNewGenSide(1, 1);

  if (north || west || northWest)
    addValuesForColumn(BlendingData::getInsideIndex(0, 0), 0, 0);
  if (north) {
    for (int i = 1; i < BlendingData::kQuartsPerSection; ++i)
      addValuesForColumn(BlendingData::getInsideIndex(i, 0), 4 * i, 0);
  }
  if (west) {
    for (int i = 1; i < BlendingData::kQuartsPerSection; ++i)
      addValuesForColumn(BlendingData::getInsideIndex(0, i), 0, 4 * i);
  }
  if (east) {
    for (int i = 1; i < BlendingData::kQuartsPerSection; ++i) {
      addValuesForColumn(
          BlendingData::getOutsideIndex(BlendingData::kCellHorizontalMaxOutside, i),
          15, 4 * i);
    }
  }
  if (south) {
    for (int i = 0; i < BlendingData::kQuartsPerSection; ++i) {
      addValuesForColumn(
          BlendingData::getOutsideIndex(i, BlendingData::kCellHorizontalMaxOutside),
          4 * i, 15);
    }
  }
  if (east && northEast) {
    addValuesForColumn(
        BlendingData::getOutsideIndex(BlendingData::kCellHorizontalMaxOutside, 0),
        15, 0);
  }
  if (east && south && southEast) {
    addValuesForColumn(
        BlendingData::getOutsideIndex(BlendingData::kCellHorizontalMaxOutside,
                                      BlendingData::kCellHorizontalMaxOutside),
        15, 15);
  }
  out->hasCalculatedData = true;
  return out;
}

// Mirrors 26.1 `Blender.of(WorldGenRegion)`: builds a Blender from neighbor
// chunks carrying `BlendingData`. Fast-paths to nullptr (zero heap allocations)
// when no chunk in the blending neighborhood carries old-world blending data.
std::shared_ptr<const Blender>
buildBlenderForRegion(const WorldGenRegion *region, ChunkTicketPos centerPos) {
  if (region == nullptr)
    return nullptr;
  constexpr int kHeightRange = Blender::kHeightBlendingRangeChunks;
  constexpr int kDensityRange = Blender::kDensityBlendingRangeChunks;
  constexpr int kMaxDistSq = (kHeightRange + 1) * (kHeightRange + 1);
  std::shared_ptr<Blender> blender;
  for (int dx = -kHeightRange; dx <= kHeightRange; ++dx) {
    for (int dz = -kHeightRange; dz <= kHeightRange; ++dz) {
      if (dx * dx + dz * dz > kMaxDistSq)
        continue;
      const int cx = centerPos.x + dx;
      const int cz = centerPos.z + dz;
      const BaseChunk *nb =
          region->getChunkIfAllowed(cx, cz, ChunkStatusId::Empty);
      if (!nb || !nb->hasBlendingData())
        continue;
      auto data =
          std::static_pointer_cast<const BlendingData>(nb->blendingDataRaw());
      if (!data)
        continue;
      if (!data->hasCalculatedData)
        data = calculateBlendingDataFromChunk(*nb, *data, *region);
      if (!blender)
        blender = std::make_shared<Blender>();
      const bool includeDensity =
          dx >= -kDensityRange && dx <= kDensityRange &&
          dz >= -kDensityRange && dz <= kDensityRange;
      blender->addChunkData(cx, cz, std::move(data), includeDensity);
    }
  }
  return blender;
}

const NormalNoise &blenderShiftNoise() {
  static const NormalNoise kShiftNoise = []() {
    XoroshiroRandomSource rng(42ULL);
    return NormalNoise::create(rng, NoiseParameters{-3, {1.0, 1.0, 1.0, 0.0}});
  }();
  return kShiftNoise;
}

struct OldChunkBox {
  double offsetX = 0.0;
  double offsetZ = 0.0;
  double centerY = 0.0;
  double radiusY = 0.0;
};

// Mirrors 26.1 `Blender.addAroundOldChunksCarvingMaskFilter`:
// returns true and populates `outProtected` (in chunk-local [0..15, minY..maxY, 0..15])
// when the center chunk or any of its 8 immediate neighbors carries BlendingData.
bool buildOldChunksCarvingProtection(const WorldGenRegion &region,
                                     const ProtoChunk &chunk,
                                     CarvingMask &outProtected) {
  std::vector<OldChunkBox> boxes;
  const ChunkTicketPos cpos = chunk.pos();
  for (int dx = -1; dx <= 1; ++dx) {
    for (int dz = -1; dz <= 1; ++dz) {
      const BaseChunk *nb =
          (dx == 0 && dz == 0)
              ? static_cast<const BaseChunk *>(&chunk)
              : region.getChunkIfAllowed(cpos.x + dx, cpos.z + dz,
                                         ChunkStatusId::Empty);
      if (!nb || !nb->hasBlendingData())
        continue;
      auto data =
          std::static_pointer_cast<const BlendingData>(nb->blendingDataRaw());
      if (!data)
        continue;
      const double radiusY = static_cast<double>(data->sectionCount * 16) * 0.5;
      const double centerY =
          static_cast<double>(data->minSectionY * 16) + radiusY;
      boxes.push_back(OldChunkBox{static_cast<double>(dx * 16),
                                  static_cast<double>(dz * 16), centerY,
                                  radiusY});
    }
  }
  if (boxes.empty())
    return false;

  const NormalNoise &shiftNoise = blenderShiftNoise();
  const int minY = chunk.minY();
  const int maxY = chunk.maxY();
  for (int lx = 0; lx < 16; ++lx) {
    for (int lz = 0; lz < 16; ++lz) {
      for (int y = minY; y < maxY; ++y) {
        const double sx = static_cast<double>(lx) + 0.5 +
                          shiftNoise.getValue(lx, y, lz) * 4.0;
        const double sy = static_cast<double>(y) + 0.5 +
                          shiftNoise.getValue(y, lz, lx) * 4.0;
        const double sz = static_cast<double>(lz) + 0.5 +
                          shiftNoise.getValue(lz, lx, y) * 4.0;
        double closest = std::numeric_limits<double>::infinity();
        for (const OldChunkBox &box : boxes) {
          const double dx = std::max(0.0, std::abs(sx - 8.0 - box.offsetX) - 8.0);
          const double dy =
              std::max(0.0, std::abs(sy - box.centerY) - box.radiusY);
          const double dz = std::max(0.0, std::abs(sz - 8.0 - box.offsetZ) - 8.0);
          const double d = std::sqrt(dx * dx + dy * dy + dz * dz);
          if (d < closest)
            closest = d;
        }
        if (closest < 4.0)
          outProtected.set(lx, y, lz);
      }
    }
  }
  return true;
}

} // namespace

NoiseBasedChunkGenerator::NoiseBasedChunkGenerator(
    const WorldgenRegistries &registries, NoiseGeneratorSettings settings,
    std::shared_ptr<const BiomeSource> biomeSource, int levelMinY,
    int levelHeight)
    : registries_(registries), settings_(std::move(settings)),
      biomeSource_(std::move(biomeSource)),
      globalFluidPicker_(createFluidPicker(settings_)),
      levelMinY_(levelMinY == std::numeric_limits<int>::min() ? settings_.minY
                                                              : levelMinY),
      levelHeight_(levelHeight <= 0 ? settings_.height : levelHeight) {
  if (!biomeSource_) {
    throw std::invalid_argument(
        "NoiseBasedChunkGenerator requires non-null BiomeSource");
  }
  const auto possibleBiomes = biomeSource_->possibleBiomes();
  featuresPerStep_ = buildFeaturesPerStep(registries_, possibleBiomes);
  resolvedFeaturesPerStep_.resize(featuresPerStep_.size());
  for (std::size_t s = 0; s < featuresPerStep_.size(); ++s) {
    const auto &ids = featuresPerStep_[s].featureIds;
    resolvedFeaturesPerStep_[s].reserve(ids.size());
    for (const std::string &fid : ids)
      resolvedFeaturesPerStep_[s].push_back(registries_.findPlacedFeature(fid));
  }
  const std::size_t numBiomes = registries_.biomeCount();
  allowedBiomeMask_.assign(numBiomes, 0);
  biomeStepFeatureIndices_.resize(numBiomes);
  for (const std::string &allowedBiome : possibleBiomes) {
    const std::uint16_t bid = registries_.findBiomeId(allowedBiome);
    if (bid == WorldgenRegistries::kInvalidBiomeId || bid >= numBiomes)
      continue;
    allowedBiomeMask_[bid] = 1;
    const auto *bgi = registries_.biomeGenerationById(bid);
    if (!bgi)
      continue;
    for (std::size_t step = 0;
         step < featuresPerStep_.size() && step < bgi->features.size();
         ++step) {
      const auto &indexById = featuresPerStep_[step].indexById;
      auto &outIndices = biomeStepFeatureIndices_[bid][step];
      outIndices.clear();
      outIndices.reserve(bgi->features[step].size());
      for (const std::string &fid : bgi->features[step]) {
        if (auto it = indexById.find(fid); it != indexById.end())
          outIndices.push_back(it->second);
      }
    }
  }
  if (!possibleBiomes.empty()) {
    const BiomeGenerationSettings *firstBgi =
        registries_.findBiomeGeneration(possibleBiomes.front());
    if (firstBgi) {
      bool allSame = true;
      for (std::size_t i = 1; i < possibleBiomes.size(); ++i) {
        const BiomeGenerationSettings *bgi =
            registries_.findBiomeGeneration(possibleBiomes[i]);
        if (!bgi || bgi->resolvedCarvers != firstBgi->resolvedCarvers) {
          allSame = false;
          break;
        }
      }
      if (allSame) {
        hasUniformCarvers_ = true;
        uniformCarvers_ = firstBgi->resolvedCarvers;
      }
    }
  }
  const bool isNether = settings_.defaultBlockState.is(Blocks::NETHERRACK);
  const bool isEnd =
      dynamic_cast<const TheEndBiomeSource *>(biomeSource_.get()) != nullptr;
  if (isNether || isEnd) {
    setSpawnContext(SpawnContext{true, isNether, settings_.seaLevel, false});
  }
}

NoiseBasedChunkGenerator::~NoiseBasedChunkGenerator() = default;

FluidPicker NoiseBasedChunkGenerator::createFluidPicker(
    const NoiseGeneratorSettings &settings) {
  BlockState lava = BlockState("minecraft:lava");
  FluidStatus lavaStatus{-54, lava};
  const int seaLevel = settings.seaLevel;
  FluidStatus seaStatus{seaLevel, settings.defaultFluidState};
  const int cutoff = std::min(-54, seaLevel);
  FluidPicker picker;
  picker.lavaStatus = lavaStatus;
  picker.seaStatus = seaStatus;
  picker.cutoff = cutoff;
  return picker;
}

RandomState &
NoiseBasedChunkGenerator::randomStateForSeed(std::int64_t worldSeed) const {
  if (RandomState *fast = fastRandomState_.load(std::memory_order_acquire);
      fast != nullptr && fastRandomSeed_ == worldSeed) [[likely]] {
    return *fast;
  }
  std::lock_guard<std::mutex> lock(mutex_);
  auto it = randomStates_.find(worldSeed);
  if (it != randomStates_.end())
    return *it->second;
  auto rs = std::make_unique<RandomState>(
      RandomState::create(settings_, registries_, worldSeed));
  RandomState &ref = *rs;
  randomStates_.emplace(worldSeed, std::move(rs));
  if (fastRandomState_.load(std::memory_order_relaxed) == nullptr) {
    fastRandomSeed_ = worldSeed;
    fastRandomState_.store(&ref, std::memory_order_release);
  }
  return ref;
}

ChunkGeneratorStructureState &
NoiseBasedChunkGenerator::structureStateForSeed(std::int64_t worldSeed) const {
  if (ChunkGeneratorStructureState *fast =
          fastStructureState_.load(std::memory_order_acquire);
      fast != nullptr && fastStructureSeed_ == worldSeed) [[likely]] {
    return *fast;
  }
  RandomState &rs = randomStateForSeed(worldSeed);
  std::lock_guard<std::mutex> lock(mutex_);
  auto it = structureStates_.find(worldSeed);
  if (it != structureStates_.end())
    return *it->second;
  auto st = std::make_unique<ChunkGeneratorStructureState>(
      worldSeed, worldSeed, registries_, *biomeSource_, rs.sampler(),
      concentricRingsEnabled_);
  ChunkGeneratorStructureState &ref = *st;
  structureStates_.emplace(worldSeed, std::move(st));
  if (fastStructureState_.load(std::memory_order_relaxed) == nullptr) {
    fastStructureSeed_ = worldSeed;
    fastStructureState_.store(&ref, std::memory_order_release);
  }
  return ref;
}

void NoiseBasedChunkGenerator::setConcentricRingsEnabled(bool enabled) {
  std::lock_guard<std::mutex> lock(mutex_);
  concentricRingsEnabled_ = enabled;
  fastStructureState_.store(nullptr, std::memory_order_release);
  structureStates_.clear();
}

void NoiseBasedChunkGenerator::setBaseHeightOverride(
    std::function<int(int, int, HeightmapType)> fn) {
  baseHeightOverride_ = std::move(fn);
}

void NoiseBasedChunkGenerator::setBaseColumnOverride(
    std::function<std::vector<BlockState>(int, int)> fn) {
  baseColumnOverride_ = std::move(fn);
}

std::shared_ptr<const NoiseBasedChunkGenerator::StructureStartsMap>
NoiseBasedChunkGenerator::structureStartsAt(ChunkTicketPos chunkPos,
                                            std::int64_t worldSeed) const {
  static const auto kEmptyStarts = std::make_shared<const StructureStartsMap>();
  ChunkGeneratorStructureState &structState = structureStateForSeed(worldSeed);

  // Lock-free fast-path: ~96% of chunks match zero StructureSet placements.
  // Avoid shard mutex contention and LRU eviction of real structures.
  const StructureSetDefinition *matchingStack[32];
  std::size_t matchCount = 0;
  std::vector<const StructureSetDefinition *> matchingOverflow;
  for (const StructureSetDefinition *set : structState.possibleStructureSets()) {
    if (!structState.isStructureChunk(*set, chunkPos.x, chunkPos.z))
      continue;
    if (matchCount < std::size(matchingStack)) {
      matchingStack[matchCount++] = set;
    } else {
      matchingOverflow.push_back(set);
    }
  }
  if (matchCount == 0) [[likely]] {
    return kEmptyStarts;
  }

  const CarverBiomeKey key{worldSeed, chunkPos.x, chunkPos.z};
  const std::size_t shardIdx = CarverBiomeKeyHash{}(key) & 31u;
  auto &shard = structureStartsCache_[shardIdx];
  std::promise<std::shared_ptr<const StructureStartsMap>> promise;
  {
    std::lock_guard<std::mutex> lock(shard.mutex);
    if (auto found = shard.map.find(key); found != shard.map.end())
      return found->second;
    if (auto inflight = shard.inFlight.find(key);
        inflight != shard.inFlight.end()) {
      auto fut = inflight->second;
      shard.mutex.unlock();
      try {
        auto res = fut.get();
        shard.mutex.lock();
        return res;
      } catch (...) {
        shard.mutex.lock();
        throw;
      }
    }
    shard.inFlight.emplace(key, promise.get_future().share());
  }

  auto finishGuard = [&shard, &key, &promise](
                         std::shared_ptr<const StructureStartsMap> result) {
    {
      std::lock_guard<std::mutex> lock(shard.mutex);
      auto [it, inserted] = shard.map.emplace(key, result);
      if (inserted) {
        shard.order.push_back(key);
        constexpr std::size_t kMaxEntriesPerShard = 256;
        while (shard.order.size() > kMaxEntriesPerShard) {
          shard.map.erase(shard.order.front());
          shard.order.pop_front();
        }
      } else {
        result = it->second;
      }
      shard.inFlight.erase(key);
    }
    promise.set_value(result);
    return result;
  };

  try {
    RandomState &rs = randomStateForSeed(worldSeed);
    StructureStartsMap computed;
    const ClampedHeightRange clamped = clampHeightRange(
        settings_.minY, settings_.height, levelMinY_, levelHeight_);

    auto processSet = [&](const StructureSetDefinition *set) {
      auto tryGenerate = [&](const std::string &structId) -> bool {
        const StructureDefinition *def = registries_.findStructure(structId);
        if (!def)
          return false;
        auto startOpt = generateStructureStart(
            *def, *this, rs, structState, worldSeed, chunkPos, clamped.minY,
            clamped.height);
        if (startOpt && startOpt->isValid()) {
          computed[structId] = std::move(*startOpt);
          return true;
        }
        return false;
      };

      if (set->structures.size() == 1) {
        (void)tryGenerate(set->structures.front().structureId);
      } else if (!set->structures.empty()) {
        std::vector<StructureSelectionEntry> options = set->structures;
        LegacyRandomSource rng(0);
        worldgen_random::setLargeFeatureSeed(rng, worldSeed, chunkPos.x,
                                             chunkPos.z);
        int totalWeight = 0;
        for (const auto &opt : options)
          totalWeight += opt.weight;
        while (!options.empty() && totalWeight > 0) {
          int roll = rng.nextInt(totalWeight);
          std::size_t idx = 0;
          for (; idx < options.size(); ++idx) {
            roll -= options[idx].weight;
            if (roll < 0)
              break;
          }
          if (idx >= options.size())
            break;
          const StructureSelectionEntry selected = options[idx];
          if (tryGenerate(selected.structureId))
            break;
          options.erase(options.begin() + static_cast<std::ptrdiff_t>(idx));
          totalWeight -= selected.weight;
        }
      }
    };

    for (std::size_t i = 0; i < matchCount; ++i)
      processSet(matchingStack[i]);
    for (const StructureSetDefinition *set : matchingOverflow)
      processSet(set);

    auto result = computed.empty()
                      ? kEmptyStarts
                      : std::make_shared<const StructureStartsMap>(
                            std::move(computed));
    return finishGuard(std::move(result));
  } catch (...) {
    {
      std::lock_guard<std::mutex> lock(shard.mutex);
      shard.inFlight.erase(key);
    }
    promise.set_exception(std::current_exception());
    throw;
  }
}

void NoiseBasedChunkGenerator::createStructures(ProtoChunk &chunk,
                                                std::int64_t worldSeed) {
  ChunkStructureData &chunkData = chunkStructureData(chunk);
  if (generateStructuresEnabled()) {
    const auto starts = structureStartsAt(chunk.pos(), worldSeed);
    const bool upgrading = chunk.isUpgrading();
    const int genMinY = chunk.generationMinY();
    const int genMaxYExcl = chunk.generationMaxY();
    for (const auto &[structId, start] : *starts) {
      if (!start.isValid() || chunkData.starts.contains(structId))
        continue;
      // 对齐 Java 26.1 `ProtoChunk.setStartForStructure` (lines 208-219)：
      // 升级中的旧区块只保留完全落在 `generationMinY..generationMaxY` ([-64, -1]) 内的结构起点。
      if (upgrading) {
        const BoundingBox bb = start.calculateBoundingBox();
        if (bb.minY < genMinY || bb.maxY >= genMaxYExcl)
          continue;
      }
      chunkData.starts[structId] = start;
    }
  }
  chunkData.startsPopulated = true;
}

void NoiseBasedChunkGenerator::createReferences(WorldGenRegion &region,
                                                ProtoChunk &chunk) {
  const ChunkTicketPos center = chunk.pos();
  const int bx0 = center.x << 4;
  const int bz0 = center.z << 4;
  ChunkStructureData &targetData = chunkStructureData(chunk);
  const std::int64_t worldSeed = region.seed();

  auto collectFromStarts = [&](const StructureStartsMap &starts,
                               ChunkTicketPos srcPos) {
    for (const auto &[structId, start] : starts) {
      if (!start.isValid())
        continue;
      const BoundingBox bb = start.calculateBoundingBox();
      if (bb.intersectsXZ(bx0, bz0, bx0 + 15, bz0 + 15)) {
        auto &refs = targetData.references[structId];
        if (std::find(refs.begin(), refs.end(), srcPos) == refs.end()) {
          refs.push_back(srcPos);
        }
      }
    }
  };

  for (int sx = center.x - 8; sx <= center.x + 8; ++sx) {
    for (int sz = center.z - 8; sz <= center.z + 8; ++sz) {
      const ChunkTicketPos srcPos{sx, sz};
      if (const BaseChunk *nb = region.getChunkIfAllowed(
              sx, sz, ChunkStatusId::StructureStarts)) {
        if (const ChunkStructureData *srcData = findChunkStructureData(*nb);
            srcData && !srcData->starts.empty()) {
          collectFromStarts(srcData->starts, srcPos);
        }
        continue;
      }
      if (!generateStructuresEnabled())
        continue;
      const auto srcStarts = structureStartsAt(srcPos, worldSeed);
      if (!srcStarts->empty())
        collectFromStarts(*srcStarts, srcPos);
    }
  }
  targetData.referencesPopulated = true;
}

NoiseChunk &
NoiseBasedChunkGenerator::getOrCreateNoiseChunk(ProtoChunk &chunk,
                                                RandomState &rs,
                                                std::int64_t worldSeed,
                                                const WorldGenRegion *region,
                                                bool requireTerrain) const {
  const bool upgrading = chunk.isUpgrading();
  const int genMinY =
      upgrading ? std::max(chunk.minY(), chunk.generationMinY()) : chunk.minY();
  const int genMaxY =
      upgrading ? std::min(chunk.maxY(), chunk.generationMaxY()) : chunk.maxY();
  const int clampedMinY = std::max(settings_.minY, genMinY);
  const int clampedTop = std::min(settings_.minY + settings_.height, genMaxY);
  const int clampedHeight = std::max(0, clampedTop - clampedMinY);

  auto *cached = static_cast<NoiseChunk *>(chunk.cachedNoiseChunkRaw());
  if (cached != nullptr) {
    const bool heightMatches =
        !upgrading ||
        (cached->cellNoiseMinY() * cached->cellHeight() == clampedMinY &&
         cached->cellCountY() * cached->cellHeight() == clampedHeight);
    if (!heightMatches) {
      chunk.setCachedNoiseChunkRaw(
          BaseChunk::OpaqueUniquePtr(nullptr, +[](void *) {}));
      cached = nullptr;
    } else if (!requireTerrain || cached->isTerrainInitialized()) {
      return *cached;
    }
  }

  DensityNodePtr beardifierNode;
  if (requireTerrain && region != nullptr) {
    std::vector<std::shared_ptr<const StructureStartsMap>> pinnedStarts;
    std::vector<const StructureStart *> starts;
    const ChunkTicketPos cpos = chunk.pos();
    if (const ChunkStructureData *refData = findChunkStructureData(chunk);
        refData && refData->referencesPopulated) {
      for (const auto &[structId, startChunks] : refData->references) {
        for (const ChunkTicketPos &startPos : startChunks) {
          if (const BaseChunk *nb = region->getChunkIfAllowed(
                  startPos.x, startPos.z, ChunkStatusId::StructureStarts)) {
            if (const ChunkStructureData *srcData = findChunkStructureData(*nb)) {
              if (auto it = srcData->starts.find(structId);
                  it != srcData->starts.end() && it->second.isValid()) {
                starts.push_back(&it->second);
              }
            }
            continue;
          }
          if (!generateStructuresEnabled())
            continue;
          auto srcStarts = structureStartsAt(startPos, worldSeed);
          if (auto it = srcStarts->find(structId);
              it != srcStarts->end() && it->second.isValid()) {
            starts.push_back(&it->second);
            pinnedStarts.push_back(std::move(srcStarts));
          }
        }
      }
    } else {
      for (int sx = cpos.x - 8; sx <= cpos.x + 8; ++sx) {
        for (int sz = cpos.z - 8; sz <= cpos.z + 8; ++sz) {
          if (const BaseChunk *nb = region->getChunkIfAllowed(
                  sx, sz, ChunkStatusId::StructureStarts)) {
            if (const ChunkStructureData *srcData = findChunkStructureData(*nb)) {
              for (const auto &[_, start] : srcData->starts) {
                if (start.isValid())
                  starts.push_back(&start);
              }
            }
            continue;
          }
          if (!generateStructuresEnabled())
            continue;
          auto srcStarts = structureStartsAt({sx, sz}, worldSeed);
          if (srcStarts->empty())
            continue;
          for (const auto &[_, start] : *srcStarts) {
            if (start.isValid())
              starts.push_back(&start);
          }
          pinnedStarts.push_back(std::move(srcStarts));
        }
      }
    }
    if (!starts.empty()) {
      auto bf = Beardifier::forChunk(starts, cpos);
      if (!bf->isEmpty()) {
        beardifierNode = density_functions::custom(std::move(bf), -1e9, 1e9);
      }
    }
  }

  std::shared_ptr<const Blender> blender =
      buildBlenderForRegion(region, chunk.pos());

  if (cached != nullptr) {
    cached->ensureTerrainInitialized(rs, settings_, globalFluidPicker_,
                                     std::move(beardifierNode),
                                     std::move(blender));
    return *cached;
  }

  std::unique_ptr<NoiseChunk> created;
  if (upgrading) {
    const int cw = settings_.sizeHorizontal * 4;
    const int cellCountXZ = 16 / cw;
    created = std::make_unique<NoiseChunk>(
        cellCountXZ, rs, chunk.pos().x * 16, chunk.pos().z * 16, clampedMinY,
        clampedHeight, settings_.sizeHorizontal, settings_.sizeVertical,
        settings_, requireTerrain ? globalFluidPicker_ : FluidPicker{},
        requireTerrain ? std::move(beardifierNode) : DensityNodePtr{},
        requireTerrain, /*isColumn=*/false, std::move(blender));
  } else {
    created = requireTerrain
                  ? NoiseChunk::forChunk(chunk, rs, settings_,
                                         globalFluidPicker_,
                                         std::move(beardifierNode),
                                         std::move(blender))
                  : NoiseChunk::forChunkBiomes(chunk, rs, settings_,
                                               std::move(blender));
  }
  NoiseChunk *raw = created.release();
  chunk.setCachedNoiseChunkRaw(
      BaseChunk::OpaqueUniquePtr(raw, &deleteNoiseChunk));
  return *raw;
}

void NoiseBasedChunkGenerator::createBiomes(WorldGenRegion &region,
                                            ProtoChunk &chunk,
                                            std::int64_t worldSeed) {
  const int sectionCount = chunk.sectionCount();
  const int quartMinX = chunk.pos().x << 2;
  const int quartMinZ = chunk.pos().z << 2;
  const int minSectionY = chunk.minSectionY();

  const bool upgrading = chunk.isUpgrading();
  const int genMinSec =
      upgrading ? std::max(minSectionY, chunk.generationMinY() >> 4)
                : minSectionY;
  const int genMaxSecExcl =
      upgrading ? std::min(minSectionY + sectionCount,
                           (chunk.generationMaxY() + 15) >> 4)
                : (minSectionY + sectionCount);
  const int startSecIdx = std::max(0, genMinSec - minSectionY);
  const int endSecIdx =
      std::clamp(genMaxSecExcl - minSectionY, startSecIdx, sectionCount);
  if (startSecIdx >= endSecIdx)
    return;

  const BiomeId lushCavesId =
      upgrading ? internBiomeId("minecraft:lush_caves") : kDefaultBiomeId;
  const BiomeId dripstoneCavesId =
      upgrading ? internBiomeId("minecraft:dripstone_caves") : kDefaultBiomeId;
  const BiomeId deepDarkId =
      upgrading ? internBiomeId("minecraft:deep_dark") : kDefaultBiomeId;
  // 对齐 Java 26.1 `BelowZeroRetrogen.getBiomeResolver` (lines 96-106)：
  // 升级旧区块时仅保留 3 个地下洞穴群系，其余均继承原区块 quartY=0 处的既有群系。
  auto applyRetrogenBiome = [&](int quartX, int quartZ,
                                BiomeId candidate) -> BiomeId {
    if (!upgrading)
      return candidate;
    if (candidate == lushCavesId || candidate == dripstoneCavesId ||
        candidate == deepDarkId) {
      return candidate;
    }
    return internBiomeId(chunk.getNoiseBiome(quartX, 0, quartZ));
  };

  if (const auto *fbs =
          dynamic_cast<const FixedBiomeSource *>(biomeSource_.get())) {
    const ClimateSampler emptySampler{};
    const BiomeId fixedBiomeId =
        fbs->getNoiseBiomeId(0, 0, 0, emptySampler);
    std::shared_ptr<const Blender> fixedBlender =
        buildBlenderForRegion(&region, chunk.pos());
    if (!upgrading && (!fixedBlender || fixedBlender->isEmpty())) {
      for (int secIdx = startSecIdx; secIdx < endSecIdx; ++secIdx)
        chunk.biomeSections[static_cast<std::size_t>(secIdx)].fill(fixedBiomeId);
      return;
    }
    for (int secIdx = startSecIdx; secIdx < endSecIdx; ++secIdx) {
      auto biomes = chunk.biomes(secIdx, chunk.defaultBiome());
      const int quartMinY = (minSectionY + secIdx) << 2;
      for (int qx = 0; qx < 4; ++qx) {
        for (int qz = 0; qz < 4; ++qz) {
          for (int qy = 0; qy < 4; ++qy) {
            BiomeId resolved = fixedBiomeId;
            if (fixedBlender && !fixedBlender->isEmpty()) {
              if (auto blended = fixedBlender->blendBiome(
                      quartMinX + qx, quartMinY + qy, quartMinZ + qz)) {
                resolved = internBiomeId(*blended);
              }
            }
            biomes.set(qx, qy, qz,
                       applyRetrogenBiome(quartMinX + qx, quartMinZ + qz,
                                          resolved));
          }
        }
      }
    }
    return;
  }

  RandomState &rs = randomStateForSeed(worldSeed);
  NoiseChunk &nc = getOrCreateNoiseChunk(chunk, rs, worldSeed, &region,
                                         /*requireTerrain=*/false);
  ClimateSampler sampler =
      nc.cachedClimateSampler(rs.router(), settings_.spawnTarget);
  const Blender *activeBlend = nc.activeBlender();
  const std::uint8_t yMask = sampler.yDependentMask;

  if (const auto *mnbs =
          dynamic_cast<const MultiNoiseBiomeSource *>(biomeSource_.get())) {
    std::array<std::array<BiomeId, 64>, kSectionCapacity> secCells{};
    const int cappedStart = std::min(startSecIdx, kSectionCapacity);
    const int cappedEnd = std::min(endSecIdx, kSectionCapacity);
    const int cappedRange = cappedEnd - cappedStart;
    for (int qx = 0; qx < 4; ++qx) {
      const int quartX = quartMinX + qx;
      const int blockX = quartX * 4;
      for (int qz = 0; qz < 4; ++qz) {
        const int quartZ = quartMinZ + qz;
        const int blockZ = quartZ * 4;
        const int minBlockY = ((minSectionY + cappedStart) << 4);

        const float baseT =
            ((yMask & (1u << 0u)) == 0 && sampler.temperature)
                ? static_cast<float>(
                      sampler.temperature->compute(blockX, minBlockY, blockZ))
                : 0.0f;
        const float baseH =
            ((yMask & (1u << 1u)) == 0 && sampler.humidity)
                ? static_cast<float>(
                      sampler.humidity->compute(blockX, minBlockY, blockZ))
                : 0.0f;
        const float baseC =
            ((yMask & (1u << 2u)) == 0 && sampler.continentalness)
                ? static_cast<float>(sampler.continentalness->compute(
                      blockX, minBlockY, blockZ))
                : 0.0f;
        const float baseE =
            ((yMask & (1u << 3u)) == 0 && sampler.erosion)
                ? static_cast<float>(
                      sampler.erosion->compute(blockX, minBlockY, blockZ))
                : 0.0f;
        const float baseD =
            ((yMask & (1u << 4u)) == 0 && sampler.depth)
                ? static_cast<float>(
                      sampler.depth->compute(blockX, minBlockY, blockZ))
                : 0.0f;
        const float baseW =
            ((yMask & (1u << 5u)) == 0 && sampler.weirdness)
                ? static_cast<float>(
                      sampler.weirdness->compute(blockX, minBlockY, blockZ))
                : 0.0f;

        const ClimateTargetPoint basePoint =
            ClimateTargetPoint::make(baseT, baseH, baseC, baseE, baseD, baseW);
        if (yMask == 0) {
          const BiomeId bid = mnbs->getNoiseBiomeId(basePoint);
          for (int secIdx = cappedStart; secIdx < cappedEnd; ++secIdx) {
            auto &cells = secCells[static_cast<std::size_t>(secIdx)];
            const int quartMinY = (minSectionY + secIdx) << 2;
            for (int qy = 0; qy < 4; ++qy) {
              BiomeId resolved = bid;
              if (activeBlend != nullptr) {
                if (auto blended =
                        activeBlend->blendBiome(quartX, quartMinY + qy, quartZ))
                  resolved = internBiomeId(*blended);
              }
              cells[BiomePaletteContainer::index(qx, qy, qz)] =
                  applyRetrogenBiome(quartX, quartZ, resolved);
            }
          }
          continue;
        }

        if (yMask == (1u << 4u) && sampler.depth) {
          constexpr std::size_t kMaxQuartsY =
              static_cast<std::size_t>(kSectionCapacity) * 4u;
          std::array<std::int64_t, kMaxQuartsY> depths{};
          std::array<std::size_t, kMaxQuartsY> valueIndices{};
          const std::size_t totalQuarts =
              static_cast<std::size_t>(cappedRange) * 4u;
          std::size_t q = 0;
          for (int secIdx = cappedStart; secIdx < cappedEnd; ++secIdx) {
            const int quartMinY = (minSectionY + secIdx) << 2;
            for (int qy = 0; qy < 4; ++qy) {
              const int blockY = (quartMinY + qy) * 4;
              depths[q++] = quantizeClimateCoord(static_cast<float>(
                  sampler.depth->compute(blockX, blockY, blockZ)));
            }
          }
          const auto &params = mnbs->parameters();
          params.findValueIndicesForDepthColumn(basePoint, depths.data(),
                                                totalQuarts,
                                                valueIndices.data());
          q = 0;
          for (int secIdx = cappedStart; secIdx < cappedEnd; ++secIdx) {
            auto &cells = secCells[static_cast<std::size_t>(secIdx)];
            const int quartMinY = (minSectionY + secIdx) << 2;
            for (int qy = 0; qy < 4; ++qy) {
              BiomeId resolved = mnbs->valueBiomeIdAt(valueIndices[q++]);
              if (activeBlend != nullptr) {
                if (auto blended =
                        activeBlend->blendBiome(quartX, quartMinY + qy, quartZ))
                  resolved = internBiomeId(*blended);
              }
              cells[BiomePaletteContainer::index(qx, qy, qz)] =
                  applyRetrogenBiome(quartX, quartZ, resolved);
            }
          }
          continue;
        }

        for (int secIdx = cappedStart; secIdx < cappedEnd; ++secIdx) {
          auto &cells = secCells[static_cast<std::size_t>(secIdx)];
          const int quartMinY = (minSectionY + secIdx) << 2;
          for (int qy = 0; qy < 4; ++qy) {
            if (activeBlend != nullptr) {
              if (auto blended =
                      activeBlend->blendBiome(quartX, quartMinY + qy, quartZ)) {
                cells[BiomePaletteContainer::index(qx, qy, qz)] =
                    applyRetrogenBiome(quartX, quartZ, internBiomeId(*blended));
                continue;
              }
            }
            const int blockY = (quartMinY + qy) * 4;
            ClimateTargetPoint pt = basePoint;
            if ((yMask & (1u << 0u)) && sampler.temperature)
              pt.temperature = quantizeClimateCoord(static_cast<float>(
                  sampler.temperature->compute(blockX, blockY, blockZ)));
            if ((yMask & (1u << 1u)) && sampler.humidity)
              pt.humidity = quantizeClimateCoord(static_cast<float>(
                  sampler.humidity->compute(blockX, blockY, blockZ)));
            if ((yMask & (1u << 2u)) && sampler.continentalness)
              pt.continentalness = quantizeClimateCoord(static_cast<float>(
                  sampler.continentalness->compute(blockX, blockY, blockZ)));
            if ((yMask & (1u << 3u)) && sampler.erosion)
              pt.erosion = quantizeClimateCoord(static_cast<float>(
                  sampler.erosion->compute(blockX, blockY, blockZ)));
            if ((yMask & (1u << 4u)) && sampler.depth)
              pt.depth = quantizeClimateCoord(static_cast<float>(
                  sampler.depth->compute(blockX, blockY, blockZ)));
            if ((yMask & (1u << 5u)) && sampler.weirdness)
              pt.weirdness = quantizeClimateCoord(static_cast<float>(
                  sampler.weirdness->compute(blockX, blockY, blockZ)));
            cells[BiomePaletteContainer::index(qx, qy, qz)] =
                applyRetrogenBiome(quartX, quartZ, mnbs->getNoiseBiomeId(pt));
          }
        }
      }
    }

    for (int secIdx = cappedStart; secIdx < cappedEnd; ++secIdx) {
      chunk.biomeSections[static_cast<std::size_t>(secIdx)] =
          BiomePalettedContainer::fromValues(
              secCells[static_cast<std::size_t>(secIdx)]);
    }
    return;
  }

  for (int qx = 0; qx < 4; ++qx) {
    for (int qz = 0; qz < 4; ++qz) {
      for (int secIdx = startSecIdx; secIdx < endSecIdx; ++secIdx) {
        auto biomes = chunk.biomes(secIdx, chunk.defaultBiome());
        const int quartMinY = (minSectionY + secIdx) << 2;
        for (int qy = 0; qy < 4; ++qy) {
          BiomeId bid = kDefaultBiomeId;
          if (activeBlend != nullptr) {
            if (auto blended = activeBlend->blendBiome(
                    quartMinX + qx, quartMinY + qy, quartMinZ + qz)) {
              bid = internBiomeId(*blended);
              biomes.set(qx, qy, qz,
                         applyRetrogenBiome(quartMinX + qx, quartMinZ + qz,
                                            bid));
              continue;
            }
          }
          bid = biomeSource_->getNoiseBiomeId(quartMinX + qx, quartMinY + qy,
                                              quartMinZ + qz, sampler);
          biomes.set(qx, qy, qz,
                     applyRetrogenBiome(quartMinX + qx, quartMinZ + qz, bid));
        }
      }
    }
  }
}

namespace {

template <int FixedW, int FixedH>
void fillFromNoiseCells(NoiseChunk &nc, ProtoChunk &chunk,
                        const BlockState &defaultBlock, int runtimeW,
                        int runtimeH) {
  const int cellW = FixedW > 0 ? FixedW : runtimeW;
  const int cellH = FixedH > 0 ? FixedH : runtimeH;
  const int cellCountXZ = nc.cellCountXZ();
  const int cellCountY = nc.cellCountY();
  const int cellMinY = nc.cellNoiseMinY();
  const int chunkStartBlockX = chunk.pos().x << 4;
  const int chunkStartBlockZ = chunk.pos().z << 4;

  Aquifer &aquifer = nc.aquifer();
  const bool defaultIsAir = defaultBlock.isAir();
  const bool defaultBlocksMotion = blocksMotion(defaultBlock);
  const bool defaultIsFluid =
      !defaultIsAir && blockStateHasFluid(defaultBlock.id());
  const bool sectionAligned =
      (FixedH == 4 || FixedH == 8) && ((chunk.minY() & 15) == 0);

  Heightmap &oceanFloor =
      chunk.getOrCreateHeightmapUnprimed(HeightmapType::OceanFloorWG);
  Heightmap &worldSurface =
      chunk.getOrCreateHeightmapUnprimed(HeightmapType::WorldSurfaceWG);

  const double invW =
      FixedW > 0 ? (1.0 / static_cast<double>(FixedW > 0 ? FixedW : 1))
                 : (1.0 / static_cast<double>(runtimeW));
  const double invH =
      FixedH > 0 ? (1.0 / static_cast<double>(FixedH > 0 ? FixedH : 1))
                 : (1.0 / static_cast<double>(runtimeH));

  constexpr int kMaxStackCellW = FixedW > 0 ? FixedW : 16;

  for (int cellXIndex = 0; cellXIndex < cellCountXZ; ++cellXIndex) {
    nc.advanceCellX(cellXIndex);
    for (int cellZIndex = 0; cellZIndex < cellCountXZ; ++cellZIndex) {
      int surfTop[kMaxStackCellW][kMaxStackCellW];
      int oceanTop[kMaxStackCellW][kMaxStackCellW];
      bool hasSurf[kMaxStackCellW][kMaxStackCellW]{};
      bool hasOcean[kMaxStackCellW][kMaxStackCellW]{};
      const bool useStackHm = (cellW <= kMaxStackCellW);

      int lastSectionIndex = chunk.sectionCount() - 1;
      ProtoChunkSection *section = &chunk.section(lastSectionIndex);
      auto blockGetter = [&chunk](int lx, int py, int lz) {
        return chunk.getBlockState(lx, py, lz);
      };

      const bool fastCell =
          !nc.hasPostDensityInterpolators() && nc.hasDirectFinalCellCache();
      const std::span<const double> cellVals = nc.directFinalCellValues();

      for (int cellYIndex = cellCountY - 1; cellYIndex >= 0; --cellYIndex) {
        const int basePosY = (cellMinY + cellYIndex) * cellH;
        if (nc.isCellProvedAir(cellYIndex, cellZIndex, basePosY)) {
          continue;
        }
        nc.selectCellYZ(cellYIndex, cellZIndex);
        if constexpr (FixedH == 4 || FixedH == 8) {
          if (sectionAligned) {
            section = &chunk.section(chunk.sectionIndex(basePosY));
          }
        }
        if (fastCell) {
          const std::size_t strideY = static_cast<std::size_t>(cellW * cellW);
          for (int xInCell = 0; xInCell < cellW; ++xInCell) {
            const int localX = (cellXIndex * cellW + xInCell) & 15;
            const int posX = chunkStartBlockX + cellXIndex * cellW + xInCell;
            for (int zInCell = 0; zInCell < cellW; ++zInCell) {
              const int localZ = (cellZIndex * cellW + zInCell) & 15;
              const int posZ = chunkStartBlockZ + cellZIndex * cellW + zInCell;
              std::size_t cellIdx =
                  static_cast<std::size_t>(xInCell * cellW + zInCell);
              for (int yInCell = cellH - 1; yInCell >= 0;
                   --yInCell, cellIdx += strideY) {
                const int posY = basePosY + yInCell;
                const int localY = posY & 15;
                if (!sectionAligned) {
                  const int sectionIndex = chunk.sectionIndex(posY);
                  if (lastSectionIndex != sectionIndex) {
                    lastSectionIndex = sectionIndex;
                    section = &chunk.section(sectionIndex);
                  }
                }
                nc.advanceVoxelCounter();
                const std::optional<BlockState> optState =
                    nc.computeSubstanceFast(posX, posY, posZ,
                                            cellVals[cellIdx]);
                if (!optState.has_value()) {
                  if (defaultIsAir)
                    continue;
                  section->setBlockState(localX, localY, localZ, defaultBlock);
                  if (useStackHm) {
                    if (!hasSurf[xInCell][zInCell]) {
                      hasSurf[xInCell][zInCell] = true;
                      surfTop[xInCell][zInCell] = posY + 1;
                    }
                    if (defaultBlocksMotion && !hasOcean[xInCell][zInCell]) {
                      hasOcean[xInCell][zInCell] = true;
                      oceanTop[xInCell][zInCell] = posY + 1;
                    }
                  } else {
                    oceanFloor.update(localX, posY, localZ, defaultBlock,
                                      blockGetter);
                    worldSurface.update(localX, posY, localZ, defaultBlock,
                                        blockGetter);
                  }
                  if (defaultIsFluid && aquifer.shouldScheduleFluidUpdate()) {
                    chunk.markPosForPostprocessing(posX, posY, posZ);
                  }
                } else {
                  const BlockState &state = *optState;
                  if (state.isAir())
                    continue;
                  section->setBlockState(localX, localY, localZ, state);
                  if (useStackHm) {
                    if (!hasSurf[xInCell][zInCell]) {
                      hasSurf[xInCell][zInCell] = true;
                      surfTop[xInCell][zInCell] = posY + 1;
                    }
                    if (!hasOcean[xInCell][zInCell] && blocksMotion(state)) {
                      hasOcean[xInCell][zInCell] = true;
                      oceanTop[xInCell][zInCell] = posY + 1;
                    }
                  } else {
                    oceanFloor.update(localX, posY, localZ, state, blockGetter);
                    worldSurface.update(localX, posY, localZ, state,
                                        blockGetter);
                  }
                  if (blockStateHasFluid(state.id()) &&
                      aquifer.shouldScheduleFluidUpdate()) {
                    chunk.markPosForPostprocessing(posX, posY, posZ);
                  }
                }
              }
            }
          }
          continue;
        }
        for (int yInCell = cellH - 1; yInCell >= 0; --yInCell) {
          const int posY = basePosY + yInCell;
          const int localY = posY & 15;
          if (!sectionAligned) {
            const int sectionIndex = chunk.sectionIndex(posY);
            if (lastSectionIndex != sectionIndex) {
              lastSectionIndex = sectionIndex;
              section = &chunk.section(sectionIndex);
            }
          }
          const double factorY = FixedH > 0
                                     ? static_cast<double>(yInCell) * invH
                                     : static_cast<double>(yInCell) /
                                           static_cast<double>(cellH);
          nc.updateForY(posY, factorY);
          for (int xInCell = 0; xInCell < cellW; ++xInCell) {
            const int localX = (cellXIndex * cellW + xInCell) & 15;
            const int posX = chunkStartBlockX + cellXIndex * cellW + xInCell;
            const double factorX = FixedW > 0
                                       ? static_cast<double>(xInCell) * invW
                                       : static_cast<double>(xInCell) /
                                             static_cast<double>(cellW);
            nc.updateForX(posX, factorX);
            for (int zInCell = 0; zInCell < cellW; ++zInCell) {
              const int localZ = (cellZIndex * cellW + zInCell) & 15;
              const int posZ = chunkStartBlockZ + cellZIndex * cellW + zInCell;
              const double factorZ = FixedW > 0
                                         ? static_cast<double>(zInCell) * invW
                                         : static_cast<double>(zInCell) /
                                               static_cast<double>(cellW);
              nc.updateForZ(posZ, factorZ);
              const std::optional<BlockState> optState =
                  nc.getInterpolatedState();
              if (!optState.has_value()) {
                if (defaultIsAir)
                  continue;
                section->setBlockState(localX, localY, localZ, defaultBlock);
                if (useStackHm) {
                  if (!hasSurf[xInCell][zInCell]) {
                    hasSurf[xInCell][zInCell] = true;
                    surfTop[xInCell][zInCell] = posY + 1;
                  }
                  if (defaultBlocksMotion && !hasOcean[xInCell][zInCell]) {
                    hasOcean[xInCell][zInCell] = true;
                    oceanTop[xInCell][zInCell] = posY + 1;
                  }
                } else {
                  oceanFloor.update(localX, posY, localZ, defaultBlock,
                                    blockGetter);
                  worldSurface.update(localX, posY, localZ, defaultBlock,
                                      blockGetter);
                }
                if (defaultIsFluid && aquifer.shouldScheduleFluidUpdate()) {
                  chunk.markPosForPostprocessing(posX, posY, posZ);
                }
              } else {
                const BlockState &state = *optState;
                if (state.isAir())
                  continue;
                section->setBlockState(localX, localY, localZ, state);
                if (useStackHm) {
                  if (!hasSurf[xInCell][zInCell]) {
                    hasSurf[xInCell][zInCell] = true;
                    surfTop[xInCell][zInCell] = posY + 1;
                  }
                  if (!hasOcean[xInCell][zInCell] && blocksMotion(state)) {
                    hasOcean[xInCell][zInCell] = true;
                    oceanTop[xInCell][zInCell] = posY + 1;
                  }
                } else {
                  oceanFloor.update(localX, posY, localZ, state, blockGetter);
                  worldSurface.update(localX, posY, localZ, state, blockGetter);
                }
                if (blockStateHasFluid(state.id()) &&
                    aquifer.shouldScheduleFluidUpdate()) {
                  chunk.markPosForPostprocessing(posX, posY, posZ);
                }
              }
            }
          }
        }
      }

      if (useStackHm) {
        for (int xInCell = 0; xInCell < cellW; ++xInCell) {
          const int localX = (cellXIndex * cellW + xInCell) & 15;
          for (int zInCell = 0; zInCell < cellW; ++zInCell) {
            const int localZ = (cellZIndex * cellW + zInCell) & 15;
            if (hasSurf[xInCell][zInCell]) {
              worldSurface.raiseHeight(localX, localZ, surfTop[xInCell][zInCell]);
            }
            if (hasOcean[xInCell][zInCell]) {
              oceanFloor.raiseHeight(localX, localZ, oceanTop[xInCell][zInCell]);
            }
          }
        }
      }
    }
    nc.swapSlices();
  }
}

} // namespace

void NoiseBasedChunkGenerator::fillFromNoise(WorldGenRegion &region,
                                             ProtoChunk &chunk,
                                             std::int64_t worldSeed) {
  RandomState &rs = randomStateForSeed(worldSeed);
  NoiseChunk &nc = getOrCreateNoiseChunk(chunk, rs, worldSeed, &region);
  if (nc.cellCountY() <= 0)
    return;

  nc.initializeForFirstCellX();
  const int cellWidth = nc.cellWidth();
  const int cellHeight = nc.cellHeight();
  const BlockState &defaultBlock = settings_.defaultBlockState;

  if (cellWidth == 4 && cellHeight == 8) {
    fillFromNoiseCells<4, 8>(nc, chunk, defaultBlock, 4, 8);
  } else if (cellWidth == 8 && cellHeight == 4) {
    fillFromNoiseCells<8, 4>(nc, chunk, defaultBlock, 8, 4);
  } else if (cellWidth == 4 && cellHeight == 4) {
    fillFromNoiseCells<4, 4>(nc, chunk, defaultBlock, 4, 4);
  } else {
    fillFromNoiseCells<0, 0>(nc, chunk, defaultBlock, cellWidth, cellHeight);
  }
  nc.stopInterpolation();
}

void NoiseBasedChunkGenerator::buildSurface(WorldGenRegion &region,
                                            ProtoChunk &chunk,
                                            std::int64_t worldSeed) {
  RandomState &rs = randomStateForSeed(worldSeed);
  NoiseChunk &nc = getOrCreateNoiseChunk(chunk, rs, worldSeed, &region);
  BiomeManager biomeManager(BiomeManager::obfuscateSeed(worldSeed));
  BiomeManager::NoiseBiomeReader reader =
      [&region, &rs, this](int qx, int qy, int qz) -> std::string_view {
    if (auto *c =
            region.getChunkIfAllowed(qx >> 2, qz >> 2, ChunkStatusId::Biomes)) {
      return c->getNoiseBiome(qx, qy, qz);
    }
    return biomeSource_->getNoiseBiome(qx, qy, qz, rs.sampler());
  };
  const WorldGenerationContext genCtx = makeWorldGenerationContext(
      settings_.minY, settings_.height, region.minY(), region.height());
  if (genCtx.genDepth <= 0)
    return;

  // 对齐 Java 26.1 `SurfaceSystem.buildSurface` (lines 91-100)：
  // 扫描仍从顶层地表向下计算 `stoneAboveDepth` / `waterHeight`，但写回受
  // `protoChunk.getHeightAccessorForGeneration()` 约束；升级旧区块时保护
  // `[generationMinY, generationMaxY)` 之外（即 Y >= 0）的全部区段与后处理坐标。
  struct ProtectedSectionBackup {
    int secIdx = 0;
    std::array<BlockState::Id, 4096> states{};
    std::vector<std::int16_t> postProc;
  };
  std::vector<ProtectedSectionBackup> protectedSections;
  const bool upgrading = chunk.isUpgrading();
  if (upgrading) {
    const int genMinY = chunk.generationMinY();
    const int genMaxY = chunk.generationMaxY();
    for (int s = 0; s < chunk.sectionCount(); ++s) {
      const ProtoChunkSection &sec = chunk.section(s);
      const int secMinY = sec.sectionY() << 4;
      const int secMaxY = secMinY + 16;
      if (secMaxY <= genMinY || secMinY >= genMaxY) {
        ProtectedSectionBackup bak;
        bak.secIdx = s;
        for (int ly = 0; ly < 16; ++ly) {
          for (int lz = 0; lz < 16; ++lz) {
            for (int lx = 0; lx < 16; ++lx) {
              bak.states[static_cast<std::size_t>((ly << 8) | (lz << 4) | lx)] =
                  sec.getBlockState(lx, ly, lz).id();
            }
          }
        }
        bak.postProc = chunk.postProcessing()[static_cast<std::size_t>(s)];
        protectedSections.push_back(std::move(bak));
      }
    }
  }

  rs.surfaceSystem(settings_).buildSurface(
      rs, biomeManager, reader, registries_, settings_.legacyRandomSource,
      genCtx.minGenY, genCtx.genDepth, chunk, nc, settings_.surfaceRule);

  if (!protectedSections.empty()) {
    bool anyRestored = false;
    for (auto &bak : protectedSections) {
      ProtoChunkSection &sec = chunk.section(bak.secIdx);
      for (int ly = 0; ly < 16; ++ly) {
        for (int lz = 0; lz < 16; ++lz) {
          for (int lx = 0; lx < 16; ++lx) {
            const BlockState::Id origId =
                bak.states[static_cast<std::size_t>((ly << 8) | (lz << 4) | lx)];
            if (sec.getBlockState(lx, ly, lz).id() != origId) {
              sec.setBlockState(lx, ly, lz, BlockState::fromId(origId));
              chunk.markColumnHeightmapsDirty(lx, lz);
              anyRestored = true;
            }
          }
        }
      }
      chunk.setPostProcessingSection(bak.secIdx, std::move(bak.postProc));
    }
    if (anyRestored)
      chunk.flushDirtyHeightmaps();
  }
}

std::size_t NoiseBasedChunkGenerator::CarverBiomeKeyHash::operator()(
    const CarverBiomeKey &key) const noexcept {
  std::uint64_t h = static_cast<std::uint64_t>(key.seed);
  h ^= static_cast<std::uint64_t>(static_cast<std::uint32_t>(key.x)) *
       0x9E3779B97F4A7C15ull;
  h ^= static_cast<std::uint64_t>(static_cast<std::uint32_t>(key.z)) *
       0xC2B2AE3D27D4EB4Full;
  h ^= h >> 33;
  h *= 0xFF51AFD7ED558CCDull;
  h ^= h >> 33;
  return static_cast<std::size_t>(h);
}

std::string_view NoiseBasedChunkGenerator::carverBiomeAt(
    ChunkTicketPos pos, std::int64_t worldSeed, RandomState &rs) const {
  const CarverBiomeKey key{worldSeed, pos.x, pos.z};
  CarverBiomeShard &shard = carverBiomeCache_[CarverBiomeKeyHash{}(key) & 31u];
  {
    std::lock_guard<std::mutex> lock(shard.mutex);
    const auto it = shard.map.find(key);
    if (it != shard.map.end())
      return registries_.biomeName(it->second);
  }
  const std::string_view biome =
      biomeSource_->getNoiseBiome(pos.x << 2, 0, pos.z << 2, rs.sampler());
  const std::uint16_t id = registries_.findBiomeId(biome);
  if (id != WorldgenRegistries::kInvalidBiomeId) {
    std::lock_guard<std::mutex> lock(shard.mutex);
    if (shard.map.size() > 4096)
      shard.map.clear();
    shard.map.emplace(key, id);
  }
  return biome;
}

std::uint16_t NoiseBasedChunkGenerator::carverBiomeIdAt(
    ChunkTicketPos pos, std::int64_t worldSeed, RandomState &rs) const {
  const CarverBiomeKey key{worldSeed, pos.x, pos.z};
  CarverBiomeShard &shard = carverBiomeCache_[CarverBiomeKeyHash{}(key) & 31u];
  {
    std::lock_guard<std::mutex> lock(shard.mutex);
    const auto it = shard.map.find(key);
    if (it != shard.map.end())
      return it->second;
  }
  const std::string_view biome =
      biomeSource_->getNoiseBiome(pos.x << 2, 0, pos.z << 2, rs.sampler());
  const std::uint16_t id = registries_.findBiomeId(biome);
  if (id != WorldgenRegistries::kInvalidBiomeId) {
    std::lock_guard<std::mutex> lock(shard.mutex);
    if (shard.map.size() > 4096)
      shard.map.clear();
    shard.map.emplace(key, id);
  }
  return id;
}

void NoiseBasedChunkGenerator::applyCarvers(WorldGenRegion &region,
                                            ProtoChunk &chunk,
                                            std::int64_t worldSeed) {
  if (hasUniformCarvers_ && uniformCarvers_.empty()) {
    (void)chunk.getOrCreateCarvingMask();
    return;
  }
  RandomState &rs = randomStateForSeed(worldSeed);
  NoiseChunk &nc = getOrCreateNoiseChunk(chunk, rs, worldSeed, &region);
  Aquifer &aquifer = nc.aquifer();
  BiomeManager correctBiomeManager(BiomeManager::obfuscateSeed(worldSeed));
  BiomeManager::NoiseBiomeReader sourceReader =
      [this, &rs](int qx, int qy, int qz) -> std::string_view {
    return biomeSource_->getNoiseBiome(qx, qy, qz, rs.sampler());
  };
  WorldGenerationContext genCtx = makeWorldGenerationContext(
      settings_.minY, settings_.height, chunk.generationMinY(),
      chunk.generationHeight());
  CarvingMask &mask = chunk.getOrCreateCarvingMask();
  if (genCtx.genDepth <= 0)
    return;
  if (chunk.isUpgrading()) {
    // 对齐 Java 26.1 `WorldCarver.java:86-87` (`protectedBlocksOnTop = chunk.isUpgrading() ? 0 : 7`)：
    // `carver.cpp` 内部对 `genCtx.minGenY + genCtx.genDepth - 1` 扣减固定 7 格顶部保护，
    // 升级旧区块（`[-64, 0)`）须补偿 +7 深度以免 `Y = -7..-1` 被裁掉；
    // `Y >= genMaxY`（>= 0）仍由下方 `oldChunkProtected` 精确屏蔽。
    genCtx.genDepth += 7;
  }

  CarvingMask oldChunkProtected(chunk.minY(), chunk.height());
  bool hasOldChunkProtection =
      buildOldChunksCarvingProtection(region, chunk, oldChunkProtected);
  if (chunk.isUpgrading()) {
    hasOldChunkProtection = true;
    const int genMinY = chunk.generationMinY();
    const int genMaxY = chunk.generationMaxY();
    for (int lx = 0; lx < 16; ++lx) {
      for (int lz = 0; lz < 16; ++lz) {
        for (int y = chunk.minY(); y < chunk.maxY(); ++y) {
          if (y < genMinY || y >= genMaxY)
            oldChunkProtected.set(lx, y, lz);
        }
      }
    }
  }
  const int ctxTopY = genCtx.minGenY + genCtx.genDepth;
  const bool needsExpandedMask = ctxTopY > chunk.maxY();
  const bool useWorkingMask = hasOldChunkProtection || needsExpandedMask;
  const int workingMaskHeight =
      needsExpandedMask ? (ctxTopY - chunk.minY()) : chunk.height();
  CarvingMask workingMask(chunk.minY(), workingMaskHeight);
  if (useWorkingMask) {
    for (int lx = 0; lx < 16; ++lx) {
      for (int lz = 0; lz < 16; ++lz) {
        for (int y = chunk.minY(); y < chunk.maxY(); ++y) {
          if (mask.get(lx, y, lz) ||
              (hasOldChunkProtection && oldChunkProtected.get(lx, y, lz))) {
            workingMask.set(lx, y, lz);
          }
        }
        if (chunk.isUpgrading() && needsExpandedMask) {
          for (int y = chunk.maxY(); y < ctxTopY; ++y) {
            workingMask.set(lx, y, lz);
          }
        }
      }
    }
  }
  CarvingMask &activeMask = useWorkingMask ? workingMask : mask;

  auto flushProtectedMask = [&]() {
    if (!useWorkingMask)
      return;
    for (int lx = 0; lx < 16; ++lx) {
      for (int lz = 0; lz < 16; ++lz) {
        for (int y = chunk.minY(); y < chunk.maxY(); ++y) {
          if (workingMask.get(lx, y, lz) &&
              (!hasOldChunkProtection || !oldChunkProtected.get(lx, y, lz)))
            mask.set(lx, y, lz);
        }
      }
    }
  };

  // 对齐 Java 26.1 `NoiseBasedChunkGenerator.applyCarvers` (line 311) + `WorldgenRandom.java:35-40`：
  // 必须使用 `WorldgenRandom::legacy(0)`，避免 `setLargeFeatureSeed` 重置种子时清空外层高斯缓存。
  WorldgenRandom carverRng = WorldgenRandom::legacy(0);

  if (hasUniformCarvers_) {
    for (int dx = -8; dx <= 8; ++dx) {
      for (int dz = -8; dz <= 8; ++dz) {
        const ChunkTicketPos sourcePos{chunk.pos().x + dx, chunk.pos().z + dz};
        for (std::size_t index = 0; index < uniformCarvers_.size(); ++index) {
          const ConfiguredCarver *carver = uniformCarvers_[index];
          if (!carver)
            continue;
          worldgen_random::setLargeFeatureSeed(
              carverRng, worldSeed + static_cast<std::int64_t>(index),
              sourcePos.x, sourcePos.z);
          if (carver->isStartChunk(carverRng)) {
            carver->carve(genCtx, settings_, rs, correctBiomeManager,
                          sourceReader, registries_, chunk, nc, carverRng,
                          aquifer, sourcePos, activeMask, &region.tagBundle());
          }
        }
      }
    }
    flushProtectedMask();
    return;
  }

  for (int dx = -8; dx <= 8; ++dx) {
    for (int dz = -8; dz <= 8; ++dz) {
      const ChunkTicketPos sourcePos{chunk.pos().x + dx, chunk.pos().z + dz};
      const std::uint16_t bid = carverBiomeIdAt(sourcePos, worldSeed, rs);
      const BiomeGenerationSettings *bgi =
          bid != WorldgenRegistries::kInvalidBiomeId
              ? registries_.biomeGenerationById(bid)
              : registries_.findBiomeGeneration(
                    carverBiomeAt(sourcePos, worldSeed, rs));
      if (!bgi)
        continue;
      const auto &carvers = bgi->resolvedCarvers;
      for (std::size_t index = 0; index < carvers.size(); ++index) {
        const ConfiguredCarver *carver = carvers[index];
        if (!carver)
          continue;
        worldgen_random::setLargeFeatureSeed(
            carverRng, worldSeed + static_cast<std::int64_t>(index),
            sourcePos.x, sourcePos.z);
        if (carver->isStartChunk(carverRng)) {
          carver->carve(genCtx, settings_, rs, correctBiomeManager, sourceReader,
                        registries_, chunk, nc, carverRng, aquifer, sourcePos,
                        activeMask, &region.tagBundle());
        }
      }
    }
  }
  flushProtectedMask();
}

void NoiseBasedChunkGenerator::spawnOriginalMobs(WorldGenRegion &region,
                                                  ProtoChunk &chunk,
                                                  std::int64_t worldSeed) {
  // 源码对照 `NoiseBasedChunkGenerator.java:490-498`（`ChunkStatus.SPAWN` 的生成器入口）。
  (void)chunk;
  if (settings_.disableMobGeneration)
    return;
  const SpawnContext context = spawnContext();
  // 26.1 在 `NaturalSpawner.spawnMobsForChunkGeneration` 里检查 `SPAWN_MOBS`；
  // 这里提前返回与「先进循环再判断」在可观察行为上等价（都不消耗随机数），
  // 但让主线程开关的语义更直白。
  if (!context.spawnMobs)
    return;

  const ChunkTicketPos center = region.centerPos();
  const int minBlockX = center.x * 16;
  const int minBlockZ = center.z * 16;
  // 群系取点：`center.getWorldPosition().atY(worldGenRegion.getMaxY())`（26.1 inclusive maxY）。
  // 必须走 `WorldGenRegion::getBiome`（BiomeManager 3D 抖动），不是 Quart 直查。
  const std::string_view biome =
      region.getBiome(Pos{minBlockX, region.maxY() - 1, minBlockZ});
  const BiomeSpawnSettings *biomeSettings =
      registries_.findBiomeSpawnSettings(biome);
  if (biomeSettings == nullptr) {
    // 原版群系必然在注册表里；缺失说明资产/注册表不一致，按「无刷怪表」保守处理
    //（不伪造空表以外的语义，也不静默生成）。
    std::cerr << "tuff: chunk-generation spawn skipped: unknown biome "
              << biome << '\n';
    return;
  }

  // 光照可用性诊断：生成期尚未持有完整光照数据时，SPAWN 由 WorldGenRegion::lightAt
  // 走零开销垂直天空柱亮度估算；这里记录未持有完整生成期光照的区块数。
  noteChunkGenerationSpawnLightAvailability(region.hasLightData());

  // 26.1：`new WorldgenRandom(new LegacyRandomSource(generateUniqueSeed()))` 后
  // `setDecorationSeed(seed, minBlockX, minBlockZ)`。setDecorationSeed 会用 worldSeed
  // 重新播种并按区块坐标派生，因此初始种子不影响结果；这里显式用 legacy(0) 起步，
  // 使同一 (worldSeed, minBlockX, minBlockZ) 的结果完全可复现。
  WorldgenRandom random = WorldgenRandom::legacy(0);
  (void)worldgen_random::setDecorationSeed(random, worldSeed, minBlockX,
                                           minBlockZ);
  spawnMobsForChunkGeneration(region, &registries_, *biomeSettings, center,
                              random, context.spawnMobs);
}

void NoiseBasedChunkGenerator::applyBiomeDecoration(WorldGenRegion &region,
                                                    ProtoChunk &chunk,
                                                    std::int64_t worldSeed) {
  const ChunkTicketPos center = chunk.pos();
  const int originX = center.x << 4;
  const int originZ = center.z << 4;
  const int boundMinY = std::max(levelMinY_, chunk.generationMinY());
  const int boundMaxY = std::min(levelMinY_ + levelHeight_, chunk.generationMaxY());
  const BoundingBox writableArea{originX, boundMinY + 1, originZ,
                                 originX + 15, boundMaxY - 1,
                                 originZ + 15};

  WorldgenRandom rng = WorldgenRandom::xoroshiro(0);
  const std::int64_t decorationSeed =
      worldgen_random::setDecorationSeed(rng, worldSeed, originX, originZ);

  // 对齐 `ChunkGenerator.applyBiomeDecoration`：收集中心及 8 邻域区块内的全群系集合（仅保留本维度 BiomeSource 可能生成的群系）。
  const std::size_t numBiomes = allowedBiomeMask_.size();
  std::array<std::uint8_t, 256> presentStack{};
  std::vector<std::uint8_t> presentHeap;
  std::uint8_t *presentMask = presentStack.data();
  if (numBiomes > presentStack.size()) {
    presentHeap.assign(numBiomes, 0);
    presentMask = presentHeap.data();
  }
  std::array<std::uint16_t, 64> presentListStack{};
  std::vector<std::uint16_t> presentListHeap;
  std::size_t presentCount = 0;
  auto markBiomeId = [&](BiomeId biomeId) {
    if (biomeId != WorldgenRegistries::kInvalidBiomeId &&
        biomeId < numBiomes && allowedBiomeMask_[biomeId] &&
        presentMask[biomeId] == 0) {
      presentMask[biomeId] = 1;
      if (presentCount < presentListStack.size()) {
        presentListStack[presentCount++] = biomeId;
      } else {
        if (presentListHeap.empty()) {
          presentListHeap.assign(presentListStack.begin(),
                                 presentListStack.end());
        }
        presentListHeap.push_back(biomeId);
        ++presentCount;
      }
    }
  };
  for (int dx = -1; dx <= 1; ++dx) {
    for (int dz = -1; dz <= 1; ++dz) {
      const BaseChunk *nb = region.getChunkIfAllowed(
          center.x + dx, center.z + dz, ChunkStatusId::Biomes);
      if (!nb)
        continue;
      const int secCount = nb->sectionCount();
      for (int s = 0; s < secCount; ++s) {
        const BiomePalettedContainer &sb =
            nb->biomeSections[static_cast<std::size_t>(s)];
        if (sb.isSingle()) {
          markBiomeId(sb.singleValue());
        } else {
          const auto *st = sb.storage();
          if (st->isDirect()) {
            for (std::size_t c = 0; c < 64; ++c)
              markBiomeId(st->valueAt(c));
          } else {
            std::uint64_t usedMask = 0;
            for (std::size_t c = 0; c < 64; ++c) {
              const std::uint16_t idx = st->indexAt(c);
              if (idx < 64)
                usedMask |= (std::uint64_t{1} << idx);
            }
            const std::size_t palSz = st->paletteSize;
            while (usedMask != 0) {
              const std::size_t bit =
                  static_cast<std::size_t>(std::countr_zero(usedMask));
              usedMask &= usedMask - 1;
              if (bit < palSz)
                markBiomeId(st->palettePtr[bit]);
            }
          }
        }
      }
    }
  }

  const ChunkStructureData *refData = findChunkStructureData(chunk);
  std::map<std::string, std::vector<ChunkTicketPos>, std::less<>> computedRefs;
  if (generateStructuresEnabled() && !refData) {
    const int bx0 = center.x << 4;
    const int bz0 = center.z << 4;
    auto collectFallbackRefs = [&](const StructureStartsMap &starts,
                                   ChunkTicketPos srcPos) {
      for (const auto &[structId, start] : starts) {
        if (!start.isValid())
          continue;
        const BoundingBox bb = start.calculateBoundingBox();
        if (bb.intersectsXZ(bx0, bz0, bx0 + 15, bz0 + 15)) {
          auto &refs = computedRefs[structId];
          if (std::find(refs.begin(), refs.end(), srcPos) == refs.end())
            refs.push_back(srcPos);
        }
      }
    };
    for (int sx = center.x - 8; sx <= center.x + 8; ++sx) {
      for (int sz = center.z - 8; sz <= center.z + 8; ++sz) {
        const ChunkTicketPos srcPos{sx, sz};
        if (const BaseChunk *nb = region.getChunkIfAllowed(
                sx, sz, ChunkStatusId::StructureStarts)) {
          if (const ChunkStructureData *srcData = findChunkStructureData(*nb);
              srcData && !srcData->starts.empty()) {
            collectFallbackRefs(srcData->starts, srcPos);
          }
          continue;
        }
        const auto srcStarts = structureStartsAt(srcPos, worldSeed);
        if (!srcStarts->empty())
          collectFallbackRefs(*srcStarts, srcPos);
      }
    }
  }
  const auto &refsMap = refData ? refData->references : computedRefs;
  const auto *templates = registries_.templateCache();
  const std::size_t genSteps =
      std::max(kDecorationStepCount, featuresPerStep_.size());

  for (std::size_t step = 0; step < genSteps; ++step) {
    int structFeatureIndex = 0;
    if (generateStructuresEnabled() && templates) {
      for (const auto &[structId, def] : registries_.structures()) {
        if (static_cast<std::size_t>(def.step) != step)
          continue;
        worldgen_random::setFeatureSeed(rng, decorationSeed, structFeatureIndex,
                                        static_cast<int>(step));
        auto refIt = refsMap.find(structId);
        if (refIt != refsMap.end()) {
          for (const ChunkTicketPos &startChunkPos : refIt->second) {
            std::shared_ptr<const StructureStartsMap> fallbackStarts;
            const StructureStart *startPtr = nullptr;
            if (const BaseChunk *nb = region.getChunkIfAllowed(
                    startChunkPos.x, startChunkPos.z,
                    ChunkStatusId::StructureStarts)) {
              if (const ChunkStructureData *srcData =
                      findChunkStructureData(*nb)) {
                if (auto it = srcData->starts.find(structId);
                    it != srcData->starts.end() && it->second.isValid()) {
                  startPtr = &it->second;
                }
              }
            } else {
              fallbackStarts = structureStartsAt(startChunkPos, worldSeed);
              if (auto it = fallbackStarts->find(structId);
                  it != fallbackStarts->end() && it->second.isValid()) {
                startPtr = &it->second;
              }
            }
            if (!startPtr)
              continue;
            for (const StructurePiece &piece : startPtr->pieces) {
              if (piece.kind != StructurePiece::Kind::ProceduralPiece &&
                  !piece.templateId.empty() &&
                  templates->getOrLoad(piece.templateId) == nullptr) {
                if (const PlacedFeature *pf =
                        registries_.findPlacedFeature(piece.templateId);
                    pf && writableArea.isInside(piece.position.x,
                                                piece.position.y,
                                                piece.position.z)) {
                  pf->place(region, *this, worldSeed, rng, piece.position,
                            false);
                }
                continue;
              }
              placeStructurePieceBlocks(piece, *templates, registries_, region,
                                        writableArea, rng);
            }
          }
        }
        ++structFeatureIndex;
      }
    }

    if (step < featuresPerStep_.size()) {
      const auto &resolvedStep = resolvedFeaturesPerStep_[step];
      std::vector<int> stepIndices;
      stepIndices.reserve(32);
      const std::uint16_t *pList = presentListHeap.empty()
                                       ? presentListStack.data()
                                       : presentListHeap.data();
      for (std::size_t pi = 0; pi < presentCount; ++pi) {
        const auto &bIndices = biomeStepFeatureIndices_[pList[pi]][step];
        stepIndices.insert(stepIndices.end(), bIndices.begin(), bIndices.end());
      }
      std::sort(stepIndices.begin(), stepIndices.end());
      stepIndices.erase(std::unique(stepIndices.begin(), stepIndices.end()),
                        stepIndices.end());

      const Pos featureOrigin{originX, boundMinY, originZ};
      for (const int globalIdx : stepIndices) {
        const PlacedFeature *pf =
            resolvedStep[static_cast<std::size_t>(globalIdx)];
        if (!pf)
          continue;
        worldgen_random::setFeatureSeed(rng, decorationSeed, globalIdx,
                                        static_cast<int>(step));
        (void)pf->place(region, *this, worldSeed, rng, featureOrigin, true);
      }
    }
  }
}

int NoiseBasedChunkGenerator::getBaseHeight(int x, int z, HeightmapType type,
                                            std::int64_t worldSeed) const {
  if (baseHeightOverride_)
    return baseHeightOverride_(x, z, type);
  RandomState &rs = randomStateForSeed(worldSeed);
  const int cellWidth = 4 * settings_.sizeHorizontal;
  const int firstCellX = floorDivInt(x, cellWidth);
  const int firstCellZ = floorDivInt(z, cellWidth);
  const int startX = firstCellX * cellWidth;
  const int startZ = firstCellZ * cellWidth;

  const ClampedHeightRange clamped = clampHeightRange(
      settings_.minY, settings_.height, levelMinY_, levelHeight_);
  if (clamped.height <= 0)
    return levelMinY_;

  NoiseChunk nc(1, rs, startX, startZ, clamped.minY, clamped.height,
                settings_.sizeHorizontal, settings_.sizeVertical, settings_,
                globalFluidPicker_, {}, true, true);
  return nc.evaluateColumnHeight(x, z, type, settings_.defaultBlockState);
}

std::vector<BlockState>
NoiseBasedChunkGenerator::getBaseColumn(int x, int z, RandomState &rs) const {
  if (baseColumnOverride_)
    return baseColumnOverride_(x, z);
  const ClampedHeightRange clamped = clampHeightRange(
      settings_.minY, settings_.height, levelMinY_, levelHeight_);
  if (clamped.height <= 0)
    return {};

  const int cellWidth = 4 * settings_.sizeHorizontal;
  const int cellHeight = 4 * settings_.sizeVertical;
  const int firstCellX = floorDivInt(x, cellWidth);
  const int firstCellZ = floorDivInt(z, cellWidth);
  const int startX = firstCellX * cellWidth;
  const int startZ = firstCellZ * cellWidth;
  const int minCellY = floorDivInt(clamped.minY, cellHeight);
  const int cellCountY = floorDivInt(clamped.height, cellHeight);

  std::vector<BlockState> col(static_cast<std::size_t>(clamped.height),
                              settings_.defaultBlockState);
  if (cellCountY <= 0)
    return col;

  NoiseChunk nc(1, rs, startX, startZ, clamped.minY, clamped.height,
                settings_.sizeHorizontal, settings_.sizeVertical, settings_,
                globalFluidPicker_, {}, true, true);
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
      const int idx = posY - clamped.minY;
      if (idx >= 0 && idx < clamped.height && optState.has_value()) {
        col[static_cast<std::size_t>(idx)] = *optState;
      }
    }
  }
  nc.stopInterpolation();
  return col;
}

std::vector<BlockState>
NoiseBasedChunkGenerator::getBaseColumn(int x, int z,
                                        std::int64_t worldSeed) const {
  if (baseColumnOverride_)
    return baseColumnOverride_(x, z);
  return getBaseColumn(x, z, randomStateForSeed(worldSeed));
}

BaseChunk::OpaqueUniquePtr cloneChunkStructureDataRaw(const void *raw) {
  if (!raw)
    return BaseChunk::OpaqueUniquePtr(nullptr, +[](void *) {});
  const auto *src = static_cast<const ChunkStructureData *>(raw);
  return BaseChunk::OpaqueUniquePtr(new ChunkStructureData(*src),
                                    &deleteChunkStructureData);
}

} // namespace tuff::worldgen
