#pragma once
// `LeavesBlock`（26.1 `net/minecraft/world/level/block/LeavesBlock.java`）的完整方块语义：
// 距离传播（`updateDistance`）、衰减判定（`decaying`）、随机刻移除、`updateShape` /
// `tick` / `getStateForPlacement` 三个回调入口，以及 `#prevents_nearby_leaf_decay` 查询。
//
// 之所以单独成文件而不是留在 `random_tick.cpp` 或 `block_behaviours.cpp`：
//   * 随机刻移除与三个回调共用同一组距离算法，分散到两处会各自演进出两份拷贝；
//   * 回调层与随机刻层都需要这组算法，抽出来才能保持二者互不依赖。

#include "redstone/world/block/random_tick.hpp"

namespace redstone {

/// `LeavesBlock.UPDATE_DISTANCE` / `BlockStateProperties.DISTANCE` 的最大值。
inline constexpr int kLeavesDecayDistance = 7;

/// `LeavesBlock.getOptionalDistanceAt`：命中 `#prevents_nearby_leaf_decay` 返回 0，
/// 具备 `distance` 属性时返回其值，否则返回 `std::nullopt`（原版 `OptionalInt.empty()`）。
std::optional<int> leavesOptionalDistanceAt(const World &world,
                                            const BlockState &state);

/// `LeavesBlock.getDistanceAt`：前一结果折叠为 1（`orElse(1)`）或自身距离。
/// 注意原版值域是 1..7；「贴着原木」是 1，0 只出现在 `getOptionalDistanceAt` 内部。
int leavesDistanceAt(const World &world, const BlockState &state);

/// `LeavesBlock.updateDistance`：六方向取最小距离再加 1，初值 7，取到 1 提前结束。
/// 必须沿用 `Direction.values()` 的顺序，不能替换为 `UPDATE_SHAPE_ORDER`。
BlockState leavesUpdateDistance(World &world, Pos pos, const BlockState &state);

/// `LeavesBlock.decaying`：`persistent` 为假且 `distance == 7`。
bool leavesDecaying(const BlockState &state);

/// 自身状态的 `distance` 属性读数（缺属性时按 7）。
int leavesDistanceOf(const BlockState &state);

/// 随机刻入口：`decaying` 时掉落并移除；这是树叶唯一的移除路径。
RandomTickResult leavesDecayRandomTick(RandomTickAccess &level, Pos pos,
                                       const BlockState &state,
                                       Random &random);

/// `LeavesBlock.updateShape`：邻居距离变化时排 1 刻（含水水刻由 `World` 统一调度）。
BlockState leavesUpdateShape(World &world, Pos pos, const BlockState &state,
                             Direction direction, Pos neighborPos,
                             const BlockState &neighbor);

/// `LeavesBlock.tick`：写回 `updateDistance`；不 drop、不 remove。
void leavesTick(World &world, Pos pos, const BlockState &state, Random &random);

/// `LeavesBlock.getStateForPlacement`：`persistent = true` + 按邻居计算距离。
BlockState leavesPlacementState(BlockState defaultState, World &world, Pos pos);

} // namespace redstone
