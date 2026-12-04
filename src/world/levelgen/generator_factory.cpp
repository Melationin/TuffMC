#include "tuff/world/levelgen/generator_factory.hpp"

#include "tuff/core/hash.hpp"
#include "tuff/world/chunk/heightmap.hpp"
#include "tuff/world/levelgen/feature.hpp"
#include "tuff/world/levelgen/jigsaw.hpp"
#include "tuff/world/levelgen/noise_chunk_generator.hpp"
#include "tuff/world/levelgen/noise_router.hpp"
#include "tuff/world/levelgen/random_source.hpp"

#include <algorithm>
#include <cmath>
#include <stdexcept>
#include <string>

namespace tuff::worldgen {
namespace {

constexpr int kMaxFlatTotalHeight = 4064;
constexpr std::size_t kStepLakes = 1;
constexpr std::size_t kStepUndergroundStructures = 2;
constexpr std::size_t kStepSurfaceStructures = 3;

std::uint64_t mix64(std::uint64_t x) noexcept {
  x = (x ^ (x >> 30u)) * 0xbf58476d1ce4e5b9ULL;
  x = (x ^ (x >> 27u)) * 0x94d049bb133111ebULL;
  return x ^ (x >> 31u);
}

BlockState resolveFlatLayerBlockState(const FlatLayerInfo &layer) {
  if (!layer.state.isAir())
    return layer.state;
  const std::string normalized = normalizeDimensionId(layer.blockId);
  if (const Block *block = findBlockByName(normalized))
    return block->defaultState();
  return airState();
}

std::optional<ClimateParameter> parseClimateParameterTag(const nbt::Tag &tag) {
  if (tag.isNumeric())
    return ClimateParameter::point(static_cast<float>(tag.asReal()));
  if (tag.isList() && tag.asList().size() == 2) {
    const auto &items = tag.asList();
    if (items[0].isNumeric() && items[1].isNumeric()) {
      return ClimateParameter::span(static_cast<float>(items[0].asReal()),
                                    static_cast<float>(items[1].asReal()));
    }
  }
  return std::nullopt;
}

std::optional<ClimateParameterPoint>
parseClimateParameterPointTag(const nbt::Tag &tag) {
  if (!tag.isCompound())
    return std::nullopt;
  const nbt::Tag *t = tag.get("temperature");
  const nbt::Tag *h = tag.get("humidity");
  const nbt::Tag *c = tag.get("continentalness");
  const nbt::Tag *e = tag.get("erosion");
  const nbt::Tag *d = tag.get("depth");
  const nbt::Tag *w = tag.get("weirdness");
  const nbt::Tag *o = tag.get("offset");
  if (!t || !h || !c || !e || !d || !w || !o || !o->isNumeric())
    return std::nullopt;
  auto tp = parseClimateParameterTag(*t);
  auto hp = parseClimateParameterTag(*h);
  auto cp = parseClimateParameterTag(*c);
  auto ep = parseClimateParameterTag(*e);
  auto dp = parseClimateParameterTag(*d);
  auto wp = parseClimateParameterTag(*w);
  if (!tp || !hp || !cp || !ep || !dp || !wp)
    return std::nullopt;
  return ClimateParameterPoint::make(*tp, *hp, *cp, *ep, *dp, *wp,
                                     static_cast<float>(o->asReal()));
}

std::string normalizePathKey(const std::filesystem::path &worldDir) {
  std::error_code ec;
  const auto canon = std::filesystem::weakly_canonical(worldDir, ec);
  if (!ec && !canon.empty())
    return canon.generic_string();
  return worldDir.lexically_normal().generic_string();
}

std::mutex &worldGenSettingsMutex() {
  static std::mutex mtx;
  return mtx;
}

std::map<std::string, WorldGenSettingsSpec, std::less<>> &
worldGenSettingsRegistry() {
  static std::map<std::string, WorldGenSettingsSpec, std::less<>> registry;
  return registry;
}

std::shared_ptr<const BiomeSource>
defaultBiomeSourceForId(std::string_view idOrSettings) {
  const std::string id = normalizeDimensionId(idOrSettings);
  if (id == "minecraft:the_nether" || id == "minecraft:nether") {
    return std::make_shared<MultiNoiseBiomeSource>(
        MultiNoiseBiomeSource::createNether());
  }
  if (id == "minecraft:the_end" || id == "minecraft:end")
    return std::make_shared<TheEndBiomeSource>();
  return std::make_shared<MultiNoiseBiomeSource>(
      MultiNoiseBiomeSource::createOverworld());
}

std::string defaultNoiseSettingsId(std::string_view dimensionId) {
  const std::string id = normalizeDimensionId(dimensionId);
  if (id == "minecraft:overworld_caves")
    return "minecraft:caves";
  if (id == "minecraft:the_nether")
    return "minecraft:nether";
  if (id == "minecraft:the_end")
    return "minecraft:end";
  return id;
}

std::shared_ptr<ChunkGenerator>
makeNoiseGenerator(const WorldgenRegistries &registries,
                   std::string_view settingsId,
                   std::shared_ptr<const BiomeSource> biomeSource,
                   const DimensionTypeSpec &type,
                   std::string_view dimensionId) {
  const NoiseGeneratorSettings *settings =
      registries.findNoiseSettings(settingsId);
  if (!settings) {
    throw std::runtime_error("missing 26.1 noise settings '" +
                             std::string(settingsId) + "' for dimension " +
                             std::string(dimensionId));
  }
  auto gen = std::make_shared<NoiseBasedChunkGenerator>(
      registries, *settings, std::move(biomeSource), type.minY, type.height);
  gen->setSpawnContext(
      SpawnContext{true, type.hasCeiling, gen->seaLevel(), type.hasSkyLight});
  return gen;
}

} // namespace

std::vector<BlockState> FlatLevelGeneratorSettings::expandedLayers() const {
  std::vector<BlockState> out;
  for (const FlatLayerInfo &layer : layersInfo) {
    if (layer.height <= 0)
      continue;
    const BlockState state = resolveFlatLayerBlockState(layer);
    const int remaining = kMaxFlatTotalHeight - static_cast<int>(out.size());
    if (remaining <= 0)
      break;
    const int count = std::min(layer.height, remaining);
    out.insert(out.end(), static_cast<std::size_t>(count), state);
  }
  return out;
}

std::size_t
FlatLevelSource::StartCacheKeyHash::operator()(const StartCacheKey &k) const noexcept {
  std::uint64_t h = mix64(static_cast<std::uint64_t>(k.seed));
  h ^= mix64(static_cast<std::uint64_t>(static_cast<std::uint32_t>(k.x)) |
             (static_cast<std::uint64_t>(static_cast<std::uint32_t>(k.z))
              << 32u));
  return static_cast<std::size_t>(h);
}

FlatLevelSource::FlatLevelSource(FlatLevelGeneratorSettings settings,
                                 int levelMinY, int levelHeight,
                                 const WorldgenRegistries *registries)
    : settings_(std::move(settings)), levelMinY_(levelMinY),
      levelHeight_(levelHeight), registries_(registries) {
  settings_.biomeId = normalizeDimensionId(
      settings_.biomeId.empty() ? "minecraft:plains" : settings_.biomeId);
  biomeSource_ = std::make_shared<FixedBiomeSource>(settings_.biomeId);

  const std::vector<BlockState> expanded = settings_.expandedLayers();
  fillNoiseLayers_.reserve(expanded.size());
  for (std::size_t i = 0; i < expanded.size(); ++i) {
    const BlockState &state = expanded[i];
    if (heightmapMatches(HeightmapType::MotionBlocking, state)) {
      fillNoiseLayers_.push_back(state);
    } else {
      fillNoiseLayers_.push_back(std::nullopt);
      if (!state.isAir())
        fillLayerPlacements_.emplace_back(static_cast<int>(i), state);
    }
  }

  const bool structuresAllowed =
      !settings_.structureOverrides.has_value() ||
      !settings_.structureOverrides->empty();
  if (registries_ != nullptr &&
      (settings_.lakes || settings_.features || structuresAllowed)) {
    NoiseGeneratorSettings helperSettings;
    if (const NoiseGeneratorSettings *overworld =
            registries_->findNoiseSettings("minecraft:overworld")) {
      helperSettings = *overworld;
    } else {
      helperSettings.defaultBlockState = defaultState("minecraft:stone");
      helperSettings.defaultFluidState = defaultState("minecraft:water");
    }
    helperSettings.minY = levelMinY_;
    helperSettings.height = levelHeight_;
    helperSettings.seaLevel = -63;
    helperGen_ = std::make_shared<NoiseBasedChunkGenerator>(
        *registries_, std::move(helperSettings), biomeSource_, levelMinY_,
        levelHeight_);
  }
}

FlatLevelSource::~FlatLevelSource() = default;

int FlatLevelSource::getSpawnHeight(int levelMinY,
                                    int levelHeight) const noexcept {
  return levelMinY +
         std::min(levelHeight, static_cast<int>(fillNoiseLayers_.size()));
}

std::shared_ptr<const FlatLevelSource::StructureStartsMap>
FlatLevelSource::structureStartsAt(ChunkTicketPos chunkPos,
                                   std::int64_t worldSeed) const {
  static const auto kEmptyStarts = std::make_shared<const StructureStartsMap>();
  if (!helperGen_ || !registries_)
    return kEmptyStarts;
  if (settings_.structureOverrides.has_value() &&
      settings_.structureOverrides->empty()) {
    return kEmptyStarts;
  }

  const StartCacheKey key{worldSeed, chunkPos.x, chunkPos.z};
  const std::size_t shardIdx =
      StartCacheKeyHash{}(key) % kStartCacheShards;
  StartCacheShard &shard = startShards_[shardIdx];
  {
    std::lock_guard<std::mutex> lock(shard.mutex);
    if (auto it = shard.map.find(key); it != shard.map.end())
      return it->second;
  }

  ChunkGeneratorStructureState &structState =
      helperGen_->structureStateForSeed(worldSeed);
  RandomState &rs = helperGen_->randomStateForSeed(worldSeed);

  StructureStartsMap computed;
  const auto &possibleSets = structState.possibleStructureSets();
  for (const StructureSetDefinition *set : possibleSets) {
    if (!set)
      continue;
    if (settings_.structureOverrides.has_value()) {
      const std::string normSetId = normalizeDimensionId(set->id);
      bool matched = false;
      for (const std::string &overrideId : *settings_.structureOverrides) {
        if (normalizeDimensionId(overrideId) == normSetId) {
          matched = true;
          break;
        }
      }
      if (!matched)
        continue;
    }
    if (!structState.isStructureChunk(*set, chunkPos.x, chunkPos.z))
      continue;

    auto tryGenerate = [&](const std::string &structId) -> bool {
      const StructureDefinition *def = registries_->findStructure(structId);
      if (!def)
        return false;
      auto startOpt = generateStructureStart(
          *def, *helperGen_, rs, structState, worldSeed, chunkPos, levelMinY_,
          levelHeight_);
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
  }

  auto result = computed.empty()
                    ? kEmptyStarts
                    : std::make_shared<const StructureStartsMap>(
                          std::move(computed));
  {
    std::lock_guard<std::mutex> lock(shard.mutex);
    auto [it, inserted] = shard.map.emplace(key, result);
    if (!inserted)
      return it->second;
  }
  return result;
}

void FlatLevelSource::createStructures(ProtoChunk &chunk,
                                       std::int64_t worldSeed) {
  ChunkStructureData &chunkData = chunkStructureData(chunk);
  if (generateStructuresEnabled() && helperGen_) {
    const auto starts = structureStartsAt(chunk.pos(), worldSeed);
    for (const auto &[structId, start] : *starts) {
      if (start.isValid() && !chunkData.starts.contains(structId))
        chunkData.starts[structId] = start;
    }
  }
  chunkData.startsPopulated = true;
}

void FlatLevelSource::createReferences(WorldGenRegion &region,
                                       ProtoChunk &chunk) {
  ChunkStructureData &targetData = chunkStructureData(chunk);
  if (generateStructuresEnabled() && helperGen_) {
    const ChunkTicketPos center = chunk.pos();
    const int bx0 = center.x << 4;
    const int bz0 = center.z << 4;
    const std::int64_t worldSeed = region.seed();

    auto collectFromStarts = [&](const StructureStartsMap &starts,
                                 ChunkTicketPos srcPos) {
      for (const auto &[structId, start] : starts) {
        if (!start.isValid())
          continue;
        const BoundingBox bb = start.calculateBoundingBox();
        if (bb.intersectsXZ(bx0, bz0, bx0 + 15, bz0 + 15)) {
          auto &refs = targetData.references[structId];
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
  }
  targetData.referencesPopulated = true;
}

void FlatLevelSource::createBiomes(WorldGenRegion &region, ProtoChunk &chunk,
                                   std::int64_t worldSeed) {
  (void)region;
  (void)worldSeed;
  const int sectionCount = chunk.sectionCount();
  for (int secIdx = 0; secIdx < sectionCount; ++secIdx)
    chunk.biomes(secIdx, chunk.defaultBiome()).fill(settings_.biomeId);
}

void FlatLevelSource::fillFromNoise(WorldGenRegion &region, ProtoChunk &chunk,
                                    std::int64_t worldSeed) {
  (void)region;
  (void)worldSeed;
  static constexpr std::array<HeightmapType, 2> kFlatHeightmaps = {
      HeightmapType::OceanFloorWG, HeightmapType::WorldSurfaceWG};
  chunk.primeHeightmaps(kFlatHeightmaps);
  const int limit =
      std::min(chunk.height(), static_cast<int>(fillNoiseLayers_.size()));
  const int baseX = chunk.pos().x << 4;
  const int baseZ = chunk.pos().z << 4;
  for (int layerIdx = 0; layerIdx < limit; ++layerIdx) {
    const std::optional<BlockState> &state =
        fillNoiseLayers_[static_cast<std::size_t>(layerIdx)];
    if (!state.has_value())
      continue;
    const int y = chunk.minY() + layerIdx;
    for (int lx = 0; lx < 16; ++lx) {
      for (int lz = 0; lz < 16; ++lz)
        chunk.setBlockState(baseX + lx, y, baseZ + lz, *state);
    }
  }
  chunk.flushDirtyHeightmaps();
}

void FlatLevelSource::buildSurface(WorldGenRegion &region, ProtoChunk &chunk,
                                   std::int64_t worldSeed) {
  (void)region;
  (void)chunk;
  (void)worldSeed;
}

void FlatLevelSource::applyCarvers(WorldGenRegion &region, ProtoChunk &chunk,
                                   std::int64_t worldSeed) {
  (void)region;
  (void)chunk;
  (void)worldSeed;
}

void FlatLevelSource::applyBiomeDecoration(WorldGenRegion &region,
                                           ProtoChunk &chunk,
                                           std::int64_t worldSeed) {
  const ChunkTicketPos center = chunk.pos();
  const int bx0 = center.x << 4;
  const int bz0 = center.z << 4;
  const int boundMinY = std::max(levelMinY_, chunk.minY());
  const int boundTop = std::min(levelMinY_ + levelHeight_, chunk.maxY());
  if (boundTop > boundMinY) {
    if (helperGen_ && registries_) {
      XoroshiroRandomSource rng(worldSeed);
      const std::int64_t decorationSeed =
          worldgen_random::setDecorationSeed(rng, worldSeed, bx0, bz0);
      const BoundingBox writableArea(bx0, boundMinY, bz0, bx0 + 15,
                                     boundTop - 1, bz0 + 15);
      const ChunkStructureData *refData = findChunkStructureData(chunk);
      const auto *templates = registries_->templateCache();
      const BiomeGenerationSettings *bgi =
          settings_.features
              ? registries_->findBiomeGeneration(settings_.biomeId)
              : nullptr;

      for (std::size_t step = 0; step < kDecorationStepCount; ++step) {
        if (generateStructuresEnabled() && refData && templates) {
          int structFeatureIndex = 0;
          for (const auto &[structId, def] : registries_->structures()) {
            if (static_cast<std::size_t>(def.step) != step)
              continue;
            worldgen_random::setFeatureSeed(rng, decorationSeed,
                                            structFeatureIndex,
                                            static_cast<int>(step));
            if (auto refIt = refData->references.find(structId);
                refIt != refData->references.end()) {
              for (const ChunkTicketPos &startPos : refIt->second) {
                const auto srcStarts = structureStartsAt(startPos, worldSeed);
                auto startIt = srcStarts->find(structId);
                if (startIt == srcStarts->end() || !startIt->second.isValid())
                  continue;
                for (const StructurePiece &piece : startIt->second.pieces) {
                  if (piece.kind != StructurePiece::Kind::ProceduralPiece &&
                      !piece.templateId.empty() &&
                      templates->getOrLoad(piece.templateId) == nullptr) {
                    if (const PlacedFeature *pf =
                            registries_->findPlacedFeature(piece.templateId);
                        pf && writableArea.isInside(piece.position.x,
                                                    piece.position.y,
                                                    piece.position.z)) {
                      (void)pf->place(region, *helperGen_, worldSeed, rng,
                                      piece.position, false);
                    }
                    continue;
                  }
                  placeStructurePieceBlocks(piece, *templates, *registries_,
                                            region, writableArea, rng);
                }
              }
            }
            ++structFeatureIndex;
          }
        }

        const Pos featureOrigin{bx0, boundMinY, bz0};
        if (step == kStepLakes && settings_.lakes) {
          static constexpr std::array<std::string_view, 2> kFlatLakes = {
              "minecraft:lake_lava_underground",
              "minecraft:lake_lava_surface"};
          for (int idx = 0; idx < static_cast<int>(kFlatLakes.size()); ++idx) {
            if (const PlacedFeature *pf =
                    registries_->findPlacedFeature(kFlatLakes[idx])) {
              worldgen_random::setFeatureSeed(rng, decorationSeed, idx,
                                              static_cast<int>(step));
              (void)pf->place(region, *helperGen_, worldSeed, rng,
                              featureOrigin, false);
            }
          }
          continue;
        }

        if (bgi && step < bgi->features.size() &&
            step != kStepUndergroundStructures &&
            step != kStepSurfaceStructures &&
            (!settings_.lakes || step != kStepLakes)) {
          const auto &stepList = bgi->features[step];
          for (int idx = 0; idx < static_cast<int>(stepList.size()); ++idx) {
            if (const PlacedFeature *pf =
                    registries_->findPlacedFeature(stepList[idx])) {
              worldgen_random::setFeatureSeed(rng, decorationSeed, idx,
                                              static_cast<int>(step));
              (void)pf->place(region, *helperGen_, worldSeed, rng,
                              featureOrigin, false);
            }
          }
        }
      }
    }

    for (const auto &[layerIdx, state] : fillLayerPlacements_) {
      const int y = chunk.minY() + layerIdx;
      if (y < boundMinY || y >= boundTop)
        continue;
      for (int lx = 0; lx < 16; ++lx) {
        for (int lz = 0; lz < 16; ++lz) {
          if (region.getBlockState(bx0 + lx, y, bz0 + lz).isAir())
            region.setBlockState(bx0 + lx, y, bz0 + lz, state, 2);
        }
      }
    }
  }
  chunk.flushDirtyHeightmaps();
}

void FlatLevelSource::spawnOriginalMobs(WorldGenRegion &region,
                                        ProtoChunk &chunk,
                                        std::int64_t worldSeed) {
  (void)region;
  (void)chunk;
  (void)worldSeed;
}

DebugLevelSource::DebugLevelSource(int levelMinY, int levelHeight,
                                   std::string biomeId)
    : levelMinY_(levelMinY), levelHeight_(levelHeight),
      biomeId_(normalizeDimensionId(biomeId.empty() ? "minecraft:plains"
                                                    : biomeId)) {}

const std::vector<BlockState> &DebugLevelSource::allStates() {
  static const std::vector<BlockState> states = [] {
    std::vector<BlockState> out;
    out.reserve(registeredStateCount());
    for (const BlockRegistration &reg : blockRegistry()) {
      const Block *block = findBlockByName(reg.name);
      if (!block)
        continue;
      auto blockStates = block->states();
      out.insert(out.end(), blockStates.begin(), blockStates.end());
    }
    return out;
  }();
  return states;
}

int DebugLevelSource::gridWidth() noexcept {
  static const int width = static_cast<int>(
      std::ceil(std::sqrt(static_cast<double>(allStates().size()))));
  return width;
}

int DebugLevelSource::gridHeight() noexcept {
  static const int height = [] {
    const int w = gridWidth();
    if (w <= 0)
      return 0;
    return static_cast<int>(
        std::ceil(static_cast<double>(allStates().size()) /
                  static_cast<double>(w)));
  }();
  return height;
}

BlockState DebugLevelSource::getBlockStateFor(int worldX, int worldZ) {
  if (worldX > 0 && worldZ > 0 && (worldX & 1) != 0 && (worldZ & 1) != 0) {
    const int gx = worldX / 2;
    const int gz = worldZ / 2;
    const int w = gridWidth();
    const int h = gridHeight();
    if (gx <= w && gz <= h) {
      const int index = std::abs(gx * w + gz);
      const auto &states = allStates();
      if (static_cast<std::size_t>(index) < states.size())
        return states[static_cast<std::size_t>(index)];
    }
  }
  return airState();
}

void DebugLevelSource::createBiomes(WorldGenRegion &region, ProtoChunk &chunk,
                                    std::int64_t worldSeed) {
  (void)region;
  (void)worldSeed;
  const int sectionCount = chunk.sectionCount();
  for (int secIdx = 0; secIdx < sectionCount; ++secIdx)
    chunk.biomes(secIdx, chunk.defaultBiome()).fill(biomeId_);
}

void DebugLevelSource::fillFromNoise(WorldGenRegion &region, ProtoChunk &chunk,
                                     std::int64_t worldSeed) {
  (void)region;
  (void)chunk;
  (void)worldSeed;
}

void DebugLevelSource::applyBiomeDecoration(WorldGenRegion &region,
                                            ProtoChunk &chunk,
                                            std::int64_t worldSeed) {
  (void)worldSeed;
  const int chunkX = chunk.pos().x;
  const int chunkZ = chunk.pos().z;
  const int baseX = chunkX << 4;
  const int baseZ = chunkZ << 4;
  const BlockState barrier = Blocks::BARRIER.defaultState();
  const bool placeBarrier =
      kBarrierHeight >= chunk.minY() && kBarrierHeight < chunk.maxY();
  const bool placeGrid = kHeight >= chunk.minY() && kHeight < chunk.maxY();

  for (int lx = 0; lx < 16; ++lx) {
    for (int lz = 0; lz < 16; ++lz) {
      const int wx = baseX + lx;
      const int wz = baseZ + lz;
      if (placeBarrier)
        region.setBlockState(wx, kBarrierHeight, wz, barrier, 2);
      if (placeGrid)
        region.setBlockState(wx, kHeight, wz, getBlockStateFor(wx, wz), 2);
    }
  }
  chunk.flushDirtyHeightmaps();
}

std::optional<BiomeSourceSpec> parseBiomeSourceCompound(const nbt::Tag &tag) {
  if (!tag.isCompound())
    return std::nullopt;
  const nbt::Tag *typeTag = tag.get("type");
  if (!typeTag || !typeTag->isString() || typeTag->asStringView().empty())
    return std::nullopt;

  BiomeSourceSpec spec;
  spec.type = normalizeDimensionId(typeTag->asStringView());
  if (spec.type == "minecraft:fixed") {
    const nbt::Tag *biomeTag = tag.get("biome");
    if (!biomeTag || !biomeTag->isString() || biomeTag->asStringView().empty())
      return std::nullopt;
    spec.fixedBiome = normalizeDimensionId(biomeTag->asStringView());
    return spec;
  }
  if (spec.type == "minecraft:checkerboard") {
    const nbt::Tag *biomesTag = tag.get("biomes");
    if (biomesTag) {
      if (biomesTag->isString()) {
        spec.checkerboardBiomes.push_back(
            normalizeDimensionId(biomesTag->asStringView()));
      } else if (biomesTag->isList()) {
        for (const nbt::Tag &entry : biomesTag->asList()) {
          if (entry.isString() && !entry.asStringView().empty()) {
            spec.checkerboardBiomes.push_back(
                normalizeDimensionId(entry.asStringView()));
          }
        }
      }
    }
    if (spec.checkerboardBiomes.empty())
      return std::nullopt;
    if (const nbt::Tag *scaleTag = tag.get("scale");
        scaleTag && scaleTag->isInteger()) {
      spec.checkerboardScale =
          std::clamp(static_cast<int>(scaleTag->asNumber()), 0, 62);
    }
    return spec;
  }
  if (spec.type == "minecraft:multi_noise") {
    if (const nbt::Tag *presetTag = tag.get("preset");
        presetTag && presetTag->isString() &&
        !presetTag->asStringView().empty()) {
      spec.multiNoisePreset = normalizeDimensionId(presetTag->asStringView());
      return spec;
    }
    if (const nbt::Tag *biomesTag = tag.get("biomes");
        biomesTag && biomesTag->isList()) {
      for (const nbt::Tag &entry : biomesTag->asList()) {
        if (!entry.isCompound())
          continue;
        const nbt::Tag *biomeTag = entry.get("biome");
        const nbt::Tag *paramsTag = entry.get("parameters");
        if (!biomeTag || !biomeTag->isString() || !paramsTag)
          continue;
        auto point = parseClimateParameterPointTag(*paramsTag);
        if (!point)
          continue;
        spec.multiNoiseEntries.emplace_back(
            *point, normalizeDimensionId(biomeTag->asStringView()));
      }
      if (!spec.multiNoiseEntries.empty())
        return spec;
    }
    return std::nullopt;
  }
  if (spec.type == "minecraft:the_end")
    return spec;
  return std::nullopt;
}

std::optional<LevelStemGeneratorSpec>
parseGeneratorCompound(const nbt::Tag &tag) {
  if (!tag.isCompound())
    return std::nullopt;
  const nbt::Tag *typeTag = tag.get("type");
  if (!typeTag || !typeTag->isString() || typeTag->asStringView().empty())
    return std::nullopt;

  LevelStemGeneratorSpec spec;
  spec.type = normalizeDimensionId(typeTag->asStringView());
  if (spec.type == "minecraft:noise") {
    if (const nbt::Tag *settingsTag = tag.get("settings");
        settingsTag && settingsTag->isString() &&
        !settingsTag->asStringView().empty()) {
      spec.noiseSettingsId = normalizeDimensionId(settingsTag->asStringView());
    }
    if (const nbt::Tag *bsTag = tag.get("biome_source"))
      spec.biomeSource = parseBiomeSourceCompound(*bsTag);
    return spec;
  }
  if (spec.type == "minecraft:flat") {
    FlatLevelGeneratorSettings flat;
    const nbt::Tag *settingsTag = tag.get("settings");
    if (!settingsTag || !settingsTag->isCompound())
      return std::nullopt;
    if (const nbt::Tag *layersTag = settingsTag->get("layers");
        layersTag && layersTag->isList()) {
      for (const nbt::Tag &layerTag : layersTag->asList()) {
        if (!layerTag.isCompound())
          continue;
        FlatLayerInfo info;
        if (const nbt::Tag *blockTag = layerTag.get("block");
            blockTag && blockTag->isString() &&
            !blockTag->asStringView().empty()) {
          info.blockId = normalizeDimensionId(blockTag->asStringView());
        }
        if (const nbt::Tag *heightTag = layerTag.get("height");
            heightTag && heightTag->isInteger()) {
          info.height = static_cast<int>(heightTag->asNumber());
        }
        if (info.height >= 0)
          flat.layersInfo.push_back(std::move(info));
      }
    }
    if (const nbt::Tag *biomeTag = settingsTag->get("biome");
        biomeTag && biomeTag->isString() && !biomeTag->asStringView().empty()) {
      flat.biomeId = normalizeDimensionId(biomeTag->asStringView());
    }
    if (const nbt::Tag *lakesTag = settingsTag->get("lakes");
        lakesTag && lakesTag->isInteger()) {
      flat.lakes = lakesTag->asNumber() != 0;
    }
    if (const nbt::Tag *featuresTag = settingsTag->get("features");
        featuresTag && featuresTag->isInteger()) {
      flat.features = featuresTag->asNumber() != 0;
    }
    if (const nbt::Tag *overridesTag = settingsTag->get("structure_overrides")) {
      std::vector<std::string> overrides;
      if (overridesTag->isString() &&
          !overridesTag->asStringView().empty()) {
        overrides.push_back(normalizeDimensionId(overridesTag->asStringView()));
      } else if (overridesTag->isList()) {
        for (const nbt::Tag &entry : overridesTag->asList()) {
          if (entry.isString() && !entry.asStringView().empty())
            overrides.push_back(normalizeDimensionId(entry.asStringView()));
        }
      }
      flat.structureOverrides = std::move(overrides);
    }
    spec.flatSettings = std::move(flat);
    return spec;
  }
  if (spec.type == "minecraft:debug")
    return spec;
  return std::nullopt;
}

std::shared_ptr<const BiomeSource>
createBiomeSource(const BiomeSourceSpec &spec) {
  const std::string type = normalizeDimensionId(spec.type);
  if (type == "minecraft:fixed") {
    return std::make_shared<FixedBiomeSource>(
        spec.fixedBiome.empty() ? "minecraft:plains" : spec.fixedBiome);
  }
  if (type == "minecraft:checkerboard") {
    if (spec.checkerboardBiomes.empty())
      return nullptr;
    return std::make_shared<CheckerboardColumnBiomeSource>(
        spec.checkerboardBiomes, spec.checkerboardScale);
  }
  if (type == "minecraft:multi_noise") {
    if (!spec.multiNoiseEntries.empty()) {
      return std::make_shared<MultiNoiseBiomeSource>(
          MultiNoiseBiomeSource::createFromList(spec.multiNoiseEntries));
    }
    const std::string preset = normalizeDimensionId(spec.multiNoisePreset);
    if (preset == "minecraft:nether") {
      return std::make_shared<MultiNoiseBiomeSource>(
          MultiNoiseBiomeSource::createNether());
    }
    return std::make_shared<MultiNoiseBiomeSource>(
        MultiNoiseBiomeSource::createOverworld());
  }
  if (type == "minecraft:the_end")
    return std::make_shared<TheEndBiomeSource>();
  return nullptr;
}

std::shared_ptr<ChunkGenerator> createChunkGenerator(
    const WorldgenRegistries *registries, std::string_view dimensionId,
    const DimensionTypeSpec &type, const LevelStemGeneratorSpec &spec,
    bool generateFeatures) {
  const std::string genType = normalizeDimensionId(spec.type);
  if (genType == "minecraft:flat") {
    FlatLevelGeneratorSettings flat =
        spec.flatSettings.value_or(FlatLevelGeneratorSettings{});
    auto gen = std::make_shared<FlatLevelSource>(
        std::move(flat), type.minY, type.height, registries);
    gen->setGenerateStructuresEnabled(generateFeatures);
    gen->setSpawnContext(
        SpawnContext{true, type.hasCeiling, gen->seaLevel(), type.hasSkyLight});
    return gen;
  }
  if (genType == "minecraft:debug") {
    auto gen = std::make_shared<DebugLevelSource>(type.minY, type.height);
    gen->setGenerateStructuresEnabled(false);
    gen->setSpawnContext(
        SpawnContext{false, type.hasCeiling, gen->seaLevel(), type.hasSkyLight});
    return gen;
  }
  if (genType == "minecraft:noise") {
    if (!registries)
      return nullptr;
    const std::string settingsId = spec.noiseSettingsId.empty()
                                       ? defaultNoiseSettingsId(dimensionId)
                                       : normalizeDimensionId(spec.noiseSettingsId);
    std::shared_ptr<const BiomeSource> biomeSource;
    if (spec.biomeSource.has_value())
      biomeSource = createBiomeSource(*spec.biomeSource);
    if (!biomeSource) {
      biomeSource = defaultBiomeSourceForId(
          spec.noiseSettingsId.empty() ? dimensionId : settingsId);
    }
    auto gen = makeNoiseGenerator(*registries, settingsId,
                                  std::move(biomeSource), type, dimensionId);
    gen->setGenerateStructuresEnabled(generateFeatures);
    return gen;
  }
  return nullptr;
}

std::shared_ptr<ChunkGenerator>
createVanillaChunkGenerator(const WorldgenRegistries &registries,
                            std::string_view dimensionId,
                            const DimensionTypeSpec &type) {
  const std::string id = normalizeDimensionId(dimensionId);
  if (id == "minecraft:overworld") {
    return makeNoiseGenerator(
        registries, "minecraft:overworld",
        std::make_shared<MultiNoiseBiomeSource>(
            MultiNoiseBiomeSource::createOverworld()),
        type, id);
  }
  if (id == "minecraft:overworld_caves") {
    return makeNoiseGenerator(
        registries, "minecraft:caves",
        std::make_shared<MultiNoiseBiomeSource>(
            MultiNoiseBiomeSource::createOverworld()),
        type, id);
  }
  if (id == "minecraft:the_nether") {
    return makeNoiseGenerator(
        registries, "minecraft:nether",
        std::make_shared<MultiNoiseBiomeSource>(
            MultiNoiseBiomeSource::createNether()),
        type, id);
  }
  if (id == "minecraft:the_end") {
    return makeNoiseGenerator(registries, "minecraft:end",
                              std::make_shared<TheEndBiomeSource>(), type, id);
  }
  return nullptr;
}

void registerParsedWorldGenSettings(const std::filesystem::path &worldDir,
                                    WorldGenSettingsSpec spec) {
  const std::string key = normalizePathKey(worldDir);
  std::lock_guard<std::mutex> lock(worldGenSettingsMutex());
  worldGenSettingsRegistry()[key] = std::move(spec);
}

std::optional<WorldGenSettingsSpec>
findParsedWorldGenSettings(const std::filesystem::path &worldDir) {
  const std::string key = normalizePathKey(worldDir);
  std::lock_guard<std::mutex> lock(worldGenSettingsMutex());
  const auto &reg = worldGenSettingsRegistry();
  if (auto it = reg.find(key); it != reg.end())
    return it->second;
  return std::nullopt;
}

} // namespace tuff::worldgen
