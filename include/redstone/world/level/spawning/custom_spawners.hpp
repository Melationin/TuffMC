#pragma once
// S-5：26.1 主世界 CustomSpawner（流浪商人 / 掠夺者巡逻队 / 幻翼 / 猫 / 村庄围攻）。
//
// 源码依据（只读 26.1 Java 源码）：
//   * server/level/ServerLevel.java:475-485（tickCustomSpawners）
//   * server/level/ServerChunkCache.java:372-411（customSpawners 位于 tickTickingChunks 之后）
//   * world/level/CustomSpawner.java
//   * world/entity/npc/wanderingtrader/WanderingTraderSpawner.java
//   * world/level/levelgen/PatrolSpawner.java
//   * world/level/levelgen/PhantomSpawner.java
//   * world/entity/npc/CatSpawner.java
//   * world/entity/ai/village/VillageSiege.java
//
// 本头文件**不包含** engine.hpp：World 以不完整类型前置声明，因此 engine.hpp 可以
// 反向按值持有 CustomSpawnerSet，而不会形成包含环。所有实现都在
// src/worldgen/custom_spawners.cpp（含 World::tickCustomSpawners）。
//
// 显式未实现项（代码内 // TODO(S-5) 与本文件注释逐条对应）：
//   * VillageSiege：依赖村庄/袭击状态与 clockManager 的 ROLL_VILLAGE_SIEGE 时间标记，
//     本仓库没有该时间线；注册为**显式未实现**，只计数并一次性日志，绝不生成僵尸围攻。
//   * 巡逻队长旗帜（Raid.getOminousBannerInstance）、PatrollingMonster 的 AI 巡逻目标。
//   * 兴趣点 DistanceTracker（sectionsToVillage）——CatSpawner 用「已占用村庄 POI 的
//     32 格欧氏范围」作为受限替代，并在统计里单独计数。
//   * 流浪商人 SavedData（wandering_trader.dat）持久化；本实现的 tickDelay/spawnDelay/
//     spawnChance 只存在于内存。
//   * 天气/月相驱动的 skyDarken（Phantom/Patrol 的光照门控复用 S-0 的运行期字段）。

#include "redstone/world/level/engine_types.hpp"

#include <cstdint>

namespace redstone {
class World;
}

namespace redstone::worldgen {

// 可观察统计：每次计时检查、尝试、成功与拒绝原因都单独计数。
// 命名按 spawner 分组，测试与文档直接引用这些字段；模拟逻辑从不读取它们。
struct CustomSpawnerStats {
  std::uint64_t ticks = 0;
  std::uint64_t skippedSpawnMobsDisabled = 0;
  std::uint64_t lastTickNs = 0;

  // WanderingTraderSpawner
  std::uint64_t traderTimerTicks = 0;
  std::uint64_t traderDelayAttempts = 0;   // spawnDelay 归零后的 chance 检查次数
  std::uint64_t traderSpawnAttempts = 0;   // 通过 1/10 gate 后的 spawn() 次数
  std::uint64_t traderSuccesses = 0;
  std::uint64_t traderSkippedNoPlayer = 0;
  std::uint64_t traderSkippedNoPosition = 0;
  std::uint64_t traderSkippedNoSpace = 0;
  std::uint64_t traderSkippedBiome = 0;
  std::uint64_t traderLlamasSpawned = 0;

  // PatrolSpawner
  std::uint64_t patrolTimerTicks = 0;
  std::uint64_t patrolAttempts = 0;
  std::uint64_t patrolNotBrightRejected = 0;
  std::uint64_t patrolChanceRejected = 0;
  std::uint64_t patrolSpectatorRejected = 0;
  std::uint64_t patrolVillageRejected = 0;
  std::uint64_t patrolChunksRejected = 0;
  std::uint64_t patrolGroupSpawned = 0;
  std::uint64_t patrolPillagers = 0;

  // PhantomSpawner
  std::uint64_t phantomTimerTicks = 0;
  std::uint64_t phantomAttempts = 0;
  std::uint64_t phantomSkyRejected = 0;
  std::uint64_t phantomExposureRejected = 0;
  std::uint64_t phantomDifficultyRejected = 0;
  std::uint64_t phantomTimeSinceRestRejected = 0;
  std::uint64_t phantomBlockRejected = 0;
  std::uint64_t phantomGroupSpawned = 0;
  std::uint64_t phantomSpawned = 0;

  // CatSpawner
  std::uint64_t catTimerTicks = 0;
  std::uint64_t catAttempts = 0;
  std::uint64_t catNoPlayer = 0;
  std::uint64_t catChunksRejected = 0;
  std::uint64_t catPlacementRejected = 0;
  std::uint64_t catNotVillageOrHut = 0;
  std::uint64_t catVillageRejected = 0;
  std::uint64_t catHutRejected = 0;
  std::uint64_t catSpawned = 0;

  // VillageSiege（显式未实现）
  std::uint64_t villageSiegeTicks = 0;
  std::uint64_t villageSiegeUnimplemented = 0;

