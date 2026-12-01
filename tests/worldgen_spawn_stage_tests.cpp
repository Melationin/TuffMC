// S-3：区块生成期生物生成（SPAWN 阶段）回归测试，覆盖 G-01 ~ G-05。
// 口径遵循 docs/spawn/mob_spawning_testing_plan.md：硬不变量精确断言，随机行为用
// 「确定 seed 下的大样本统计收敛」验证，不锁定随机序列。
//
// 光照前提：默认 asyncWorldGenLight=true 时 Light 阶段只把工作投递给主线程
// LightService，SPAWN 不阻塞等待完整光照，而是通过 WorldGenRegion::lightAt
// 的零开销垂直天空柱估算亮度，因此默认路径直接产出 CREATURE；--sync-worldgen-light
// （asyncWorldGenLight=false）走内联预计算光照，同样保持可用。
#include "tuff/world/level/world.hpp"
#include "tuff/world/entity/mob.hpp"
#include "tuff/world/light/service.hpp"
#include "tuff/core/shapes.hpp"
#include "tuff/world/level/world_chunk_manager.hpp"
#include "tuff/world/levelgen/worldgen.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iostream>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <stdexcept>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

namespace {

using namespace tuff;
using namespace tuff::worldgen;

void require(bool condition, const std::string &message) {
  if (!condition)
    throw std::runtime_error(message);
}

const WorldgenRegistries *gRegistries = nullptr;
constexpr std::int64_t kSeed = 4242424242LL;
constexpr int kOverworldMinY = -64;
constexpr int kOverworldHeight = 384;

struct ParsedSpawnTag {
  std::string type;
  double x = 0.0;
  double y = 0.0;
  double z = 0.0;
  double yaw = 0.0;
  bool hasUuid = false;
};

std::optional<ParsedSpawnTag> parseSpawnTag(const nbt::Tag &tag) {
  if (tag.type() != 10)
    return std::nullopt;
  const nbt::Tag *id = tag.get("id");
  const nbt::Tag *pos = tag.get("Pos");
  if (id == nullptr || id->type() != 8 || id->asStringView().empty() ||
      pos == nullptr || pos->type() != 9 || pos->asList().size() != 3)
    return std::nullopt;
  ParsedSpawnTag parsed;
  parsed.type = id->asString();
  parsed.x = pos->asList()[0].asReal();
  parsed.y = pos->asList()[1].asReal();
  parsed.z = pos->asList()[2].asReal();
  if (const nbt::Tag *rotation = tag.get("Rotation");
      rotation != nullptr && rotation->type() == 9 &&
      rotation->asList().size() == 2)
    parsed.yaw = rotation->asList()[0].asReal();
  const nbt::Tag *uuid = tag.get("UUID");
  parsed.hasUuid =
      uuid != nullptr && uuid->type() == 11 && uuid->asInts().size() == 4;
  return parsed;
}

// 与 NoiseBasedChunkGenerator::spawnOriginalMobs 完全相同的群系取点：
// BiomeManager（3D 抖动）在 (minBlockX, maxY, minBlockZ) 处取群系。
std::string chunkSpawnBiome(const ProtoChunk &proto, std::int64_t seed) {
  const BiomeManager manager(BiomeManager::obfuscateSeed(seed));
  const BiomeManager::NoiseBiomeReader reader =
      [&proto](int qx, int qy, int qz) {
        return proto.getNoiseBiome(qx, qy, qz);
      };
  return std::string(manager.getBiome(proto.pos().x * 16, proto.maxY(),
                                      proto.pos().z * 16, reader));
}

const EntityType &typeOf(const std::string &id) {
  const EntityType *type = entityType(id);
  require(type != nullptr, "unknown entity type " + id);
  return *type;
}

bool typeInCreatureTable(const std::vector<MobSpawnerData> &table,
                         const std::string &id) {
  return std::any_of(table.begin(), table.end(),
                     [&id](const MobSpawnerData &entry) {
                       return entry.entityType == id;
                     });
}

// 生成夹具：真实 26.1 overworld 噪声生成器 + 独立 LightService 光学表。
// LightService 只用于给 Light 阶段提供光学表；本测试不把区块提交给它。
struct GeneratorRig {
  std::shared_ptr<MultiNoiseBiomeSource> biomes;
  std::unique_ptr<NoiseBasedChunkGenerator> generator;
  std::unique_ptr<LightService> lightService;
  std::shared_ptr<LightOpticalContext> lightContext;

