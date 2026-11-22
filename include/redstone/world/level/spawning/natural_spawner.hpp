#pragma once
// 26.1 自然刷怪的**区块生成期**部分（S-3）。逐条对照的 Java 源码：
//   * world/level/levelgen/NoiseBasedChunkGenerator.java:490-498（spawnOriginalMobs）
//   * world/level/NaturalSpawner.java:369-449（spawnMobsForChunkGeneration）
//   * world/level/NaturalSpawner.java:451-465（getTopNonCollidingPos）
//   * world/entity/EntityType.java:1403-1407（getSpawnAABB）
//   * world/level/ChunkStatusTasks.java:159-166（generateSpawn：主线程 executor 之外）
//
// 运行期（`NaturalSpawner` + `checkDespawn`）属于 S-4，会在同一模块上扩展；
// 本文件现在只提供生成期所需的纯判定 + 纯标签产出，不启动任何 tick 循环。
//
// **并行安全边界**：
//   * 全部实体都在生成 worker 上构造成**本地** `Mob`，成功后立刻
//     `entity_codec::encodeEntityNbt` 编码成 `nbt::Tag`；
//   * 标签只能经 `WorldGenRegion::addFreshEntity` 写入**中心区块**的
//     `ProtoChunk::entities()`；
//   * 绝不构造/注册 `World` 实体，也不读写 `World::entities` 或其它主线程容器。
//   主线程物化见 `World::installGeneratedProtoChunk` / `WorldChunkManager::installLoaded`。

#include "redstone/world/level/engine_types.hpp"
#include "redstone/world/levelgen/noise_router.hpp"

#include "redstone/world/entity/mob_category.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <string_view>
#include <utility>
#include <vector>

namespace redstone {
class Entity;
class EntityType;
class Heightmap;
class Mob;
class Random;
class World;
struct WorldChunk;
namespace worldgen {
class RandomSource;
class WorldGenRegion;
class WorldgenRegistries;
} // namespace worldgen
} // namespace redstone

