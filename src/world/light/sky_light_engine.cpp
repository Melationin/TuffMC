#include "world/light/sky_light_engine.hpp"

#include <cstdio>
#include <cstdlib>

#include <algorithm>
#include <bit>
#include <utility>

namespace tuff::light_internal {
namespace {

template <class Visitor>
void forEachFaceCell(const LightEngineHost &owner,
                     const LightChunkSnapshot *chunk, int direction,
                     Visitor visitor) {
  const int minX = chunk->chunkX * 16;
  const int minZ = chunk->chunkZ * 16;
  const int minY = (owner.minBlockSectionY - 1) * 16;
  const int maxY =
      (owner.minBlockSectionY + owner.blockSectionCount + 1) * 16;
  if (direction == 2 || direction == 3) {
    const int z = direction == 2 ? minZ : minZ + 15;
    for (int y = minY; y < maxY; ++y)
      for (int x = 0; x < 16; ++x)
        visitor(LightPos{minX + x, y, z});
  } else if (direction == 4 || direction == 5) {
    const int x = direction == 4 ? minX : minX + 15;
    for (int y = minY; y < maxY; ++y)
      for (int z = 0; z < 16; ++z)
        visitor(LightPos{x, y, minZ + z});
  }
}

} // namespace

SkyLightPropagator::SkyLightPropagator(
    LightEngineHost &light,
    FlatMap<std::uint64_t, WorkingChunk, UInt64Hash> &workingChunks,
    const FlatSet<std::uint64_t, UInt64Hash> &removedChunks,
    FlatMap<std::uint64_t, SkyColumnSources, UInt64Hash> &sources,
    const FlatSet<std::uint64_t, UInt64Hash> &affectedChunks,
    SkyPropagatorScratch &scratchBuffers)
    : owner(light), working(workingChunks), removed(removedChunks),
      sourceHeights(sources), affected(affectedChunks),
      checks(scratchBuffers.checks), checkQueue(scratchBuffers.checkQueue),
      decreaseBuckets(scratchBuffers.decreaseBuckets),
      increaseBuckets(scratchBuffers.increaseBuckets),
      scratch_(scratchBuffers),
      layersByChunk(scratchBuffers.layersByChunk),
      dirtySectionMasks(scratchBuffers.dirtySectionMasks),
      dirtySectionsOverflow(scratchBuffers.dirtySectionsOverflow),
      storedEligible(scratchBuffers.storedEligible),
      nonEmptyMasks(scratchBuffers.nonEmptyMasks) {
  scratchBuffers.clear();
}

void SkyLightPropagator::enqueueCheck(LightPos position) {
  if (checks.insert(position).second)
    checkQueue.push(position);
}

void SkyLightPropagator::seedChunk(std::uint64_t key) {
  WorkingChunk *chunk = workingChunk(key);
  if (!chunk)
    return;
  const int chunkX = chunk->chunkX;
  const int chunkZ = chunk->chunkZ;
  const SkyColumnSources sources = computeSources(key);
  sourceHeights[key] = sources;
  clearLines(*chunk);
  const int minY = owner.minBlockSectionY * 16;
  const int lightBottom = (owner.minBlockSectionY - 1) * 16;
  const int sentinel = minY - 1;
  // Lowest y that still receives full sky light for each column. A column
  // without any obstruction is lit through the bottom padding as well.
  std::array<int, 256> litFrom{};
  for (int column = 0; column < 256; ++column) {
    const int source = sources[static_cast<std::size_t>(column)];
    litFrom[static_cast<std::size_t>(column)] =
        source == sentinel ? lightBottom : source;
  }
  bool insertedAny = false;
  for (int sectionY = owner.minBlockSectionY - 1;
       sectionY <= owner.minBlockSectionY + owner.blockSectionCount;
       ++sectionY) {
    if (storageReady && !eligibleHere(chunkX, sectionY, chunkZ))
      continue;
    if (!chunk->snapshot->section(sectionY))
      continue;
    const int baseY = sectionY * 16;
    int minFirst = std::numeric_limits<int>::max();
    int maxFirst = std::numeric_limits<int>::min();
    for (int column = 0; column < 256; ++column) {
      const int first = litFrom[static_cast<std::size_t>(column)] - baseY;
      minFirst = std::min(minFirst, first);
      maxFirst = std::max(maxFirst, first);
    }
    LightValues *layer = workingLayer(key, sectionY);
    if (!layer) {
      LightValues fresh;
      if (maxFirst <= 0) {
        fresh.fill(15);
      } else if (minFirst >= 16) {
        fresh.fill(0);
      } else {
        fresh.fillFromLitHeights(baseY, litFrom);
      }
      layer = insertWorkingLayer(key, sectionY, std::move(fresh), false);
      if (!layer)
        continue;
      insertedAny = true;
    } else {
      if (maxFirst <= 0) {
        layer->fill(15);
      } else if (minFirst >= 16) {
        layer->fill(0);
      } else {
        layer->fillFromLitHeights(baseY, litFrom);
      }
    }
    markSectionDirty({chunkX, sectionY, chunkZ});
  }
  if (insertedAny) {
    invalidateInheritedBases(key);
    ++sectionCacheGen_;
  }
  const SkyColumnSources *northChunk = chunkSourcesOrNull(chunkX, chunkZ - 1);
  const SkyColumnSources *southChunk = chunkSourcesOrNull(chunkX, chunkZ + 1);
  const SkyColumnSources *westChunk = chunkSourcesOrNull(chunkX - 1, chunkZ);
  const SkyColumnSources *eastChunk = chunkSourcesOrNull(chunkX + 1, chunkZ);
  const bool hasNorth = northChunk != nullptr;
  const bool hasSouth = southChunk != nullptr;
  const bool hasWest = westChunk != nullptr;
  const bool hasEast = eastChunk != nullptr;
  for (int z = 0; z < 16; ++z) {
    for (int x = 0; x < 16; ++x) {
      const int north =
          z > 0 ? sources[HeightmapColumnKey(x, z - 1)]
                : (northChunk ? (*northChunk)[HeightmapColumnKey(x, 15)]
                              : sentinel);
      const int south =
          z < 15 ? sources[HeightmapColumnKey(x, z + 1)]
                 : (southChunk ? (*southChunk)[HeightmapColumnKey(x, 0)]
                               : sentinel);
      const int west =
          x > 0 ? sources[HeightmapColumnKey(x - 1, z)]
                : (westChunk ? (*westChunk)[HeightmapColumnKey(15, z)]
                             : sentinel);
      const int east =
          x < 15 ? sources[HeightmapColumnKey(x + 1, z)]
                 : (eastChunk ? (*eastChunk)[HeightmapColumnKey(0, z)]
                              : sentinel);
      seedColumnFast(chunkX, chunkZ, x, z, sources[HeightmapColumnKey(x, z)],
                     north, south, west, east, hasNorth, hasSouth, hasWest,
                     hasEast);
    }
  }
}

void SkyLightPropagator::initPersistedSources(std::uint64_t key) {
  sourceHeights[key] = computeSources(key);
}

void SkyLightPropagator::seedIncoming(std::uint64_t key,
                                      std::uint8_t directionMask) {
  const LightChunkSnapshot *chunk = stateFor(key);
  if (!chunk)
    return;
  const int minLightY = owner.minBlockSectionY - 1;
  const int maxLightY = owner.minBlockSectionY + owner.blockSectionCount;
  const bool noPendingDecreases = checkQueue.empty() && decreaseBucketMask_ == 0;
  WorkingLayers *ownLayersPtr = nullptr;
  auto getOwnLayers = [&]() -> WorkingLayers & {
    if (!ownLayersPtr)
      ownLayersPtr = &workingLayers(key);
    return *ownLayersPtr;
  };
  for (int direction = 2; direction < 6; ++direction) {
    if ((directionMask & (1u << direction)) == 0)
      continue;
    const LightPos delta = kDirectionOffsets[direction];
    const std::uint64_t neighborKey =
        chunkKey(chunk->chunkX + delta.x, chunk->chunkZ + delta.z);
    const LightChunkSnapshot *neighbor = stateFor(neighborKey);
    if (!neighbor)
      continue;
    const int nChunkX = neighbor->chunkX;
    const int nChunkZ = neighbor->chunkZ;
    const int nMinX = nChunkX * 16;
    const int nMinZ = nChunkZ * 16;
    const int faceDir = direction ^ 1;
    const std::uint8_t outMask = static_cast<std::uint8_t>(1u << faceDir);
    WorkingLayers *nLayersPtr = nullptr;
    auto getNLayers = [&]() -> WorkingLayers & {
      if (!nLayersPtr)
        nLayersPtr = &workingLayers(neighborKey);
      return *nLayersPtr;
    };
    for (int sectionY = minLightY; sectionY <= maxLightY; ++sectionY) {
      const LightSectionSnapshot *sec = neighbor->section(sectionY);
      if (!sec)
        continue;
      const LightSectionSnapshot *ownSec = chunk->section(sectionY);
      if (!ownSec)
        continue;
      if (storageReady && !eligibleHere(chunk->chunkX, sectionY, chunk->chunkZ))
        continue;

      const LightValues *wl = workingLayer(neighborKey, sectionY);
      const auto &layer =
          sec->layers[static_cast<std::size_t>(LightLayer::Sky)];
      std::optional<std::uint8_t> neighborUniform;
      if (wl) {
        if (wl->isUniformFast())
          neighborUniform = wl->uniformValueFast();
      } else if (!layer.isMissing()) {
        if (layer.isUniform())
          neighborUniform = layer.uniformValue();
      }
      if (neighborUniform && *neighborUniform <= 1)
        continue;

      const LightValues *ownWl = workingLayer(key, sectionY);
      const auto &ownLayer =
          ownSec->layers[static_cast<std::size_t>(LightLayer::Sky)];
      const LightValues *ownInheritedWl = nullptr;
      const LightSectionSnapshot *ownInheritedRaw = nullptr;
      bool ownMissingAll15 = false;
      std::optional<std::uint8_t> ownUniform;
      if (ownWl) {
        if (ownWl->isUniformFast())
          ownUniform = ownWl->uniformValueFast();
      } else if (!ownLayer.isMissing()) {
        if (ownLayer.isUniform())
          ownUniform = ownLayer.uniformValue();
      } else {
        WorkingLayers &oLayers = getOwnLayers();
        const int ownBaseY = inheritedBase(oLayers, chunk, sectionY);
        if (ownBaseY == kNoInheritedSection) {
          ownMissingAll15 = true;
          ownUniform = 15;
        } else {
          const int ownBaseIndex = workingSectionIndex(ownBaseY);
          ownInheritedWl =
              ownBaseIndex < 0
                  ? nullptr
                  : oLayers.sections[static_cast<std::size_t>(ownBaseIndex)]
                        .get();
          ownInheritedRaw = chunk->section(ownBaseY);
          if (ownInheritedWl) {
            if (ownInheritedWl->isUniformFast())
              ownUniform = ownInheritedWl->uniformValueFast();
          } else if (ownInheritedRaw) {
            const auto &inhLayer =
                ownInheritedRaw
                    ->layers[static_cast<std::size_t>(LightLayer::Sky)];
            if (inhLayer.isMissing()) {
              ownMissingAll15 = true;
              ownUniform = 15;
            } else if (inhLayer.isUniform()) {
              ownUniform = inhLayer.uniformValue();
            }
          } else {
            ownMissingAll15 = true;
            ownUniform = 15;
          }
        }
      }

      if (noPendingDecreases && ownUniform && *ownUniform == 15)
        continue;

      const LightValues *inheritedWl = nullptr;
      const LightSectionSnapshot *inheritedRaw = nullptr;
      bool missingAll15 = false;
      if (!wl && layer.isMissing()) {
        WorkingLayers &nLayers = getNLayers();
        const int baseY = inheritedBase(nLayers, neighbor, sectionY);
        if (baseY == kNoInheritedSection) {
          if (!ownWl && ownLayer.isMissing() && ownMissingAll15)
            continue;
          missingAll15 = true;
          neighborUniform = 15;
        } else {
          const int baseIndex = workingSectionIndex(baseY);
          inheritedWl =
              baseIndex < 0
                  ? nullptr
                  : nLayers.sections[static_cast<std::size_t>(baseIndex)].get();
          inheritedRaw = neighbor->section(baseY);
          if (inheritedWl) {
            if (inheritedWl->isUniformFast()) {
              neighborUniform = inheritedWl->uniformValueFast();
              if (*neighborUniform <= 1)
                continue;
            }
          } else if (inheritedRaw &&
                     inheritedRaw
                         ->layers[static_cast<std::size_t>(LightLayer::Sky)]
                         .isUniform()) {
            const std::uint8_t u =
                inheritedRaw
                    ->layers[static_cast<std::size_t>(LightLayer::Sky)]
                    .uniformValue();
            if (u <= 1)
              continue;
            neighborUniform = u;
          }
        }
      }

      if (noPendingDecreases && neighborUniform && ownUniform &&
          static_cast<int>(*neighborUniform) - 1 <=
              static_cast<int>(*ownUniform))
        continue;

      const int baseY = sectionY * 16;
      const auto readFaceLevel = [&](int x, int y, int z) -> int {
        if (wl)
          return (*wl)[lightIndex(x, y, z)];
        if (!layer.isMissing())
          return layer.get(x, y, z);
        if (missingAll15)
          return 15;
        if (inheritedWl)
          return (*inheritedWl)[lightIndex(x, 0, z)];
        return (inheritedRaw &&
                !inheritedRaw->layers[static_cast<std::size_t>(LightLayer::Sky)]
                     .isMissing())
                   ? inheritedRaw->light(LightLayer::Sky, x, 0, z)
                   : 15;
      };
      const auto readOwnFaceLevel = [&](int x, int y, int z) -> int {
        if (ownUniform)
          return *ownUniform;
        if (ownWl)
          return (*ownWl)[lightIndex(x, y, z)];
        if (!ownLayer.isMissing())
          return ownLayer.get(x, y, z);
        if (ownMissingAll15)
          return 15;
        if (ownInheritedWl)
          return (*ownInheritedWl)[lightIndex(x, 0, z)];
        return (ownInheritedRaw &&
                !ownInheritedRaw
                     ->layers[static_cast<std::size_t>(LightLayer::Sky)]
                     .isMissing())
                   ? ownInheritedRaw->light(LightLayer::Sky, x, 0, z)
                   : 15;
      };

      const bool inBlockRange =
          sectionY >= owner.minBlockSectionY &&
          sectionY < owner.minBlockSectionY + owner.blockSectionCount;
      const LightSectionView *ownDirectView = nullptr;
      bool ownViewFetched = false;
      const LightSectionView *neighborDirectView = nullptr;
      bool neighborViewFetched = false;
      const auto ownOpacityAt = [&](int x, int y, int z) -> int {
        if (!inBlockRange)
          return 1;
        if (!ownViewFetched) {
          ownViewFetched = true;
          ownDirectView = owner.directSectionViewPtr(key, sectionY);
        }
        if (!ownDirectView)
          return 16;
        return lightOpacity(owner.propertiesForState(
            ownDirectView->atomicStateAt(lightIndex(x, y, z))));
      };
      const auto neighborEmptyShapeAt = [&](int x, int y, int z) -> bool {
        if (!inBlockRange)
          return true;
        if (!neighborViewFetched) {
          neighborViewFetched = true;
          neighborDirectView =
              owner.directSectionViewPtr(neighborKey, sectionY);
        }
        if (!neighborDirectView)
          return false;
        return emptyShape(owner.propertiesForState(
            neighborDirectView->atomicStateAt(lightIndex(x, y, z))));
      };

      if (faceDir == 2 || faceDir == 3) {
        const int localZ = (faceDir == 2) ? 0 : 15;
        const int ownLocalZ = (faceDir == 2) ? 15 : 0;
        const int worldZ = nMinZ + localZ;
        for (int y = 0; y < 16; ++y) {
          for (int x = 0; x < 16; ++x) {
            const int level = readFaceLevel(x, y, localZ);
            if (level <= 1)
              continue;
            if (noPendingDecreases) {
              const int toLevel = readOwnFaceLevel(x, y, ownLocalZ);
              if (level - 1 <= toLevel)
                continue;
              if (level - ownOpacityAt(x, y, ownLocalZ) <= toLevel)
                continue;
            }
            const LightPos pos{nMinX + x, baseY + y, worldZ};
            enqueueIncrease(pos, static_cast<std::uint8_t>(level), outMask,
                            neighborEmptyShapeAt(x, y, localZ), false);
          }
        }
      } else {
        const int localX = (faceDir == 4) ? 0 : 15;
        const int ownLocalX = (faceDir == 4) ? 15 : 0;
        const int worldX = nMinX + localX;
        for (int y = 0; y < 16; ++y) {
          for (int z = 0; z < 16; ++z) {
            const int level = readFaceLevel(localX, y, z);
            if (level <= 1)
              continue;
            if (noPendingDecreases) {
              const int toLevel = readOwnFaceLevel(ownLocalX, y, z);
              if (level - 1 <= toLevel)
                continue;
              if (level - ownOpacityAt(ownLocalX, y, z) <= toLevel)
                continue;
            }
            const LightPos pos{worldX, baseY + y, nMinZ + z};
            enqueueIncrease(pos, static_cast<std::uint8_t>(level), outMask,
                            neighborEmptyShapeAt(localX, y, z), false);
          }
        }
      }
    }
  }
}

void SkyLightPropagator::seedOutgoing(std::uint64_t key,
                                      std::uint8_t directionMask) {
  const LightChunkSnapshot *chunk = stateFor(key);
  if (!chunk)
    return;
  for (int direction = 2; direction < 6; ++direction) {
    if ((directionMask & (1u << direction)) == 0)
      continue;
    const LightPos delta = kDirectionOffsets[direction];
    const LightChunkSnapshot *neighbor =
        stateFor(chunkKey(chunk->chunkX + delta.x, chunk->chunkZ + delta.z));
    if (!neighbor)
      continue;
    forEachFaceCell(owner, chunk, direction, [&](LightPos position) {
      const int level = storedLevel(position);
      if (level <= 1)
        return;
      const LightPos to = offset(position, direction);
      if (level - 1 <= storedLevel(to))
        return;
      enqueueIncrease(position, static_cast<std::uint8_t>(level),
                      static_cast<std::uint8_t>(1u << direction),
                      emptyShape(stateAt(position)), false);
    });
  }
}

void SkyLightPropagator::clearIncomingFrom(std::uint64_t removedKey) {
  const int chunkX = static_cast<int>(removedKey >> 32);
  const int chunkZ = static_cast<int>(static_cast<std::uint32_t>(removedKey));
  for (int direction = 2; direction < 6; ++direction) {
    const LightPos delta = kDirectionOffsets[direction];
    const LightChunkSnapshot *neighbor =
        stateFor(chunkKey(chunkX + delta.x, chunkZ + delta.z));
    if (!neighbor)
      continue;
    forEachFaceCell(owner, neighbor, direction ^ 1, [&](LightPos position) {
      enqueueCheck(position);
    });
  }
}

void SkyLightPropagator::syncStorageEligibility(
    const FlatSet<std::uint64_t, UInt64Hash> *skipAllocateChunks) {
  storedEligible.clear();
  eligibleValid = false;
  const int lightCount = owner.blockSectionCount + 2;
  const bool useMask = lightCount <= 64;
  const std::uint64_t allLightMask =
      lightCount >= 64 ? ~std::uint64_t{0}
                       : ((std::uint64_t{1} << lightCount) - 1);
  for (std::uint64_t key : affected) {
    if (removed.contains(key))
      continue;
    WorkingChunk *chunkPtr = ensureWorking(key);
    if (!chunkPtr)
      continue;
    WorkingChunk &chunk = *chunkPtr;
    const int sectionX = static_cast<int>(static_cast<std::int32_t>(key >> 32));
    const int sectionZ = static_cast<int>(static_cast<std::uint32_t>(key));
    const int minLightY = chunk.snapshot->minLightSectionY();
    const bool skipAlloc =
        skipAllocateChunks != nullptr && skipAllocateChunks->contains(key);
    if (useMask) {
      std::uint64_t combined = 0;
      for (int dx = -1; dx <= 1; ++dx)
        for (int dz = -1; dz <= 1; ++dz)
          combined |= chunkBlockNonEmptyMask(chunkKey(sectionX + dx, sectionZ + dz));
      const std::uint64_t eligibleMask =
          ((combined << 1) | combined | (combined >> 1)) & allLightMask;
      WorkingLayers &wl = workingLayers(key);
      wl.eligibleMask = eligibleMask;
      wl.hasEligibleMask = true;
      for (int idx = 0; idx < lightCount; ++idx) {
        const int y = minLightY + idx;
        if (((eligibleMask >> idx) & 1u) != 0) {
          if (!skipAlloc)
            allocateSection(key, y);
        } else {
          if (wl.sections[static_cast<std::size_t>(idx)]) {
            dropWorkingLayer(key, y);
            invalidateInheritedBases(key);
          }
          unmarkSectionDirty({sectionX, y, sectionZ});
          const auto *old = chunk.snapshot->section(y);
          if (old &&
              !old->layers[static_cast<std::size_t>(LightLayer::Sky)]
                   .isMissing()) {
            auto *edit = chunk.sectionForEdit(y);
            edit->layers[static_cast<std::size_t>(LightLayer::Sky)] =
                LightLayerSnapshot::missing();
            chunk.dirtySections.push_back(y);
            chunk.dirty = true;
            chunk.propagated = true;
          }
        }
      }
      continue;
    }

    for (int y = minLightY;
         y < chunk.snapshot->minBlockSectionY +
                 chunk.snapshot->blockSectionCount + 1;
         ++y) {
      // 原版规则：本段与周围 26 个邻居全空时，横向不可能有光进来，该层可以省略。
      // 判定范围由调用方收窄为“本批真正要计算的区块”，它们的窗口恰好是“自身 +
      // 8 个邻居”，而 Light 的依赖保证这 8 个邻居都已注册几何 → 结果唯一确定。
      bool eligible = false;
      for (int dx = -1; dx <= 1 && !eligible; ++dx)
        for (int dz = -1; dz <= 1 && !eligible; ++dz)
          for (int dy = -1; dy <= 1 && !eligible; ++dy)
            eligible =
                blockSectionNonEmpty(sectionX + dx, y + dy, sectionZ + dz);
      const SectionPos3 sectionKey{sectionX, y, sectionZ};
      if (eligible) {
        storedEligible.insert(sectionKey);
        if (!skipAlloc)
          allocateSection(key, y);
      } else {
        dropWorkingLayer(key, y);
        invalidateInheritedBases(key);
        unmarkSectionDirty(sectionKey);
        const auto *old = chunk.snapshot->section(y);
        if (old &&
            !old->layers[static_cast<std::size_t>(LightLayer::Sky)]
                 .isMissing()) {
          auto *edit = chunk.sectionForEdit(y);
          edit->layers[static_cast<std::size_t>(LightLayer::Sky)] =
              LightLayerSnapshot::missing();
          chunk.dirtySections.push_back(y);
          chunk.dirty = true;
          chunk.propagated = true;
        }
      }
    }
  }
  storageReady = true;
}

std::vector<std::uint64_t> SkyLightPropagator::expandNeighborEligibility(
    const FlatSet<std::uint64_t, UInt64Hash> &loadedChunks,
    const FlatSet<std::uint64_t, UInt64Hash> &alreadyScoped) {
  std::vector<std::uint64_t> expanded;
  if (loadedChunks.empty())
    return expanded;
  const int lightCount = owner.blockSectionCount + 2;
  const bool useMask = lightCount <= 64;
  const std::uint64_t allLightMask =
      lightCount >= 64 ? ~std::uint64_t{0}
                       : ((std::uint64_t{1} << lightCount) - 1);
  const int minLightY = owner.minBlockSectionY - 1;
  FlatSet<std::uint64_t, UInt64Hash> expandedSet;

  for (std::uint64_t dKey : loadedChunks) {
    if (removed.contains(dKey))
      continue;
    const int dX = static_cast<int>(static_cast<std::int32_t>(dKey >> 32));
    const int dZ = static_cast<int>(static_cast<std::uint32_t>(dKey));
    if (useMask) {
      const std::uint64_t dMask = chunkBlockNonEmptyMask(dKey);
      for (int dx = -1; dx <= 1; ++dx) {
        for (int dz = -1; dz <= 1; ++dz) {
          const std::uint64_t nKey = chunkKey(dX + dx, dZ + dz);
          if (removed.contains(nKey) || alreadyScoped.contains(nKey))
            continue;
          std::uint64_t blockMask = dMask;
          if (nKey == dKey) {
            for (int sx = -1; sx <= 1; ++sx)
              for (int sz = -1; sz <= 1; ++sz)
                blockMask |= chunkBlockNonEmptyMask(chunkKey(dX + sx, dZ + sz));
          }
          if (blockMask == 0)
            continue;
          const std::uint64_t addedEligible =
              ((blockMask << 1) | blockMask | (blockMask >> 1)) & allLightMask;
          const LightChunkSnapshot *nSnap = stateFor(nKey);
          if (!nSnap)
            continue;
          std::uint64_t existingMask = 0;
          if (const WorkingLayers *existingWl = findWorkingLayers(nKey);
              existingWl && existingWl->hasEligibleMask) {
            existingMask = existingWl->eligibleMask;
          } else {
            for (int idx = 0; idx < lightCount; ++idx) {
              const int y = minLightY + idx;
              if (workingLayer(nKey, y) != nullptr) {
                existingMask |= (std::uint64_t{1} << idx);
                continue;
              }
              const auto *sec = nSnap->section(y);
              if (sec &&
                  !sec->layers[static_cast<std::size_t>(LightLayer::Sky)]
                       .isMissing()) {
                existingMask |= (std::uint64_t{1} << idx);
              }
            }
          }
          const std::uint64_t newlyEligible = addedEligible & ~existingMask;
          if (newlyEligible == 0)
            continue;
          WorkingLayers &wl = workingLayers(nKey);
          wl.eligibleMask = existingMask | newlyEligible;
          wl.hasEligibleMask = true;
          std::uint64_t bits = newlyEligible;
          while (bits != 0) {
            const int idx = std::countr_zero(bits);
            bits &= bits - 1;
            allocateSection(nKey, minLightY + idx);
          }
          if (expandedSet.insert(nKey).second)
            expanded.push_back(nKey);
        }
      }
      continue;
    }

    // Fallback for > 62 block sections.
    for (int dx = -1; dx <= 1; ++dx) {
      for (int dz = -1; dz <= 1; ++dz) {
        const int nX = dX + dx;
        const int nZ = dZ + dz;
        const std::uint64_t nKey = chunkKey(nX, nZ);
        if (removed.contains(nKey) || alreadyScoped.contains(nKey))
          continue;
        const LightChunkSnapshot *nSnap = stateFor(nKey);
        if (!nSnap)
          continue;
        const int sourceRadius = nKey == dKey ? 1 : 0;
        bool addedAny = false;
        for (int y = minLightY; y < minLightY + lightCount; ++y) {
          bool eligible = false;
          for (int sx = -sourceRadius; sx <= sourceRadius && !eligible; ++sx)
            for (int sz = -sourceRadius; sz <= sourceRadius && !eligible; ++sz)
              for (int sy = -1; sy <= 1 && !eligible; ++sy)
                eligible = blockSectionNonEmpty(dX + sx, y + sy, dZ + sz);
          if (!eligible)
            continue;
          const auto *sec = nSnap->section(y);
          if (sec &&
              sec->layers[static_cast<std::size_t>(LightLayer::Sky)]
                  .isMissing() &&
              workingLayer(nKey, y) == nullptr) {
            storedEligible.insert({nX, y, nZ});
            allocateSection(nKey, y);
            addedAny = true;
          }
        }
        if (addedAny && expandedSet.insert(nKey).second)
          expanded.push_back(nKey);
      }
    }
  }
  if (!expanded.empty()) {
    eligibleValid = false;
    storageReady = true;
  }
  return expanded;
}

int SkyLightPropagator::columnSource(std::uint64_t key, int localX,
                                     int localZ) {
  WorkingChunk *chunk = workingChunk(key);
  if (!chunk)
    return owner.minBlockSectionY * 16 - 1;
  return sourcesForWorking(key, *chunk)[HeightmapColumnKey(localX, localZ)];
}

SkyColumnSources &SkyLightPropagator::sourcesForWorking(std::uint64_t key,
                                                        WorkingChunk &) {
  auto found = sourceHeights.find(key);
  if (found == sourceHeights.end())
    found = sourceHeights.emplace(key, computeSources(key)).first;
  return found->second;
}

int SkyLightPropagator::updateColumnSource(std::uint64_t key, int localX,
                                           int localZ, int changedY) {
  WorkingChunk *chunk = workingChunk(key);
  if (!chunk)
    return owner.minBlockSectionY * 16 - 1;
  auto &sources = sourcesForWorking(key, *chunk);
  const int column = HeightmapColumnKey(localX, localZ);
  int source = sources[column];
  if (changedY + 1 < source)
    return source;

  const auto updateEdge = [&](int edgeY) {
    if (edgeY < owner.minBlockSectionY * 16)
      return;
    const int upperY = edgeY + 1;
    const auto &top = sourcePropertyAt(key, localX, upperY, localZ);
    const auto &bottom = sourcePropertyAt(key, localX, edgeY, localZ);
    if (isSourceEdgeOccluded(top, bottom)) {
      if (upperY > source)
        source = upperY;
    } else if (upperY == source) {
      source = findSourceBelow(key, localX, localZ, edgeY);
    }
  };
  updateEdge(changedY);
  updateEdge(changedY - 1);
  sources[column] = static_cast<std::int16_t>(source);
  return source;
}

void SkyLightPropagator::applyColumnSource(std::uint64_t key, int localX,
                                           int localZ, int oldSource,
                                           int newSource) {
  WorkingChunk *chunk = workingChunk(key);
  if (!chunk || oldSource == newSource)
    return;
  const int chunkX = chunk->chunkX;
  const int chunkZ = chunk->chunkZ;
  const int bx = chunkX * 16 + localX;
  const int bz = chunkZ * 16 + localZ;
  const int blockMinY = owner.minBlockSectionY * 16;
  const int lightBottom = (owner.minBlockSectionY - 1) * 16;
  const bool borderZ0 = localZ == 0;
  const bool borderZ15 = localZ == 15;
  const bool borderX0 = localX == 0;
  const bool borderX15 = localX == 15;
  const bool isChunkBorder = borderZ0 || borderZ15 || borderX0 || borderX15;

  const auto ineligibleBorderDirs = [&](int secY) -> std::uint8_t {
    if (!isChunkBorder)
      return 0;
    std::uint8_t mask = 0;
    if (borderZ0 && isSectionStoredEligible(chunkX, secY, chunkZ - 1))
      mask |= static_cast<std::uint8_t>(1u << 2);
    if (borderZ15 && isSectionStoredEligible(chunkX, secY, chunkZ + 1))
      mask |= static_cast<std::uint8_t>(1u << 3);
    if (borderX0 && isSectionStoredEligible(chunkX - 1, secY, chunkZ))
      mask |= static_cast<std::uint8_t>(1u << 4);
    if (borderX15 && isSectionStoredEligible(chunkX + 1, secY, chunkZ))
      mask |= static_cast<std::uint8_t>(1u << 5);
    return mask;
  };

  if (newSource > oldSource) {
    const int oldFirst = oldSource == blockMinY - 1 ? lightBottom : oldSource;
    const int minSecY = oldFirst >> 4;
    const int maxSecY = (newSource - 1) >> 4;
    for (int secY = minSecY; secY <= maxSecY; ++secY) {
      const int yLo = std::max(oldFirst, secY * 16);
      const int yHi = std::min(newSource, (secY + 1) * 16);
      if (storageReady && !eligibleHere(chunkX, secY, chunkZ)) {
        const std::uint8_t borderDirs = ineligibleBorderDirs(secY);
        if (borderDirs == 0)
          continue;
        const int oldLevel = storedLevel({bx, yLo, bz});
        if (oldLevel > 0) {
          for (int y = yLo; y < yHi; ++y)
            enqueueDecrease({bx, y, bz}, static_cast<std::uint8_t>(oldLevel),
                            borderDirs);
        }
        continue;
      }
      const SectionCacheEntry *entry = &lookupSection({bx, yLo, bz});
      if (!entry->snapshot)
        continue;
      for (int y = yLo; y < yHi; ++y) {
        const LightPos position{bx, y, bz};
        const int oldLevel = storedLevelInEntry(*entry, position);
        if (oldLevel > 0) {
          bool insertedSection = false;
          setStoredLevelInEntry(*entry, position, 0, oldLevel, insertedSection);
          if (insertedSection)
            entry = &lookupSection(position);
          std::uint8_t dirs = 0b111100u;
          if (y == oldFirst)
            dirs |= static_cast<std::uint8_t>(1u << 0);
          if (y == newSource - 1)
            dirs |= static_cast<std::uint8_t>(1u << 1);
          enqueueDecrease(position, static_cast<std::uint8_t>(oldLevel), dirs);
        }
      }
    }
  } else {
    const int newFirst = newSource == blockMinY - 1 ? lightBottom : newSource;
    const int minSecY = newFirst >> 4;
    const int maxSecY = (oldSource - 1) >> 4;
    for (int secY = minSecY; secY <= maxSecY; ++secY) {
      const int yLo = std::max(newFirst, secY * 16);
      const int yHi = std::min(oldSource, (secY + 1) * 16);
      if (storageReady && !eligibleHere(chunkX, secY, chunkZ)) {
        const std::uint8_t borderDirs = ineligibleBorderDirs(secY);
        if (borderDirs == 0)
          continue;
        for (int y = yLo; y < yHi; ++y)
          enqueueIncrease({bx, y, bz}, 15, borderDirs, false, true);
        continue;
      }
      const SectionCacheEntry *entry = &lookupSection({bx, yLo, bz});
      if (!entry->snapshot)
        continue;
      for (int y = yLo; y < yHi; ++y) {
        const LightPos position{bx, y, bz};
        const int oldLevel = storedLevelInEntry(*entry, position);
        bool insertedSection = false;
        setStoredLevelInEntry(*entry, position, 15, oldLevel, insertedSection);
        if (insertedSection)
          entry = &lookupSection(position);
        std::uint8_t dirs = 0b111100u;
        if (y == newFirst)
          dirs |= static_cast<std::uint8_t>(1u << 0);
        if (y == oldSource - 1)
          dirs |= static_cast<std::uint8_t>(1u << 1);
        enqueueIncrease(position, 15, dirs, false, true);
      }
    }
  }
  if (newSource > oldSource)
    seedColumn(chunkX, chunkZ, localX, localZ, newSource);
}

void SkyLightPropagator::run() {
  while (!checkQueue.empty()) {
    const LightPos position = checkQueue.pop();
    checks.erase(position);
    checkNode(position);
  }
  static constexpr std::array<std::ptrdiff_t, 6> kCellDelta{
      {-256, 256, -16, 16, -1, 1}};
  static constexpr std::array<std::uint8_t, 6> kOutDirMask{
      {static_cast<std::uint8_t>(63u & ~(1u << 1)),
       static_cast<std::uint8_t>(63u & ~(1u << 0)),
       static_cast<std::uint8_t>(63u & ~(1u << 3)),
       static_cast<std::uint8_t>(63u & ~(1u << 2)),
       static_cast<std::uint8_t>(63u & ~(1u << 5)),
       static_cast<std::uint8_t>(63u & ~(1u << 4))}};

  for (int level = 15; level >= 1; --level) {
    const std::uint16_t levelBit = static_cast<std::uint16_t>(1u << level);
    if ((decreaseBucketMask_ & levelBit) == 0)
      continue;
    auto &bucket = decreaseBuckets[static_cast<std::size_t>(level)];
    bool hasCachedSec = false;
    SectionPos3 cachedSec{};
    const SectionCacheEntry *fromEntry = nullptr;
    const SkyColumnSources *secSources = nullptr;
    int secBaseY = 0;
    bool dirtiedSec = false;

    const int levelMinus1 = level - 1;
    const std::size_t bucketSize = bucket.size();
    const DecreaseTask *const tasks = bucket.data();
    for (std::size_t ti = 0; ti < bucketSize; ++ti) {
      const DecreaseTask &task = tasks[ti];
      ++owner.lightQueueEntries;
      const SectionPos3 sec = sectionOf(task.position);
      if (!hasCachedSec || !(sec == cachedSec)) {
        cachedSec = sec;
        hasCachedSec = true;
        fromEntry = &lookupSection(task.position);
        secSources = chunkSourcesOrNull(sec.x, sec.z);
        secBaseY = sec.y * 16;
        dirtiedSec = false;
      } else if (fromEntry->generation != sectionCacheGen_) {
        fromEntry = &lookupSection(task.position);
      }
      const int lx = task.position.x & 15;
      const int ly = task.position.y & 15;
      const int lz = task.position.z & 15;
      const bool isInterior =
          (static_cast<unsigned>(lx - 1) < 14u) &
          (static_cast<unsigned>(ly - 1) < 14u) &
          (static_cast<unsigned>(lz - 1) < 14u);
      if (isInterior && fromEntry->mixedBytes != nullptr &&
          secSources != nullptr) [[likely]] {
        std::atomic<std::uint8_t> *const bytes = fromEntry->mixedBytes;
        const std::size_t fromCell =
            lightIndex(task.position.x, task.position.y, task.position.z);
        std::uint8_t dirs = task.directions;
        while (dirs != 0) {
          const int dir = std::countr_zero(dirs);
          dirs &= static_cast<std::uint8_t>(dirs - 1);
          const LightPos delta = kDirectionOffsets[static_cast<std::size_t>(dir)];
          const int nx = lx + delta.x;
          const int ny = ly + delta.y;
          const int nz = lz + delta.z;
          if (secBaseY + ny >= (*secSources)[HeightmapColumnKey(nx, nz)]) {
            enqueueIncrease({task.position.x + delta.x,
                             task.position.y + delta.y,
                             task.position.z + delta.z},
                            15, 63, false, true);
            continue;
          }
          const std::size_t nCell = static_cast<std::size_t>(
              static_cast<std::ptrdiff_t>(fromCell) + kCellDelta[dir]);
          auto &slot = bytes[nCell >> 1];
          const std::uint8_t packed = slot.load(std::memory_order_relaxed);
          const unsigned shift = static_cast<unsigned>((nCell & 1) * 4);
          const int toLevel = static_cast<int>((packed >> shift) & 15);
          if (toLevel == 0)
            continue;
          const LightPos to{task.position.x + delta.x,
                            task.position.y + delta.y,
                            task.position.z + delta.z};
          if (toLevel <= levelMinus1) {
            const std::uint8_t mask = static_cast<std::uint8_t>(15u << shift);
            slot.store(static_cast<std::uint8_t>(packed & ~mask),
                       std::memory_order_relaxed);
            if (!dirtiedSec) {
              dirtiedSec = true;
              markSectionDirty(sec);
            }
            if (toLevel > 1) {
              decreaseBuckets[static_cast<std::size_t>(toLevel)].push_back(
                  DecreaseTask{to, static_cast<std::uint8_t>(toLevel),
                               kOutDirMask[dir]});
              decreaseBucketMask_ |= static_cast<std::uint16_t>(1u << toLevel);
            }
          } else {
            enqueueIncrease(to, static_cast<std::uint8_t>(toLevel),
                            static_cast<std::uint8_t>(1u << (dir ^ 1)), false,
                            false);
          }
        }
      } else {
        propagateDecrease(task);
      }
    }
    bucket.clear();
    decreaseBucketMask_ &= static_cast<std::uint16_t>(~levelBit);
  }
  for (int level = 15; level >= 1; --level) {
    const std::uint16_t levelBit = static_cast<std::uint16_t>(1u << level);
    if ((increaseBucketMask_ & levelBit) == 0)
      continue;
    auto &bucket = increaseBuckets[static_cast<std::size_t>(level)];
    bool hasCachedSec = false;
    SectionPos3 cachedSec{};
    bool isPadding = false;
    const SectionCacheEntry *fromEntry = nullptr;
    const LightEngineHost::DirectSectionCacheEntry *fromDirect = nullptr;
    bool dirtiedSec = false;

    const int fromLevelMinus1 = level - 1;
    const std::size_t bucketSize = bucket.size();
    const IncreaseTask *const tasks = bucket.data();
    for (std::size_t ti = 0; ti < bucketSize; ++ti) {
      const IncreaseTask &task = tasks[ti];
      ++owner.lightQueueEntries;
      const SectionPos3 sec = sectionOf(task.position);
      if (!hasCachedSec || !(sec == cachedSec)) {
        cachedSec = sec;
        hasCachedSec = true;
        isPadding = sec.y == owner.minBlockSectionY - 1 ||
                    sec.y == owner.minBlockSectionY + owner.blockSectionCount;
        fromEntry = &lookupSection(task.position);
        fromDirect =
            isPadding
                ? nullptr
                : owner.lookupDirectSectionCache(chunkKey(sec.x, sec.z), sec.y);
        if (fromDirect && !fromDirect->fastPropsBuilt)
          owner.buildFastProps(*fromDirect);
        dirtiedSec = false;
      } else if (fromEntry->generation != sectionCacheGen_) {
        fromEntry = &lookupSection(task.position);
      }

      const std::size_t fromCell =
          lightIndex(task.position.x, task.position.y, task.position.z);
      int fromLevel;
      if (fromEntry->mixedBytes) {
        const std::uint8_t packed =
            fromEntry->mixedBytes[fromCell >> 1].load(std::memory_order_relaxed);
        fromLevel = static_cast<int>((packed >> ((fromCell & 1) * 4)) & 15);
      } else {
        fromLevel = storedLevelInEntry(*fromEntry, task.position);
      }
      if (task.fromEmission && fromLevel < level) {
        bool insertedSection = false;
        setStoredLevelInEntry(*fromEntry, task.position, level, fromLevel,
                              insertedSection);
        if (insertedSection)
          fromEntry = &lookupSection(task.position);
        fromLevel = level;
      }
      if (fromLevel != level)
        continue;

      const int lx = task.position.x & 15;
      const int ly = task.position.y & 15;
      const int lz = task.position.z & 15;
      std::uint8_t crossMask = 0;
      if (ly == 0)
        crossMask |= static_cast<std::uint8_t>(1u << 0);
      else if (ly == 15)
        crossMask |= static_cast<std::uint8_t>(1u << 1);
      if (lz == 0)
        crossMask |= static_cast<std::uint8_t>(1u << 2);
      else if (lz == 15)
        crossMask |= static_cast<std::uint8_t>(1u << 3);
      if (lx == 0)
        crossMask |= static_cast<std::uint8_t>(1u << 4);
      else if (lx == 15)
        crossMask |= static_cast<std::uint8_t>(1u << 5);

      const std::uint8_t sameDirs =
          static_cast<std::uint8_t>(task.directions & ~crossMask);
      const std::uint8_t crossDirs =
          static_cast<std::uint8_t>(task.directions & crossMask);

      // Uniform 段内所有同段邻居亮度均等于 fromLevel >= fromLevel - 1，无需传播同段方向。
      if (fromEntry->mixedBytes == nullptr) {
        const bool isUniformSec =
            (fromEntry->values != nullptr && fromEntry->values->isUniformFast()) ||
            (fromEntry->values == nullptr && fromEntry->snapshot != nullptr &&
             fromEntry->snapshot->layers[static_cast<std::size_t>(LightLayer::Sky)]
                 .isUniform());
        if (isUniformSec) {
          if (crossDirs != 0)
            propagateIncreaseBoundary(task, crossDirs, fromEntry, fromDirect,
                                      isPadding);
          continue;
        }
        propagateIncreaseBoundary(task, task.directions, fromEntry, fromDirect,
                                  isPadding);
        continue;
      }

      if (sameDirs != 0 &&
          (isPadding || (fromDirect != nullptr && fromDirect->kind >= 1)))
          [[likely]] {
        std::atomic<std::uint8_t> *const bytes = fromEntry->mixedBytes;
        const std::uint8_t kind = isPadding ? 1 : fromDirect->kind;
        const CompactOptical singleOpt =
            isPadding ? kEmptyCompact : fromDirect->singleOpt;
        const std::uint8_t *const byteCells =
            kind == 2 ? fromDirect->byteCells : nullptr;
        const std::uint16_t palCount = kind >= 2 ? fromDirect->palCount : 0;
        const CompactOptical *const pal =
            kind >= 2 ? owner.fastPalData(*fromDirect) : nullptr;

        std::uint8_t fromShape = 0;
        if (!task.fromEmpty) {
          CompactOptical fOpt;
          if (kind == 1) {
            fOpt = singleOpt;
          } else {
            const std::uint16_t pIdx =
                kind == 2
                    ? static_cast<std::uint16_t>(
                          std::atomic_ref<const std::uint8_t>(byteCells[fromCell])
                              .load(std::memory_order_relaxed))
                    : fromDirect->view.atomicPaletteIndexAt(fromCell);
            fOpt = pIdx < palCount
                       ? pal[pIdx]
                       : makeCompactOptical(owner.propertiesForState(
                             fromDirect->view.atomicStateAt(fromCell)));
          }
          if ((fOpt.shape & 0x7Fu) == 0x7Fu) [[unlikely]]
            incomplete = true;
          fromShape = static_cast<std::uint8_t>(fOpt.shape & 0x7Fu);
        }

        std::uint8_t dirs = sameDirs;
        if (kind == 1) {
          const int newLevel = level - static_cast<int>(singleOpt.opacity);
          if ((singleOpt.shape & 0x7Fu) == 0x7Fu) [[unlikely]]
            incomplete = true;
          if (newLevel > 0) {
            const std::uint8_t toShape =
                static_cast<std::uint8_t>(singleOpt.shape & 0x7Fu);
            const bool toEmpty = (singleOpt.shape & 0x80u) != 0u;
            while (dirs != 0) {
              const int dir = std::countr_zero(dirs);
              dirs &= static_cast<std::uint8_t>(dirs - 1);
              const std::size_t nCell = static_cast<std::size_t>(
                  static_cast<std::ptrdiff_t>(fromCell) + kCellDelta[dir]);
              auto &slot = bytes[nCell >> 1];
              const std::uint8_t packed = slot.load(std::memory_order_relaxed);
              const unsigned shift = static_cast<unsigned>((nCell & 1) * 4);
              const int toLevel = static_cast<int>((packed >> shift) & 15);
              if (newLevel <= toLevel)
                continue;
              if ((fromShape | toShape) != 0u &&
                  compactFaceOccludes(fromShape, toShape, dir))
                continue;
              const std::uint8_t mask = static_cast<std::uint8_t>(15u << shift);
              slot.store(static_cast<std::uint8_t>(
                             (packed & ~mask) |
                             (static_cast<std::uint8_t>(newLevel) << shift)),
                         std::memory_order_relaxed);
              if (!dirtiedSec) {
                dirtiedSec = true;
                markSectionDirty(sec);
              }
              if (newLevel > 1) {
                increaseBuckets[static_cast<std::size_t>(newLevel)].push_back(
                    IncreaseTask{offset(task.position, dir),
                                 static_cast<std::uint8_t>(newLevel),
                                 kOutDirMask[dir], toEmpty, false});
                increaseBucketMask_ |= static_cast<std::uint16_t>(1u << newLevel);
              }
            }
          }
        } else {
          while (dirs != 0) {
            const int dir = std::countr_zero(dirs);
            dirs &= static_cast<std::uint8_t>(dirs - 1);
            const std::size_t nCell = static_cast<std::size_t>(
                static_cast<std::ptrdiff_t>(fromCell) + kCellDelta[dir]);
            auto &slot = bytes[nCell >> 1];
            const std::uint8_t packed = slot.load(std::memory_order_relaxed);
            const unsigned shift = static_cast<unsigned>((nCell & 1) * 4);
            const int toLevel = static_cast<int>((packed >> shift) & 15);
            if (fromLevelMinus1 <= toLevel)
              continue;
            const std::uint16_t pIdx =
                kind == 2
                    ? static_cast<std::uint16_t>(
                          std::atomic_ref<const std::uint8_t>(byteCells[nCell])
                              .load(std::memory_order_relaxed))
                    : fromDirect->view.atomicPaletteIndexAt(nCell);
            const CompactOptical toOpt =
                pIdx < palCount
                    ? pal[pIdx]
                    : makeCompactOptical(owner.propertiesForState(
                          fromDirect->view.atomicStateAt(nCell)));
            if ((toOpt.shape & 0x7Fu) == 0x7Fu) [[unlikely]]
              incomplete = true;
            const int newLevel = level - static_cast<int>(toOpt.opacity);
            if (newLevel <= toLevel)
              continue;
            const std::uint8_t toShape =
                static_cast<std::uint8_t>(toOpt.shape & 0x7Fu);
            if ((fromShape | toShape) != 0u &&
                compactFaceOccludes(fromShape, toShape, dir))
              continue;
            const std::uint8_t mask = static_cast<std::uint8_t>(15u << shift);
            slot.store(static_cast<std::uint8_t>(
                           (packed & ~mask) |
                           (static_cast<std::uint8_t>(newLevel) << shift)),
                       std::memory_order_relaxed);
            if (!dirtiedSec) {
              dirtiedSec = true;
              markSectionDirty(sec);
            }
            if (newLevel > 1) {
              increaseBuckets[static_cast<std::size_t>(newLevel)].push_back(
                  IncreaseTask{offset(task.position, dir),
                               static_cast<std::uint8_t>(newLevel),
                               kOutDirMask[dir],
                               (toOpt.shape & 0x80u) != 0u, false});
              increaseBucketMask_ |= static_cast<std::uint16_t>(1u << newLevel);
            }
          }
        }
        if (crossDirs != 0)
          propagateIncreaseBoundary(task, crossDirs, fromEntry, fromDirect,
                                    isPadding);
      } else {
        propagateIncreaseBoundary(task, task.directions, fromEntry, fromDirect,
                                  isPadding);
      }
    }
    bucket.clear();
    increaseBucketMask_ &= static_cast<std::uint16_t>(~levelBit);
  }
}

void SkyLightPropagator::commitLayers() {
  const auto commitOne = [&](const SectionPos3 &position, std::uint64_t key) {
    WorkingChunk *chunk = ensureWorking(key);
    if (!chunk)
      return;
    const LightSectionSnapshot *current = chunk->snapshot->section(position.y);
    if (!current)
      return;
    const LightValues *layer = workingLayer(key, position.y);
    if (!layer)
      return;
    const auto uniform = layer->uniformValue();
    const LightLayerRef payload =
        uniform && layer->ref().isMixed()
            ? LightLayerRef(LightLayerSnapshot::uniform(*uniform))
            : layer->ref();
    if (!current->layers[static_cast<std::size_t>(LightLayer::Sky)].samePayload(
            payload)) {
      if (LightSectionSnapshot *section = chunk->sectionForEdit(position.y))
        section->layers[static_cast<std::size_t>(LightLayer::Sky)] = payload;
    }
    chunk->dirtySections.push_back(position.y);
    chunk->dirty = true;
    chunk->propagated = true;
  };
  const int minLightY = owner.minBlockSectionY - 1;
  for (const auto &[key, mask] : dirtySectionMasks) {
    const int chunkX = static_cast<int>(static_cast<std::int32_t>(key >> 32));
    const int chunkZ = static_cast<int>(static_cast<std::uint32_t>(key));
    std::uint64_t m = mask;
    while (m != 0) {
      // Iterate sections top-down (y descending) so inherited layers see upper sections first.
      const int idx = 63 - std::countl_zero(m);
      m &= ~(std::uint64_t{1} << idx);
      commitOne({chunkX, minLightY + idx, chunkZ}, key);
    }
  }
  if (!dirtySectionsOverflow.empty()) {
    std::vector<SectionPos3> ordered(dirtySectionsOverflow.begin(),
                                     dirtySectionsOverflow.end());
    std::sort(ordered.begin(), ordered.end(),
              [](const auto &left, const auto &right) {
                if (left.x != right.x)
                  return left.x < right.x;
                if (left.z != right.z)
                  return left.z < right.z;
                return left.y > right.y;
              });
    for (const SectionPos3 &position : ordered)
      commitOne(position, chunkKey(position.x, position.z));
  }
}

int SkyLightPropagator::workingSectionIndex(int sectionY) const {
  const std::int64_t index =
      static_cast<std::int64_t>(sectionY) -
      static_cast<std::int64_t>(owner.minBlockSectionY - 1);
  return index >= 0 && index < owner.blockSectionCount + 2
             ? static_cast<int>(index)
             : -1;
}

SkyLightPropagator::WorkingLayers *
SkyLightPropagator::findWorkingLayers(std::uint64_t chunkKeyValue) const {
  ChunkCacheEntry &entry = chunkCache_[chunkL1Slot(chunkKeyValue)];
  if (entry.key == chunkKeyValue && entry.layersValid)
    return entry.layers;
  const auto found = layersByChunk.find(chunkKeyValue);
  if (found == layersByChunk.end())
    return nullptr;
  WorkingLayers *ptr = found->second.get();
  if (entry.key != chunkKeyValue)
    entry = ChunkCacheEntry{chunkKeyValue, nullptr, ptr, false, true};
  else {
    entry.layers = ptr;
    entry.layersValid = true;
  }
  return ptr;
}

SkyLightPropagator::WorkingLayers &
SkyLightPropagator::workingLayers(std::uint64_t chunkKeyValue) const {
  ChunkCacheEntry &entry = chunkCache_[chunkL1Slot(chunkKeyValue)];
  if (entry.key == chunkKeyValue && entry.layersValid)
    return *entry.layers;
  const auto found = layersByChunk.find(chunkKeyValue);
  WorkingLayers *ptr = nullptr;
  if (found != layersByChunk.end()) {
    ptr = found->second.get();
  } else {
    auto inserted = layersByChunk.try_emplace(
        chunkKeyValue,
        scratch_.acquireWorkingLayers(
            static_cast<std::size_t>(owner.blockSectionCount + 2)));
    ptr = inserted.first->second.get();
  }
  if (entry.key != chunkKeyValue)
    entry = ChunkCacheEntry{chunkKeyValue, nullptr, ptr, false, true};
  else {
    entry.layers = ptr;
    entry.layersValid = true;
  }
  return *ptr;
}

LightValues *SkyLightPropagator::workingLayer(std::uint64_t chunkKeyValue,
                                              int sectionY) {
  return const_cast<LightValues *>(
      std::as_const(*this).workingLayer(chunkKeyValue, sectionY));
}

const LightValues *SkyLightPropagator::workingLayer(std::uint64_t chunkKeyValue,
                                                    int sectionY) const {
  const int index = workingSectionIndex(sectionY);
  if (index < 0)
    return nullptr;
  const WorkingLayers *layers = findWorkingLayers(chunkKeyValue);
  if (!layers)
    return nullptr;
  return layers->sections[static_cast<std::size_t>(index)].get();
}

void SkyLightPropagator::invalidateInheritedBases(
    std::uint64_t chunkKeyValue) const {
  WorkingLayers *layers = findWorkingLayers(chunkKeyValue);
  if (!layers)
    return;
  std::fill(layers->inherited.begin(), layers->inherited.end(),
            kUnknownInheritedSection);
}

LightValues *SkyLightPropagator::insertWorkingLayer(std::uint64_t chunkKeyValue,
                                                    int sectionY,
                                                    LightValues values,
                                                    bool invalidateInherited) {
  const int index = workingSectionIndex(sectionY);
  if (index < 0)
    return nullptr;
  WorkingLayers &layers = workingLayers(chunkKeyValue);
  std::unique_ptr<LightValues> &slot =
      layers.sections[static_cast<std::size_t>(index)];
  if (slot)
    return slot.get();
  slot = scratch_.acquireLightValues(std::move(values));
  if (invalidateInherited) {
    invalidateInheritedBases(chunkKeyValue);
    ++sectionCacheGen_;
  }
  return slot.get();
}

std::uint64_t
SkyLightPropagator::chunkBlockNonEmptyMask(std::uint64_t chunkKeyValue) const {
  if (const auto it = nonEmptyMasks.find(chunkKeyValue);
      it != nonEmptyMasks.end())
    return it->second;
  std::uint64_t mask = 0;
  const int count = std::min(owner.blockSectionCount, 62);
  if (owner.hasChunkGeometry(chunkKeyValue)) {
    for (int i = 0; i < count; ++i) {
      const int secY = owner.minBlockSectionY + i;
      if (const std::optional<bool> nonEmpty =
              owner.sectionNonEmpty(chunkKeyValue, secY)) {
        if (*nonEmpty)
          mask |= (std::uint64_t{1} << (i + 1));
      }
    }
  } else if (const LightChunkSnapshot *chunk = stateFor(chunkKeyValue)) {
    for (int i = 0; i < count; ++i) {
      const int secY = owner.minBlockSectionY + i;
      const LightSectionSnapshot *sec = chunk->section(secY);
      if (sec && !sec->empty)
        mask |= (std::uint64_t{1} << (i + 1));
    }
  }
  nonEmptyMasks.emplace(chunkKeyValue, mask);
  return mask;
}

void SkyLightPropagator::dropWorkingLayer(std::uint64_t chunkKeyValue,
                                          int sectionY) {
  const int index = workingSectionIndex(sectionY);
  if (index < 0)
    return;
  WorkingLayers *layers = findWorkingLayers(chunkKeyValue);
  if (!layers)
    return;
  auto &slot = layers->sections[static_cast<std::size_t>(index)];
  if (!slot)
    return;
  scratch_.releaseLightValues(slot);
  invalidateInheritedBases(chunkKeyValue);
  ++sectionCacheGen_;
}

void SkyLightPropagator::dropAllWorkingLayers(std::uint64_t chunkKeyValue) {
  ChunkCacheEntry &entry = chunkCache_[chunkL1Slot(chunkKeyValue)];
  if (entry.key == chunkKeyValue) {
    entry.layers = nullptr;
    entry.layersValid = false;
  }
  ++sectionCacheGen_;
  if (const auto it = layersByChunk.find(chunkKeyValue);
      it != layersByChunk.end()) {
    scratch_.releaseWorkingLayers(std::move(it->second));
    layersByChunk.erase(it);
  }
}

int SkyLightPropagator::inheritedBase(WorkingLayers &layers,
                                      const LightChunkSnapshot *chunk,
                                      int sectionY) const {
  const int index = workingSectionIndex(sectionY);
  if (index < 0)
    return kNoInheritedSection;
  const std::size_t cacheIndex = static_cast<std::size_t>(index);
  if (layers.inherited[cacheIndex] != kUnknownInheritedSection)
    return layers.inherited[cacheIndex];
  int result = kNoInheritedSection;
  for (int aboveY = sectionY + 1;
       aboveY < chunk->minBlockSectionY + chunk->blockSectionCount + 1;
       ++aboveY) {
    const int aboveIndex = workingSectionIndex(aboveY);
    if (aboveIndex < 0)
      continue;
    if (layers.sections[static_cast<std::size_t>(aboveIndex)]) {
      result = aboveY;
      break;
    }
    const LightSectionSnapshot *above = chunk->section(aboveY);
    if (above &&
        !above->layers[static_cast<std::size_t>(LightLayer::Sky)].isMissing()) {
      result = aboveY;
      break;
    }
  }
  layers.inherited[cacheIndex] = result;
  return result;
}

LightValues
SkyLightPropagator::initialWorkingLayer(std::uint64_t chunkKeyValue,
                                        const LightChunkSnapshot *chunk,
                                        int sectionY) const {
  LightValues layer{};
  const LightSectionSnapshot *section = chunk->section(sectionY);
  if (section &&
      !section->layers[static_cast<std::size_t>(LightLayer::Sky)].isMissing())
    return LightValues::fromLayer(
        section->layers[static_cast<std::size_t>(LightLayer::Sky)]);

  WorkingLayers &layers = workingLayers(chunkKeyValue);
  const int baseY = inheritedBase(layers, chunk, sectionY);
  const int baseIndex =
      baseY == kNoInheritedSection ? -1 : workingSectionIndex(baseY);
  const LightValues *workingBase =
      baseIndex < 0
          ? nullptr
          : layers.sections[static_cast<std::size_t>(baseIndex)].get();
  const LightSectionSnapshot *rawBase =
      baseY == kNoInheritedSection ? nullptr : chunk->section(baseY);
  if (workingBase) {
    if (const auto uniform = workingBase->uniformValue()) {
      layer.fill(*uniform);
      return layer;
    }
  } else if (!rawBase ||
             rawBase->layers[static_cast<std::size_t>(LightLayer::Sky)]
                 .isMissing()) {
    layer.fill(15);
    return layer;
  } else if (rawBase->layers[static_cast<std::size_t>(LightLayer::Sky)]
                 .isUniform()) {
    layer.fill(rawBase->layers[static_cast<std::size_t>(LightLayer::Sky)]
                   .uniformValue());
    return layer;
  }
  std::array<std::uint8_t, 256> cols{};
  bool allEqual = true;
  std::uint8_t first = 15;
  for (int z = 0; z < 16; ++z) {
    for (int x = 0; x < 16; ++x) {
      const std::uint8_t inherited =
          workingBase ? (*workingBase)[lightIndex(x, 0, z)]
                      : rawBase->light(LightLayer::Sky, x, 0, z);
      const std::size_t colIndex = static_cast<std::size_t>((z << 4) | x);
      cols[colIndex] = inherited;
      if (colIndex == 0)
        first = inherited;
      else if (inherited != first)
        allEqual = false;
    }
  }
  if (allEqual) {
    layer.fill(first);
    return layer;
  }
  layer.fillInheritedMixed(cols);
  return layer;
}

bool SkyLightPropagator::blockSectionNonEmpty(int x, int y, int z) const {
  const auto key = chunkKey(x, z);
  // 先查已经注册的几何：它在 InitializeLight 阶段就已登记，与“这个区块是否
  // 已经发布过光照快照”无关。
  if (const std::optional<bool> nonEmpty = owner.sectionNonEmpty(key, y))
    return *nonEmpty;
  const LightChunkSnapshot *chunk = stateFor(key);
  if (!chunk || y < chunk->minBlockSectionY ||
      y >= chunk->minBlockSectionY + chunk->blockSectionCount)
    return false;
  const LightSectionSnapshot *section = chunk->section(y);
  return section && !section->empty;
}

WorkingChunk *SkyLightPropagator::workingChunk(std::uint64_t key) {
  const auto found = working.find(key);
  if (found != working.end())
    return &found->second;
  return ensureWorking(key);
}

const LightChunkSnapshot *
SkyLightPropagator::stateFor(std::uint64_t key) const {
  ChunkCacheEntry &entry = chunkCache_[chunkL1Slot(key)];
  if (entry.key == key && entry.snapshotValid)
    return entry.snapshot;
  const LightChunkSnapshot *result = nullptr;
  if (!removed.contains(key)) {
    const auto current = working.find(key);
    if (current != working.end())
      result = current->second.snapshot.get();
    else {
      const auto &stored = owner.storedLayerSnapshot(LightLayer::Sky, key);
      if (stored)
        result = stored.get();
    }
  }
  if (entry.key != key)
    entry = ChunkCacheEntry{key, result, nullptr, true, false};
  else {
    entry.snapshot = result;
    entry.snapshotValid = true;
  }
  return result;
}

WorkingChunk *SkyLightPropagator::ensureWorking(std::uint64_t key) {
  if (removed.contains(key))
    return nullptr;
  const auto current = working.find(key);
  if (current != working.end())
    return &current->second;
  const auto &stored = owner.storedLayerSnapshot(LightLayer::Sky, key);
  if (!stored)
    return nullptr;
  WorkingChunk next;
  next.key = key;
  next.lifecycleEpoch = stored->lifecycleEpoch;
  next.chunkX = stored->chunkX;
  next.chunkZ = stored->chunkZ;
  next.inPlace = true;
  next.snapshot = stored;
  ChunkCacheEntry &entry = chunkCache_[chunkL1Slot(key)];
  if (entry.key == key)
    entry.snapshotValid = false;
  ++sectionCacheGen_;
  return &working.emplace(key, std::move(next)).first->second;
}

const SkyLightPropagator::SectionCacheEntry &
SkyLightPropagator::lookupSection(LightPos position) const {
  static const SectionCacheEntry kOutOfRange{};
  if (position.y < (owner.minBlockSectionY - 1) * 16 ||
      position.y >=
          (owner.minBlockSectionY + owner.blockSectionCount + 1) * 16)
    return kOutOfRange;
  const SectionPos3 section{position.x >> 4, position.y >> 4,
                            position.z >> 4};
  SectionCacheEntry &entry = sectionCache_[sectionL1Slot(section)];
  if (entry.generation == sectionCacheGen_ && entry.section == section)
    return entry;
  const std::uint64_t key = chunkKey(section.x, section.z);
  const LightChunkSnapshot *chunk = stateFor(key);
  WorkingLayers *layers = findWorkingLayers(key);
  const int index = workingSectionIndex(section.y);
  LightValues *values =
      (layers && index >= 0) ? layers->sections[static_cast<std::size_t>(index)].get()
                             : nullptr;
  const LightSectionSnapshot *snapshot =
      chunk ? chunk->section(section.y) : nullptr;
  entry.section = section;
  entry.generation = sectionCacheGen_;
  entry.chunk = chunk;
  entry.snapshot = snapshot;
  entry.layers = layers;
  entry.values = values;
  entry.mixedBytes = values ? values->mixedBytes() : nullptr;
  return entry;
}

const SkyLightPropagator::SectionCacheEntry &
SkyLightPropagator::lookupNeighborSection(
    const SectionCacheEntry &fromEntry, SectionPos3 fromSec,
    LightPos to) const {
  if ((to.x >> 4) == fromSec.x && (to.y >> 4) == fromSec.y &&
      (to.z >> 4) == fromSec.z)
    return fromEntry;
  return lookupSection(to);
}

const LightSectionSnapshot *
SkyLightPropagator::sectionAt(LightPos position) const {
  return lookupSection(position).snapshot;
}

const BlockLightProperties &
SkyLightPropagator::stateAt(LightPos position) const {
  return owner.blockPropertiesAt(position.x, position.y, position.z,
                                 incomplete);
}

int SkyLightPropagator::storedLevelInEntry(const SectionCacheEntry &entry,
                                           LightPos position) const {
  if (entry.mixedBytes) {
    const std::size_t index = lightIndex(position.x, position.y, position.z);
    const std::uint8_t packed =
        entry.mixedBytes[index >> 1].load(std::memory_order_relaxed);
    return static_cast<int>((packed >> ((index & 1) * 4)) & 15);
  }
  if (entry.values)
    return (*entry.values)[lightIndex(position.x, position.y, position.z)];
  const LightChunkSnapshot *chunk = entry.chunk;
  if (!chunk)
    return 0;
  const LightSectionSnapshot *section = entry.snapshot;
  if (section &&
      !section->layers[static_cast<std::size_t>(LightLayer::Sky)].isMissing())
    return section->light(LightLayer::Sky, position.x & 15, position.y & 15,
                          position.z & 15);
  WorkingLayers &layers =
      entry.layers ? *entry.layers
                   : workingLayers(chunkKey(position.x >> 4, position.z >> 4));
  const int baseY = inheritedBase(layers, chunk, position.y >> 4);
  if (baseY == kNoInheritedSection)
    return 15;
  const int baseIndex = workingSectionIndex(baseY);
  if (const LightValues *layer =
          baseIndex < 0
              ? nullptr
              : layers.sections[static_cast<std::size_t>(baseIndex)].get())
    return (*layer)[lightIndex(position.x, 0, position.z)];
  const LightSectionSnapshot *above = chunk->section(baseY);
  return above &&
                 !above->layers[static_cast<std::size_t>(LightLayer::Sky)]
                      .isMissing()
             ? above->light(LightLayer::Sky, position.x & 15, 0,
                            position.z & 15)
             : 15;
}

int SkyLightPropagator::storedLevel(LightPos position) const {
  return storedLevelInEntry(lookupSection(position), position);
}

bool SkyLightPropagator::isSectionStoredEligible(int sectionX, int sectionY,
                                                 int sectionZ) const {
  const std::uint64_t packed = chunkKey(sectionX, sectionZ);
  if (owner.blockSectionCount + 2 <= 64) {
    if (const WorkingLayers *wl = findWorkingLayers(packed);
        wl && wl->hasEligibleMask) {
      const int idx = workingSectionIndex(sectionY);
      return idx >= 0 && ((wl->eligibleMask >> idx) & 1u) != 0;
    }
  }
  if (affected.contains(packed))
    return storedEligible.contains({sectionX, sectionY, sectionZ});
  const LightChunkSnapshot *chunk = stateFor(packed);
  const LightSectionSnapshot *section =
      chunk ? chunk->section(sectionY) : nullptr;
  return section &&
         !section->layers[static_cast<std::size_t>(LightLayer::Sky)]
              .isMissing();
}

bool SkyLightPropagator::eligibleHere(int sectionX, int sectionY,
                                      int sectionZ) {
  const std::uint64_t packed =
      (static_cast<std::uint64_t>(static_cast<std::uint32_t>(sectionX)) << 32) |
      static_cast<std::uint32_t>(sectionZ);
  if (eligibleValid && eligibleChunkKey == packed &&
      eligibleSectionY == sectionY)
    return eligibleResult;
  eligibleChunkKey = packed;
  eligibleSectionY = sectionY;
  eligibleResult = isSectionStoredEligible(sectionX, sectionY, sectionZ);
  eligibleValid = true;
  return eligibleResult;
}

LightValues *SkyLightPropagator::bulkValues(std::uint64_t chunkKeyValue,
                                            int sectionY) {
  if (sectionY < owner.minBlockSectionY - 1 ||
      sectionY > owner.minBlockSectionY + owner.blockSectionCount)
    return nullptr;
  if (LightValues *layer = workingLayer(chunkKeyValue, sectionY))
    return layer;
  const int sectionX =
      static_cast<int>(static_cast<std::int32_t>(chunkKeyValue >> 32));
  const int sectionZ =
      static_cast<int>(static_cast<std::uint32_t>(chunkKeyValue));
  if (storageReady && !eligibleHere(sectionX, sectionY, sectionZ))
    return nullptr;
  const LightChunkSnapshot *chunk = stateFor(chunkKeyValue);
  const LightSectionSnapshot *section = chunk ? chunk->section(sectionY) : nullptr;
  if (!section)
    return nullptr;
  return insertWorkingLayer(
      chunkKeyValue, sectionY,
      initialWorkingLayer(chunkKeyValue, chunk, sectionY));
}

void SkyLightPropagator::markSectionDirty(SectionPos3 section) {
  const int idx = section.y - (owner.minBlockSectionY - 1);
  if (idx >= 0 && idx < 64) {
    const std::uint64_t cKey = chunkKey(section.x, section.z);
    if (lastDirtyEpoch_ != dirtySectionMasks.rehashEpoch() ||
        lastDirtyKey_ != cKey || !lastDirtyMask_) {
      lastDirtyMask_ = &dirtySectionMasks[cKey];
      lastDirtyKey_ = cKey;
      lastDirtyEpoch_ = dirtySectionMasks.rehashEpoch();
    }
    *lastDirtyMask_ |= (std::uint64_t{1} << idx);
  } else {
    dirtySectionsOverflow.insert(section);
  }
}

void SkyLightPropagator::unmarkSectionDirty(SectionPos3 section) {
  const int idx = section.y - (owner.minBlockSectionY - 1);
  if (idx >= 0 && idx < 64) {
    const std::uint64_t cKey = chunkKey(section.x, section.z);
    if (const auto it = dirtySectionMasks.find(cKey);
        it != dirtySectionMasks.end()) {
      it->second &= ~(std::uint64_t{1} << idx);
      if (it->second == 0) {
        dirtySectionMasks.erase(it);
        lastDirtyMask_ = nullptr;
      }
    }
  } else {
    dirtySectionsOverflow.erase(section);
  }
}

bool SkyLightPropagator::setStoredLevelInEntry(const SectionCacheEntry &entry,
                                               LightPos position, int level,
                                               int knownCurrentLevel,
                                               bool &insertedSection) {
  insertedSection = false;
  if (!entry.snapshot)
    return false;
  if (knownCurrentLevel == level)
    return false;
  const SectionPos3 key{position.x >> 4, position.y >> 4, position.z >> 4};
  const std::uint64_t chunkKeyValue = chunkKey(key.x, key.z);
  LightValues *layer = entry.values;
  if (!layer) {
    if (storageReady && !eligibleHere(key.x, key.y, key.z))
      return false;
    const LightChunkSnapshot *chunk = entry.chunk;
    if (!chunk)
      return false;
    layer = insertWorkingLayer(
        chunkKeyValue, key.y, initialWorkingLayer(chunkKeyValue, chunk, key.y));
    if (!layer)
      return false;
    insertedSection = true;
  }
  const auto index = lightIndex(position.x, position.y, position.z);
  if (entry.mixedBytes) {
    auto &slot = entry.mixedBytes[index >> 1];
    const std::uint8_t old = slot.load(std::memory_order_relaxed);
    const unsigned shift = static_cast<unsigned>((index & 1) * 4);
    const std::uint8_t mask = static_cast<std::uint8_t>(15u << shift);
    slot.store(static_cast<std::uint8_t>((old & ~mask) |
                                         ((static_cast<std::uint8_t>(level) & 15u)
                                          << shift)),
               std::memory_order_relaxed);
  } else {
    layer->writeFast(index, static_cast<std::uint8_t>(level));
    if (!insertedSection)
      entry.mixedBytes = layer->mixedBytes();
  }
  markSectionDirty(key);
  return true;
}

bool SkyLightPropagator::setStoredLevel(LightPos position, int level) {
  const SectionCacheEntry &entry = lookupSection(position);
  if (!entry.snapshot)
    return false;
  const int current = storedLevelInEntry(entry, position);
  bool insertedSection = false;
  return setStoredLevelInEntry(entry, position, level, current,
                               insertedSection);
}

void SkyLightPropagator::allocateSection(std::uint64_t chunkKeyValue,
                                         int sectionY) {
  const SectionPos3 key{
      static_cast<int>(static_cast<std::int32_t>(chunkKeyValue >> 32)), sectionY,
      static_cast<int>(static_cast<std::uint32_t>(chunkKeyValue))};
  if (workingLayer(chunkKeyValue, sectionY))
    return;
  const LightChunkSnapshot *chunk = stateFor(chunkKeyValue);
  if (!chunk)
    return;
  const LightSectionSnapshot *section = chunk->section(sectionY);
  if (!section ||
      !section->layers[static_cast<std::size_t>(LightLayer::Sky)].isMissing())
    return;
  insertWorkingLayer(chunkKeyValue, sectionY,
                     initialWorkingLayer(chunkKeyValue, chunk, sectionY));
  markSectionDirty(key);
}

const BlockLightProperties &SkyLightPropagator::sourcePropertyAt(
    std::uint64_t key, int x, int y, int z) const {
  const BlockLightProperties *props = owner.sectionPropertiesAt(key, x, y, z);
  return props ? *props : unsupportedLightProperties();
}

bool SkyLightPropagator::isSourceEdgeOccluded(
    const BlockLightProperties &top, const BlockLightProperties &bottom) {
  if (bottom.supported && bottom.dampening != 0)
    return true;
  return faceShapesOcclude(top, bottom, 0);
}

int SkyLightPropagator::findSourceBelow(std::uint64_t key, int x, int z,
                                        int topY) const {
  const int minY = owner.minBlockSectionY * 16;
  const int firstBottomY = topY - 1;
  if (firstBottomY < minY)
    return minY - 1;
  const int firstSectionY = firstBottomY >> 4;
  const int bottomSectionY = minY >> 4;
  const BlockLightProperties *topState = &sourcePropertyAt(key, x, topY, z);
  for (int sectionY = firstSectionY; sectionY >= bottomSectionY; --sectionY) {
    const std::optional<LightSectionView> direct =
        owner.directSectionView(key, sectionY);
    const int baseY = sectionY * 16;
    const int localStart = sectionY == firstSectionY ? (firstBottomY & 15) : 15;
    bool uniformEmpty = false;
    if (direct && direct->empty && direct->bits == 0) {
      const auto &properties = owner.propertiesForState(direct->single);
      uniformEmpty = properties.supported && properties.dampening == 0 &&
                     !hasLightFaceRect(properties, 0) &&
                     !hasLightFaceRect(properties, 1);
    }
    if (uniformEmpty) {
      const auto &empty = emptyLightProperties();
      if (isSourceEdgeOccluded(*topState, empty))
        return baseY + localStart + 1;
      topState = &empty;
      continue;
    }
    if (!direct)
      return baseY + localStart + 1;
    for (int localY = localStart; localY >= 0; --localY) {
      const BlockLightProperties &bottom = owner.propertiesForState(
          direct->atomicStateAt(lightIndex(x, baseY + localY, z)));
      if (isSourceEdgeOccluded(*topState, bottom))
        return baseY + localY + 1;
      topState = &bottom;
    }
  }
  return minY - 1;
}

int SkyLightPropagator::computeSource(std::uint64_t key, int x, int z) const {
  const int minY = owner.minBlockSectionY * 16;
  const int topSectionY = owner.minBlockSectionY + owner.blockSectionCount - 1;
  const int bottomSectionY = owner.minBlockSectionY;
  const auto &empty = emptyLightProperties();
  const BlockLightProperties *top = &empty;
  for (int sectionY = topSectionY; sectionY >= bottomSectionY; --sectionY) {
    const std::optional<LightSectionView> direct =
        owner.directSectionView(key, sectionY);
    const int baseY = sectionY * 16;
    if (!direct)
      return baseY + 16;
    // Java 26.1 ChunkSkyLightSources.findLowestSourceY:
    // if (section.hasOnlyAir()) { topState = AIR; skip section; }
    // Do NOT test isEdgeOccluded(topState, AIR) before skipping an all-air section.
    if (direct->empty) {
      top = &empty;
      continue;
    }
    for (int localY = 15; localY >= 0; --localY) {
      const BlockLightProperties &bottom = owner.propertiesForState(
          direct->atomicStateAt(lightIndex(x, baseY + localY, z)));
      if (isSourceEdgeOccluded(*top, bottom))
        return baseY + localY + 1;
      top = &bottom;
    }
  }
  return minY - 1;
}

SkyColumnSources
SkyLightPropagator::computeSources(std::uint64_t key) const {
  const int minY = owner.minBlockSectionY * 16;
  const int sentinel = minY - 1;
  const int topSectionY = owner.minBlockSectionY + owner.blockSectionCount - 1;
  const int bottomSectionY = owner.minBlockSectionY;
  const auto &empty = emptyLightProperties();

  SkyColumnSources result;
  result.fill(static_cast<std::int16_t>(sentinel));
  std::array<const BlockLightProperties *, 256> tops;
  tops.fill(&empty);
  std::array<bool, 256> done{};
  int remainingOpen = 256;
  int nonEmptyTopCount = 0;

  for (int sectionY = topSectionY;
       sectionY >= bottomSectionY && remainingOpen > 0; --sectionY) {
    const auto *direct = owner.directSectionViewPtr(key, sectionY);
    const int baseY = sectionY * 16;
    if (!direct) {
      for (int col = 0; col < 256; ++col) {
        if (!done[col]) {
          result[col] = baseY + 16;
          done[col] = true;
        }
      }
      remainingOpen = 0;
      break;
    }

    // Java 26.1 ChunkSkyLightSources.findLowestSourceY:
    // when section.hasOnlyAir() (direct->empty), skip the section and reset
    // remembered topState to AIR without testing isEdgeOccluded(topState, AIR).
    if (direct->empty) {
      if (nonEmptyTopCount != 0) {
        for (int col = 0; col < 256; ++col) {
          if (!done[col] && tops[col] != &empty) {
            tops[col] = &empty;
          }
        }
        nonEmptyTopCount = 0;
      }
      continue;
    }

    if (direct->bits == 0) {
      const auto &props = owner.propertiesForState(direct->single);
      const bool selfOccludes = isSourceEdgeOccluded(props, props);
      for (int col = 0; col < 256; ++col) {
        if (done[col])
          continue;
        if (isSourceEdgeOccluded(*tops[col], props)) {
          result[col] = baseY + 16;
          done[col] = true;
          --remainingOpen;
          if (tops[col] != &empty)
            --nonEmptyTopCount;
        } else if (selfOccludes) {
          result[col] = baseY + 15;
          done[col] = true;
          --remainingOpen;
          if (tops[col] != &empty)
            --nonEmptyTopCount;
        } else {
          if (tops[col] == &empty)
            ++nonEmptyTopCount;
          tops[col] = &props;
        }
      }
      continue;
    }

    const std::size_t palCount =
        std::min<std::size_t>(direct->palette.size(), 256);
    std::array<const BlockLightProperties *, 256> palProps{};
    std::array<std::uint8_t, 256> palFastKind{}; // 1: air-like, 2: occludes empty
    for (std::size_t pi = 0; pi < palCount; ++pi) {
      const BlockState::Id sid =
          std::atomic_ref<const BlockState::Id>(direct->palette.data()[pi])
              .load(std::memory_order_acquire);
      const auto &props = owner.propertiesForState(sid);
      palProps[pi] = &props;
      if (props.supported && props.dampening == 0 &&
          !hasLightFaceRect(props, 0) && !hasLightFaceRect(props, 1)) {
        palFastKind[pi] = 1;
      } else if (isSourceEdgeOccluded(empty, props)) {
        palFastKind[pi] = 2;
      }
    }
    const bool fast8 = (direct->bits == 8) &&
                       (std::endian::native == std::endian::little) &&
                       (direct->packedWords.size() >= 512);
    const auto *bytes8 =
        fast8
            ? reinterpret_cast<const std::uint8_t *>(direct->packedWords.data())
            : nullptr;

    for (int localY = 15; localY >= 0 && remainingOpen > 0; --localY) {
      const std::size_t planeBase = static_cast<std::size_t>(localY) << 8;
      const int edgeResultY = baseY + localY + 1;
      for (int col = 0; col < 256; ++col) {
        if (done[col])
          continue;
        const std::size_t cell = planeBase + static_cast<std::size_t>(col);
        const std::uint16_t pIdx =
            fast8 ? static_cast<std::uint16_t>(
                        std::atomic_ref<const std::uint8_t>(bytes8[cell])
                            .load(std::memory_order_relaxed))
                  : direct->atomicPaletteIndexAt(cell);
        if (pIdx < palCount && tops[col] == &empty) [[likely]] {
          const std::uint8_t fk = palFastKind[pIdx];
          if (fk == 1)
            continue;
          if (fk == 2) {
            result[col] = edgeResultY;
            done[col] = true;
            --remainingOpen;
            continue;
          }
        }
        const BlockLightProperties &bottom =
            pIdx < palCount
                ? *palProps[pIdx]
                : owner.propertiesForState(direct->atomicStateAt(cell));
        if (isSourceEdgeOccluded(*tops[col], bottom)) {
          result[col] = edgeResultY;
          done[col] = true;
          --remainingOpen;
          if (tops[col] != &empty)
            --nonEmptyTopCount;
        } else {
          if (tops[col] == &empty)
            ++nonEmptyTopCount;
          tops[col] = &bottom;
        }
      }
    }
  }
  return result;
}

void SkyLightPropagator::clearLines(WorkingChunk &chunk) {
  const std::size_t sectionCount = chunk.snapshot->sections.size();
  for (std::size_t i = 0; i < sectionCount; ++i) {
    const auto &section = chunk.snapshot->sections[i];
    if (!section)
      continue;
    if (!section->layers[static_cast<std::size_t>(LightLayer::Sky)]
             .isMissing()) {
      if (auto *editable = chunk.sectionForEdit(section->sectionY))
        editable->layers[static_cast<std::size_t>(LightLayer::Sky)] =
            LightLayerSnapshot::missing();
    }
    if (chunk.inPlace)
      chunk.dirtySections.push_back(section->sectionY);
  }
  const std::uint64_t key = chunkKey(chunk.chunkX, chunk.chunkZ);
  if (WorkingLayers *wl = findWorkingLayers(key); wl && wl->hasEligibleMask) {
    for (auto &sec : wl->sections)
      scratch_.releaseLightValues(sec);
    std::fill(wl->inherited.begin(), wl->inherited.end(),
              kUnknownInheritedSection);
    ++sectionCacheGen_;
  } else {
    dropAllWorkingLayers(key);
    invalidateInheritedBases(key);
  }
}

const SkyColumnSources *
SkyLightPropagator::chunkSourcesOrNull(int chunkX, int chunkZ) {
  const std::uint64_t epoch = sourceHeights.rehashEpoch();
  if (sourceCacheEpoch_ != epoch) {
    for (auto &e : sourceCache_)
      e.valid = false;
    sourceCacheEpoch_ = epoch;
  }
  const std::uint64_t key = chunkKey(chunkX, chunkZ);
  SourceCacheEntry &entry = sourceCache_[chunkL1Slot(chunkX, chunkZ)];
  if (entry.valid && entry.key == key)
    return entry.sources;
  auto found = sourceHeights.find(key);
  if (found == sourceHeights.end()) {
    if (!owner.hasChunkGeometry(key)) {
      entry.key = key;
      entry.sources = nullptr;
      entry.valid = true;
      return nullptr;
    }
    found = sourceHeights.emplace(key, computeSources(key)).first;
    const std::uint64_t newEpoch = sourceHeights.rehashEpoch();
    if (sourceCacheEpoch_ != newEpoch) {
      for (auto &e : sourceCache_)
        e.valid = false;
      sourceCacheEpoch_ = newEpoch;
    }
  }
  const SkyColumnSources *ptr = &found->second;
  SourceCacheEntry &slot = sourceCache_[chunkL1Slot(chunkX, chunkZ)];
  slot.key = key;
  slot.sources = ptr;
  slot.valid = true;
  return ptr;
}

int SkyLightPropagator::sourceFor(int blockX, int blockZ) {
  const int chunkX = blockX >> 4;
  const int chunkZ = blockZ >> 4;
  const SkyColumnSources *src = chunkSourcesOrNull(chunkX, chunkZ);
  if (!src)
    return owner.minBlockSectionY * 16 - 1;
  return (*src)[HeightmapColumnKey(blockX & 15, blockZ & 15)];
}

void SkyLightPropagator::seedColumn(int chunkX, int chunkZ, int x, int z,
                                    int source) {
  const int bx = chunkX * 16 + x;
  const int bz = chunkZ * 16 + z;
  const std::uint64_t selfKey = chunkKey(chunkX, chunkZ);
  const auto hasChunk = [&](int cx, int cz) {
    const std::uint64_t k = chunkKey(cx, cz);
    return k == selfKey || owner.hasChunkGeometry(k);
  };
  const int north = sourceFor(bx, bz - 1);
  const int south = sourceFor(bx, bz + 1);
  const int west = sourceFor(bx - 1, bz);
  const int east = sourceFor(bx + 1, bz);
  seedColumnFast(chunkX, chunkZ, x, z, source, north, south, west, east,
                 z > 0 || hasChunk(chunkX, chunkZ - 1),
                 z < 15 || hasChunk(chunkX, chunkZ + 1),
                 x > 0 || hasChunk(chunkX - 1, chunkZ),
                 x < 15 || hasChunk(chunkX + 1, chunkZ));
}

void SkyLightPropagator::seedColumnFast(int chunkX, int chunkZ, int x, int z,
                                        int source, int north, int south,
                                        int west, int east, bool hasNorthChunk,
                                        bool hasSouthChunk, bool hasWestChunk,
                                        bool hasEastChunk) {
  const int minY = owner.minBlockSectionY * 16;
  const int lightBottom = (owner.minBlockSectionY - 1) * 16;
  const int lightTop =
      (owner.minBlockSectionY + owner.blockSectionCount + 1) * 16;
  const int sentinel = minY - 1;
  const int bx = chunkX * 16 + x;
  const int bz = chunkZ * 16 + z;
  const std::uint64_t selfKey = chunkKey(chunkX, chunkZ);
  const int neighborHighest = std::max({north, south, west, east});
  const int first = source == sentinel ? minY : source;
  const int topSeedY =
      std::min(lightTop - 1, std::max(source, neighborHighest - 1));
  if (topSeedY < first)
    return;
  const std::uint64_t northKey =
      z > 0 ? selfKey : chunkKey(chunkX, chunkZ - 1);
  const std::uint64_t southKey =
      z < 15 ? selfKey : chunkKey(chunkX, chunkZ + 1);
  const std::uint64_t westKey =
      x > 0 ? selfKey : chunkKey(chunkX - 1, chunkZ);
  const std::uint64_t eastKey =
      x < 15 ? selfKey : chunkKey(chunkX + 1, chunkZ);
  const bool northLoaded = (z > 0) || (hasNorthChunk && stateFor(northKey) != nullptr);
  const bool southLoaded = (z < 15) || (hasSouthChunk && stateFor(southKey) != nullptr);
  const bool westLoaded = (x > 0) || (hasWestChunk && stateFor(westKey) != nullptr);
  const bool eastLoaded = (x < 15) || (hasEastChunk && stateFor(eastKey) != nullptr);

  for (int y = topSeedY; y >= first; --y) {
    if (y != source && y >= neighborHighest)
      continue;
    std::uint8_t directions = 0;
    if (y == source && y - 1 >= lightBottom) {
      if (y - 1 < minY) {
        directions |= 1u << 0;
      } else if (const BlockLightProperties *below =
                     owner.sectionPropertiesAt(selfKey, bx, y - 1, bz)) {
        if (lightOpacity(*below) < 15) {
          const BlockLightProperties &selfProps = sourcePropertyAt(selfKey, x, y, z);
          if (!faceShapesOcclude(selfProps, *below, 0))
            directions |= 1u << 0;
        }
      } else {
        directions |= 1u << 0;
      }
    }
    const auto checkHoriz = [&](int dir, bool loaded, std::uint64_t toKey,
                                int nx, int nz) {
      if (!loaded) {
        directions |= static_cast<std::uint8_t>(1u << dir);
        return;
      }
      const BlockLightProperties *toProps =
          owner.sectionPropertiesAt(toKey, nx, y, nz);
      if (!toProps || lightOpacity(*toProps) < 15)
        directions |= static_cast<std::uint8_t>(1u << dir);
    };
    if (y < north)
      checkHoriz(2, northLoaded, northKey, bx, bz - 1);
    if (y < south)
      checkHoriz(3, southLoaded, southKey, bx, bz + 1);
    if (y < west)
      checkHoriz(4, westLoaded, westKey, bx - 1, bz);
    if (y < east)
      checkHoriz(5, eastLoaded, eastKey, bx + 1, bz);
    if (directions)
      enqueueIncrease({bx, y, bz}, 15, directions, false, true);
  }
}

bool SkyLightPropagator::isSource(LightPos position) {
  return position.y >= sourceFor(position.x, position.z);
}

void SkyLightPropagator::checkNode(LightPos position) {
  if (!sectionAt(position))
    return;
  if (isSource(position)) {
    const bool isEmpty = emptyShape(stateAt(position));
    // 无遮挡直射天空光源（如空气/非面遮挡透明方块）亮度恒为 15 且六面不遮挡，
    // 绝不会导致任何邻居天空光下降，无需发射 15 级全向暗波再重亮。
    if (!isEmpty)
      enqueueDecrease(position, 15, 63u & ~(1u << 1));
    enqueueIncrease(position, 15, 63u & ~(1u << 1), isEmpty, true);
  } else {
    const int oldLevel = storedLevel(position);
    if (oldLevel > 0) {
      setStoredLevel(position, 0);
      enqueueDecrease(position, static_cast<std::uint8_t>(oldLevel), 63);
    } else {
      enqueueDecrease(position, 1, 63);
    }
  }
}

void SkyLightPropagator::propagateIncreaseBoundary(
    const IncreaseTask &task, std::uint8_t dirs,
    const SectionCacheEntry *&fromEntry,
    const LightEngineHost::DirectSectionCacheEntry *fromDirect,
    bool isPadding) {
  const SectionPos3 fromSec = sectionOf(task.position);
  const int fromLevel = task.level;
  const int emptySectionsBelow =
      ((task.position.y & 15) == 0 && (dirs & 0b111100u) != 0)
          ? countEmptySectionsBelowIfAtBorder(task.position)
          : 0;
  std::uint8_t fromShape = 0;
  if (!task.fromEmpty) {
    const std::size_t fromCell =
        lightIndex(task.position.x, task.position.y, task.position.z);
    const CompactOptical fOpt =
        fromDirect ? owner.compactInEntry(*fromDirect, fromCell, incomplete)
                   : (isPadding ? kEmptyCompact : kUnsupportedCompact);
    if ((fOpt.shape & 0x7Fu) == 0x7Fu) [[unlikely]]
      incomplete = true;
    fromShape = static_cast<std::uint8_t>(fOpt.shape & 0x7Fu);
  }
  const int fromLevelMinus1 = fromLevel - 1;
  while (dirs != 0) {
    const int direction = std::countr_zero(dirs);
    dirs &= static_cast<std::uint8_t>(dirs - 1);
    const LightPos to = offset(task.position, direction);
    const bool sameSection = ((to.x >> 4) == fromSec.x) &
                             ((to.y >> 4) == fromSec.y) &
                             ((to.z >> 4) == fromSec.z);
    const SectionCacheEntry &toEntry =
        sameSection ? *fromEntry : lookupSection(to);
    if (!toEntry.snapshot) {
      if ((to.x >> 4) != fromSec.x || (to.z >> 4) != fromSec.z)
        ++owner.unloadedNeighborSkips;
      continue;
    }
    const int toLevel = storedLevelInEntry(toEntry, to);
    if (fromLevelMinus1 <= toLevel)
      continue;
    const std::size_t toCell = lightIndex(to.x, to.y, to.z);
    CompactOptical toOpt;
    if (sameSection) {
      toOpt = fromDirect ? owner.compactInEntry(*fromDirect, toCell, incomplete)
                         : (isPadding ? kEmptyCompact : kUnsupportedCompact);
    } else {
      const int toSecY = to.y >> 4;
      const bool toPadding =
          toSecY == owner.minBlockSectionY - 1 ||
          toSecY == owner.minBlockSectionY + owner.blockSectionCount;
      if (toPadding) {
        toOpt = kEmptyCompact;
      } else {
        const auto *toDirect = owner.lookupDirectSectionCache(
            chunkKey(to.x >> 4, to.z >> 4), toSecY);
        toOpt = toDirect ? owner.compactInEntry(*toDirect, toCell, incomplete)
                         : kUnsupportedCompact;
      }
    }
    if ((toOpt.shape & 0x7Fu) == 0x7Fu) [[unlikely]]
      incomplete = true;
    const int newLevel = fromLevel - static_cast<int>(toOpt.opacity);
    const std::uint8_t toShape =
        static_cast<std::uint8_t>(toOpt.shape & 0x7Fu);
    if (newLevel <= toLevel || compactFaceOccludes(fromShape, toShape, direction))
      continue;
    bool insertedSection = false;
    if (!setStoredLevelInEntry(toEntry, to, newLevel, toLevel, insertedSection))
      continue;
    if (insertedSection || fromEntry->generation != sectionCacheGen_)
      fromEntry = &lookupSection(task.position);
    if (newLevel > 1) {
      const std::uint8_t outDirs =
          static_cast<std::uint8_t>(63u & ~(1u << (direction ^ 1)));
      const bool toEmpty = (toOpt.shape & 0x80u) != 0u;
      enqueueIncrease(to, static_cast<std::uint8_t>(newLevel), outDirs,
                      toEmpty, false);
    }
    if (emptySectionsBelow > 0)
      propagateFromEmptySections(to, direction, newLevel, true,
                                 emptySectionsBelow);
  }
}

void SkyLightPropagator::propagateIncrease(const IncreaseTask &task) {
  const SectionPos3 fromSec = sectionOf(task.position);
  const SectionCacheEntry *fromEntry = &lookupSection(task.position);
  int fromLevel = storedLevelInEntry(*fromEntry, task.position);
  if (task.fromEmission) {
    if (fromLevel < task.level) {
      bool insertedSection = false;
      setStoredLevelInEntry(*fromEntry, task.position, task.level, fromLevel,
                            insertedSection);
      if (insertedSection)
        fromEntry = &lookupSection(task.position);
      fromLevel = task.level;
    }
  }
  if (fromLevel != task.level)
    return;
  const int emptySectionsBelow =
      countEmptySectionsBelowIfAtBorder(task.position);
  const std::uint64_t fromChunkKey = chunkKey(fromSec.x, fromSec.z);
  const LightSectionView *fromDirectView =
      owner.directSectionViewPtr(fromChunkKey, fromSec.y);
  const auto &fromQueued =
      task.fromEmpty
          ? emptyLightProperties()
          : (fromDirectView
                 ? owner.propertiesInView(*fromDirectView, task.position.x,
                                          task.position.y, task.position.z,
                                          incomplete)
                 : stateAt(task.position));

  std::uint8_t dirs = task.directions;
  while (dirs != 0) {
    const int direction = std::countr_zero(dirs);
    dirs &= static_cast<std::uint8_t>(dirs - 1);
    const LightPos to = offset(task.position, direction);
    const bool sameSection = ((to.x >> 4) == fromSec.x) &
                             ((to.y >> 4) == fromSec.y) &
                             ((to.z >> 4) == fromSec.z);
    const SectionCacheEntry &toEntry =
        sameSection ? *fromEntry : lookupSection(to);
    if (!toEntry.snapshot) {
      if ((to.x >> 4) != fromSec.x || (to.z >> 4) != fromSec.z)
        ++owner.unloadedNeighborSkips;
      continue;
    }
    const int toLevel = storedLevelInEntry(toEntry, to);
    if (fromLevel - 1 <= toLevel)
      continue;
    const auto &toState =
        (sameSection && fromDirectView)
            ? owner.propertiesInView(*fromDirectView, to.x, to.y, to.z,
                                     incomplete)
            : stateAt(to);
    const int newLevel = fromLevel - lightOpacity(toState);
    if (newLevel <= toLevel || faceShapesOcclude(fromQueued, toState, direction))
      continue;
    bool insertedSection = false;
    if (!setStoredLevelInEntry(toEntry, to, newLevel, toLevel, insertedSection))
      continue;
    if (insertedSection)
      fromEntry = &lookupSection(task.position);
    if (newLevel > 1) {
      const std::uint8_t outDirs =
          static_cast<std::uint8_t>(63u & ~(1u << (direction ^ 1)));
      const bool toEmpty = emptyShape(toState);
      enqueueIncrease(to, static_cast<std::uint8_t>(newLevel), outDirs,
                      toEmpty, false);
    }
    if (emptySectionsBelow > 0)
      propagateFromEmptySections(to, direction, newLevel, true,
                                 emptySectionsBelow);
  }
}

void SkyLightPropagator::propagateDecrease(const DecreaseTask &task) {
  const int emptySectionsBelow =
      countEmptySectionsBelowIfAtBorder(task.position);
  const SectionPos3 fromSec = sectionOf(task.position);
  const SectionCacheEntry *fromEntry = &lookupSection(task.position);
  std::uint8_t dirs = task.directions;
  while (dirs != 0) {
    const int direction = std::countr_zero(dirs);
    dirs &= static_cast<std::uint8_t>(dirs - 1);
    const LightPos to = offset(task.position, direction);
    const SectionCacheEntry &toEntry =
        lookupNeighborSection(*fromEntry, fromSec, to);
    if (!toEntry.snapshot) {
      if ((to.x >> 4) != fromSec.x || (to.z >> 4) != fromSec.z)
        ++owner.unloadedNeighborSkips;
      continue;
    }
    if (isSource(to)) {
      enqueueIncrease(to, 15, 63, false, true);
      continue;
    }
    const int toLevel = storedLevelInEntry(toEntry, to);
    if (toLevel == 0)
      continue;
    if (toLevel <= int(task.level) - 1) {
      bool insertedSection = false;
      if (!setStoredLevelInEntry(toEntry, to, 0, toLevel, insertedSection))
        continue;
      if (insertedSection)
        fromEntry = &lookupSection(task.position);
      enqueueDecrease(to, static_cast<std::uint8_t>(toLevel),
                      static_cast<std::uint8_t>(63u & ~(1u << (direction ^ 1))));
      propagateFromEmptySections(to, direction, toLevel, false,
                                 emptySectionsBelow);
    } else {
      enqueueIncrease(to, static_cast<std::uint8_t>(toLevel),
                      static_cast<std::uint8_t>(1u << (direction ^ 1)), false,
                      false);
    }
  }
}

int SkyLightPropagator::countEmptySectionsBelowIfAtBorder(
    LightPos position) const {
  if ((position.y & 15) != 0)
    return 0;
  const int localX = position.x & 15;
  const int localZ = position.z & 15;
  if (localX != 0 && localX != 15 && localZ != 0 && localZ != 15)
    return 0;
  const int sectionX = position.x >> 4;
  const int sectionZ = position.z >> 4;
  const int sectionY = position.y >> 4;
  if (owner.blockSectionCount + 2 <= 64) {
    if (const WorkingLayers *wl = findWorkingLayers(chunkKey(sectionX, sectionZ));
        wl && wl->hasEligibleMask) {
      const int idx = workingSectionIndex(sectionY);
      if (idx <= 0)
        return 0;
      const std::uint64_t belowMask =
          wl->eligibleMask & ((std::uint64_t{1} << idx) - 1);
      if (belowMask == 0)
        return idx;
      const int highest = 63 - std::countl_zero(belowMask);
      return idx - 1 - highest;
    }
  }
  int count = 0;
  while (sectionY - count - 1 >= owner.minBlockSectionY - 1) {
    if (isSectionStoredEligible(sectionX, sectionY - count - 1, sectionZ))
      break;
    ++count;
  }
  return count;
}

bool SkyLightPropagator::crossedSkySectionEdge(int direction, int localX,
                                               int localZ) {
  if (direction == 2)
    return localZ == 15;
  if (direction == 3)
    return localZ == 0;
  if (direction == 4)
    return localX == 15;
  if (direction == 5)
    return localX == 0;
  return false;
}

void SkyLightPropagator::propagateFromEmptySections(LightPos to, int direction,
                                                    int level, bool increase,
                                                    int emptySectionsBelow) {
  if (emptySectionsBelow == 0 ||
      !crossedSkySectionEdge(direction, to.x & 15, to.z & 15))
    return;
  const int sectionX = to.x >> 4;
  const int sectionZ = to.z >> 4;
  int sectionY = (to.y >> 4) - 1;
  const int bottomSectionY = sectionY - emptySectionsBelow + 1;
  while (sectionY >= bottomSectionY) {
    if (!isSectionStoredEligible(sectionX, sectionY, sectionZ)) {
      --sectionY;
      continue;
    }
    for (int localY = 15; localY >= 0; --localY) {
      const LightPos position{to.x, sectionY * 16 + localY, to.z};
      if (increase) {
        if (setStoredLevel(position, level) && level > 1)
          enqueueIncrease(
              position, static_cast<std::uint8_t>(level),
              static_cast<std::uint8_t>(63u & ~(1u << (direction ^ 1))), true,
              false);
      } else {
        if (storedLevel(position) == 0)
          continue;
        if (setStoredLevel(position, 0))
          enqueueDecrease(
              position, static_cast<std::uint8_t>(level),
              static_cast<std::uint8_t>(63u & ~(1u << (direction ^ 1))));
      }
    }
    --sectionY;
  }
}

void SkyLightPropagator::enqueueIncrease(LightPos position, std::uint8_t level,
                                         std::uint8_t directions,
                                         bool fromEmpty, bool source) {
  if (level == 0 || level > 15)
    return;
  increaseBuckets[static_cast<std::size_t>(level)].push_back(
      IncreaseTask{position, level, directions, fromEmpty, source});
  increaseBucketMask_ |= static_cast<std::uint16_t>(1u << level);
}

void SkyLightPropagator::enqueueDecrease(LightPos position, std::uint8_t level,
                                         std::uint8_t directions) {
  if (level == 0 || level > 15)
    return;
  decreaseBuckets[static_cast<std::size_t>(level)].push_back(
      DecreaseTask{position, level, directions});
  decreaseBucketMask_ |= static_cast<std::uint16_t>(1u << level);
}

} // namespace tuff::light_internal
