#ifdef TUFF_PLUGIN_LOADER
#include "mods/plugin_loader/bridge/action.hpp"
#endif
#include "tuff/world/level/spawning/natural_spawner.hpp"
#include "tuff/world/level/world_diagnostics.hpp"
#include "tuff/world/level/world_observers.hpp"

#include "tuff/core/tag_registry.hpp"
#include "tuff/world/chunk/local_section_cache.hpp"
#include "tuff/world/level/world.hpp"
#include "tuff/world/level/world_border.hpp"
#include "tuff/world/entity/entity_base.hpp"
#include "tuff/world/entity/living_entity.hpp"
#include "tuff/world/light/service.hpp"
#include "tuff/world/entity/mob_base.hpp"
#include "tuff/world/entity/entity_codec.hpp"
#include "tuff/world/levelgen/world_gen_region.hpp"
#include "tuff/world/level/spawning/mobs_at.hpp"
#include "tuff/world/levelgen/random_source.hpp"
#include "tuff/world/level/spawning/spawn_placement.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <iostream>
#include <limits>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace tuff::spawning_detail {
int nextIntForSpawn(Random &random, int bound);
} // namespace tuff::spawning_detail

namespace tuff::worldgen {
namespace {

// S-3 诊断：缺少本区块光照数据的 SPAWN 次数（跨线程原子计数）。
std::atomic<std::uint64_t> gSpawnWithoutLight{0};
std::atomic<bool> gSpawnWithoutLightLogged{false};

bool checkSpawnObstructionInRegion(const WorldGenRegion &region,
                                   const Mob &mob) {
  if (region.containsAnyLiquid(mob.boundingBox())) {
    return false;
  }
  if (mob.typeName() == "minecraft:ocelot") {
    const Pos pos = mob.blockPosition();
    const BlockState below = region.getBlock(pos.relative(Direction::Down));
    return pos.y >= region.seaLevel() &&
           (below.is(Blocks::GRASS_BLOCK) ||
            region.hasTag(below, BlockTag::Leaves));
  }
  return true;
}

// 26.1 `Mth.clamp((double)x, (double)xo + width, xo + 16.0 - width)`。
// 之所以用 double：原版这里的边界是 `xo + width`（double 提升），夹紧后的 `fx/fz`
// 因此严格落在中心区块 `[xo + w, xo + 16 - w]` 内，保证不跨块写邻居。
double clampSpawnCoordinate(int value, int origin, double width) {
  return std::clamp(static_cast<double>(value),
                    static_cast<double>(origin) + width,
                    static_cast<double>(origin) + 16.0 - width);
}

int floorToBlock(double value) {
  return static_cast<int>(std::floor(value));
}

int spawnPackSizeSpan(const MobSpawnerData &data) {
  const std::int64_t span = static_cast<std::int64_t>(data.maxCount) -
                            static_cast<std::int64_t>(data.minCount) + 1;
  // Java's SpawnerData codec requires a positive minimum.
  if (data.minCount <= 0 || span <= 0)
    return 0;
  return static_cast<int>(span);
}

// 生成 worker 上的诊断输出：实体层/生成层没有日志框架，又不能把失败静默吞掉。
// 逐进程最多打印 8 行，避免刷屏，但绝不伪装成成功。
void logGenerationSpawnIssue(const std::string &message) {
  static std::atomic<int> remaining{8};
  if (remaining.fetch_sub(1, std::memory_order_relaxed) > 0)
    std::cerr << "tuff: chunk-generation spawn: " << message << '\n';
}

// 对应 `Entity.snapTo(x, y, z, yRot, xRot)`：写入位置与朝向，并把旧值对齐
//（`setYRot`/`setXRot` 会同步 `yRotO`/`xRotO`），头部朝向与躯干一致。
// 运行期 `Entity` 的 `setPos` 同时刷新包围盒与区段索引，因此在 worker 上安全
//（实体尚未注册进任何世界容器）。
void snapMobTo(Mob &mob, double x, double y, double z, float yaw) {
  mob.setPos(x, y, z);
  mob.yaw = yaw;
  mob.pitch = 0.0f;
  mob.oldYaw = yaw;
  mob.oldPitch = 0.0f;
  mob.setYHeadRot(yaw);
}

// 对应 `LevelReader.getLightLevelDependentMagicValue`（`LevelReader.java:114-119`）：
//   v = maxLocalRawBrightness(pos) / 15
//   curvedV = v / (4 - 3v)
//   Mth.lerp(ambientLight, curvedV, 1.0F) == curvedV（t = 1）
// 生成期 `WorldGenRegion.getSkyDarken()` 在原版恒为 0，因此这里不额外传暗化量。
float lightLevelDependentMagicValue(const WorldGenRegion &region, Pos pos) {
  const float value =
      static_cast<float>(region.maxLocalRawBrightness(pos)) / 15.0f;
  return value / (4.0f - 3.0f * value);
}

// 对应 `PathfinderMob.checkSpawnRules(level, reason)` =
// `getWalkTargetValue(blockPosition(), level) >= 0.0F`，而 26.1 CREATURE 表里的
// 全部品种都是 `Animal`，其 `getWalkTargetValue` 为
//   `below.is(GRASS_BLOCK) ? 10.0F : getPathfindingCostFromLightLevels(pos)`
//（`Animal.java:94-96`、`LevelReader.java:110-119`）。
//
// 已知边界：S-1 的 `Mob::checkSpawnRules` 仍是原版基类默认的恒 true（`Mob.java:795`），
// 运行期消费者还没有 `PathfinderMob` 层；这里在生成期先按源码实现，TODO(S-4) 把同一
// 判定搬到 `Mob` 的逐品种覆写上，避免两套语义长期分叉。
bool pathfinderCheckSpawnRulesInRegion(const WorldGenRegion &region, Pos pos) {
  const BlockState below = region.getBlock(Pos{pos.x, pos.y - 1, pos.z});
  if (below.is(Blocks::GRASS_BLOCK))
    return true;
  return lightLevelDependentMagicValue(region, pos) - 0.5f >= 0.0f;
}

} // namespace

void noteChunkGenerationSpawnLightAvailability(bool available) {
  if (available)
    return;
  gSpawnWithoutLight.fetch_add(1, std::memory_order_relaxed);
  (void)gSpawnWithoutLightLogged;
}

std::uint64_t chunkGenerationSpawnWithoutLightCount() noexcept {
  return gSpawnWithoutLight.load(std::memory_order_relaxed);
}

void resetChunkGenerationSpawnDiagnosticsForTest() noexcept {
  gSpawnWithoutLight.store(0, std::memory_order_relaxed);
  gSpawnWithoutLightLogged.store(false, std::memory_order_relaxed);
}

Aabb spawnAabb(const EntityType &type, double x, double y, double z) {
  const float scale = spawnDimensionsScale(type);
  const double halfWidth =
      static_cast<double>(scale) * static_cast<double>(type.width) / 2.0;
  const double height = static_cast<double>(scale) *
                        static_cast<double>(type.height);
  return Aabb{x - halfWidth, y, z - halfWidth, x + halfWidth, y + height,
              z + halfWidth};
}

float spawnDimensionsScale(const EntityType &type) {
  // 单一事实源：读取 `MobTypeSpec::spawnDimensionsScale`（26.1 仅 Slime 与 MagmaCube 为 4.0F，其余为 1.0F）。
  const MobTypeSpec *spec = findMobTypeSpec(type.name);
  return spec ? spec->spawnDimensionsScale : 1.0f;
}

Pos getTopNonCollidingPos(const WorldGenRegion &region, const EntityType &type,
                          int x, int z) {
  return region.getTopNonCollidingPos(type, x, z);
}

std::size_t spawnMobsForChunkGeneration(
    WorldGenRegion &region, const WorldgenRegistries *registries,
    const BiomeSpawnSettings &settings, ChunkTicketPos chunkPos,
    RandomSource &random, bool spawnMobs) {
  return spawnMobsForChunkGeneration(region, registries, settings, chunkPos,
                                    random, spawnMobs, {});
}

std::size_t spawnMobsForChunkGeneration(
    WorldGenRegion &region, const WorldgenRegistries *registries,
    const BiomeSpawnSettings &settings, ChunkTicketPos chunkPos,
    RandomSource &random, bool spawnMobs, const WorldGenRegionBorder &border) {
  // 源码对照 `NaturalSpawner.java:369-449`。
  const std::vector<MobSpawnerData> &entries =
      settings.spawns(MobCategory::Creature);
  // `WeightedList` 的「总权重为 0 即空表」语义由 S-2 的 `WeightedSpawnList` 提供；
  // 这里按值拷一份小表以便复用同一抽样实现（CREATURE 条目通常个位数）。
  const WeightedSpawnList mobs(entries);
  if (mobs.isEmpty() || !spawnMobs)
    return 0;

  const int xo = chunkPos.x * 16;
  const int zo = chunkPos.z * 16;
  const auto center = region.centerPos();
  const auto worldFactory = XoroshiroRandomSource(region.seed()).forkPositional();
  const auto regionFactory =
      worldFactory.fromHashOf("minecraft:worldgen_region_random")
          .forkPositional();
  auto regionRandom = regionFactory.at(center.x * 16, 0, center.z * 16);
  // Mob::finalizeSpawn currently takes the legacy Random type.
  auto finalizationSeed = regionRandom;
  Random finalizationRandom(finalizationSeed.nextLong());
  std::size_t spawned = 0;

  while (random.nextFloat() < settings.creatureSpawnProbability) {
    const std::optional<MobSpawnerData> next = mobs.getRandom(random);
    if (!next.has_value())
      continue; // 原版 `getRandom` 为空 -> 回到 while 条件
    const MobSpawnerData &data = *next;
    const EntityType *type = entityType(data.entityType);
    if (type == nullptr || !isSupportedMobType(type->name)) {
      // 26.1 自带资产里的刷怪类型必然已注册且可创建；走到这里意味着数据包越界。
      // 显式记录并跳过，绝不生成占位实体或静默成功。
      logGenerationSpawnIssue("skipping unsupported spawner type " +
                              data.entityType);
      continue;
    }

    const int span = spawnPackSizeSpan(data);
    if (span == 0)
      continue;
    const int count = data.minCount + random.nextInt(span);
    int x = xo + random.nextInt(16);
    int z = zo + random.nextInt(16);
    const int startX = x;
    const int startZ = z;

    // 对应 NaturalSpawner.spawnMobsForChunkGeneration 的 groupSpawnData = null。
    SpawnGroupData groupData;
    for (int index = 0; index < count; ++index) {
      bool success = false;
      for (int attempt = 0; !success && attempt < 4; ++attempt) {
        const Pos pos = region.getTopNonCollidingPos(*type, x, z);
        if (type->canSummon &&
            isSpawnPositionOkInRegion(region, pos, *type, border)) {
          const float width = type->width;
          const double fx = clampSpawnCoordinate(x, xo, width);
          const double fz = clampSpawnCoordinate(z, zo, width);
          const Aabb spawnBox = spawnAabb(*type, fx, pos.y, fz);
          const Pos anchor{floorToBlock(fx), pos.y, floorToBlock(fz)};
          // 注意控制流：Java 在这里 `continue`，会**跳过**循环体末尾的漂移代码
          //（下一次尝试仍从同一列开始）。C++ 的 `continue` 同样跳到 for 的 update
          // 表达式，因此这段是逐字对照。
          if (!region.noCollision(spawnBox) ||
              !spawnCheckSpawnRulesInRegion(
                  *type, region, registries,
                  EntitySpawnReason::ChunkGeneration, anchor, regionRandom)) {
            continue;
          }

          std::shared_ptr<Mob> mob =
              createMob(std::string_view(type->name));
          if (!mob)
            continue; // createMob 已向 stderr 记录拒绝原因

          snapMobTo(*mob, fx, static_cast<double>(pos.y), fz,
                    random.nextFloat() * 360.0f);
          // 26.1：`mob.checkSpawnRules(level, CHUNK_GENERATION) &&
          // mob.checkSpawnObstruction(level)`。
          if (pathfinderCheckSpawnRulesInRegion(region, anchor) &&
              checkSpawnObstructionInRegion(region, *mob)) {
            // TODO: WorldGenRegion 尚无 World difficulty / dayTime / moonBrightness
            // 快照（chunk_generator.hpp 超出当前修改范围）；暂以 Normal 初始难度
            // 计算 DifficultyInstance 局域乘数，不再硬编码 1.0f。
            const float specialMultiplier =
                DifficultyInstance::create(Difficulty::Normal, 0, 0, 0.0f)
                    .getSpecialMultiplier();
            groupData = mob->finalizeSpawn(
                finalizationRandom, specialMultiplier, groupData,
                EntitySpawnReason::ChunkGeneration);
            // 生成期实体必须先有可持久化 UUID：主线程安装时 `addEntity` 只对
            // 全零 UUID 重新分配，而 `decodeEntityNbt` 会保留标签里的值。
            mob->uuid = generateEntityUuid();
            std::string error;
            nbt::Tag tag = entity_codec::encodeEntityNbt(*mob, error);
            if (!tag.isCompound()) {
              logGenerationSpawnIssue("cannot encode " + type->name +
                                      ": " + error);
            } else if (!region.addFreshEntity(std::move(tag), &error)) {
              logGenerationSpawnIssue("rejected " + type->name + ": " + error);
            } else {
              ++spawned;
              success = true;
            }
          }
        }

        // 对应源码：`x += random.nextInt(5) - random.nextInt(5);` 后接一个
        // 「越界就从起点重新抖动 z、并重抖 x」的 for 循环（update 表达式重抖 z）。
        x += random.nextInt(5) - random.nextInt(5);
        for (z += random.nextInt(5) - random.nextInt(5);
             x < xo || x >= xo + 16 || z < zo || z >= zo + 16;
             z = startZ + random.nextInt(5) - random.nextInt(5)) {
          x = startX + random.nextInt(5) - random.nextInt(5);
        }
      }
    }
  }
  return spawned;
}


// ===========================================================================
// S-4：运行期自然刷怪（World 版）
// ===========================================================================
namespace {

// 对应 Entity.blockPosition()：脚部坐标向下取整。
Pos blockPositionOf(const Entity &entity) {
  return Pos{static_cast<int>(std::floor(entity.position.x)),
             static_cast<int>(std::floor(entity.position.y)),
             static_cast<int>(std::floor(entity.position.z))};
}

// 对应 NaturalSpawner.getRoughBiome(pos, chunk)：
//   chunk.getNoiseBiome(QuartPos.fromBlock(x), QuartPos.fromBlock(y), QuartPos.fromBlock(z))
// ChunkAccess.getNoiseBiome 只按 Y 取区段、按 (quart & 3) 取区段内局部坐标，
// 与 chunk 的 x/z 原点无关；因此这里把目标区块自身的 quart 原点加回局部坐标，
// 用 World::getNoiseBiome（Quart 直查）复现同一取点。绝不能换成 getBiome(Pos)
//（那是 BiomeManager 的 3D 抖动，结果可以不同）。
std::string_view roughBiomeAt(World &world, Pos pos, int chunkX, int chunkZ) {
  const int quartY = pos.y >> 2; // QuartPos.fromBlock：负数向下取整
  const int localQuartX = (pos.x >> 2) & 3;
  const int localQuartZ = (pos.z >> 2) & 3;
  return world.getNoiseBiome(chunkX * 4 + localQuartX, quartY,
                             chunkZ * 4 + localQuartZ);
}

// 对应 MobSpawnSettings.getMobSpawnCost(type)：群系未配置势能预算时返回 nullptr。
const MobSpawnCost *spawnCostAt(World &world,
                                const WorldgenRegistries &registries, Pos pos,
                                int chunkX, int chunkZ,
                                std::string_view entityType) {
  const BiomeSpawnSettings *settings =
      registries.findBiomeSpawnSettings(roughBiomeAt(world, pos, chunkX, chunkZ));
  return settings ? settings->spawnCost(entityType) : nullptr;
}

// 对应 ChunkMap.playerIsCloseEnoughForSpawning：非旁观者、区块中心 XZ 欧氏
// 距离平方 < 16384.0（严格小于；127.9 纳入、128.1 排除）。
bool playerCloseEnoughForSpawning(const Entity &player, int chunkX,
                                  int chunkZ) {
  const auto *living = static_cast<const LivingEntity *>(&player);
  if (living->isSpectator())
    return false;
  const double centerX = static_cast<double>(chunkX * 16 + 8);
  const double centerZ = static_cast<double>(chunkZ * 16 + 8);
  const double dx = centerX - player.position.x;
  const double dz = centerZ - player.position.z;
  return dx * dx + dz * dz < 16384.0;
}

// 对应 Level.getNearestPlayer(x, y, z, -1.0, false)：最近的非旁观者玩家。
Entity *nearestPlayerAt(World &world, double x, double y, double z) {
  return world.getNearestPlayer(Vec3{x, y, z}, -1.0);
}

// 对应 NaturalSpawner.getRandomSpawnMobAt：
// WATER_AMBIENT 在 reduced_water_ambient_spawns 标签群系有 0.98 拒刷。
std::optional<MobSpawnerData>
getRandomSpawnMobAt(World &world, const WorldgenRegistries &registries,
                    MobCategory category, Pos pos,
                    const LocalSectionCache<3, 2, 3> *cache) {
  std::string_view biome;
  if (category == MobCategory::WaterAmbient) {
    biome = world.getBiome(pos);
    if (registries.biomeMatches(biome,
                                "#minecraft:reduced_water_ambient_spawns") &&
        world.random.nextFloat() < 0.98f)
      return std::nullopt;
  }
  return weightedSpawnListGetRandom(
      mobsAtEntries(world, registries, category, pos, biome, cache),
      world.random);
}

// 对应 NaturalSpawner.canSpawnMobAt：结构/群系表必须仍包含被抽中的条目。
bool canSpawnMobAt(World &world, const WorldgenRegistries &registries,
                   MobCategory category, const MobSpawnerData &spawnerData,
                   Pos pos, const LocalSectionCache<3, 2, 3> *cache) {
  return weightedSpawnListContains(
      mobsAtEntries(world, registries, category, pos, {}, cache), spawnerData);
}

bool noCollisionWithCache(World &world, const LocalSectionCache<3, 2, 3> &cache,
                          const Aabb &box) {
  constexpr double kEps = 1.0e-7;
  const int x0 = static_cast<int>(std::floor(box.minX - kEps)) - 1;
  const int y0 = static_cast<int>(std::floor(box.minY - kEps)) - 1;
  const int z0 = static_cast<int>(std::floor(box.minZ - kEps)) - 1;
  const int x1 = static_cast<int>(std::floor(box.maxX + kEps)) + 1;
  const int y1 = static_cast<int>(std::floor(box.maxY + kEps)) + 1;
  const int z1 = static_cast<int>(std::floor(box.maxZ + kEps)) + 1;
  const int yClamped0 = std::max(y0, world.minY());
  const int yClamped1 = std::min(y1, world.maxY() - 1);
  if (yClamped0 > yClamped1)
    return !world.hasEntityCollision(nullptr, box);
  if (cache.isAllAirInBox(x0, yClamped0, z0, x1, yClamped1, z1))
    return !world.hasEntityCollision(nullptr, box);
  return world.noCollision(box);
}

inline BlockState readBlockCenterOrWorld(const World &world,
                                         const WorldChunk *centerChunk,
                                         int chunkX, int chunkZ,
                                         const LocalSectionCache<3, 2, 3> *cache,
                                         Pos pos) noexcept {
  if (pos.y < world.minY() || pos.y >= world.maxY())
    return BlockState::fromId(0);
  if (cache != nullptr)
    return cache->getBlock(pos.x, pos.y, pos.z);
  if (centerChunk != nullptr && (pos.x >> 4) == chunkX &&
      (pos.z >> 4) == chunkZ) {
    const int sy = (pos.y - world.minY()) >> 4;
    if (sy >= 0 && sy < static_cast<int>(centerChunk->sections.size())) {
      const BlockSection &sec =
          centerChunk->sections[static_cast<std::size_t>(sy)];
      if (sec.hasOnlyAir())
        return BlockState::fromId(0);
      const int cell =
          ((pos.y & 15) << 8) | ((pos.z & 15) << 4) | (pos.x & 15);
      return BlockState::fromId(sec.get(cell));
    }
    return BlockState::fromId(0);
  }
  return world.getBlock(pos);
}

// 对应 NaturalSpawner.isValidSpawnPostitionForType（源码拼写如此）。
template <class EnsureCacheFn>
bool isValidSpawnPositionForType(World &world,
                                 const WorldgenRegistries &registries,
                                 MobCategory category,
                                 const MobSpawnerData &currentSpawnData,
                                 const EntityType &type, int chunkX, int chunkZ,
                                 const WorldChunk *centerChunk, Pos pos,
                                 double nearestPlayerDistanceSqr,
                                 const LocalSectionCache<3, 2, 3> *existingCache,
                                 EnsureCacheFn &&ensureCache,
                                 bool skipCanSpawnMobAt) {
  if (type.category == MobCategory::Misc)
    return false;
  const MobCategorySettings &settings = mobCategorySettings(type.category);
  const double despawnDistance = static_cast<double>(settings.despawnDistance);
  if (!type.canSpawnFarFromPlayer &&
      nearestPlayerDistanceSqr > despawnDistance * despawnDistance)
    return false;
  if (!type.canSummon ||
      (!skipCanSpawnMobAt &&
       !canSpawnMobAt(world, registries, category, currentSpawnData, pos,
                      existingCache)))
    return false;
  // 快速单格前置过滤：水生/岩浆生物在干空气/非目标流体格上 95%+ 直接淘汰，
  // 避免为此构造 3x2x3 的 9 区块 LocalSectionCache。
  const SpawnPlacementType placement =
      SpawnPlacements::instance().placementType(type);
  if (placement == SpawnPlacementType::InWater) {
    const BlockState here =
        readBlockCenterOrWorld(world, centerChunk, chunkX, chunkZ, existingCache, pos);
    if (!fluidHasTag(fluidStateOf(here).getType(), FluidTag::Water))
      return false;
  } else if (placement == SpawnPlacementType::InLava) {
    const BlockState here =
        readBlockCenterOrWorld(world, centerChunk, chunkX, chunkZ, existingCache, pos);
    if (!fluidHasTag(fluidStateOf(here).getType(), FluidTag::Lava))
      return false;
  } else if (placement == SpawnPlacementType::OnGround) {
    const BlockState below = readBlockCenterOrWorld(
        world, centerChunk, chunkX, chunkZ, existingCache,
        Pos{pos.x, pos.y - 1, pos.z});
    if (below.isAir())
      return false;
  }
  const LocalSectionCache<3, 2, 3> *cache =
      existingCache ? existingCache : ensureCache();
  if (!isSpawnPositionOk(world, pos, type, cache))
    return false;
  if (!spawnCheckSpawnRules(type, world, &registries,
                            EntitySpawnReason::Natural, pos, world.random,
                            cache))
    return false;
  const Aabb box =
      spawnAabb(type, pos.x + 0.5, static_cast<double>(pos.y), pos.z + 0.5);
  return cache ? noCollisionWithCache(world, *cache, box)
               : world.noCollision(box);
}

// 对应 NaturalSpawner.isValidPositionForMob。
bool isValidPositionForMob(World &world, Mob &mob,
                           double nearestPlayerDistanceSqr) {
  const MobCategorySettings &settings = mobCategorySettings(mob.type().category);
  const double despawnDistance = static_cast<double>(settings.despawnDistance);
  if (nearestPlayerDistanceSqr > despawnDistance * despawnDistance &&
      mob.removeWhenFarAway(nearestPlayerDistanceSqr))
    return false;
  return mob.checkSpawnRules(world, EntitySpawnReason::Natural) &&
         mob.checkSpawnObstruction(world);
}

} // namespace

void PotentialCalculator::addCharge(Pos pos, double charge) {
  if (charge != 0.0)
    charges_.push_back(PointCharge{pos, charge});
}

double PotentialCalculator::PointCharge::potentialChange(Pos other) const {
  // 对应 PotentialCalculator.PointCharge.getPotentialChange：
  // BlockPos.distSqr 是整数坐标差平方和；同点返回 +INF（与源码一致）。
  const double dx = static_cast<double>(pos.x) - static_cast<double>(other.x);
  const double dy = static_cast<double>(pos.y) - static_cast<double>(other.y);
  const double dz = static_cast<double>(pos.z) - static_cast<double>(other.z);
  const double distSqr = dx * dx + dy * dy + dz * dz;
  if (distSqr == 0.0)
    return std::numeric_limits<double>::infinity();
  return charge / std::sqrt(distSqr);
}

double PotentialCalculator::getPotentialEnergyChange(Pos pos,
                                                     double charge) const {
  if (charge == 0.0)
    return 0.0;
  double potentialChange = 0.0;
  for (const PointCharge &point : charges_)
    potentialChange += point.potentialChange(pos);
  return potentialChange * charge;
}

void LocalMobCapCalculator::reset(World &world) {
  world_ = &world;
  players_.clear();
  counts_.clear();
  world.forEachNonSpectatorPlayer([&](Entity &player) {
    players_.push_back(&player);
    counts_.emplace_back();
    counts_.back().fill(0);
  });
}

void LocalMobCapCalculator::addMob(int chunkX, int chunkZ,
                                   MobCategory category) {
  for (std::size_t i = 0; i < players_.size(); ++i) {
    const Entity *player = players_[i];
    if (!player || player->isRemoved())
      continue;
    if (!playerCloseEnoughForSpawning(*player, chunkX, chunkZ))
      continue;
    counts_[i][mobCategoryIndex(category)] += 1;
  }
}

bool LocalMobCapCalculator::canSpawn(MobCategory category, int chunkX,
                                     int chunkZ) const {
  for (std::size_t i = 0; i < players_.size(); ++i) {
    const Entity *player = players_[i];
    if (!player || player->isRemoved())
      continue;
    if (!playerCloseEnoughForSpawning(*player, chunkX, chunkZ))
      continue;
    const int count = counts_[i][mobCategoryIndex(category)];
    if (count < mobCategorySettings(category).maxInstancesPerChunk)
      return true;
  }
  return false;
}

int LocalMobCapCalculator::mobCount(std::size_t playerIndex,
                                    MobCategory category) const {
  if (playerIndex >= counts_.size())
    return 0;
  return counts_[playerIndex][mobCategoryIndex(category)];
}

void SpawnState::reset(World &world, const WorldgenRegistries &registries,
                       int spawnableChunkCount,
                       LocalMobCapCalculator &localMobCap) {
  world_ = &world;
  registries_ = &registries;
  spawnableChunkCount_ = spawnableChunkCount;
  mobCategoryCounts_.fill(0);
  spawnPotential_.clear();
  localMobCap_ = &localMobCap;
  lastCheckedPos_.reset();
  lastCheckedType_ = nullptr;
  lastCharge_ = 0.0;
}

void SpawnState::clear() noexcept {
  mobCategoryCounts_.fill(0);
  spawnPotential_.clear();
  lastCheckedPos_.reset();
  lastCheckedType_ = nullptr;
  lastCharge_ = 0.0;
}

void SpawnState::recordCharge(Pos pos, double charge) {
  spawnPotential_.addCharge(pos, charge);
}

void SpawnState::recordEntityCount(MobCategory category) {
  mobCategoryCounts_[mobCategoryIndex(category)] += 1;
}

bool SpawnState::canSpawn(const EntityType &type, Pos testPos, int chunkX,
                          int chunkZ) {
  lastCheckedPos_ = testPos;
  lastCheckedType_ = &type;
  const MobSpawnCost *mobSpawnCost =
      spawnCostAt(*world_, *registries_, testPos, chunkX, chunkZ, type.name);
  if (mobSpawnCost == nullptr) {
    lastCharge_ = 0.0;
    return true;
  }
  lastCharge_ = mobSpawnCost->charge;
  const double energyChange =
      spawnPotential_.getPotentialEnergyChange(testPos, mobSpawnCost->charge);
  return energyChange <= mobSpawnCost->energyBudget;
}

void SpawnState::afterSpawn(Mob &mob, int chunkX, int chunkZ) {
  const EntityType &type = mob.type();
  const Pos pos = blockPositionOf(mob);
  double charge = 0.0;
  if (lastCheckedPos_ && *lastCheckedPos_ == pos && lastCheckedType_ == &type) {
    charge = lastCharge_;
  } else if (const MobSpawnCost *mobSpawnCost = spawnCostAt(
                 *world_, *registries_, pos, chunkX, chunkZ, type.name)) {
    charge = mobSpawnCost->charge;
  }
  spawnPotential_.addCharge(pos, charge);
  const MobCategory category = type.category;
  mobCategoryCounts_[mobCategoryIndex(category)] += 1;
  // 对应 LocalMobCapCalculator.addMob(ChunkPos.containing(mob.blockPosition()), category)。
  localMobCap_->addMob(pos.x >> 4, pos.z >> 4, category);
}

bool SpawnState::canSpawnForCategoryGlobal(MobCategory category) const {
  const int maxMobCount = mobCategorySettings(category).maxInstancesPerChunk *
                          spawnableChunkCount_ / kMobSpawnMagicNumber;
  return mobCategoryCounts_[mobCategoryIndex(category)] < maxMobCount;
}

bool SpawnState::canSpawnForCategoryLocal(MobCategory category, int chunkX,
                                          int chunkZ) const {
  return localMobCap_ && localMobCap_->canSpawn(category, chunkX, chunkZ);
}

void createStateInto(SpawnState &state, World &world, int spawnableChunkCount,
                     const WorldgenRegistries &registries,
                     LocalMobCapCalculator &localMobCapCalculator) {
  state.reset(world, registries, spawnableChunkCount, localMobCapCalculator);
  localMobCapCalculator.reset(world);
  for (const auto &entityPtr : world.entities) {
    Entity *entity = entityPtr.get();
    if (!entity || entity->isRemoved())
      continue;
    const MobCategory category = entity->type().category;
    if (category == MobCategory::Misc)
      continue;
    Mob *mob = dynamic_cast<Mob *>(entity);
    if (mob != nullptr &&
        (mob->isPersistenceRequired() || mob->requiresCustomPersistence()))
      continue;
    const Pos pos = blockPositionOf(*entity);
    const int chunkX = pos.x >> 4;
    const int chunkZ = pos.z >> 4;
    // 对应 NaturalSpawner.ChunkGetter.query + getFullChunk：区块不在 FULL 状态时
    // 原版回调不会执行，因此该实体既不计电荷、也不计局域/全局数量。
    // TODO(S-6): 这里用 isChunkLoaded 代表“FULL 已安装”；若后续引入
    // 生成中的 proto 区块被挂入 World，需要换成真正的 FULL 状态查询。
    if (!world.isChunkLoaded(chunkX, chunkZ))
      continue;
    if (const MobSpawnCost *mobSpawnCost = spawnCostAt(
            world, registries, pos, chunkX, chunkZ, entity->typeName()))
      state.recordCharge(pos, mobSpawnCost->charge);
    if (mob != nullptr)
      localMobCapCalculator.addMob(chunkX, chunkZ, category);
    state.recordEntityCount(category);
  }
}

SpawnState createState(World &world, int spawnableChunkCount,
                       const WorldgenRegistries &registries,
                       LocalMobCapCalculator &localMobCapCalculator) {
  SpawnState state;
  createStateInto(state, world, spawnableChunkCount, registries,
                  localMobCapCalculator);
  return state;
}

void getFilteredSpawningCategories(const SpawnState &state, bool spawnFriendlies,
                                   bool spawnEnemies, bool spawnPersistent,
                                   std::vector<MobCategory> &out) {
  out.clear();
  for (const MobCategory category : kMobCategories) {
    if (category == MobCategory::Misc)
      continue;
    const MobCategorySettings &settings = mobCategorySettings(category);
    if ((spawnFriendlies || !settings.friendly) &&
        (spawnEnemies || settings.friendly) &&
        (spawnPersistent || !settings.persistent) &&
        state.canSpawnForCategoryGlobal(category))
      out.push_back(category);
  }
}

std::vector<MobCategory>
getFilteredSpawningCategories(const SpawnState &state, bool spawnFriendlies,
                              bool spawnEnemies, bool spawnPersistent) {
  std::vector<MobCategory> out;
  getFilteredSpawningCategories(state, spawnFriendlies, spawnEnemies,
                                spawnPersistent, out);
  return out;
}

Pos getRandomPosWithin(World &world, int chunkX, int chunkZ,
                       const Heightmap *worldSurface) {
  // 源码对照 NaturalSpawner.getRandomPosWithin（NaturalSpawner.java:347-357）。
  // World::height 返回 highestTaken，原版 ChunkAccess.getHeight 返回 firstAvailable
  //（= highestTaken + 1），因此 topEmptyY 就是 highestTaken + 1。
  const int localX = world.random.nextInt(16);
  const int localZ = world.random.nextInt(16);
  const int x = chunkX * 16 + localX;
  const int z = chunkZ * 16 + localZ;
  const int topEmptyY =
      worldSurface ? (worldSurface->highestTaken(localX, localZ) + 1)
                   : world.minY();
  const int range = topEmptyY - world.minY() + 1;
  const int y = range <= 0 ? world.minY()
                           : world.minY() + world.random.nextInt(range);
  return Pos{x, y, z};
}

Pos getRandomPosWithin(World &world, int chunkX, int chunkZ) {
  return getRandomPosWithin(
      world, chunkX, chunkZ,
      world.heightmap(chunkX, chunkZ, HeightmapType::WorldSurface));
}

Pos getTopNonCollidingPos(World &world, const EntityType &type, int x, int z) {
  // 源码对照 NaturalSpawner.getTopNonCollidingPos（NaturalSpawner.java:451-465）。
  const int firstAvailable =
      world.height(SpawnPlacements::instance().heightmapType(type), x, z) + 1;
  Pos pos{x, firstAvailable, z};
  if (world.dimension().hasCeiling) {
    // 原版第一段没有 minY 保护；这里补上同样的下界保护，避免越界读取。
    do {
      pos.y -= 1;
    } while (pos.y > world.minY() && !world.getBlock(pos).isAir());
    do {
      pos.y -= 1;
    } while (pos.y > world.minY() && world.getBlock(pos).isAir());
  }
  return adjustSpawnPosition(world, pos, type);
}

bool canSpawnEntitiesInChunk(World &world, int chunkX, int chunkZ) {
  if (!world.isChunkLoaded(chunkX, chunkZ))
    return false;
  const Pos anchor{chunkX * 16, world.minY(), chunkZ * 16};
  if (world.observers().entityTickPositionReady && !world.observers().entityTickPositionReady(anchor))
    return false;
  const WorldBorder &border = world.worldBorder();
  return border.isWithinBounds(anchor) &&
         border.isWithinBounds(Pos{anchor.x + 15, anchor.y, anchor.z + 15});
}

bool isRightDistanceToPlayerAndSpawnPoint(World &world, int chunkX, int chunkZ,
                                          Pos pos,
                                          double nearestPlayerDistanceSqr) {
  if (nearestPlayerDistanceSqr <= 576.0)
    return false;
  // RespawnData.pos().closerToCenterThan(Vec3(pos.x + 0.5, pos.y, pos.z + 0.5), 24.0)：
  // 仅当当前维度就是世界出生点所在维度（默认 minecraft:overworld）时适用，不跨维度误杀 Nether/End。
  if (world.dimensionId() == world.worldSpawnDimension()) {
    const double spawnX = static_cast<double>(world.worldSpawn.x) + 0.5;
    const double spawnY = static_cast<double>(world.worldSpawn.y) + 0.5;
    const double spawnZ = static_cast<double>(world.worldSpawn.z) + 0.5;
    const double dx = spawnX - (static_cast<double>(pos.x) + 0.5);
    const double dy = spawnY - static_cast<double>(pos.y);
    const double dz = spawnZ - (static_cast<double>(pos.z) + 0.5);
    if (dx * dx + dy * dy + dz * dz < 576.0)
      return false;
  }
  const int posChunkX = pos.x >> 4;
  const int posChunkZ = pos.z >> 4;
  return (posChunkX == chunkX && posChunkZ == chunkZ) ||
         canSpawnEntitiesInChunk(world, posChunkX, posChunkZ);
}

bool spawnChunkLightPublished(const World &world, int chunkX, int chunkZ) {
  if (!world.isChunkLoaded(chunkX, chunkZ))
    return false;
  const LightService *service = world.lightService();
  if (service == nullptr)
    return true; // 无异步光照：缺失亮度按 0 继续（S-2 语义）
  const LightService::ChunkStatus status = service->chunkStatus(chunkX, chunkZ);
  return status.loaded && status.complete;
}

void spawnCategoryForChunk(World &world, MobCategory category, int chunkX,
                           int chunkZ, const WorldChunk *centerChunk,
                           const Heightmap *worldSurface, SpawnState &state,
                           const WorldgenRegistries &registries) {
  const Pos start = getRandomPosWithin(world, chunkX, chunkZ, worldSurface);
  if (start.y >= world.minY() + 1)
    spawnCategoryForPosition(world, category, chunkX, chunkZ, centerChunk,
                             start, state, registries);
}

void spawnCategoryForChunk(World &world, MobCategory category, int chunkX,
                           int chunkZ, SpawnState &state,
                           const WorldgenRegistries &registries) {
  const WorldChunk *centerChunk = world.chunkMap().findWorldChunk(chunkX, chunkZ);
  const Heightmap *worldSurface =
      (centerChunk && centerChunk->heightmaps.initialized())
          ? centerChunk->heightmaps.find(HeightmapType::WorldSurface)
          : nullptr;
  spawnCategoryForChunk(world, category, chunkX, chunkZ, centerChunk,
                        worldSurface, state, registries);
}

void spawnForChunk(World &world, int chunkX, int chunkZ,
                   const WorldChunk *centerChunk, SpawnState &state,
                   const std::vector<MobCategory> &spawningCategories,
                   const WorldgenRegistries &registries) {
  const Heightmap *worldSurface =
      (centerChunk && centerChunk->heightmaps.initialized())
          ? centerChunk->heightmaps.find(HeightmapType::WorldSurface)
          : nullptr;
  for (const MobCategory category : spawningCategories) {
    if (state.canSpawnForCategoryLocal(category, chunkX, chunkZ))
      spawnCategoryForChunk(world, category, chunkX, chunkZ, centerChunk,
                            worldSurface, state, registries);
  }
}

void spawnForChunk(World &world, int chunkX, int chunkZ, SpawnState &state,
                   const std::vector<MobCategory> &spawningCategories,
                   const WorldgenRegistries &registries) {
  spawnForChunk(world, chunkX, chunkZ,
                world.chunkMap().findWorldChunk(chunkX, chunkZ), state,
                spawningCategories, registries);
}

void spawnCategoryForPosition(World &world, MobCategory category, int chunkX,
                              int chunkZ, Pos start, SpawnState &state,
                              const WorldgenRegistries &registries) {
  spawnCategoryForPosition(world, category, chunkX, chunkZ,
                           world.chunkMap().findWorldChunk(chunkX, chunkZ),
                           start, state, registries);
}

void spawnCategoryForPosition(World &world, MobCategory category, int chunkX,
                              int chunkZ, const WorldChunk *centerChunk,
                              Pos start, SpawnState &state,
                              const WorldgenRegistries &registries) {
  // 严格对照 NaturalSpawner.spawnCategoryForPosition（NaturalSpawner.java:154-235）。
  // 目标区块的起始方块是红石导体时整段跳过（原版 blockState.isRedstoneConductor）。
  BlockState startState = BlockState::fromId(0);
  if (start.y >= world.minY() && start.y < world.maxY()) {
    if (centerChunk != nullptr && (start.x >> 4) == chunkX &&
        (start.z >> 4) == chunkZ) {
      const int sy = (start.y - world.minY()) >> 4;
      if (sy >= 0 && sy < static_cast<int>(centerChunk->sections.size())) {
        const BlockSection &sec =
            centerChunk->sections[static_cast<std::size_t>(sy)];
        if (!sec.hasOnlyAir()) {
          const int cell =
              ((start.y & 15) << 8) | ((start.z & 15) << 4) | (start.x & 15);
          startState = BlockState::fromId(sec.get(cell));
        }
      }
    } else {
      startState = world.getBlock(start);
    }
  }
  if (isRedstoneConductor(startState))
    return;
  const int yStart = start.y;
  std::optional<LocalSectionCache<3, 2, 3>> sectionCache;
  auto ensureSectionCache = [&]() -> const LocalSectionCache<3, 2, 3> * {
    if (!sectionCache) {
      const int minY =
          world.minY() + (((yStart - 1 - world.minY()) >> 4) << 4);
      sectionCache.emplace(world, (chunkX - 1) << 4, minY, (chunkZ - 1) << 4);
    }
    return &*sectionCache;
  };
  int clusterSize = 0;
  std::optional<MobSpawnerData> currentSpawnData;
  Pos pos{};
  for (int groupCount = 0; groupCount < 3; ++groupCount) {
    int x = start.x;
    int z = start.z;
    currentSpawnData.reset();
    // 对应 NaturalSpawner.spawnCategoryForPosition 的 groupData = null；
    // AgeableMob 的 5% 幼体判定要求同一组内 groupSize > 0，因此必须跨成员传递。
    SpawnGroupData groupData;
    // 对应 int max = Mth.ceil(level.random.nextFloat() * 4.0F)；
    int max = static_cast<int>(
        std::ceil(static_cast<double>(world.random.nextFloat()) * 4.0f));
    int groupSize = 0;
    for (int ll = 0; ll < max; ++ll) {
      x += world.random.nextInt(6) - world.random.nextInt(6);
      z += world.random.nextInt(6) - world.random.nextInt(6);
      pos = Pos{x, yStart, z};
      const double xx = static_cast<double>(x) + 0.5;
      const double zz = static_cast<double>(z) + 0.5;
      Entity *nearestPlayer = nearestPlayerAt(world, xx, yStart, zz);
      if (nearestPlayer == nullptr)
        continue;
      const double nearestPlayerDistanceSqr = nearestPlayer->distanceToSqr(
          Vec3{xx, static_cast<double>(yStart), zz});
      if (!isRightDistanceToPlayerAndSpawnPoint(
              world, chunkX, chunkZ, pos, nearestPlayerDistanceSqr))
        continue;
      const LocalSectionCache<3, 2, 3> *existingCache =
          sectionCache ? &*sectionCache : nullptr;
      bool justPickedAtThisPos = false;
      if (!currentSpawnData.has_value()) {
        const std::optional<MobSpawnerData> nextSpawnData =
            getRandomSpawnMobAt(world, registries, category, pos, existingCache);
        if (!nextSpawnData.has_value())
          break;
        const int span = spawnPackSizeSpan(*nextSpawnData);
        if (span == 0)
          break;
        currentSpawnData = *nextSpawnData;
        justPickedAtThisPos = true;
        max = currentSpawnData->minCount +
              spawning_detail::nextIntForSpawn(world.random, span);
      }
      const EntityType *type = entityType(currentSpawnData->entityType);
      if (type == nullptr) {
        logGenerationSpawnIssue("skipping unsupported spawner type " +
                                currentSpawnData->entityType);
        continue;
      }
      if (!isValidSpawnPositionForType(
              world, registries, category, *currentSpawnData, *type, chunkX,
              chunkZ, centerChunk, pos, nearestPlayerDistanceSqr, existingCache,
              ensureSectionCache, justPickedAtThisPos))
        continue;
      // 对应 extraTest.test(type, pos, chunk)（SpawnState::canSpawn）。
      if (!state.canSpawn(*type, pos, chunkX, chunkZ))
        continue;
      std::shared_ptr<Mob> mob = createMob(world, type->name);
      if (!mob)
        return;
      snapMobTo(*mob, xx, static_cast<double>(yStart), zz,
                world.random.nextFloat() * 360.0f);
      if (!isValidPositionForMob(world, *mob, nearestPlayerDistanceSqr))
        continue;
      // 原版传 level.getCurrentDifficultyAt(mob.blockPosition())；本仓库的
      // DifficultyInstance 只保留基础难度 * 0.75（见 engine_types.hpp），
      // 区域/局部难度与月相仍是 TODO(S-5)。
#ifdef TUFF_PLUGIN_LOADER
      // Unlike summon, decide before finalizeSpawn: zombies and spiders may
      // already attach a mount or register a passenger during finalization.
      plugin::Action spawn(world, nullptr, TP_SPAWN_BEFORE);
      if (spawn) {
        spawn.pos = mob->blockPosition();
        spawn.text = mob->typeName();
        spawn.data = "natural";
        const std::array<double, 3> original{xx, static_cast<double>(yStart), zz};
        spawn.destination = original;
        spawn.mutableFields = TP_EDIT_DESTINATION;
        if (!spawn.allow())
          continue;
        if (spawn.destination != original) {
          const auto [dx, dy, dz] = spawn.destination;
          if (!(dx >= -30000000 && dx < 30000000 && dz >= -30000000 &&
                dz < 30000000 && dy >= world.minY() && dy < world.maxY()) ||
              !world.worldBorder().isWithinBounds(dx, dz)) {
            spawn.finish(false);
            continue;
          }
          const Pos target{static_cast<int>(std::floor(dx)),
                           static_cast<int>(std::floor(dy)),
                           static_cast<int>(std::floor(dz))};
          if (!world.isLoaded(target) ||
              !state.canSpawn(*type, target, target.x >> 4, target.z >> 4)) {
            spawn.finish(false);
            continue;
          }
          mob->setPos(dx, dy, dz);
          mob->oldPosition = mob->position;
        }
      }
      const auto nextGroup = mob->finalizeSpawn(world, groupData,
                                                EntitySpawnReason::Natural);
      if (!world.addEntity(mob)) {
        spawn.finish(false);
        continue;
      }
      groupData = nextGroup;
      ++clusterSize;
      ++groupSize;
      const Pos actual = mob->blockPosition();
      state.afterSpawn(*mob, actual.x >> 4, actual.z >> 4);
      if (spawn) {
        spawn.pos = actual;
        spawn.uuid = mob->uuid;
        spawn.finish(true);
      }
#else
      groupData = mob->finalizeSpawn(world, groupData,
                                     EntitySpawnReason::Natural);
      ++clusterSize;
      ++groupSize;
      world.addEntity(mob);
      state.afterSpawn(*mob, chunkX, chunkZ);
#endif
      // 对应 mob.getMaxSpawnClusterSize()：S-1 的 Mob 虚函数仍统一返回 4，
      // 逐品种覆写值（Ghast=1、马=6、鱼=8 等）由 S-2 的 spawnClusterSize 表提供。
      // TODO(S-5)：把 spawnClusterSize 并回 Mob 虚函数，避免两张表长期分叉。
      if (clusterSize >= spawnClusterSize(*type))
        return;
      if (mob->isMaxGroupSizeReached(groupSize))
        break;
    }
  }
}

void NaturalSpawnScratch::clear() noexcept {
  chunkKeys.clear();
  candidates.clear();
  candidateEntries.clear();
  categories.clear();
  state.clear();
}

} // namespace tuff::worldgen