namespace redstone::worldgen {

// 对应 `EntityType.getSpawnAABB(x, y, z)`（26.1 `EntityType.java:1403-1407`）：
// halfWidth = spawnDimensionsScale * width / 2；height 同样乘 scale；底部对齐 y。
Aabb spawnAabb(const EntityType &type, double x, double y, double z);

// 对应 `EntityType.spawnDimensionsScale`：26.1 只有 `slime` / `magma_cube` 登记为 4.0F，
// 其余实体为 1.0F。S-0 的 `EntityType` 元数据表还没有这一列（TODO(S-4) 归并进去）。
float spawnDimensionsScale(const EntityType &type);

// 对应 `NaturalSpawner.getTopNonCollidingPos`（委托 `WorldGenRegion` 上的同名方法）。
Pos getTopNonCollidingPos(const WorldGenRegion &region, const EntityType &type,
                          int x, int z);

// 对应 `NaturalSpawner.spawnMobsForChunkGeneration(level, biome, chunkPos, random)`。
//
// `settings` 必须是 `region.getBiome(Pos{minBlockX, maxY, minBlockZ})` 对应的
// `BiomeSpawnSettings`（调用方 `NoiseBasedChunkGenerator::spawnOriginalMobs` 负责取点）。
// `spawnMobs` 对应 `GameRules.SPAWN_MOBS`（主线程显式传入，绝不读全局）。
// 返回真正追加到中心 `ProtoChunk::entities()` 的实体数量；所有拒绝路径都显式记录，
// 不会静默丢弃。
std::size_t spawnMobsForChunkGeneration(WorldGenRegion &region,
                                        const WorldgenRegistries *registries,
                                        const BiomeSpawnSettings &settings,
                                        ChunkTicketPos chunkPos,
                                        RandomSource &random, bool spawnMobs);

// ---- 生成期刷怪诊断（S-3）----
//
// `asyncWorldGenLight = true`（默认）时，`Light` 阶段只把光照工作投递给主线程的
// `LightService`，`SPAWN` 不阻塞等待完整光照，而是由 `WorldGenRegion::lightAt`
// 使用零开销垂直天空柱亮度估算；`asyncWorldGenLight = false`（`--sync-worldgen-light`）
// 时读内联预计算光照。
//   * `noteChunkGenerationSpawnLightAvailability(available)` 在每个走到 `SPAWN`
//     的区块上调用一次（`NoiseBasedChunkGenerator::spawnOriginalMobs`）；
//   * `chunkGenerationSpawnWithoutLightCount()` 返回「未持有完整生成期光照、
//     走天空柱回退」的区块计数。
void noteChunkGenerationSpawnLightAvailability(bool available);
std::uint64_t chunkGenerationSpawnWithoutLightCount() noexcept;
void resetChunkGenerationSpawnDiagnosticsForTest() noexcept;


// ===========================================================================
// S-4：运行期自然刷怪（World 版 API）
// 逐条对照的 Java 源码：
//   * world/level/NaturalSpawner.java:64-367（createState / spawnForChunk /
//     spawnCategoryFor{Chunk,Position} / SpawnState）
//   * world/level/PotentialCalculator.java（势能电荷模型）
//   * world/level/LocalMobCapCalculator.java（每玩家局域上限）
//   * server/level/ServerChunkCache.java:320-429（tickChunks 的刷怪段）
//   * server/level/ChunkMap.java:931-1025（候选区块与玩家距离）
//   * world/entity/MobCategory.java（8 类参数）
//
// 与 S-3 的分工：S-3 只在生成 worker 上产出 ProtoChunk 实体标签；本段只在主线程
// 的 World 上运行，直接读写 World::entities。运行期不伪造 WorldGenRegion。
// ===========================================================================

// 对应 PotentialCalculator.PointCharge + getPotentialEnergyChange：
//   * addCharge 只记录 charge != 0 的点电荷；
//   * getPotentialEnergyChange(pos, charge) = sum(charge_i / sqrt(distSqr)) * charge；
//   * 同一点（distSqr == 0）的单项为 +INF（原版 Double.POSITIVE_INFINITY），
//     乘上正电荷后仍为 +INF，因此同点永远超出任何有限 energyBudget。
class PotentialCalculator {
public:
  void addCharge(Pos pos, double charge);
  double getPotentialEnergyChange(Pos pos, double charge) const;
  void clear() noexcept { charges_.clear(); }
  bool empty() const noexcept { return charges_.empty(); }
  std::size_t chargeCount() const noexcept { return charges_.size(); }

private:
  struct PointCharge {
    Pos pos;
    double charge = 0.0;
    double potentialChange(Pos other) const;
  };
  std::vector<PointCharge> charges_;
};

// 对应 LocalMobCapCalculator：
//   * 每个非旁观者玩家统计其「区块中心 XZ 欧氏距离 < 128」内已生成的同类 Mob 数
//     （与 ChunkMap.playerIsCloseEnoughForSpawning 同一判据，S-0 语义）；
//   * canSpawn(category, chunk) 只要附近任一非旁观者玩家未满 category.max 即 true；
//   * 附近没有非旁观者玩家 -> false（原版 getPlayersNear 为空集合）。
// 与原版的差异：本实现不缓存「区块 -> 附近玩家列表」，每次按玩家快照 O(P) 现算。
// 之所以接受该差异，是为了零堆分配与更少的容器状态；P（在线玩家数）在该路径上
// 通常为个位数，S-6 会实测单刻开销。
class LocalMobCapCalculator {
public:
  LocalMobCapCalculator() = default;
  explicit LocalMobCapCalculator(World &world) : world_(&world) {}
  void bind(World &world) noexcept { world_ = &world; }
  // 清空计数并重新快照当前非旁观者玩家（保留 vector 容量，避免每刻分配）。
  void reset(World &world);
  // 对应 addMob(ChunkPos, MobCategory)：给该区块附近所有非旁观者玩家计数 +1。
  void addMob(int chunkX, int chunkZ, MobCategory category);
  // 对应 canSpawn(MobCategory, ChunkPos)。
  bool canSpawn(MobCategory category, int chunkX, int chunkZ) const;
  // 测试/诊断可见：trackedPlayerCount / mobCount。
  std::size_t trackedPlayerCount() const noexcept { return players_.size(); }
  int mobCount(std::size_t playerIndex, MobCategory category) const;

private:
  World *world_ = nullptr;
  std::vector<Entity *> players_;
  std::vector<std::array<int, kMobCategoryCount>> counts_;
};

// 对应 NaturalSpawner.SpawnState：
//   * spawnableChunkCount：DistanceManager.getNaturalSpawnChunkCount（含旁观者）；
//   * mobCategoryCounts：8 类当前实体数（MISC 也记录，但刷怪类别表排除它）；
//   * SpawnState.canSpawn：以目标区块的 rough biome（Quart 直查）取 spawnCost，
//     再用 PotentialCalculator 校验 energyBudget；
//   * afterSpawn：记录电荷、类别计数与局域玩家计数；
//   * canSpawnForCategoryGlobal：count < max * spawnableChunkCount / 289（严格小于）；
//   * canSpawnForCategoryLocal：委托 LocalMobCapCalculator。
//
// 与原版的差异：SpawnState 以引用持有 LocalMobCapCalculator（原版按值持有），
// 以便 World 侧跨刻复用同一份容器；调用方必须保证其生命周期覆盖 SpawnState
// （World::tickNaturalSpawning 的 scratch 满足，测试也应保持局部变量顺序）。
class SpawnState {
public:
  SpawnState() = default;