  explicit GeneratorRig(bool disableMobGeneration = false) {
    const NoiseGeneratorSettings *settings =
        gRegistries->findNoiseSettings("minecraft:overworld");
    require(settings != nullptr, "missing minecraft:overworld noise settings");
    NoiseGeneratorSettings copy = *settings;
    copy.disableMobGeneration = disableMobGeneration;
    biomes = std::make_shared<MultiNoiseBiomeSource>(
        MultiNoiseBiomeSource::createOverworld());
    generator = std::make_unique<NoiseBasedChunkGenerator>(
        *gRegistries, copy, biomes, kOverworldMinY, kOverworldHeight);
    LightWorkerOptions options;
    options.batchWindowMs = 0;
    lightService = std::make_unique<LightService>(kOverworldMinY >> 4,
                                                  kOverworldHeight >> 4,
                                                  options);
    lightContext = std::make_shared<LightOpticalContext>();
    lightContext->set(lightService->opticalTable(),
                      lightService->skyLightEnabled());
  }
};

std::unique_ptr<ChunkGenerationPipeline>
makePipeline(GeneratorRig &rig, bool asyncWorldGenLight = true) {
  return std::make_unique<ChunkGenerationPipeline>(
      *rig.generator, kSeed, nullptr, nullptr, rig.lightContext, nullptr,
      asyncWorldGenLight);
}

struct SpawnedEntity {
  ChunkTicketPos chunk;
  std::string type;
  double x = 0.0;
  double y = 0.0;
  double z = 0.0;
  double yaw = 0.0;
};

std::vector<SpawnedEntity> collectSpawnedEntities(const ProtoChunk &proto) {
  std::vector<SpawnedEntity> out;
  for (const nbt::Tag &tag : proto.entities()) {
    const std::optional<ParsedSpawnTag> parsed = parseSpawnTag(tag);
    require(parsed.has_value(), "generated entity tag must carry id/Pos");
    require(parsed->hasUuid, "generated entity tag must carry a UUID");
    SpawnedEntity entity;
    entity.chunk = proto.pos();
    entity.type = parsed->type;
    entity.x = parsed->x;
    entity.y = parsed->y;
    entity.z = parsed->z;
    entity.yaw = parsed->yaw;
    out.push_back(std::move(entity));
  }
  return out;
}

// ===========================================================================
// G-01：开关门控
// ===========================================================================
void testG01SwitchGate() {
  // (a) NoiseGeneratorSettings.disableMobGeneration = true。
  {
    GeneratorRig rig(/*disableMobGeneration=*/true);
    auto pipeline = makePipeline(rig);
    for (const ChunkTicketPos pos : {ChunkTicketPos{0, 0}, {1, 0}, {0, 1},
                                     {1, 1}}) {
      BaseChunk &chunk = pipeline->ensureStatus(pos, ChunkStatusId::Full);
      const auto &proto = static_cast<const ProtoChunk &>(chunk);
      require(proto.entities().empty(),
              "disableMobGeneration=true must never add generation-time "
              "entities");
    }
  }
  // (b) GameRules.SPAWN_MOBS = false（主线程通过 SpawnContext 显式传入）。
  {
    GeneratorRig rig;
    rig.generator->setSpawnContext(SpawnContext{/*spawnMobs=*/false,
                                                /*hasCeiling=*/false,
                                                /*seaLevel=*/63});
    auto pipeline = makePipeline(rig);
    for (const ChunkTicketPos pos : {ChunkTicketPos{0, 0}, {1, 0}, {0, 1},
                                     {1, 1}}) {
      BaseChunk &chunk = pipeline->ensureStatus(pos, ChunkStatusId::Full);
      const auto &proto = static_cast<const ProtoChunk &>(chunk);
      require(proto.entities().empty(),
              "spawnMobs=false must never add generation-time entities");
    }
  }
  // (c) 默认 asyncWorldGenLight=true：SPAWN 不等待完整光照，使用天空柱亮度估算
  //     直接产出 CREATURE（entities > 0 且未计算完整光照）。
  {
    resetChunkGenerationSpawnDiagnosticsForTest();
    GeneratorRig rig;
    auto pipeline = makePipeline(rig);
    std::size_t entityCount = 0;
    for (int cz = 0; cz < 8; ++cz) {
      for (int cx = 0; cx < 8; ++cx) {
        BaseChunk &chunk =
            pipeline->ensureStatus({cx, cz}, ChunkStatusId::Full);
        const auto &proto = static_cast<const ProtoChunk &>(chunk);
        require(proto.precomputedLight() == nullptr && !proto.isLightCorrect(),
                "async worldgen light must not compute full light inline");
        entityCount += proto.entities().size();
      }
    }
    require(entityCount > 0,
            "default async worldgen light must spawn CREATURE mobs via "
            "sky-column brightness fallback");
    require(chunkGenerationSpawnWithoutLightCount() == 64,
            "async worldgen light: every SPAWN chunk must be counted as "
            "using sky-column fallback, got " +
                std::to_string(chunkGenerationSpawnWithoutLightCount()));
  }
  // (d) 显式同步模式（--sync-worldgen-light / asyncWorldGenLight=false）仍正常工作。
  {
    resetChunkGenerationSpawnDiagnosticsForTest();
    GeneratorRig rig;
    auto pipeline = makePipeline(rig, /*asyncWorldGenLight=*/false);
    std::size_t entityCount = 0;
    for (int cz = 0; cz < 8; ++cz) {
      for (int cx = 0; cx < 8; ++cx) {
        BaseChunk &chunk =
            pipeline->ensureStatus({cx, cz}, ChunkStatusId::Full);
        const auto &proto = static_cast<const ProtoChunk &>(chunk);
        require(proto.isLightCorrect() && proto.precomputedLight() != nullptr,
                "sync worldgen light must compute precomputedLight inline");
        entityCount += proto.entities().size();
      }
    }
    require(entityCount > 0,
            "sync worldgen light must still spawn CREATURE mobs");
    require(chunkGenerationSpawnWithoutLightCount() == 0,
            "sync worldgen light must have 0 fallback chunks");
  }
  resetChunkGenerationSpawnDiagnosticsForTest();
}

// ===========================================================================
// S-3b：WorldGenRegion::lightAt 天空柱亮度估算单元测试
// ===========================================================================
void testSkyColumnLightFallback() {
  const ChunkStep &step =
      ChunkPyramid::generationPyramid().getStepTo(ChunkStatusId::Spawn);
  const int radius = step.directDependencies().getRadius();
  const int stride = radius * 2 + 1;
  auto makeRegion = [&](ProtoChunk &proto, bool skyLightEnabled) {
    std::vector<BaseChunk *> cache(
        static_cast<std::size_t>(stride) * stride, nullptr);
    cache[static_cast<std::size_t>(radius) * stride +
          static_cast<std::size_t>(radius)] = &proto;
    return WorldGenRegion(step, proto, std::move(cache), radius, kSeed, {},
                          skyLightEnabled);
  };

  const BlockState grassBlock = defaultState("minecraft:grass_block");
  const BlockState shortGrass = defaultState("minecraft:short_grass");
  const BlockState dandelion = defaultState("minecraft:dandelion");
  const BlockState stone = defaultState("minecraft:stone");
  const BlockState oakLeaves =
      defaultState("minecraft:oak_leaves")
          .with("distance", "1")
          .with("persistent", "true");

  // 1. 露天草方块、短草、蒲公英 -> sky == 15, block == 0, hasLightData == false。
  // 2. 实心石头屋顶（黑暗洞穴） -> sky == 0 且地下刷出 0 只动物。
  // 3. 薄树叶（3 层 oak_leaves） -> sky == 12 (> 8)。
  {
    ProtoChunk proto(ChunkTicketPos{0, 0}, -64, 384);
    for (int x = 0; x < 16; ++x) {
      for (int z = 0; z < 16; ++z) {
        proto.setBlockState(x, 63, z, grassBlock, 0);
      }
    }
    // (2, 64, 2) 露天草上方（空）；(3, 64, 3) 放置 short_grass；(4, 64, 4) 放置蒲公英。
    proto.setBlockState(3, 64, 3, shortGrass, 0);
    proto.setBlockState(4, 64, 4, dandelion, 0);
    // (6, 68..70, 6) 3 层薄树叶。
    for (int y = 68; y <= 70; ++y)
      proto.setBlockState(6, y, 6, oakLeaves, 0);
    // (8, 80, 8) 实心石头屋顶（洞穴顶）。
    proto.setBlockState(8, 80, 8, stone, 0);

    WorldGenRegion region = makeRegion(proto, /*skyLightEnabled=*/true);
    require(!region.hasLightData(),
            "unlit proto chunk must report hasLightData() == false");
    require(region.blockBrightness(Pos{2, 64, 2}) == 0,
            "fallback blockBrightness must be 0");
    require(region.skyBrightness(Pos{2, 64, 2}) == 15,
            "open grass must read skyBrightness == 15");
    require(region.skyBrightness(Pos{3, 64, 3}) == 15,
            "grass with short_grass must read skyBrightness == 15");
    require(region.skyBrightness(Pos{4, 64, 4}) == 15,
            "grass with dandelion must read skyBrightness == 15");
    require(region.skyBrightness(Pos{6, 64, 6}) == 12,
            "under 3 leaf blocks must read skyBrightness == 12 (> 8)");
    require(region.skyBrightness(Pos{8, 64, 8}) == 0,
            "under solid stone roof must read skyBrightness == 0");

    // 4. Nether / End（skyLightEnabled == false）-> sky == 0（即使露天）。
    WorldGenRegion noSkyRegion = makeRegion(proto, /*skyLightEnabled=*/false);
    require(noSkyRegion.skyBrightness(Pos{2, 64, 2}) == 0,
            "skyLightEnabled=false must always return skyBrightness == 0");
    require(noSkyRegion.skyBrightness(Pos{3, 64, 3}) == 0,
            "skyLightEnabled=false with short_grass must return 0");

    // 5. 已持有真实光照（PrecomputedChunkLight）时优先读真实值而非回退。
    auto pre = std::make_shared<PrecomputedChunkLight>();
    pre->isLightOn = true;
    pre->skyLightEnabled = true;
    pre->blockLayers.resize(static_cast<std::size_t>(proto.sectionCount() + 2));
    pre->skyLayers.resize(static_cast<std::size_t>(proto.sectionCount() + 2));
    const int secIdx = (64 >> 4) - (proto.minSectionY() - 1);
    pre->blockLayers[static_cast<std::size_t>(secIdx)] =
        LightLayerSnapshot::mixedEmpty();
    pre->blockLayers[static_cast<std::size_t>(secIdx)].writeCell(
        lightIndex(8, 64 & 15, 8), 9);
    pre->skyLayers[static_cast<std::size_t>(secIdx)] =
        LightLayerSnapshot::mixedEmpty();
    pre->skyLayers[static_cast<std::size_t>(secIdx)].writeCell(
        lightIndex(8, 64 & 15, 8), 5);
    proto.setPrecomputedLight(pre);
    proto.setLightCorrect(true);
    require(region.hasLightData(),
            "precomputedLight with isLightOn must report hasLightData() == true");
    require(region.blockBrightness(Pos{8, 64, 8}) == 9,
            "real precomputed block light must override fallback");
    require(region.skyBrightness(Pos{8, 64, 8}) == 5,
            "real precomputed sky light must override fallback");
  }

  // 洞穴整块石顶覆盖草地：spawnMobsForChunkGeneration 必须产出 0 只动物。
  {
    ProtoChunk caveProto(ChunkTicketPos{0, 0}, -64, 384);
    for (int x = 0; x < 16; ++x) {
      for (int z = 0; z < 16; ++z) {
        caveProto.setBlockState(x, 40, z, grassBlock, 0);
        caveProto.setBlockState(x, 80, z, stone, 0);
      }
    }
    WorldGenRegion caveRegion = makeRegion(caveProto, /*skyLightEnabled=*/true);
    caveRegion.setSpawnContext(SpawnContext{true, /*hasCeiling=*/true, 63, true});
    const BiomeSpawnSettings *plains =
        gRegistries->findBiomeSpawnSettings("minecraft:plains");
    require(plains != nullptr, "minecraft:plains spawn settings must exist");
    for (int attempt = 0; attempt < 20; ++attempt) {
      WorldgenRandom rng = WorldgenRandom::legacy(1000 + attempt);
      const std::size_t spawned = spawnMobsForChunkGeneration(
          caveRegion, gRegistries, *plains, ChunkTicketPos{0, 0}, rng, true);
      require(spawned == 0,
              "dark cave under solid stone roof must never spawn animals");
    }
    require(caveProto.entities().empty(),
            "dark cave proto must contain 0 spawned animals");
  }
}

// ===========================================================================
// G-02 / G-03 共用夹具：一次生成 8x8=64 个主世界区块（内联光照）。
// ===========================================================================
struct GridFixture {
  GeneratorRig rig;
  std::unique_ptr<ChunkGenerationPipeline> pipeline;
  std::map<ChunkTicketPos, std::vector<SpawnedEntity>> perChunk;
  std::map<ChunkTicketPos, std::string> biomeByChunk;
  std::size_t totalEntities = 0;
  std::size_t chunksWithCreatureTable = 0;
  std::size_t chunksWithSpawns = 0;