// ===========================================================================
// World::tickNaturalSpawning：对应 ServerChunkCache.tickChunks 的刷怪段。
// 无玩家 / spawnMobs 关闭 / 无注册表时提前返回，绝不构建 SpawnState 或候选列表。
// ===========================================================================
void tuff::World::tickNaturalSpawning() {
  const auto startTime = std::chrono::steady_clock::now();
  NaturalSpawnStats &stats = diagnostics().naturalSpawnStats;
  ++stats.ticks;
  const std::int64_t currentGameTime = gameTime();
  const std::int64_t timeDiff =
      std::max<std::int64_t>(0, currentGameTime - lastInhabitedUpdate_);
  lastInhabitedUpdate_ = currentGameTime;
  if (!hasNonSpectatorPlayers()) {
    ++stats.skippedNoPlayers;
    stats.lastTickNs = static_cast<std::uint64_t>(
        std::chrono::duration_cast<std::chrono::nanoseconds>(
            std::chrono::steady_clock::now() - startTime)
            .count());
    return;
  }
  auto incrementSpawningChunksInhabited = [&]() {
    if (timeDiff <= 0)
      return;
    std::vector<worldgen::SpawningChunkCandidate> entries;
    collectSpawningChunksInto(entries);
    for (const auto &entry : entries) {
      if (auto *chunk = const_cast<WorldChunk *>(entry.chunk)) {
        chunk->inhabitedTime += timeDiff;
      }
    }
  };
  if (!rules.spawnMobs) {
    // 仍推进玩家周围刷怪候选区块的 inhabitedTime（ServerChunkCache.java:389-422），
    // 但不构建 SpawnState 与类别表，避免白付 O(E) 遍历。
    incrementSpawningChunksInhabited();
    ++stats.skippedDisabled;
    stats.lastTickNs = static_cast<std::uint64_t>(
        std::chrono::duration_cast<std::chrono::nanoseconds>(
            std::chrono::steady_clock::now() - startTime)
            .count());
    return;
  }
  if (spawnRegistries == nullptr) {
    incrementSpawningChunksInhabited();
    ++stats.skippedNoRegistries;
    stats.lastTickNs = static_cast<std::uint64_t>(
        std::chrono::duration_cast<std::chrono::nanoseconds>(
            std::chrono::steady_clock::now() - startTime)
            .count());
    return;
  }
  if (!naturalSpawnScratch_)
    naturalSpawnScratch_ = std::make_unique<worldgen::NaturalSpawnScratch>();
  worldgen::NaturalSpawnScratch &scratch = *naturalSpawnScratch_;

  // 对应 tickChunks 的 naturalSpawnCount。
  const int chunkCount = spawnableChunkCountInto(scratch.chunkKeys);
  stats.spawnableChunkCount = static_cast<std::uint64_t>(chunkCount);

  const bool spawnEnemies =
      difficulty != Difficulty::Peaceful && rules.spawnMobs && rules.spawnMonsters;
  // 对应 this.level.getGameTime() % 400L == 0L（tickChunks 在 +1 之后调用，
  // 与 World::time_ 的当前刻一致）。
  const bool spawnPersistent = (gameTime() % 400) == 0;

  worldgen::createStateInto(scratch.state, *this, chunkCount, *spawnRegistries,
                            scratch.localCap);
  ++stats.stateBuilds;
  worldgen::getFilteredSpawningCategories(scratch.state, true, spawnEnemies,
                                          spawnPersistent, scratch.categories);
  stats.categories = static_cast<std::uint64_t>(scratch.categories.size());

  collectSpawningChunksInto(scratch.candidateEntries);
  stats.candidates = static_cast<std::uint64_t>(scratch.candidateEntries.size());
  // 对应 Util.shuffle(spawningChunks, level.getRandom())。
  for (std::size_t i = scratch.candidateEntries.size(); i > 1; --i) {
    const auto swapTo =
        static_cast<std::size_t>(random.nextInt(static_cast<int>(i)));
    std::swap(scratch.candidateEntries[i - 1],
              scratch.candidateEntries[swapTo]);
  }

  for (const auto &candidate : scratch.candidateEntries) {
    const int chunkX = candidate.chunkX;
    const int chunkZ = candidate.chunkZ;
    const WorldChunk *centerChunk = candidate.chunk;
    if (centerChunk && timeDiff > 0) {
      const_cast<WorldChunk *>(centerChunk)->inhabitedTime += timeDiff;
    }
    // 对应 tickSpawningChunk 的 canSpawnEntitiesInChunk（票据/边界门控）。
    if (!centerChunk ||
        !worldgen::canSpawnEntitiesInChunk(*this, chunkX, chunkZ)) {
      ++stats.skippedNotEntityTicking;
      continue;
    }
    // S-4 的光照门控：未发布光照的区块不刷、不崩溃、不计为成功（N-07）。
    if (const LightService *service = lightService(); service != nullptr) {
      const LightService::ChunkStatus status =
          service->chunkStatus(chunkX, chunkZ);
      if (!status.loaded || !status.complete) {
        ++stats.skippedNoLight;
        continue;
      }
    }
    ++stats.chunksVisited;
    if (scratch.categories.empty())
      continue;
    const std::array<int, kMobCategoryCount> before =
        scratch.state.mobCategoryCounts();
    worldgen::spawnForChunk(*this, chunkX, chunkZ, centerChunk, scratch.state,
                            scratch.categories, *spawnRegistries);
    ++stats.chunksSpawned;
    const std::array<int, kMobCategoryCount> &after =
        scratch.state.mobCategoryCounts();
    for (std::size_t category = 0; category < kMobCategoryCount; ++category) {
      const int delta = after[category] - before[category];
      if (delta <= 0)
        continue;
      stats.spawned += static_cast<std::uint64_t>(delta);
      stats.categorySpawns[category] += static_cast<std::uint64_t>(delta);
    }
  }
  stats.lastTickNs = static_cast<std::uint64_t>(
      std::chrono::duration_cast<std::chrono::nanoseconds>(
          std::chrono::steady_clock::now() - startTime)
          .count());
}