  // 复用容器重建状态（保留 PotentialCalculator 的 vector 容量）。
  void reset(World &world, const WorldgenRegistries &registries,
             int spawnableChunkCount, LocalMobCapCalculator &localMobCap);
  void clear() noexcept;
  // createState 单遍统计入口（对应 spawnPotential.addCharge /
  // Object2IntOpenHashMap.addTo）。它们不修改 lastChecked*，不会影响
  // canSpawn/afterSpawn 的 charge 复用语义。
  void recordCharge(Pos pos, double charge);
  void recordEntityCount(MobCategory category);

  // chunkX/chunkZ 是本次刷怪的目标区块（原版传入 LevelChunk，rough biome 取
  // 该区块内 pos 的局部坐标；见 NaturalSpawner.getRoughBiome）。
  bool canSpawn(const EntityType &type, Pos testPos, int chunkX, int chunkZ);
  void afterSpawn(Mob &mob, int chunkX, int chunkZ);

  bool canSpawnForCategoryGlobal(MobCategory category) const;
  bool canSpawnForCategoryLocal(MobCategory category, int chunkX,
                                int chunkZ) const;

  int spawnableChunkCount() const noexcept { return spawnableChunkCount_; }
  const std::array<int, kMobCategoryCount> &mobCategoryCounts() const noexcept {
    return mobCategoryCounts_;
  }
  int mobCategoryCount(MobCategory category) const {
    return mobCategoryCounts_[mobCategoryIndex(category)];
  }
  const PotentialCalculator &spawnPotential() const noexcept {
    return spawnPotential_;
  }

private:
  World *world_ = nullptr;
  const WorldgenRegistries *registries_ = nullptr;
  int spawnableChunkCount_ = 0;
  std::array<int, kMobCategoryCount> mobCategoryCounts_{};
  PotentialCalculator spawnPotential_;
  LocalMobCapCalculator *localMobCap_ = nullptr;
  // 对应 SpawnState.lastCheckedPos / lastCheckedType / lastCharge：
  // 若 canSpawn 与 afterSpawn 检查的是同一位置同一类型，直接复用已算出的 charge。
  std::optional<Pos> lastCheckedPos_;
  const EntityType *lastCheckedType_ = nullptr;
  double lastCharge_ = 0.0;
};

// 对应 NaturalSpawner.createState：单次遍历 World::entities。
// 跳过持久化/骑乘/拴绳 Mob；跳过 MISC；只统计已加载区块内的实体（原版
// getFullChunk 未命中时回调不执行）。charge 使用 World::getNoiseBiome 的 rough biome。
SpawnState createState(World &world, int spawnableChunkCount,
                       const WorldgenRegistries &registries,
                       LocalMobCapCalculator &localMobCapCalculator);
void createStateInto(SpawnState &state, World &world, int spawnableChunkCount,
                     const WorldgenRegistries &registries,
                     LocalMobCapCalculator &localMobCapCalculator);

// 对应 NaturalSpawner.getFilteredSpawningCategories：排除 MISC，并应用
// spawnFriendlies / spawnEnemies / spawnPersistent 与全局上限。
// 输出型重载复用调用方 vector（保留容量）。
void getFilteredSpawningCategories(const SpawnState &state, bool spawnFriendlies,
                                   bool spawnEnemies, bool spawnPersistent,
                                   std::vector<MobCategory> &out);
std::vector<MobCategory>
getFilteredSpawningCategories(const SpawnState &state, bool spawnFriendlies,
                              bool spawnEnemies, bool spawnPersistent);

// 对应 NaturalSpawner.spawnForChunk：对每个类别先 canSpawnForCategoryLocal，
// 再调用 spawnCategoryForChunk。
void spawnForChunk(World &world, int chunkX, int chunkZ, SpawnState &state,
                   const std::vector<MobCategory> &spawningCategories,
                   const WorldgenRegistries &registries);
void spawnForChunk(World &world, int chunkX, int chunkZ,
                   const WorldChunk *centerChunk, SpawnState &state,
                   const std::vector<MobCategory> &spawningCategories,
                   const WorldgenRegistries &registries);

// 对应 NaturalSpawner.spawnCategoryForChunk / spawnCategoryForPosition。
// start 是 getRandomPosWithin 的结果；调用方需保证 y >= minY + 1。
void spawnCategoryForChunk(World &world, MobCategory category, int chunkX,
                           int chunkZ, SpawnState &state,
                           const WorldgenRegistries &registries);
void spawnCategoryForChunk(World &world, MobCategory category, int chunkX,
                           int chunkZ, const WorldChunk *centerChunk,
                           const Heightmap *worldSurface, SpawnState &state,
                           const WorldgenRegistries &registries);
void spawnCategoryForPosition(World &world, MobCategory category, int chunkX,
                              int chunkZ, Pos start, SpawnState &state,
                              const WorldgenRegistries &registries);
void spawnCategoryForPosition(World &world, MobCategory category, int chunkX,
                              int chunkZ, const WorldChunk *centerChunk,
                              Pos start, SpawnState &state,
                              const WorldgenRegistries &registries);

// 对应 NaturalSpawner.getRandomPosWithin：x/z 在区块内随机，top 取
// WORLD_SURFACE 高度图的 firstAvailable + 1，y 在 [minY, top] 内均匀取整。
Pos getRandomPosWithin(World &world, int chunkX, int chunkZ);
Pos getRandomPosWithin(World &world, int chunkX, int chunkZ,
                       const Heightmap *worldSurface);

// 对应 NaturalSpawner.getTopNonCollidingPos 的运行期版本：高度图 + 1，
// hasCeiling 维度向下两段扫描，最后 adjustSpawnPosition（ON_GROUND 下移一格）。
Pos getTopNonCollidingPos(World &world, const EntityType &type, int x, int z);

// 对应 NaturalSpawner.isRightDistanceToPlayerAndSpawnPoint：
//   * 最近非旁观者玩家距 > 24（distSqr <= 576 拒绝，闭区间）；
//   * 世界出生点 24 格内拒绝（同维度；本仓库单维度 World 恒为同维度）；
//   * 目标区块就是本区块，或 canSpawnEntitiesInChunk（票据/边界门控）。
bool isRightDistanceToPlayerAndSpawnPoint(World &world, int chunkX, int chunkZ,
                                          Pos pos,
                                          double nearestPlayerDistanceSqr);

// 对应 ServerLevel.canSpawnEntitiesInChunk 在本仓库可得的部分：
// entityManager.canPositionTick 用 entityTickPositionReady 钩子表达，
// WorldBorder.isWithinBounds 用内置默认边界（见 S-2 的 isWithinWorldBorder）。
bool canSpawnEntitiesInChunk(World &world, int chunkX, int chunkZ);

// S-4 的运行期光照门控：已安装区块的光照由 World 唯一的 LightService 发布。
//   * 未启用 LightService（离线/同步夹具）：返回 true，亮度查询按「未照明 = 0」
//     继续（S-2 语义），绝不伪造光照；
//   * 启用 LightService：只有 chunkStatus.loaded && complete 才返回 true，
//     尚未发布光照的区块会被调用方跳过并计入 skippedNoLight（N-07）。
// 绝不在这里同步等待光照或扫描区段。
bool spawnChunkLightPublished(const World &world, int chunkX, int chunkZ);

struct SpawningChunkCandidate {
  int chunkX = 0;
  int chunkZ = 0;
  const WorldChunk *chunk = nullptr;
};

// 跨刻复用的刷怪容器（World 成员，懒初始化）。除首次构造外，稳态 tick 不分配：
// 候选区块、类别表、SpawnState 的电荷 vector 与 LocalMobCapCalculator 的计数
// vector 都保留容量。
struct NaturalSpawnScratch {
  std::vector<std::uint64_t> chunkKeys;
  std::vector<std::pair<int, int>> candidates;
  std::vector<SpawningChunkCandidate> candidateEntries;
  std::vector<MobCategory> categories;
  LocalMobCapCalculator localCap;
  SpawnState state;
  void clear() noexcept;
};

} // namespace redstone::worldgen
