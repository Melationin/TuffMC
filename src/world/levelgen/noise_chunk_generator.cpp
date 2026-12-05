#include "tuff/world/levelgen/noise_chunk_generator.hpp"

#include "tuff/world/level/world.hpp"
#include "tuff/world/levelgen/jigsaw.hpp"
#include "tuff/world/level/spawning/natural_spawner.hpp"
#include "tuff/world/levelgen/random_source.hpp"

#include <algorithm>
#include <bit>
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
  const auto starts = structureStartsAt(chunk.pos(), worldSeed);
  for (const auto &[structId, start] : *starts) {
    if (start.isValid() && !chunkData.starts.contains(structId))
      chunkData.starts[structId] = start;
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
            srcData && srcData->startsPopulated) {
          if (!srcData->starts.empty())
            collectFromStarts(srcData->starts, srcPos);
          continue;
        }
      }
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
  auto *cached = static_cast<NoiseChunk *>(chunk.cachedNoiseChunkRaw());
  if (cached != nullptr && (!requireTerrain || cached->isTerrainInitialized())) {
    return *cached;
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
            if (const ChunkStructureData *srcData = findChunkStructureData(*nb);
                srcData && srcData->startsPopulated) {
              if (auto it = srcData->starts.find(structId);
                  it != srcData->starts.end() && it->second.isValid()) {
                starts.push_back(&it->second);
              }
              continue;
            }
          }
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

  if (cached != nullptr) {
    cached->ensureTerrainInitialized(rs, settings_, globalFluidPicker_,
                                     std::move(beardifierNode));
    return *cached;
  }

  std::unique_ptr<NoiseChunk> created =
      requireTerrain
          ? NoiseChunk::forChunk(chunk, rs, settings_, globalFluidPicker_,
                                 std::move(beardifierNode))
          : NoiseChunk::forChunkBiomes(chunk, rs, settings_);
  NoiseChunk *raw = created.release();
  chunk.setCachedNoiseChunkRaw(
      BaseChunk::OpaqueUniquePtr(raw, &deleteNoiseChunk));
  return *raw;
}