  GridFixture() : rig() {
    rig.generator->setSpawnContext(
        SpawnContext{true, false, 63});
    pipeline = makePipeline(rig);
    constexpr int kGrid = 8;
    for (int cz = 0; cz < kGrid; ++cz) {
      for (int cx = 0; cx < kGrid; ++cx) {
        const ChunkTicketPos pos{cx, cz};
        BaseChunk &chunk = pipeline->ensureStatus(pos, ChunkStatusId::Full);
        const auto &proto = static_cast<const ProtoChunk &>(chunk);
        const std::string biome = chunkSpawnBiome(proto, kSeed);
        biomeByChunk[pos] = biome;
        const BiomeSpawnSettings *settings =
            gRegistries->findBiomeSpawnSettings(biome);
        require(settings != nullptr,
                "spawn biome must exist in the worldgen registry: " + biome);
        if (!settings->spawns(MobCategory::Creature).empty())
          ++chunksWithCreatureTable;
        std::vector<SpawnedEntity> entities = collectSpawnedEntities(proto);
        if (!entities.empty())
          ++chunksWithSpawns;
        totalEntities += entities.size();
        perChunk[pos] = std::move(entities);
      }
    }
  }
};

GridFixture &grid() {
  static GridFixture fixture;
  return fixture;
}

void testG02CreatureSpawns() {
  GridFixture &fixture = grid();
  // 至少 64 个区块（8x8），且必须包含真实 CREATURE 产出。
  require(fixture.perChunk.size() >= 64,
          "G-02 must generate at least 64 overworld chunks");
  require(fixture.chunksWithCreatureTable >= 32,
          "expected a meaningful share of chunks with a CREATURE spawn table, "
          "got " + std::to_string(fixture.chunksWithCreatureTable));
  require(fixture.totalEntities > 0,
          "chunk generation must produce at least one CREATURE on this seed");
  require(fixture.chunksWithSpawns > 0, "some chunk must carry spawns");
  std::cout << "[G-02] 64 chunks: " << fixture.chunksWithCreatureTable
            << " with a non-empty CREATURE table, " << fixture.chunksWithSpawns
            << " with spawns, " << fixture.totalEntities << " entities total"
            << std::endl;

  // 所有 SPAWN 阶段产出生物都必须属于「该区块群系」的 CREATURE 表；
  // FEATURES 阶段结构（如废弃矿井）可能额外写入非生物载具实体（例如 minecraft:chest_minecart）。
  std::size_t creatureEntities = 0;
  for (const auto &[pos, entities] : fixture.perChunk) {
    const BiomeSpawnSettings *settings =
        gRegistries->findBiomeSpawnSettings(fixture.biomeByChunk.at(pos));
    require(settings != nullptr, "biome settings missing");
    const auto &table = settings->spawns(MobCategory::Creature);
    for (const SpawnedEntity &entity : entities) {
      if (entity.type == "minecraft:chest_minecart")
        continue;
      ++creatureEntities;
      require(typeInCreatureTable(table, entity.type),
              entity.type + " is not in the CREATURE table of " +
                  fixture.biomeByChunk.at(pos));
      require(typeOf(entity.type).category == MobCategory::Creature,
              "generation-time entity category must be CREATURE");
      require(isSupportedMobType(entity.type),
              "generation-time entity must be a supported mob");
    }
  }
  require(creatureEntities > 0,
          "expected at least one SPAWN-stage CREATURE entity across grid");

  // 同一 seed 重复生成结果稳定：只比较几何与朝向（UUID 使用线程本地随机源，
  // 按测试规划不锁定）。用全新 pipeline 重生成一个已知有产出的区块。
  std::optional<ChunkTicketPos> repeated;
  for (const auto &[pos, entities] : fixture.perChunk) {
    if (!entities.empty()) {
      repeated = pos;
      break;
    }
  }
  require(repeated.has_value(), "no chunk with spawns to repeat");
  GeneratorRig secondRig;
  secondRig.generator->setSpawnContext(SpawnContext{true, false, 63});
  auto secondPipeline = makePipeline(secondRig);
  BaseChunk &rechunk =
      secondPipeline->ensureStatus(*repeated, ChunkStatusId::Full);
  const auto again =
      collectSpawnedEntities(static_cast<const ProtoChunk &>(rechunk));
  const auto &first = fixture.perChunk.at(*repeated);
  require(again.size() == first.size(),
          "same seed must reproduce the same spawn count");
  for (std::size_t i = 0; i < again.size(); ++i) {
    require(again[i].type == first[i].type && again[i].x == first[i].x &&
                again[i].y == first[i].y && again[i].z == first[i].z &&
                again[i].yaw == first[i].yaw,
            "same seed must reproduce identical spawn geometry");
  }
}

// ===========================================================================
// G-03：几何合法性（中心夹紧、无碰撞、hasCeiling）
// ===========================================================================
// 测试侧独立复核方块碰撞：不复用 WorldGenRegion::noCollision，避免「自己验自己」。
bool testNoBlockCollision(const BaseChunk &chunk, const Aabb &box) {
  constexpr double kEpsilon = 1.0e-7;
  const int x0 = static_cast<int>(std::floor(box.minX - kEpsilon)) - 1;
  const int y0 = static_cast<int>(std::floor(box.minY - kEpsilon)) - 1;
  const int z0 = static_cast<int>(std::floor(box.minZ - kEpsilon)) - 1;
  const int x1 = static_cast<int>(std::floor(box.maxX + kEpsilon)) + 1;
  const int y1 = static_cast<int>(std::floor(box.maxY + kEpsilon)) + 1;
  const int z1 = static_cast<int>(std::floor(box.maxZ + kEpsilon)) + 1;
  for (int y = std::max(y0, chunk.minY());
       y <= std::min(y1, chunk.maxY() - 1); ++y) {
    for (int z = z0; z <= z1; ++z) {
      for (int x = x0; x <= x1; ++x) {
        const BlockState state = chunk.getBlockState(x, y, z);
        const VoxelShape &shape = collisionShape(state);
        for (const ShapeBox &part : shape) {
          const double px0 = part.x0 / 16.0 + x;
          const double py0 = part.y0 / 16.0 + y;
          const double pz0 = part.z0 / 16.0 + z;
          const double px1 = part.x1 / 16.0 + x;
          const double py1 = part.y1 / 16.0 + y;
          const double pz1 = part.z1 / 16.0 + z;
          if (px1 > box.minX && px0 < box.maxX && py1 > box.minY &&
              py0 < box.maxY && pz1 > box.minZ && pz0 < box.maxZ)
            return false;
        }
      }
    }
  }
  return true;
}

void testG03Geometry() {
  GridFixture &fixture = grid();
  constexpr double kTolerance = 1.0e-6;
  for (const auto &[pos, entities] : fixture.perChunk) {
    if (entities.empty())
      continue;
    const BaseChunk *chunk = fixture.pipeline->findChunk(pos);
    require(chunk != nullptr, "generated chunk must still be held");
    const int xo = pos.x * 16;
    const int zo = pos.z * 16;
    for (const SpawnedEntity &entity : entities) {
      if (entity.type == "minecraft:chest_minecart")
        continue;
      const EntityType &type = typeOf(entity.type);
      const double width = static_cast<double>(type.width);
      // (1) 坐标夹紧在中心区块 [xo + w, xo + 16 - w]。
      require(entity.x >= xo + width - kTolerance &&
                  entity.x <= xo + 16.0 - width + kTolerance,
              "spawn x must be clamped inside the center chunk for " +
                  entity.type);
      require(entity.z >= zo + width - kTolerance &&
                  entity.z <= zo + 16.0 - width + kTolerance,
              "spawn z must be clamped inside the center chunk for " +
                  entity.type);
      require(static_cast<int>(std::floor(entity.x)) >> 4 == pos.x &&
                  static_cast<int>(std::floor(entity.z)) >> 4 == pos.z,
              "spawn block must belong to the center chunk (no cross-chunk "
              "writes)");
      // (2) 生成期 AABB 与地形无碰撞（用生成后的区块独立复核）。
      const Aabb box = spawnAabb(type, entity.x, entity.y, entity.z);
      require(testNoBlockCollision(*chunk, box),
              "generated " + entity.type + " AABB collides with terrain at " +
                  std::to_string(pos.x) + "," + std::to_string(pos.z));
      // 实体必须站在可支撑的方块上（adjustSpawnPosition 的结果）。
      require(entity.y > static_cast<double>(chunk->minY()) &&
                  entity.y < static_cast<double>(chunk->maxY()),
              "spawn Y must stay inside the build height");
      const Pos below{static_cast<int>(std::floor(entity.x)),
                      static_cast<int>(std::floor(entity.y)) - 1,
                      static_cast<int>(std::floor(entity.z))};
      require(stateBlocksMotion(chunk->getBlockState(below.x, below.y,
                                                     below.z)),
              "spawn must rest on a motion-blocking block");
    }
  }

  // (3) hasCeiling：合成一个「天花板 + 大空腔 + 薄平台 + 地面」的列，验证
  // getTopNonCollidingPos 不会停在天花板顶面，而是向下穿越到空腔内的平台下方。
  {
    ProtoChunk proto(ChunkTicketPos{0, 0}, 0, 128);
    const BlockState stone = defaultState("minecraft:stone");
    for (int x = 0; x < 16; ++x) {
      for (int z = 0; z < 16; ++z) {
        for (int y = 0; y <= 9; ++y)
          proto.setBlockState(x, y, z, stone, 0);
        proto.setBlockState(x, 21, z, stone, 0); // 薄平台
        for (int y = 51; y <= 127; ++y)
          proto.setBlockState(x, y, z, stone, 0); // 天花板
      }
    }
    const ChunkStep &step =
        ChunkPyramid::generationPyramid().getStepTo(ChunkStatusId::Spawn);
    const int radius = step.directDependencies().getRadius();
    const int stride = radius * 2 + 1;
    std::vector<BaseChunk *> cache(
        static_cast<std::size_t>(stride) * stride, nullptr);
    cache[static_cast<std::size_t>(radius) * stride +
          static_cast<std::size_t>(radius)] = &proto;
    WorldGenRegion region(step, proto, std::move(cache), radius, kSeed);
    region.setSpawnContext(SpawnContext{true, /*hasCeiling=*/true,
                                        /*seaLevel=*/32});
    const EntityType &sheep = typeOf("minecraft:sheep");
    const Pos pos = region.getTopNonCollidingPos(sheep, 8, 8);
    // 天花板底面 = 51，结果必须严格在其下方。
    require(pos.y < 51, "hasCeiling spawn must not stay on the ceiling top");
    // 源码逐字复算：heightmap 首可用 Y=128 -> 50（向下遇到的第一个空气）
    // -> 21（穿越空腔后遇到的第一个实心=薄平台）-> adjustSpawnPosition 下移一格 = 20。
    require(pos.y == 20,
            "hasCeiling downward scan must follow the 26.1 two-loop rule, got " +
                std::to_string(pos.y));
    // 对照组：关闭 hasCeiling 时不会向下穿越（停在天花板之上）。
    region.setSpawnContext(SpawnContext{true, /*hasCeiling=*/false, 32});
    const Pos withoutCeiling = region.getTopNonCollidingPos(sheep, 8, 8);
    require(withoutCeiling.y == 128,
            "without hasCeiling the heightmap top is returned, got " +
                std::to_string(withoutCeiling.y));
  }
}

// ===========================================================================
// G-04：WorldGenScheduler 8 线程 + 取消/重提，连续 10 轮
// ===========================================================================
void testG04ConcurrentScheduler() {
  GeneratorRig rig;
  rig.generator->setSpawnContext(SpawnContext{true, false, 63});
  WorldGenSchedulerConfig config;
  config.threadCount = 8;
  require(config.asyncWorldGenLight,
          "WorldGenSchedulerConfig::asyncWorldGenLight must default to true");
  WorldGenScheduler scheduler(*rig.generator, kSeed, nullptr, nullptr,
                              rig.lightContext, nullptr, config);

  std::uint64_t epoch = 1;
  std::size_t validatedEntities = 0;
  std::size_t expectedRequested = 0;
  for (int round = 0; round < 10; ++round) {
    std::vector<ChunkTicketPos> positions;
    for (int dz = 0; dz < 4; ++dz)
      for (int dx = 0; dx < 4; ++dx)
        positions.push_back({200 + round * 8 + dx, 200 + dz});
    for (const ChunkTicketPos &pos : positions)
      scheduler.submitDemand(
          DemandRequest{pos, ChunkStatusId::Full, true, true, epoch++, 0});
    // 取消其中 4 个，然后立刻用新 epoch 重新提交（取消/重提竞态）。
    const std::array<ChunkTicketPos, 4> cancelled = {
        positions[1], positions[4], positions[11], positions[14]};
    for (const ChunkTicketPos &pos : cancelled)
      scheduler.cancelDemand(pos, true);
    for (const ChunkTicketPos &pos : cancelled)
      scheduler.submitDemand(
          DemandRequest{pos, ChunkStatusId::Full, true, true, epoch++, 0});
    // 每轮 16 个目标 + 4 个取消后重提 = 20 条 demand 记录。
    expectedRequested += positions.size() + cancelled.size();

    const auto deadline =
        std::chrono::steady_clock::now() + std::chrono::seconds(120);
    StreamingDemandStats stats{};
    for (;;) {
      for (CompletedResidency &item : scheduler.drainCompletedResidency()) {
        require(item.ok, "generation failed: " + item.detail);
        require(item.proto != nullptr, "completed generation must hold a proto");
        const auto &proto = *item.proto;
        for (const nbt::Tag &tag : proto.entities()) {
          const std::optional<ParsedSpawnTag> parsed = parseSpawnTag(tag);
          require(parsed.has_value(), "scheduler entity tag is malformed");
          // 0 越界写邻居：每个实体的方块坐标必须落在它自己的区块里。
          require((static_cast<int>(std::floor(parsed->x)) >> 4) ==
                          proto.pos().x &&
                      (static_cast<int>(std::floor(parsed->z)) >> 4) ==
                          proto.pos().z,
                  "scheduler worker wrote an entity outside its own chunk");
          require(isSupportedMobType(parsed->type) ||
                      parsed->type == "minecraft:chest_minecart",
                  "scheduler worker produced an unsupported entity type");
          ++validatedEntities;
        }
      }
      stats = scheduler.streamingStats();
      if (stats.requested == expectedRequested &&
          stats.requested ==
              stats.completed + stats.failed + stats.cancelled)
        break;
      require(std::chrono::steady_clock::now() < deadline,
              "scheduler round timed out");
      std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    require(stats.failed == 0, "scheduler generation failures must be 0");
    require(stats.cancelled > 0, "cancellation must be observed");
  }
  require(validatedEntities > 0,
          "8-thread scheduler must reproduce generation-time spawns");
  std::cout << "[G-04] 10 rounds x 20 demands, " << validatedEntities
            << " validated generation-time entities" << std::endl;
  scheduler.shutdownStreaming();
}

// ===========================================================================
// G-05：主线程物化 + 存盘往返
// ===========================================================================
void testG05Materialization(const std::filesystem::path &scratch) {
  // (a) World::installGeneratedProtoChunk：生成期标签在主线程变成 World 实体。
  {
    GeneratorRig rig;
    rig.generator->setSpawnContext(SpawnContext{true, false, 63});
    auto pipeline = makePipeline(rig);
    std::optional<ChunkTicketPos> target;
    std::vector<SpawnedEntity> expected;
    for (int cz = 0; cz < 8 && !target.has_value(); ++cz) {
      for (int cx = 0; cx < 8 && !target.has_value(); ++cx) {
        const ChunkTicketPos pos{cx, cz};
        BaseChunk &chunk = pipeline->ensureStatus(pos, ChunkStatusId::Full);
        auto entities = collectSpawnedEntities(
            static_cast<const ProtoChunk &>(chunk));
        bool hasMob = false;
        for (const auto &e : entities) {
          if (isSupportedMobType(e.type)) {
            hasMob = true;
            break;
          }
        }
        if (hasMob) {
          target = pos;
          expected = std::move(entities);
        }
      }
    }
    require(target.has_value(), "need a generated chunk with initial mobs");
    const auto proto = pipeline->takeProtoChunk(*target);
    require(proto != nullptr, "generated proto must be available");
    require(proto->entities().size() == expected.size(),
            "proto must still carry the generated entity tags");

    World world(kOverworldMinY, kOverworldMinY + kOverworldHeight);
    require(world.installGeneratedProtoChunk(proto),
            "installGeneratedProtoChunk must succeed");
    require(world.isChunkLoaded(target->x, target->z),
            "installed generated chunk must be resident");
    std::size_t mobs = 0;
    std::set<std::string> types;
    for (const auto &entity : world.entities) {
      if (dynamic_cast<Mob *>(entity.get()) == nullptr)
        continue;
      ++mobs;
      types.insert(entity->typeName());
      require((static_cast<int>(std::floor(entity->position.x)) >> 4) ==
                      target->x &&
                  (static_cast<int>(std::floor(entity->position.z)) >> 4) ==
                      target->z,
              "materialized entity must stay in its own chunk");
    }
    require(mobs == expected.size(),
            "every generated tag must be materialized, expected " +
                std::to_string(expected.size()) + " got " +
                std::to_string(mobs));
    std::set<std::string> expectedTypes;
    for (const SpawnedEntity &entity : expected)
      expectedTypes.insert(entity.type);
    require(types == expectedTypes, "materialized entity types must match");

    // 物化后的实体必须能进入 S-1 的快照（卸载写盘路径的前提）。
    const auto snapshot = world.snapshotChunkItemEntities(target->x, target->z);
    require(!snapshot.hasUnsupported, snapshot.detail);
    require(snapshot.records.size() == expected.size(),
            "snapshot must serialize every generated mob");
  }

  // (b) WorldChunkManager::installLoaded 的生成路径 + 卸载/重载往返。
  {
    std::filesystem::path regionDir = scratch / "g05" / "region";
    std::filesystem::remove_all(scratch / "g05");
    std::filesystem::create_directories(regionDir);
    World world(kOverworldMinY, kOverworldMinY + kOverworldHeight);
    // Manager 的调度器用 `World::seed`：必须与 GridFixture 的 seed 一致，
    // 否则同一坐标的生成期刷怪结果不可比。
    world.setSeed(static_cast<std::uint64_t>(kSeed));
    LightWorkerOptions lightOptions;
    lightOptions.batchWindowMs = 0;
    world.enableLighting(lightOptions);
    GeneratorRig rig;
    rig.generator->setSpawnContext(SpawnContext{true, false, 63});
    auto generator = std::shared_ptr<ChunkGenerator>(rig.generator.release());
    WorldChunkManager manager(world, regionDir, 2, 10, {}, {}, generator);
    require(manager.asyncWorldGenLight(),
            "WorldChunkManager::asyncWorldGenLight must default to true");
    manager.setSaveOnlyOnUnload(true);

    // 选一个已知会产出生成期生物的区块（与 GridFixture 同一 seed/取点）。
    std::optional<ChunkTicketPos> spawnTarget;
    for (const auto &[pos, entities] : grid().perChunk) {
      for (const auto &e : entities) {
        if (isSupportedMobType(e.type)) {
          spawnTarget = pos;
          break;
        }
      }
      if (spawnTarget.has_value())
        break;
    }
    require(spawnTarget.has_value(), "grid must contain a chunk with spawns");
    const ChunkTicketPos target = *spawnTarget;
    manager.setForced(target, true);
    const auto pumpUntil = [&](const std::function<bool()> &predicate,
                               int timeoutMs) {
      const auto deadline = std::chrono::steady_clock::now() +
                            std::chrono::milliseconds(timeoutMs);
      for (;;) {
        manager.pump();
        world.drainLightPublications();
        if (predicate())
          return true;
        if (std::chrono::steady_clock::now() >= deadline)
          return false;
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
      }
    };
    require(pumpUntil([&] { return world.isChunkLoaded(target.x, target.z); },
                      120000),
            "manager installed the generated chunk");
    // 只统计**目标区块内**的 Mob：forced 票会让 ring 1/2 也达到 FULL 并被安装，
    // 那些邻居区块可能各有自己的生成期生物，不能计入本区块的往返断言。
    const auto mobsInChunk = [&](const ChunkTicketPos &chunk) {
      std::set<std::string> types;
      std::size_t count = 0;
      for (const auto &entity : world.entities) {
        if (dynamic_cast<Mob *>(entity.get()) == nullptr)
          continue;
        if ((static_cast<int>(std::floor(entity->position.x)) >> 4) != chunk.x ||
            (static_cast<int>(std::floor(entity->position.z)) >> 4) != chunk.z)
          continue;
        ++count;
        types.insert(entity->typeName());
      }
      return std::make_pair(count, types);
    };
    const auto [initialMobs, initialTypes] = mobsInChunk(target);
    require(initialMobs > 0,
            "generated chunk must carry initial mobs after installLoaded");

    // 卸载：撤票 -> 区块与实体写盘。
    manager.setForced(target, false);
    require(pumpUntil([&] { return !world.isChunkLoaded(target.x, target.z); },
                      120000),
            "generated chunk with mobs unloads and persists");
    const auto residencyDrained = [&] {
      const auto deadline =
          std::chrono::steady_clock::now() + std::chrono::seconds(60);
      for (;;) {
        manager.serverTick(true, true);
        manager.pump();
        world.drainLightPublications();
        if (manager.managedChunks().empty())
          return true;
        if (std::chrono::steady_clock::now() >= deadline)
          return false;
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
      }
    }();
    if (!residencyDrained) {
      std::cerr << "[G-05] managedChunks failed to drain; remaining="
                << manager.managedChunks().size() << std::endl;
      for (const auto &[mx, mz] : manager.managedChunks()) {
        const ChunkTicketPos mp{mx, mz};
        const auto mStatus = manager.managedStatus(mp);
        const auto lStatus = manager.lifecycleStatus(mp);
        std::cerr << "  pos=(" << mx << "," << mz << ")"
                  << " ticketLevel="
                  << manager.ticketSources().tickets().loadingGraph().levelAt(mp)
                  << " loaded=" << (world.isChunkLoaded(mx, mz) ? 1 : 0)
                  << " lifecycleState="
                  << (lStatus ? static_cast<int>(lStatus->state) : -1)
                  << " dirty=" << (lStatus ? lStatus->dirtyVersion : 0)
                  << " saved=" << (lStatus ? lStatus->savedDirtyVersion : 0)
                  << " blocker='" << (mStatus ? mStatus->blocker : std::string{})
                  << "' detail='" << (lStatus ? lStatus->detail : std::string{})
                  << "'" << std::endl;
      }
      for (const auto &f : manager.failedGenerationWrites()) {
        std::cerr << "  failedGenWrite pos=(" << f.position.x << ","
                  << f.position.z << ") ver=" << f.version
                  << " detail='" << f.detail << "'" << std::endl;
      }
    }
    require(residencyDrained,
            "mob chunk finished saving and left managed residency");

    // 重载：读盘 + 实体区恢复。
    manager.setForced(target, true);
    require(pumpUntil([&] { return world.isChunkLoaded(target.x, target.z); },
                      120000),
            "mob chunk reloaded from disk");
    const auto [reloadedMobs, reloadedTypes] = mobsInChunk(target);
    require(reloadedMobs == initialMobs,
            "reload must restore every generated mob, expected " +
                std::to_string(initialMobs) + " got " +
                std::to_string(reloadedMobs));
    require(reloadedTypes == initialTypes,
            "reload must restore the same mob types");
    std::cout << "[G-05] chunk (" << target.x << "," << target.z << ") restored "
              << reloadedMobs << " mobs after unload/reload" << std::endl;
  }
}

} // namespace

int main(int argc, char **argv) {
  try {
    require(argc >= 3,
            "usage: worldgen_spawn_stage_tests <assets/worldgen26_1> <scratch>");
    WorldgenRegistries registries =
        WorldgenRegistries::loadFromDirectory(argv[1]);
    gRegistries = &registries;
    const std::filesystem::path scratch = argv[2];
    std::filesystem::create_directories(scratch);
    testG01SwitchGate();
    testSkyColumnLightFallback();
    testG02CreatureSpawns();
    testG03Geometry();
    testG04ConcurrentScheduler();
    testG05Materialization(scratch);
    std::cout << "worldgen spawn stage tests passed" << std::endl;
    return 0;
  } catch (const std::exception &error) {
    std::cerr << "worldgen spawn stage test failure: " << error.what() << '\n';
    return 1;
  }
}
