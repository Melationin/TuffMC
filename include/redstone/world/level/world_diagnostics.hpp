#pragma once
// 世界模拟层的诊断与性能统计计数器：从 `engine.hpp` 拆出以保持 `World` 接口轻量；
// 模拟逻辑从不读取这些计数器，仅用于测试夹具与基准测试观测。
#include "redstone/world/entity/mob_category.hpp"
#include <array>
#include <cstdint>

namespace redstone {

// 高度图直扫柱面的诊断计数器。生产路径默认关闭，仅测试夹具针对长跨度场景开启以验证跳过空区段效果。
struct HeightmapScanStats {
  bool enabled = false;
  std::uint64_t scans = 0;
  std::uint64_t visitedSections = 0;
  std::uint64_t skippedSections = 0;
  std::uint64_t readCells = 0;
};

// 容器/漏斗睡眠优化与传输统计计数器，用于验证空闲漏斗跳过与事件唤醒效果。
struct ContainerTickStats {
  std::uint64_t activeTicks = 0;
  std::uint64_t sleepingSkippedTicks = 0;
  std::uint64_t sleepTransitions = 0;
  std::uint64_t wakeups = 0;
  std::uint64_t cachedEmptyChecks = 0;
  std::uint64_t cachedFullChecks = 0;
  std::uint64_t cachedNoOpTransfers = 0;
};

// `ServerExplosion.calculateExplodedPositions` 的工作计数器（按 `World` 生命周期累计）。
// 模拟逻辑本身从不读取这些计数器；它们仅用于测试夹具量化单次爆炸实际触发了多少次方块探测、
// 产生了多少候选条目，以及最终排序去重丢弃了多少冗余条目。
struct ExplosionStats {
  std::uint64_t explosions = 0;
  // 未命中直映缓存而真正读取方块状态的探测次数（probe）。
  std::uint64_t probes = 0;
  // 去重前追加到待破坏列表的候选条目数（射线步进进入新位置且仍有剩余能量时记入）。
  std::uint64_t candidates = 0;
  // 经 sort + unique 后实际送入 `interactWithBlocks` 的最终破坏数。
  std::uint64_t destroyed = 0;
};

// 对应 ServerChunkCache.tickChunks 的刷怪段统计（naturalSpawnCount +
// tickSpawningChunks）。仅用于测试/S-6 诊断；模拟逻辑从不读取它。
struct NaturalSpawnStats {
  std::uint64_t ticks = 0;
  std::uint64_t skippedNoPlayers = 0;
  std::uint64_t skippedDisabled = 0;
  std::uint64_t skippedNoRegistries = 0;
  std::uint64_t stateBuilds = 0;
  std::uint64_t spawnableChunkCount = 0;
  std::uint64_t candidates = 0;
  // 当前 tick 通过过滤的刷怪类别数（对应 spawningCategories.size()）。
  std::uint64_t categories = 0;
  std::uint64_t chunksVisited = 0;
  std::uint64_t chunksSpawned = 0;
  std::uint64_t skippedNoLight = 0;
  std::uint64_t skippedNotEntityTicking = 0;
  std::uint64_t spawned = 0;
  std::array<std::uint64_t, kMobCategoryCount> categorySpawns{};
  std::uint64_t lastTickNs = 0;
  void reset() { *this = {}; }
};

struct RandomTickStats {
  std::uint64_t chunksVisited = 0;
  std::uint64_t sectionsVisited = 0;
  std::uint64_t sectionsSparsePath = 0;
  std::uint64_t sectionsDensePath = 0;
  std::uint64_t positionsProbed = 0;
  std::uint64_t blocksTicked = 0;
  std::uint64_t fluidsTicked = 0;
  std::uint64_t ticksApplied = 0;
  std::uint64_t ticksUnsupported = 0;
  std::uint64_t lastTickNs = 0;
  void reset() { *this = {}; }
};

struct WorldDiagnostics {
  HeightmapScanStats heightmapScanStats{};
  ContainerTickStats containerTickStats{};
  ExplosionStats explosionStats{};
  // `BlockGetter.traverseBlocks` 射线步进统计计数器（用途同上：量化射线裁剪调用次数与探测格数）。
  std::uint64_t clipCalls = 0;
  std::uint64_t clipCells = 0;
  NaturalSpawnStats naturalSpawnStats{};
  RandomTickStats randomTickStats{};
};

} // namespace redstone
