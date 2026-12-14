#include "world/level/internal.hpp"
#include "tuff/world/entity/entity_section_manager.hpp"

#include "tuff/world/level/datapack_state.hpp"
#include "tuff/world/level/end_dragon_fight.hpp"
#include "tuff/world/level/raid.hpp"
#include "tuff/world/level/world_border.hpp"
#include "tuff/world/level/spawning/natural_spawner.hpp"
#include "tuff/world/levelgen/biome_source.hpp"
#include "tuff/world/levelgen/climate.hpp"
#include "tuff/world/levelgen/noise_router.hpp"
#include "tuff/world/scores/boss_bar.hpp"
#include "tuff/world/scores/scoreboard.hpp"
#include "tuff/commands/builtin_commands.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>

namespace tuff {
namespace {

float computeOverworldBaseSkyLightLevel(std::int64_t totalTicks) noexcept {
  // 26.1 Timelines.OVERWORLD_DAY (period = 24000):
  //   SKY_LIGHT_LEVEL base = 15.0F, FloatModifier.MULTIPLY keyframes:
  //     133 -> 1.0F, 11867 -> 1.0F, 13670 -> 0.26666668F, 22330 -> 0.26666668F
  constexpr std::int64_t kPeriod = 24000;
  constexpr float kNightMultiplier = 0.26666668f;
  std::int64_t t = totalTicks % kPeriod;
  if (t < 0)
    t += kPeriod;
  float mult = 1.0f;
  if (t >= 133 && t <= 11867) {
    mult = 1.0f;
  } else if (t > 11867 && t < 13670) {
    const float alpha =
        static_cast<float>(t - 11867) / static_cast<float>(13670 - 11867);
    mult = 1.0f + (kNightMultiplier - 1.0f) * alpha;
  } else if (t >= 13670 && t <= 22330) {
    mult = kNightMultiplier;
  } else {
    const std::int64_t elapsed =
        (t > 22330) ? (t - 22330) : (kPeriod - 22330 + t);
    const float alpha =
        static_cast<float>(elapsed) / static_cast<float>(kPeriod + 133 - 22330);
    mult = kNightMultiplier + (1.0f - kNightMultiplier) * alpha;
  }
  return 15.0f * mult;
}

int readNibbleLight(const CompactLightLayer &layer, Pos pos) {
  return static_cast<int>(layer.get(pos.x, pos.y, pos.z));
}

template <class ChunkPtr>
const PersistedLightSection *findPersistedLightSection(ChunkPtr chunk,
                                                       int sectionY,
                                                       int minSectionY) {
  const int syRel = sectionY - minSectionY;
  if (syRel >= 0 &&
      syRel < static_cast<int>(chunk->persistedLightSectionIndex.size())) {
    const int secIdx =
        chunk->persistedLightSectionIndex[static_cast<std::size_t>(syRel)];
    return secIdx >= 0
               ? &chunk->persistedLight
                      ->sections[static_cast<std::size_t>(secIdx)]
               : nullptr;
  }
  for (const PersistedLightSection &sec : chunk->persistedLight->sections) {
    if (sec.sectionY == sectionY)
      return &sec;
  }
  return nullptr;
}

template <class ChunkPtr>
int readPersistedBlockLight(ChunkPtr chunk, Pos pos, int sectionY,
                            int minSectionY, int maxSectionY) {
  if (sectionY < minSectionY - 1 || sectionY > maxSectionY)
    return 0;
  if (const PersistedLightSection *sec =
          findPersistedLightSection(chunk, sectionY, minSectionY))
    return readNibbleLight(sec->blockLight, pos);
  return 0;
}

template <class ChunkPtr>
int readPersistedSkyLight(ChunkPtr chunk, Pos pos, int sectionY,
                          int minSectionY, int maxSectionY) {
  if (sectionY > maxSectionY)
    return 15;
  const int minLightSectionY = minSectionY - 1;
  if (sectionY >= minLightSectionY) {
    if (const PersistedLightSection *sec =
            findPersistedLightSection(chunk, sectionY, minSectionY)) {
      if (sec->skyLight.has_value())
        return readNibbleLight(sec->skyLight, pos);
    }
  }
  // Matches 26.1 SkyLightSectionStorage.getLightValue
  // (SkyLightSectionStorage.java:24-48): below minLightSectionY or when the
  // bottom/top padding section has no stored sky layer, inherit upward from
  // the lowest stored section's y=0 plane (or 15 under an open sky).
  if (sectionY <= minLightSectionY || sectionY == maxSectionY) {
    const Pos flatPos{pos.x, 0, pos.z};
    for (int aboveY = std::max(sectionY + 1, minLightSectionY);
         aboveY <= maxSectionY; ++aboveY) {
      if (const PersistedLightSection *above =
              findPersistedLightSection(chunk, aboveY, minSectionY)) {
        if (above->skyLight.has_value())
          return readNibbleLight(above->skyLight, flatPos);
      }
    }
    return 15;
  }
  return 0;
}

template <class ChunkPtr>
std::optional<int> readWorldBrightness(const LightService *lightService,
                                       ChunkPtr chunk, Pos pos, int cx, int cz,
                                       int minY, int maxY, bool blockOnly,
                                       bool hasSkyLight, int skyDarkening = 0,
                                       bool allowMissingSky = false) {
  if (!chunk)
    return std::nullopt;
  const int darkening = std::max(0, skyDarkening);
  if (lightService) {
    const auto blockView =
        lightService->latestLayerChunk(LightLayer::Block, cx, cz);
    if (blockView) {
      // Matches LevelLightEngine.getRawBrightness (LevelLightEngine.java:148-165)
      // and SkyLightSectionStorage.getLightValue (SkyLightSectionStorage.java:24-48):
      // delegate directly to LightChunkSnapshot::lightValue so the light padding
      // sections below minY ([minY - 16, minY - 1]) and above maxY remain readable
      // with skylight inheritance, and when skylight is disabled return live block
      // light without waiting for a sky layer.
      const bool useSkyLight =
          !blockOnly && hasSkyLight && lightService->skyLightEnabled();
      if (!useSkyLight)
        return blockView->lightValue(LightLayer::Block, pos.x, pos.y, pos.z);
      const auto skyView =
          lightService->latestLayerChunk(LightLayer::Sky, cx, cz);
      if (skyView) {
        const int block =
            blockView->lightValue(LightLayer::Block, pos.x, pos.y, pos.z);
        const int sky =
            skyView->lightValue(LightLayer::Sky, pos.x, pos.y, pos.z);
        return std::max(block, std::max(0, sky - darkening));
      }
      if (allowMissingSky) {
        const int block =
            blockView->lightValue(LightLayer::Block, pos.x, pos.y, pos.z);
        int sky = 0;
        if (chunk->persistedLight && chunk->persistedLight->isLightOn) {
          const int sectionY = pos.y >> 4;
          const int minSectionY = minY >> 4;
          const int maxSectionY = (maxY + 15) >> 4;
          sky = readPersistedSkyLight(chunk, pos, sectionY, minSectionY,
                                      maxSectionY);
        }
        return std::max(block, std::max(0, sky - darkening));
      }
    }
  }
  if (chunk->persistedLight && chunk->persistedLight->isLightOn) {
    const bool useSkyLight = !blockOnly && hasSkyLight;
    const int sectionY = pos.y >> 4;
    const int minSectionY = minY >> 4;
    const int maxSectionY = (maxY + 15) >> 4;
    const bool inLightRange =
        sectionY >= minSectionY - 1 && sectionY <= maxSectionY;
    const PersistedLightSection *sec =
        inLightRange ? findPersistedLightSection(chunk, sectionY, minSectionY)
                     : nullptr;
    const int block = sec ? readNibbleLight(sec->blockLight, pos) : 0;
    if (!useSkyLight)
      return block;
    int sky = 0;
    if (sectionY > maxSectionY) {
      sky = 15;
    } else if (sec && sec->skyLight.has_value()) {
      sky = readNibbleLight(sec->skyLight, pos);
    } else if (sectionY <= minSectionY - 1 || sectionY == maxSectionY) {
      const int minLightSectionY = minSectionY - 1;
      const Pos flatPos{pos.x, 0, pos.z};
      sky = 15;
      for (int aboveY = std::max(sectionY + 1, minLightSectionY);
           aboveY <= maxSectionY; ++aboveY) {
        if (const PersistedLightSection *above =
                findPersistedLightSection(chunk, aboveY, minSectionY)) {
          if (above->skyLight.has_value()) {
            sky = readNibbleLight(above->skyLight, flatPos);
            break;
          }
        }
      }
    }
    return std::max(block, std::max(0, sky - darkening));
  }
  return std::nullopt;
}

// 单层（天空光 / 方块光）亮度读取，对应 `Level.getBrightness(LightLayer, BlockPos)`。
// 与 `readWorldBrightness` 共用同一套数据来源与缺省语义，但绝不合成另一层：
// 没有对应层数据时返回 `std::nullopt`，绝不返回 `max(block, sky)` 冒充。
template <class ChunkPtr>
std::optional<int> readWorldLayerBrightness(const LightService *lightService,
                                            ChunkPtr chunk, Pos pos, int cx,
                                            int cz, int minY, int maxY,
                                            LightLayer layer,
                                            bool hasSkyLight) {
  if (!chunk)
    return std::nullopt;
  if (lightService) {
    if (layer == LightLayer::Sky &&
        (!hasSkyLight || !lightService->skyLightEnabled())) {
      if (lightService->latestLayerChunk(LightLayer::Block, cx, cz))
        return 0;
    } else {
      const auto view = lightService->latestLayerChunk(layer, cx, cz);
      if (view)
        return view->lightValue(layer, pos.x, pos.y, pos.z);
    }
  }
  if (chunk->persistedLight && chunk->persistedLight->isLightOn) {
    if (layer == LightLayer::Sky && !hasSkyLight)
      return 0;
    const int sectionY = pos.y >> 4;
    const int minSectionY = minY >> 4;
    const int maxSectionY = (maxY + 15) >> 4;
    return layer == LightLayer::Sky
               ? readPersistedSkyLight(chunk, pos, sectionY, minSectionY,
                                       maxSectionY)
               : readPersistedBlockLight(chunk, pos, sectionY, minSectionY,
                                         maxSectionY);
  }
  return std::nullopt;
}

int spawnChunkCoordOf(double blockCoordinate) {
  return static_cast<int>(std::floor(blockCoordinate / 16.0));
}

// 对应 `ChunkMap.euclideanDistanceSquared`：区块中心取 `chunkX * 16 + 8`，
// 判定 `< 128 * 128 = 16384.0`（严格小于，127.9 纳入、128.1 排除）。
bool isWithinSpawnDistance(double playerX, double playerZ, int chunkX,
                           int chunkZ) {
  const double centerX = static_cast<double>(chunkX * 16 + 8);
  const double centerZ = static_cast<double>(chunkZ * 16 + 8);
  const double dx = centerX - playerX;
  const double dz = centerZ - playerZ;
  const double limit = static_cast<double>(World::kSpawnDistanceBlock) *
                       static_cast<double>(World::kSpawnDistanceBlock);
  return dx * dx + dz * dz < limit;
}

template <typename Visitor>
void visitSpawningChunks(const World &world, const PlayerSpatialGrid &playerGrid,
                         int kSpawnDistChunk, Visitor &&visit) {
  std::size_t playerCount = 0;
  playerGrid.forEachNonSpectatorPlayer([&](Entity &player) {
    ++playerCount;
    const double playerX = player.position.x;
    const double playerZ = player.position.z;
    const int playerChunkX = spawnChunkCoordOf(playerX);
    const int playerChunkZ = spawnChunkCoordOf(playerZ);
    for (int dx = -kSpawnDistChunk; dx <= kSpawnDistChunk; ++dx) {
      for (int dz = -kSpawnDistChunk; dz <= kSpawnDistChunk; ++dz) {
        const int chunkX = playerChunkX + dx;
        const int chunkZ = playerChunkZ + dz;
        const WorldChunk *chunk =
            world.chunkMap().findWorldChunk(chunkX, chunkZ);
        if (!chunk)
          continue;
        if (isWithinSpawnDistance(playerX, playerZ, chunkX, chunkZ))
          visit(chunkX, chunkZ, chunk);
      }
    }
  });
  (void)playerCount;
}
} // namespace

std::optional<int> World::rawBrightness(Pos pos) const {
  return rawBrightness(pos, 0);
}

std::optional<int> World::rawBrightness(Pos pos, int skyDarkening) const {
  const int cx = chunkIndex(pos.x);
  const int cz = chunkIndex(pos.z);
  return readWorldBrightness(lightService_.get(), chunkAtCached(cx, cz), pos,
                             cx, cz, minY_, maxY_, false,
                             dimension_.hasSkyLight, skyDarkening);
}

std::optional<int> World::blockBrightness(Pos pos) const {
  const int cx = chunkIndex(pos.x);
  const int cz = chunkIndex(pos.z);
  return readWorldBrightness(lightService_.get(), chunkAtCached(cx, cz), pos,
                             cx, cz, minY_, maxY_, true,
                             dimension_.hasSkyLight);
}

std::optional<int> World::skyBrightness(Pos pos) const {
  const int cx = chunkIndex(pos.x);
  const int cz = chunkIndex(pos.z);
  return readWorldLayerBrightness(lightService_.get(), chunkAtCached(cx, cz),
                                  pos, cx, cz, minY_, maxY_, LightLayer::Sky,
                                  dimension_.hasSkyLight);
}

int World::maxLocalRawBrightness(Pos pos, int skyDarkening) const {
  // 对应 `LevelReader.getMaxLocalRawBrightness` 的世界边界短路：
  // 水平坐标越界（`>= 30000000` 或 `< -30000000`）时原版直接返回 15。
  if (pos.x < -30000000 || pos.z < -30000000 || pos.x >= 30000000 ||
      pos.z >= 30000000)
    return 15;
  const int cx = chunkIndex(pos.x);
  const int cz = chunkIndex(pos.z);
  return readWorldBrightness(lightService_.get(), chunkAtCached(cx, cz), pos,
                             cx, cz, minY_, maxY_, false,
                             dimension_.hasSkyLight, skyDarkening,
                             /*allowMissingSky=*/true)
      .value_or(0);
}

std::vector<Entity *> World::players() const {
  std::vector<Entity *> out;
  out.reserve(playerGrid_.size());
  playerGrid_.forEachPlayer([&](Entity &player) { out.push_back(&player); });
  return out;
}

std::vector<Entity *> World::nonSpectatorPlayers() const {
  std::vector<Entity *> out;
  out.reserve(playerGrid_.nonSpectatorCount());
  playerGrid_.forEachNonSpectatorPlayer(
      [&](Entity &player) { out.push_back(&player); });
  return out;
}

Entity *World::getNearestPlayer(Vec3 pos, double maxDistance) const {
  return playerGrid_.nearestNonSpectatorPlayer(pos, maxDistance);
}

Entity *World::getNearestPlayer(const Entity &source,
                                double maxDistance) const {
  // 源码对照 `EntityGetter.java:75-105`：距离基准是实体坐标（脚部），谓词为
  // `EntitySelector.NO_SPECTATORS`（不排除创造模式，与 `filterOutCreative=false` 一致）。
  return playerGrid_.nearestNonSpectatorPlayer(source.position, maxDistance);
}

bool World::containsAnyLiquid(const Aabb &box) const {
  // 源码对照 `LevelReader.containsAnyLiquid`：`floor(min)` 到 `ceil(max)`（左闭右开），
  // 按区段分组并在 `!sec.hasFluid()` 时整段跳过；不把「无区块数据」当作液体。
  const int x0 = static_cast<int>(std::floor(box.minX));
  const int x1 = static_cast<int>(std::ceil(box.maxX));
  const int y0 = std::max(static_cast<int>(std::floor(box.minY)), minY_);
  const int y1 = std::min(static_cast<int>(std::ceil(box.maxY)), maxY_);
  const int z0 = static_cast<int>(std::floor(box.minZ));
  const int z1 = static_cast<int>(std::ceil(box.maxZ));
  if (x0 >= x1 || y0 >= y1 || z0 >= z1)
    return false;
  const int cx0 = chunkIndex(x0);
  const int cx1 = chunkIndex(x1 - 1);
  const int cz0 = chunkIndex(z0);
  const int cz1 = chunkIndex(z1 - 1);
  const int sy0 = sectionIndex(y0);
  const int sy1 = sectionIndex(y1 - 1);
  for (int cx = cx0; cx <= cx1; ++cx) {
    const int bx0 = std::max(x0, cx << 4);
    const int bx1 = std::min(x1, (cx << 4) + 16);
    for (int cz = cz0; cz <= cz1; ++cz) {
      const Chunk *chunk = chunkAtCached(cx, cz);
      if (!chunk)
        continue;
      const int bz0 = std::max(z0, cz << 4);
      const int bz1 = std::min(z1, (cz << 4) + 16);
      for (int sy = sy0; sy <= sy1; ++sy) {
        const Section &sec = chunk->sections[static_cast<std::size_t>(sy)];
        if (!sec.hasFluid())
          continue;
        const int secYMin = minY_ + (sy << 4);
        const int by0 = std::max(y0, secYMin);
        const int by1 = std::min(y1, secYMin + 16);
        for (int x = bx0; x < bx1; ++x) {
          const int lx = x & 15;
          for (int y = by0; y < by1; ++y) {
            const int lyBase = ((y & 15) << 8) | lx;
            for (int z = bz0; z < bz1; ++z) {
              if (blockStateHasFluid(sec.get(lyBase | ((z & 15) << 4))))
                return true;
            }
          }
        }
      }
    }
  }
  return false;
}

int World::spawnableChunkCount() const {
  std::vector<std::uint64_t> keys;
  return spawnableChunkCountInto(keys);
}

int World::spawnableChunkCountInto(std::vector<std::uint64_t> &keys) const {
  // 对应 DistanceManager.naturalSpawnChunkCounter：该 ChunkTracker 的源节点是
  // 「化整到区块坐标后存在玩家（含旁观者）的区块」，等级按切比雪夫距离 +1 传播，
  // 只有等级 <= 8 的节点保留在 chunks 中，因此计数就是 17x17 方块并集大小。
  // 这里用可复用键列表 + 排序去重替代每刻构造 std::set（S-0 遗留 TODO）。
  keys.clear();
  std::size_t playerCount = 0;
  playerGrid_.forEachPlayer([&](Entity &player) {
    ++playerCount;
    const int playerChunkX = spawnChunkCoordOf(player.position.x);
    const int playerChunkZ = spawnChunkCoordOf(player.position.z);
    keys.reserve(keys.size() +
                 static_cast<std::size_t>((2 * kSpawnDistanceChunk + 1) *
                                          (2 * kSpawnDistanceChunk + 1)));
    for (int dx = -kSpawnDistanceChunk; dx <= kSpawnDistanceChunk; ++dx)
      for (int dz = -kSpawnDistanceChunk; dz <= kSpawnDistanceChunk; ++dz) {
        const int chunkX = playerChunkX + dx;
        const int chunkZ = playerChunkZ + dz;
        keys.push_back(
            (static_cast<std::uint64_t>(static_cast<std::uint32_t>(chunkX))
             << 32) |
            static_cast<std::uint32_t>(chunkZ));
      }
  });
  if (playerCount == 0)
    return 0;
  std::sort(keys.begin(), keys.end());
  keys.erase(std::unique(keys.begin(), keys.end()), keys.end());
  return static_cast<int>(keys.size());
}

std::vector<std::pair<int, int>> World::collectSpawningChunks() const {
  std::vector<std::pair<int, int>> out;
  collectSpawningChunksInto(out);
  return out;
}

void World::collectSpawningChunksInto(
    std::vector<std::pair<int, int>> &out) const {
  // 对应 ChunkMap.collectSpawningChunks：候选区块集合来自 getSpawnCandidateChunks，
  // 先要求 holder 的 getTickingChunk() 非空，再过滤 anyPlayerCloseEnoughForSpawningInternal ——
  // 即存在 !isSpectator() 且 XZ 欧氏距离 < 128 的玩家。
  // 本层用 isChunkLoaded 表达“数据已驻留”，EntityTicking 门控由 S-4 的票据层
  // 在消费者侧施加（worldgen::canSpawnEntitiesInChunk 的 entityTickPositionReady）。
  out.clear();
  visitSpawningChunks(*this, playerGrid_, kSpawnDistanceChunk,
                      [&](int chunkX, int chunkZ, const WorldChunk *) {
                        out.emplace_back(chunkX, chunkZ);
                      });
  if (out.size() <= 1)
    return;
  // 原版此处不排序（随后用 level.random 洗牌）；排序只是为了去重并
  // 使单测的集合断言确定，洗牌后顺序仍由随机源决定。
  std::sort(out.begin(), out.end());
  out.erase(std::unique(out.begin(), out.end()), out.end());
}

void World::collectSpawningChunksInto(
    std::vector<worldgen::SpawningChunkCandidate> &out) const {
  out.clear();
  visitSpawningChunks(
      *this, playerGrid_, kSpawnDistanceChunk,
      [&](int chunkX, int chunkZ, const WorldChunk *chunk) {
        out.push_back(
            worldgen::SpawningChunkCandidate{chunkX, chunkZ, chunk});
      });
  if (out.size() <= 1)
    return;
  std::sort(out.begin(), out.end(),
            [](const worldgen::SpawningChunkCandidate &a,
               const worldgen::SpawningChunkCandidate &b) {
              return a.chunkX != b.chunkX ? a.chunkX < b.chunkX
                                          : a.chunkZ < b.chunkZ;
            });
  out.erase(std::unique(out.begin(), out.end(),
                        [](const worldgen::SpawningChunkCandidate &a,
                           const worldgen::SpawningChunkCandidate &b) {
                          return a.chunkX == b.chunkX && a.chunkZ == b.chunkZ;
                        }),
            out.end());
}

int World::getHeight(HeightmapType type, int blockX, int blockZ) const {
  if (blockX >= -30000000 && blockZ >= -30000000 && blockX < 30000000 &&
      blockZ < 30000000) {
    if (isChunkLoaded(chunkIndex(blockX), chunkIndex(blockZ)))
      return height(type, blockX, blockZ) + 1;
    return minY_;
  }
  return seaLevel + 1;
}

bool World::canSeeSky(Pos pos) const {
  if (const auto sky = skyBrightness(pos))
    return *sky >= 15;
  return dimension_.hasSkyLight &&
         getHeight(HeightmapType::MotionBlocking, pos.x, pos.z) <= pos.y;
}

std::string_view World::getNoiseBiome(int quartX, int quartY, int quartZ) const {
  const int chunkX = quartX >> 2;
  const int chunkZ = quartZ >> 2;
  const Chunk *chunk = chunkAtCached(chunkX, chunkZ);
  if (!chunk)
    return "minecraft:plains";
  const int minQuartY = minY_ >= 0 ? (minY_ / 4) : ((minY_ - 3) / 4);
  const int maxQuartY = (maxY_ >= 0 ? (maxY_ / 4) : ((maxY_ - 3) / 4)) - 1;
  const int clampedY = std::clamp(quartY, minQuartY, maxQuartY);
  const int secIdx = sectionIndex(clampedY * 4);
  if (secIdx < 0 || secIdx >= static_cast<int>(chunk->sections.size()))
    return "minecraft:plains";
  const BiomePalettedContainer &biomes =
      chunk->biomeSections[static_cast<std::size_t>(secIdx)];
  const int lqx = quartX & 3;
  const int lqy = clampedY & 3;
  const int lqz = quartZ & 3;
  const BiomeId bid =
      biomes.get(static_cast<std::size_t>((lqy * 4 + lqz) * 4 + lqx));
  return biomeName(bid);
}

std::string_view World::getBiome(Pos pos) const {
  // 对应 `Level.getBiome(BlockPos)` -> `BiomeManager.getBiome`：以 8 角点抖动距离最小者
  // 选取 `4x4x4` Quart 网格上的噪声群系，而不是直接取 `pos >> 2` 的那一格。
  // 抖动种子由世界种子的 SHA-256 前 8 字节派生（原版 BiomeManager.obfuscateSeed）。
  // 原版只在服务器启动时算一次（MinecraftServer.java:460），这里同样按种子缓存，
  // 不再每次查询重算 SHA-256。
  if (!biomeZoomSeedValid_ || biomeZoomSeedSource_ != seed) {
    biomeZoomSeed_ = worldgen::BiomeManager::obfuscateSeed(
        static_cast<std::int64_t>(seed));
    biomeZoomSeedSource_ = seed;
    biomeZoomSeedValid_ = true;
  }
  const worldgen::BiomeManager biomeManager(biomeZoomSeed_);
  return biomeManager.getBiome(
      pos.x, pos.y, pos.z, [this](int quartX, int quartY, int quartZ) {
        return getNoiseBiome(quartX, quartY, quartZ);
      });
}

void World::tickChunks() {
  // S-4：对应 ServerChunkCache.tickChunks 的 tickSpawningChunks，必须在
  // forEachBlockTickingChunk（随机刻）之前执行。因此它也在下面的
  // 提前返回之前：无随机刻区块（或 randomTickSpeed == 0）时仍然会刷怪。
  tickNaturalSpawning();
  const bool checkThunder = canHaveWeather() && isRaining() && isThundering() &&
                            playerGrid_.hasNonSpectatorPlayers();
  if (rules.randomTickSpeed > 0 || checkThunder) {
    const std::uint64_t worldIndexRev = chunkMap_->worldIndexRevision();
    if (cachedWorldIndexRevision_ != worldIndexRev) {
      loadedChunksSorted_.clear();
      loadedChunksSorted_.reserve(chunkMap_->worldIndex().size());
      for (const auto &[key, chunk] : chunkMap_->worldIndex()) {
        if (!chunk || !chunk->loaded)
          continue;
        const int cx = static_cast<int>(key >> 32);
        const int cz = static_cast<int>(static_cast<std::uint32_t>(key));
        loadedChunksSorted_.push_back(TickingChunkEntry{key, chunk, cx, cz});
      }
      if (loadedChunksSorted_.size() > 1) {
        std::sort(loadedChunksSorted_.begin(), loadedChunksSorted_.end(),
                  [](const TickingChunkEntry &a, const TickingChunkEntry &b) {
                    return a.key < b.key;
                  });
      }
      cachedWorldIndexRevision_ = worldIndexRev;
    }
    if (checkThunder) {
      randomTickChunkScratch_ = loadedChunksSorted_;
      for (const TickingChunkEntry &entry : randomTickChunkScratch_) {
        if (!entry.chunk || !entry.chunk->loaded)
          continue;
        const Pos chunkOrigin{entry.x * 16, minY_, entry.z * 16};
        if (observers_->randomTickPositionReady) {
          if (!observers_->randomTickPositionReady(chunkOrigin))
            continue;
        } else {
          if (observers_->blockTickPositionReady &&
              !observers_->blockTickPositionReady(chunkOrigin))
            continue;
          if (observers_->entityTickPositionReady &&
              !observers_->entityTickPositionReady(chunkOrigin))
            continue;
        }
        // Matches 26.1 ServerChunkCache.tickChunks -> ChunkMap.collectSpawningChunks
        // (ServerChunkCache.java:389-422, ChunkMap.java:931-1025): lightning only
        // rolls in chunks whose center (cx*16 + 8, cz*16 + 8) is within 128 horizontal
        // blocks (distSq < 16384.0) of at least one non-spectator player.
        const double chunkCenterX = static_cast<double>(entry.x * 16 + 8);
        const double chunkCenterZ = static_cast<double>(entry.z * 16 + 8);
        bool playerCloseEnough = false;
        playerGrid_.forEachNonSpectatorPlayerInBoxXZ(
            chunkCenterX - 128.0, chunkCenterX + 128.0, chunkCenterZ - 128.0,
            chunkCenterZ + 128.0, [&](Entity &player) -> bool {
              const double dx = chunkCenterX - player.position.x;
              const double dz = chunkCenterZ - player.position.z;
              if (dx * dx + dz * dz < 16384.0) {
                playerCloseEnough = true;
                return false;
              }
              return true;
            });
        if (!playerCloseEnough)
          continue;
        if (random.nextInt(100000) == 0) {
          tickThunderAtChunk(entry.x, entry.z);
        }
      }
    }
    if (rules.randomTickSpeed > 0 && !loadedChunksSorted_.empty()) {
      // 对应 `ServerChunkCache.tickChunks` ->
      // `chunkMap.forEachBlockTickingChunk(chunk -> level.tickChunk(chunk, tickSpeed))`
      // （`ChunkMap.java:945-955` 遍历 `distanceManager.forEachEntityTickingChunk`
      // 且要求 `holder.getTickingChunk() != null`）：
      // 逐区块依次执行降水（iceandsnow）与该区块的全部随机方块/流体刻（tickBlocks）。
      tickRandomTickingChunks();
    }
  }
  // S-5：customSpawners 位于随机刻（forEachBlockTickingChunk）之后，受 customSpawnersEnabled 门控。
  if (customSpawnersEnabled) {
    tickCustomSpawners(difficulty != Difficulty::Peaceful && rules.spawnMobs &&
                       rules.spawnMonsters);
  }
}

void World::syncSkyAndMoonFromTime(bool updateSky) noexcept {
  if (skyDarken != weather_.lastUpdatedSkyDarken)
    skyDarkenOverride_ = true;
  if (!skyDarkenOverride_ && !dimension_.hasFixedTime &&
      dimension_.hasSkyLight && !dimension_.defaultClock.empty() &&
      dimension_.defaultClock != "minecraft:the_end") {
    weather_.baseSkyLightLevel = computeOverworldBaseSkyLightLevel(dayTime());
  }
  if (updateSky)
    updateSkyBrightness();

  if (surfaceSlimeSpawnChance != lastAutoSurfaceSlimeChance_)
    surfaceSlimeChanceOverride_ = true;
  if (!surfaceSlimeChanceOverride_ && !dimension_.hasFixedTime &&
      dimension_.defaultClock == "minecraft:overworld") {
    surfaceSlimeSpawnChance = moonBrightness() * 0.5f;
    lastAutoSurfaceSlimeChance_ = surfaceSlimeSpawnChance;
  }
}

void World::tick(bool runsNormally) {
  const auto worldTickStart = std::chrono::steady_clock::now();
  struct TickLightGuard {
    World &world;
    bool prevRunsNormally;
    ~TickLightGuard() {
      world.inWorldTick_ = false;
      world.runsNormally_ = prevRunsNormally;
      world.flushPendingLightCells();
    }
  };
  inWorldTick_ = true;
  TickLightGuard tickLightGuard{*this, runsNormally_};
  runsNormally_ = runsNormally;
  if (worldBorder_ && observers_)
    worldBorder_->setObservers(observers_.get());
  if (scoreboard_ && observers_)
    scoreboard_->setObservers(observers_.get());
  if (observers_ && observers_->entityLeashObserver) {
    WorldObservers *obs = observers_.get();
    for (const auto &e : entities) {
      if (e && !e->isRemoved() && !e->onLeashChanged) {
        e->onLeashChanged = [obs](Entity &leashee, Entity *newHolder) {
          if (obs->entityLeashObserver)
            obs->entityLeashObserver(leashee.id, newHolder ? newHolder->id : 0);
        };
      }
    }
  }
  struct HandlingTickGuard {
    bool &flag;
    bool active = false;
    ~HandlingTickGuard() {
      if (active)
        flag = false;
    }
  } handlingTickGuard{handlingTick_, true};
  // 对应 `ServerLevel.tick`（`ServerLevel.java:347, 398`）：`handlingTick`
  // 必须在入口处（scheduledFunctions / weather / worldBorder 之前）置真，
  // 直到 `runEvents()` 之后再清零。
  handlingTick_ = true;
  if (!playerGrid_.empty())
    hadPlayersForEmptyTime_ = true;
  if (runsNormally)
    advanceWeatherCycle();
  syncSkyAndMoonFromTime(true);
  if (runsNormally) {
    // When owned by ServerWorldSet, ServerWorldSet::tick pre-publishes the
    // incremented gameTime to every dimension before draining scheduled
    // functions or ticking any dimension (matching Java DerivedLevelData).
    // Standalone World::tick still increments time_ directly.
    if (!externalGameTime_)
      ++time_;
    if (!clockTimeReader_ && dayTime_.has_value() && rules.advanceTime) {
      ++(*dayTime_);
      syncSkyAndMoonFromTime(true);
    } else if (!clockTimeReader_ && !dayTime_.has_value()) {
      syncSkyAndMoonFromTime(true);
    }
    if (worldBorder_)
      worldBorder_->tick();
    // 对应 ServerLevel.tickTime -> server.getScheduledEvents().tick(server, time)
    // （ServerLevel.java:465-473, TimerQueue.java:51-63）：
    // 按 (triggerTime, sequentialId) 逐条弹出到期事件并立即执行，允许回调内重入 /schedule。
    auto drainScheduledQueue = [&](std::vector<ScheduledFunction> &queue,
                                   bool *dirtyFlag) {
      while (!queue.empty()) {
        auto best = queue.end();
        for (auto it = queue.begin(); it != queue.end(); ++it) {
          if (it->triggerTime > time_)
            continue;
          if (best == queue.end() || it->triggerTime < best->triggerTime ||
              (it->triggerTime == best->triggerTime &&
               it->sequentialId < best->sequentialId)) {
            best = it;
          }
        }
        if (best == queue.end())
          break;
        ScheduledFunction entry = std::move(*best);
        queue.erase(best);
        if (dirtyFlag)
          *dirtyFlag = true;
        const std::string_view execId =
            !entry.callbackId.empty()
                ? std::string_view(entry.callbackId)
                : (entry.isTag && entry.id.starts_with('#')
                       ? std::string_view(entry.id).substr(1)
                       : std::string_view(entry.id));
        if (observers_ && observers_->functionExecutor) {
          observers_->functionExecutor(*this, execId, entry.isTag);
        } else {
          command::executeWorldFunction(*this, execId, entry.isTag);
        }
      }
    };
    if (sharedScheduledFunctions_ && ownsScheduledFunctionTick_) {
      drainScheduledQueue(sharedScheduledFunctions_->events,
                          &sharedScheduledFunctions_->dirty);
    }
    if (!scheduledFunctions.empty()) {
      drainScheduledQueue(scheduledFunctions, nullptr);
    }
    // ServerLevel.tick: blockTicks.tick(gameTime, 65536, this::tickBlock).
    // LevelTicks collects the due ticks first, then runs them; ticks scheduled
    // during execution stay pending for the next tick.
    auto tickReady = [this](Pos headPos) -> TickReadyStatus {
      if (!isChunkLoaded(headPos.x >> 4, headPos.z >> 4))
        return TickReadyStatus::NotLoaded;
      if (observers().blockTickPositionReady &&
          !observers().blockTickPositionReady(headPos))
        return TickReadyStatus::Deferred;
      return TickReadyStatus::Ready;
    };
    tickQueue_->tick(time_, 65536, tickReady,
                     [this](Pos pos, const Block *block) {
                       tickBlockAt(pos, block);
                     });
    // ServerLevel.tick: fluidTicks.tick(gameTime, 65536, this::tickFluid) runs
    // right after blockTicks and before ChunkSource.tick, with its own budget.
    fluidTickQueue_->tick(time_, 65536, tickReady,
                          [this](Pos pos, const Fluid *fluid) {
                            tickFluidAt(pos, fluid);
                          });
    if (raids_) {
      if (observers_ && observers_->bossBarObserver && raids_->nextId() > 1) {
        struct RaidBarSnap {
          int id = 0;
          bool active = false;
          float progress = 0.0f;
        };
        std::vector<RaidBarSnap> before;
        const int maxId = raids_->nextId();
        for (int rid = 1; rid < maxId; ++rid) {
          if (const Raid *r = raids_->get(rid)) {
            before.push_back(
                {rid, r->isActive() && !r->isStopped(), r->bossbarProgress()});
          }
        }
        raids_->tick(*this);
        auto makeRaidBar = [](int rid, float progress, bool visible) {
          CustomBossBar bar;
          bar.id = "raid:" + std::to_string(rid);
          bar.uuidWords = {0x52414944, 0, 0, rid};
          bar.name = nbt::Tag::makeCompound();
          bar.name.put("translate",
                       nbt::Tag::makeString("event.minecraft.raid"));
          bar.displayText = "Raid";
          bar.color = BossBarColor::Red;
          bar.overlay = BossBarOverlay::Notched10;
          bar.max = 10000;
          bar.value = static_cast<int>(
              std::lround(std::clamp(progress, 0.0f, 1.0f) * 10000.0f));
          bar.visible = visible;
          return bar;
        };
        const int maxAfterId = raids_->nextId();
        for (int rid = 1; rid < maxAfterId; ++rid) {
          const Raid *r = raids_->get(rid);
          const bool nowActive = r && r->isActive() && !r->isStopped();
          const float nowProg = r ? r->bossbarProgress() : 0.0f;
          bool wasActive = false;
          float prevProg = 0.0f;
          for (const auto &snap : before) {
            if (snap.id == rid) {
              wasActive = snap.active;
              prevProg = snap.progress;
              break;
            }
          }
          if (!wasActive && nowActive) {
            observers_->bossBarObserver(makeRaidBar(rid, nowProg, true), 0);
          } else if (wasActive && !nowActive) {
            observers_->bossBarObserver(makeRaidBar(rid, nowProg, false), 1);
          } else if (wasActive && nowActive &&
                     std::abs(nowProg - prevProg) > 1.0e-4f) {
            observers_->bossBarObserver(makeRaidBar(rid, nowProg, true), 2);
          }
        }
      } else {
        raids_->tick(*this);
      }
    }
    // ServerLevel.tick -> ServerChunkCache.tick -> ServerChunkCache.tickChunks:
    // random block/fluid ticks run after scheduled ticks and before broadcasting
    // dirty block updates.
    const auto rtStart = std::chrono::steady_clock::now();
    playerGrid_.refreshAll();
    tickChunks();
    const auto rtEnd = std::chrono::steady_clock::now();
    diagnostics().randomTickStats.lastTickNs = static_cast<std::uint64_t>(
        std::chrono::duration_cast<std::chrono::nanoseconds>(rtEnd - rtStart)
            .count());
  }
  // ServerChunkCache.tick broadcasts ChunkHolder's dirty block positions
  // even while frozen (`ServerChunkCache.java:353`), so player block edits and
  // tracking updates still replicate while the world tick rate is frozen.
  if (lightService_)
    lightService_->drainPublished();
  if (observers_->blockUpdatesBroadcastObserver)
    observers_->blockUpdatesBroadcastObserver();
  // ServerChunkCache.tick: ChunkMap.tick/ServerEntity.sendChanges follows
  // chunk broadcasts and precedes block events and this tick's entity motion.
  if (observers_->entityTrackingBroadcastObserver)
    observers_->entityTrackingBroadcastObserver();
  if (runsNormally)
    runEvents();
  handlingTick_ = false;
  handlingTickGuard.active = false;
  // ServerLevel.java:400-409: track emptyTime when empty-dimension pause is enabled,
  // players have joined, or chunk-manager ticket tracking is active.
  const bool trackEmptyTime =
      emptyTimePauseEnabled || hadPlayersForEmptyTime_ ||
      (observers_ && observers_->hasActiveTickets);
  if (trackEmptyTime) {
    const bool hasPlayers = !playerGrid_.empty();
    const bool hasActiveTickets =
        observers_ && observers_->hasActiveTickets &&
        observers_->hasActiveTickets();
    if (hasPlayers || hasActiveTickets)
      resetEmptyTime();
    if (runsNormally)
      ++emptyTime_;
  }
  const bool emptyPaused = trackEmptyTime && emptyTime_ >= 300;
  // ServerLevel.tick: dragonFight (runsNormally), entities (filtered by !isEntityFrozen when frozen),
  // then block entities (only when runsNormally), all gated by emptyTime < 300.
  playerGrid_.refreshAll();
  if (!emptyPaused) {
    if (runsNormally && dragonFight_)
      dragonFight_->tick(*this);
    // Matches 26.1 ServerLevel.tickNonPassenger / LivingEntity.baseTick:
    // world border movement blocking is enforced via WorldBorder collision shapes
    // during Entity::move (no post-tick pull-back clamp), and OutOfBorder damage is
    // applied exclusively to players inside LivingEntity::baseTick.
    tickEntities();
    if (runsNormally) {
      if (traceUpdates)
        log.push_back({"block_entities", {}, ""});
      auto &tickers = blockEntityTickers();
      mergePendingPistonTickers();
      mergePendingContainerTickers();
      if (!tickers.pendingGenericBlockEntityTickers_.empty()) {
        tickers.genericBlockEntityTickers.reserve(
            tickers.genericBlockEntityTickers.size() +
            tickers.pendingGenericBlockEntityTickers_.size());
        for (auto &entry : tickers.pendingGenericBlockEntityTickers_)
          tickers.genericBlockEntityTickers.push_back(std::move(entry));
        tickers.pendingGenericBlockEntityTickers_.clear();
      }
      if (!tickers.pendingUnifiedBlockEntityTickers.empty()) {
        tickers.unifiedBlockEntityTickers.reserve(
            tickers.unifiedBlockEntityTickers.size() +
            tickers.pendingUnifiedBlockEntityTickers.size());
        for (auto &entry : tickers.pendingUnifiedBlockEntityTickers)
          tickers.unifiedBlockEntityTickers.push_back(std::move(entry));
        tickers.pendingUnifiedBlockEntityTickers.clear();
      }
      {
        struct UnifiedPassGuard {
          BlockEntityTickManager &t;
          explicit UnifiedPassGuard(BlockEntityTickManager &mgr) : t(mgr) {
            t.tickingUnifiedBlockEntities = true;
            t.tickingPistonBlockEntities = true;
            t.tickingContainerBlockEntities = true;
            t.tickingGenericBlockEntities_ = true;
          }
          ~UnifiedPassGuard() {
            t.tickingUnifiedBlockEntities = false;
            t.tickingPistonBlockEntities = false;
            t.tickingContainerBlockEntities = false;
            t.tickingGenericBlockEntities_ = false;
          }
        } guard{tickers};

        const std::int64_t now = gameTime();
        const std::size_t count = tickers.unifiedBlockEntityTickers.size();
        for (std::size_t i = 0; i < count; ++i) {
          UnifiedBlockEntityTicker &entry =
              tickers.unifiedBlockEntityTickers[i];
          switch (entry.kind) {
          case BlockEntityTickerKind::Piston:
            if (entry.piston && !entry.piston->removed)
              pistonTickSingleSlot(*this, *entry.piston);
            break;
          case BlockEntityTickerKind::Container:
            if (entry.container && !entry.container->removed)
              tickSingleContainerSlot(*this, *entry.container, now);
            break;
          case BlockEntityTickerKind::Generic: {
            std::shared_ptr<BlockEntity> be = entry.generic.entity.lock();
            if (!be || be->removed || !entry.generic.tickServer) {
              entry.generic.entity.reset();
              break;
            }
            if (!isLoaded(entry.generic.pos))
              break;
            if (observers_->blockTickPositionReady &&
                !observers_->blockTickPositionReady(entry.generic.pos))
              break;
            entry.generic.tickServer(*this, entry.generic.pos,
                                     getBlock(entry.generic.pos), *be);
            if (be->removed)
              entry.generic.entity.reset();
            break;
          }
          }
        }
        if (observers_->blockEntityTicker)
          observers_->blockEntityTicker(*this);
      }
      // Sweep unified list first so raw PistonTickerSlot* / ContainerTickerSlot*
      // entries are dropped before sweepPistonTickers / sweepContainerTickers
      // free the underlying unique_ptr slots.
      {
        std::size_t kept = 0;
        for (std::size_t i = 0; i < tickers.unifiedBlockEntityTickers.size();
             ++i) {
          const auto &entry = tickers.unifiedBlockEntityTickers[i];
          bool dead = false;
          switch (entry.kind) {
          case BlockEntityTickerKind::Piston:
            dead = !entry.piston || entry.piston->removed;
            break;
          case BlockEntityTickerKind::Container:
            dead = !entry.container || entry.container->removed;
            break;
          case BlockEntityTickerKind::Generic: {
            auto be = entry.generic.entity.lock();
            dead = !be || be->removed || !entry.generic.tickServer;
            break;
          }
          }
          if (dead)
            continue;
          if (kept != i)
            tickers.unifiedBlockEntityTickers[kept] =
                std::move(tickers.unifiedBlockEntityTickers[i]);
          ++kept;
        }
        tickers.unifiedBlockEntityTickers.resize(kept);
      }
      sweepPistonTickers();
      sweepContainerTickers();
      {
        std::size_t kept = 0;
        for (std::size_t i = 0; i < tickers.genericBlockEntityTickers.size();
             ++i) {
          auto be = tickers.genericBlockEntityTickers[i].entity.lock();
          if (!be || be->removed ||
              !tickers.genericBlockEntityTickers[i].tickServer)
            continue;
          if (kept != i)
            tickers.genericBlockEntityTickers[kept] =
                std::move(tickers.genericBlockEntityTickers[i]);
          ++kept;
        }
        tickers.genericBlockEntityTickers.resize(kept);
      }
    }
  }
  if (runsNormally && cleanup_ && cleanup_->autoAdvance && cleanup_->manager) {
    const double elapsedMs =
        std::chrono::duration<double, std::milli>(
            std::chrono::steady_clock::now() - worldTickStart)
            .count();
    cleanup_->manager->advanceTick(elapsedMs);
  }
}

WorldBorder &World::worldBorder() noexcept {
  if (worldBorder_ && observers_)
    worldBorder_->setObservers(observers_.get());
  return *worldBorder_;
}
const WorldBorder &World::worldBorder() const noexcept { return *worldBorder_; }
DataPackState &World::dataPacks() noexcept { return *dataPacks_; }
const DataPackState &World::dataPacks() const noexcept { return *dataPacks_; }
TriggerStore &World::triggers() noexcept { return *triggers_; }
const TriggerStore &World::triggers() const noexcept { return *triggers_; }

} // namespace tuff
