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

#include "redstone/engine_types.hpp"
#include "redstone/worldgen/noise_router.hpp"

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string_view>

namespace redstone {
class Mob;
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
// 默认 `asyncWorldGenLight = true` 时，`Light` 阶段只把光照工作投递给主线程的
// `LightService`，`SPAWN` 阶段拿不到本区块光照。此时区域亮度按原版「未照明区块
// 读到 0」处理，依赖亮度门槛的 CREATURE 规则（Animal 的 `getRawBrightness > 8`）
// 会 fail-closed 不刷怪。这条路径必须**可观察**，不能表现为静默的 0：
//   * `noteChunkGenerationSpawnLightAvailability(available)` 在每个走到 `SPAWN`
//     的区块上调用一次（`NoiseBasedChunkGenerator::spawnOriginalMobs`）；
//   * `chunkGenerationSpawnWithoutLightCount()` 返回「缺光照」的区块计数；
//   * 首次缺光照会打印一行 `spawn skipped: light unavailable ...`。
// 与 S-4/光照阶段后续修复的接口：把 SPAWN 推迟到主线程光照发布之后，或在生成期
// 同步算光（见 docs/spawn/mob_spawning_implementation.md 的 S-3 未实现项）。
void noteChunkGenerationSpawnLightAvailability(bool available);
std::uint64_t chunkGenerationSpawnWithoutLightCount() noexcept;
void resetChunkGenerationSpawnDiagnosticsForTest() noexcept;

} // namespace redstone::worldgen
