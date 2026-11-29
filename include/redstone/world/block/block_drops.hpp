#pragma once
// 方块掉落与破坏后副作用的公共接口（对应 26.1 `Block.getDrops` /
// `Block.dropResources` / `BlockBehaviour.spawnAfterBreak`）。
//
// `BlockBehaviours::GetDropsFn` / `SpawnAfterBreakFn` 的槽位定义在 `block.hpp`；
// 本头文件只暴露经验球投放入口，供世界侧掉落包装与测试使用。

namespace redstone {

class World;
struct Pos;

/// 对应 `Block.popExperience(ServerLevel, BlockPos, int)`：按 `ExperienceOrb.award`
/// 的分档规则（`getExperienceValue`）把一个经验总量拆成若干经验球实体。
/// 调用方负责先行应用 `gameRule blockDrops` 与附魔修正。
void popBlockExperience(World &world, Pos pos, int amount);

} // namespace redstone