  void reset() { *this = CustomSpawnerStats{}; }
};

// 对应 26.1 WanderingTraderSpawner：tickDelay 1200 / spawnDelay 24000 /
// spawnChance 25（上限 75、每次 +25、成功后回落到 25）。
//
// 与原版的已知差异：原版持有一个独立的 RandomSource；本实现共用 World::random
// （随机分布等价、序列不同，测试不锁随机序列）。spawn() 的 1/10 gate 与
// findSpawnPositionNear 的 10 次尝试逐条照搬。
class WanderingTraderSpawner {
public:
  void tick(World &world, bool spawnEnemies, CustomSpawnerStats &stats);

  int tickDelay() const noexcept { return tickDelay_; }
  int spawnDelay() const noexcept { return spawnDelay_; }
  int spawnChance() const noexcept { return spawnChance_; }
  // 测试夹具钩子：只改计时/概率状态，不绕过任何真实判定。
  void setTickDelayForTesting(int value) noexcept { tickDelay_ = value; }
  void setSpawnDelayForTesting(int value) noexcept { spawnDelay_ = value; }
  void setSpawnChanceForTesting(int value) noexcept { spawnChance_ = value; }

private:
  bool spawn(World &world, CustomSpawnerStats &stats);
  int tickDelay_ = 1200;
  int spawnDelay_ = 24000;
  int spawnChance_ = 25;
};

// 对应 26.1 PatrolSpawner：nextTick 归零后 += 12000 + nextInt(1200)，
// 只在白天（!hasFixedTime && skyDarken < 4）且 nextInt(5)==0 时尝试。
class PatrolSpawner {
public:
  void tick(World &world, bool spawnEnemies, CustomSpawnerStats &stats);

  int nextTick() const noexcept { return nextTick_; }
  void setNextTickForTesting(int value) noexcept { nextTick_ = value; }

private:
  bool spawnPatrolMember(World &world, Pos pos, bool leader,
                        CustomSpawnerStats &stats);
  int nextTick_ = 0;
};

// 对应 26.1 PhantomSpawner：nextTick 归零后 += (60 + nextInt(60)) * 20。
// 原版依赖玩家 TIME_SINCE_REST 统计；本仓库没有 stats 系统，因此用
// ServerPlayer::timeSinceRest 作为**受限替代**（每 tick 递增、入睡归零）。
class PhantomSpawner {
public:
  void tick(World &world, bool spawnEnemies, CustomSpawnerStats &stats);

  int nextTick() const noexcept { return nextTick_; }
  void setNextTickForTesting(int value) noexcept { nextTick_ = value; }

private:
  int nextTick_ = 0;
};

// 对应 26.1 CatSpawner：每 1200 tick 尝试一次，玩家周围 8..31 格。
// 村庄判定用「附近 32 格内存在已占用的村庄 POI（床/钟/工作站）」这一受限替代；
// 女巫小屋判定用 26.1 StructureTags.CATS_SPAWN_IN 中本仓库实际生成过的
// swamp_hut 结构（structureWithPieceAt）。两者都不满足时不生成、只计数。
class CatSpawner {
public:
  void tick(World &world, bool spawnEnemies, CustomSpawnerStats &stats);

  int nextTick() const noexcept { return nextTick_; }
  void setNextTickForTesting(int value) noexcept { nextTick_ = value; }

private:
  void spawnCat(World &world, Pos pos, bool makePersistent,
                CustomSpawnerStats &stats);
  int nextTick_ = 0;
};

// 对应 26.1 VillageSiege。原版依赖：
//   * level.isBrightOutside() / clockManager().isAtTimeMarker(ROLL_VILLAGE_SIEGE)
//   * level.isVillage(pos)（POI DistanceTracker）
//   * 20 只僵尸的围攻状态机
// 本仓库没有村庄 DistanceTracker 与 clock 时间标记，因此本类注册为
// **显式未实现**：只在 spawnEnemies 时计数并输出一次日志，绝不生成僵尸。
class VillageSiege {
public:
  void tick(World &world, bool spawnEnemies, CustomSpawnerStats &stats);
};

// World 按值持有的五个 spawner 与共享统计。tick 对应
// ServerLevel.tickCustomSpawners：规则的顶层门控（spawnMobs）由
// World::tickCustomSpawners 负责，各 spawner 只处理自己的规则/难度/时间门控。
struct CustomSpawnerSet {
  WanderingTraderSpawner wanderingTrader;
  PatrolSpawner patrol;
  PhantomSpawner phantom;
  CatSpawner cat;
  VillageSiege villageSiege;
  CustomSpawnerStats stats;

  void tick(World &world, bool spawnEnemies);
  void reset() {
    wanderingTrader = WanderingTraderSpawner{};
    patrol = PatrolSpawner{};
    phantom = PhantomSpawner{};
    cat = CatSpawner{};
    villageSiege = VillageSiege{};
    stats.reset();
  }
};

} // namespace redstone::worldgen