void NoiseBasedChunkGenerator::createBiomes(WorldGenRegion &region,
                                            ProtoChunk &chunk,
                                            std::int64_t worldSeed) {
  (void)region;
  const int sectionCount = chunk.sectionCount();
  if (const auto *fbs =
          dynamic_cast<const FixedBiomeSource *>(biomeSource_.get())) {
    const ClimateSampler emptySampler{};
    const BiomeId fixedBiomeId =
        fbs->getNoiseBiomeId(0, 0, 0, emptySampler);
    const BiomeId defBiomeId = chunk.defaultBiomeId();
    if (fixedBiomeId == defBiomeId) {
      for (int secIdx = 0; secIdx < sectionCount; ++secIdx)
        chunk.biomeSections[static_cast<std::size_t>(secIdx)].reset();
    } else {
      const auto shared = makeUniformSectionBiomes(fixedBiomeId);
      for (int secIdx = 0; secIdx < sectionCount; ++secIdx)
        chunk.biomeSections[static_cast<std::size_t>(secIdx)] = shared;
    }
    return;
  }

  RandomState &rs = randomStateForSeed(worldSeed);
  NoiseChunk &nc = getOrCreateNoiseChunk(chunk, rs, worldSeed, nullptr,
                                         /*requireTerrain=*/false);
  ClimateSampler sampler =
      nc.cachedClimateSampler(rs.router(), settings_.spawnTarget);

  const int quartMinX = chunk.pos().x << 2;
  const int quartMinZ = chunk.pos().z << 2;
  const int minSectionY = chunk.minSectionY();
  const std::uint8_t yMask = sampler.yDependentMask;

  if (const auto *mnbs =
          dynamic_cast<const MultiNoiseBiomeSource *>(biomeSource_.get())) {
    std::array<std::array<BiomeId, 64>, kSectionCapacity> secCells{};
    const int cappedSections = std::min(sectionCount, kSectionCapacity);
    for (int qx = 0; qx < 4; ++qx) {
      const int quartX = quartMinX + qx;
      const int blockX = quartX * 4;
      for (int qz = 0; qz < 4; ++qz) {
        const int quartZ = quartMinZ + qz;
        const int blockZ = quartZ * 4;
        const int minBlockY = (minSectionY << 4);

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
          for (int secIdx = 0; secIdx < cappedSections; ++secIdx) {
            auto &cells = secCells[static_cast<std::size_t>(secIdx)];
            for (int qy = 0; qy < 4; ++qy)
              cells[BiomePaletteContainer::index(qx, qy, qz)] = bid;
          }
          continue;
        }

        if (yMask == (1u << 4u) && sampler.depth) {
          constexpr std::size_t kMaxQuartsY =
              static_cast<std::size_t>(kSectionCapacity) * 4u;
          std::array<std::int64_t, kMaxQuartsY> depths{};
          std::array<std::size_t, kMaxQuartsY> valueIndices{};
          const std::size_t totalQuarts =
              static_cast<std::size_t>(cappedSections) * 4u;
          std::size_t q = 0;
          for (int secIdx = 0; secIdx < cappedSections; ++secIdx) {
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
          for (int secIdx = 0; secIdx < cappedSections; ++secIdx) {
            auto &cells = secCells[static_cast<std::size_t>(secIdx)];
            for (int qy = 0; qy < 4; ++qy) {
              cells[BiomePaletteContainer::index(qx, qy, qz)] =
                  mnbs->valueBiomeIdAt(valueIndices[q++]);
            }
          }
          continue;
        }

        for (int secIdx = 0; secIdx < cappedSections; ++secIdx) {
          auto &cells = secCells[static_cast<std::size_t>(secIdx)];
          const int quartMinY = (minSectionY + secIdx) << 2;
          for (int qy = 0; qy < 4; ++qy) {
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
                mnbs->getNoiseBiomeId(pt);
          }
        }
      }
    }

    const BiomeId defBiomeId = chunk.defaultBiomeId();
    for (int secIdx = 0; secIdx < cappedSections; ++secIdx) {
      const auto &cells = secCells[static_cast<std::size_t>(secIdx)];
      const BiomeId first = cells[0];
      bool uniform = true;
      for (std::size_t i = 1; i < 64; ++i) {
        if (cells[i] != first) {
          uniform = false;
          break;
        }
      }
      if (uniform) {
        if (first == defBiomeId) {
          chunk.biomeSections[static_cast<std::size_t>(secIdx)].reset();
        } else {
          chunk.biomeSections[static_cast<std::size_t>(secIdx)] =
              makeUniformSectionBiomes(first);
        }
      } else {
        auto sb = std::make_shared<SectionBiomes>();
        std::array<BiomeId, 64> palIds{};
        std::size_t palCount = 0;
        for (std::size_t i = 0; i < 64; ++i) {
          const BiomeId bid = cells[i];
          std::uint8_t idx = 0;
          bool found = false;
          for (std::size_t p = 0; p < palCount; ++p) {
            if (bid == palIds[p]) {
              idx = static_cast<std::uint8_t>(p);
              found = true;
              break;
            }
          }
          if (!found) {
            idx = static_cast<std::uint8_t>(palCount);
            palIds[palCount++] = bid;
            sb->palette.push_back(bid);
          }
          sb->indices[i] = idx;
        }
        chunk.biomeSections[static_cast<std::size_t>(secIdx)] = std::move(sb);
      }
    }
    return;
  }

  for (int qx = 0; qx < 4; ++qx) {
    for (int qz = 0; qz < 4; ++qz) {
      for (int secIdx = 0; secIdx < sectionCount; ++secIdx) {
        auto biomes = chunk.biomes(secIdx, chunk.defaultBiome());
        const int quartMinY = (minSectionY + secIdx) << 2;
        for (int qy = 0; qy < 4; ++qy) {
          const BiomeId bid = biomeSource_->getNoiseBiomeId(
              quartMinX + qx, quartMinY + qy, quartMinZ + qz, sampler);
          biomes.set(qx, qy, qz, bid);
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
  const int boundMinY = std::max(levelMinY_, chunk.minY());
  const int boundTop = std::min(levelMinY_ + levelHeight_, chunk.maxY());
  const ClampedHeightRange clamped = clampHeightRange(
      settings_.minY, settings_.height, boundMinY,
      std::max(0, boundTop - boundMinY));
  if (clamped.height <= 0)
    return;
  rs.surfaceSystem(settings_).buildSurface(
      rs, biomeManager, reader, registries_, settings_.legacyRandomSource,
      clamped.minY, clamped.height, chunk, nc, settings_.surfaceRule);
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
  const int boundMinY = std::max(levelMinY_, chunk.minY());
  const int boundTop = std::min(levelMinY_ + levelHeight_, chunk.maxY());
  const ClampedHeightRange clamped = clampHeightRange(
      settings_.minY, settings_.height, boundMinY,
      std::max(0, boundTop - boundMinY));
  WorldGenerationContext genCtx{clamped.minY, clamped.height};
  CarvingMask &mask = chunk.getOrCreateCarvingMask();
  if (clamped.height <= 0)
    return;
  LegacyRandomSource carverRng(0);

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
                          aquifer, sourcePos, mask, &region.tagBundle());
          }
        }
      }
    }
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
                        mask, &region.tagBundle());
        }
      }
    }
  }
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

  // 光照可用性诊断：asyncWorldGenLight=true（默认）时 Light 阶段只把工作投递给
  // LightService，SPAWN 不阻塞等待，而是由 WorldGenRegion::lightAt 走零开销垂直
  // 天空柱亮度估算；这里记录未持有完整生成期光照的区块数。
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
  const int boundMinY = std::max(levelMinY_, chunk.minY());
  const int boundMaxY = std::min(levelMinY_ + levelHeight_, chunk.maxY());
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
      const BiomeId defBiomeId = nb->defaultBiomeId();
      for (int s = 0; s < secCount; ++s) {
        const SectionBiomes *sb =
            nb->biomeSections[static_cast<std::size_t>(s)].get();
        if (!sb || sb->palette.empty()) {
          markBiomeId(defBiomeId);
        } else if (sb->palette.size() == 1) {
          markBiomeId(sb->palette[0]);
        } else {
          std::uint64_t usedMask = 0;
          for (std::uint8_t idx : sb->indices) {
            if (idx < 64)
              usedMask |= (std::uint64_t{1} << idx);
          }
          const std::size_t palSz = sb->palette.size();
          while (usedMask != 0) {
            const std::size_t bit =
                static_cast<std::size_t>(std::countr_zero(usedMask));
            usedMask &= usedMask - 1;
            if (bit < palSz)
              markBiomeId(sb->palette[bit]);
          }
        }
      }
    }
  }

  const ChunkStructureData *refData = findChunkStructureData(chunk);
  std::map<std::string, std::vector<ChunkTicketPos>, std::less<>> computedRefs;
  if (!refData) {
    const int bx0 = center.x << 4;
    const int bz0 = center.z << 4;
    for (int sx = center.x - 8; sx <= center.x + 8; ++sx) {
      for (int sz = center.z - 8; sz <= center.z + 8; ++sz) {
        const auto srcStarts = structureStartsAt({sx, sz}, worldSeed);
        for (const auto &[structId, start] : *srcStarts) {
          if (!start.isValid())
            continue;
          const BoundingBox bb = start.calculateBoundingBox();
          if (bb.intersectsXZ(bx0, bz0, bx0 + 15, bz0 + 15)) {
            auto &refs = computedRefs[structId];
            const ChunkTicketPos srcPos{sx, sz};
            if (std::find(refs.begin(), refs.end(), srcPos) == refs.end())
              refs.push_back(srcPos);
          }
        }
      }
    }
  }
  const auto &refsMap = refData ? refData->references : computedRefs;
  const auto *templates = registries_.templateCache();
  const std::size_t genSteps =
      std::max(kDecorationStepCount, featuresPerStep_.size());

  for (std::size_t step = 0; step < genSteps; ++step) {
    int structFeatureIndex = 0;
    if (templates) {
      for (const auto &[structId, def] : registries_.structures()) {
        if (static_cast<std::size_t>(def.step) != step)
          continue;
        worldgen_random::setFeatureSeed(rng, decorationSeed, structFeatureIndex,
                                        static_cast<int>(step));
        auto refIt = refsMap.find(structId);
        if (refIt != refsMap.end()) {
          for (const ChunkTicketPos &startChunkPos : refIt->second) {
            const auto srcStarts = structureStartsAt(startChunkPos, worldSeed);
            auto startIt = srcStarts->find(structId);
            if (startIt == srcStarts->end() || !startIt->second.isValid())
              continue;
            for (const StructurePiece &piece : startIt->second.pieces) {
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

BaseChunk::OpaqueUniquePtr cloneChunkStructureDataRaw(const void *raw) {
  if (!raw)
    return BaseChunk::OpaqueUniquePtr(nullptr, +[](void *) {});
  const auto *src = static_cast<const ChunkStructureData *>(raw);
  return BaseChunk::OpaqueUniquePtr(new ChunkStructureData(*src),
                                    &deleteChunkStructureData);
}

} // namespace tuff::worldgen
