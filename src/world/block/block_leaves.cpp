// `LeavesBlock`（26.1 `net/minecraft/world/level/block/LeavesBlock.java`）的方块语义实现。
//
// 距离传播、衰减判定、随机刻移除与 `updateShape` / `tick` / `getStateForPlacement`
// 三个回调共用同一组算法，因此集中在同一文件；`random_tick.cpp` 只保留随机刻派发，
// `block_behaviours.cpp` 只保留回调绑定，两者互不依赖对方的内部实现。

#include "tuff/world/block/block_leaves.hpp"
#include "tuff/simulation/blocks/leaves_and_eyeblossom_core.hpp"
#include "tuff/world/fluid/fluid.hpp"
#include "world/block/blocks/plant_world_traits.hpp"

#include <algorithm>
#include <array>
#include <string_view>

namespace tuff {

std::optional<int> leavesOptionalDistanceAt(const World &world,
                                            const BlockState &state) {
  return plant_sim::leavesOptionalDistanceAtT(world, state);
}

int leavesDistanceAt(const World &world, const BlockState &state) {
  return plant_sim::leavesDistanceAtT(world, state);
}

int leavesDistanceOf(const BlockState &state) {
  return plant_sim::leavesDistanceOf(state);
}

// `LeavesBlock.java:106-122` 的 `updateDistance`：六个方向取最小值再加 1，
// 初值 7，取到 1 立即结束。
BlockState leavesUpdateDistance(World &world, Pos pos,
                                const BlockState &state) {
  return plant_sim::leavesUpdateDistanceT(world, pos, state);
}

// `LeavesBlock.java:77-79` 的 `decaying`：`persistent` 为真时永不算 distance、永不衰减。
bool leavesDecaying(const BlockState &state) {
  return plant_sim::leavesDecaying(state);
}

// `LeavesBlock.java:70-74` 的 `randomTick`：`decaying` 时 `dropResources` + `removeBlock`。
// 这是本引擎里树叶唯一的移除路径；`tick` 只写回距离，不 drop、不 remove，
// 因此不存在两套扣减。
RandomTickResult leavesDecayRandomTick(RandomTickAccess &level, Pos pos,
                                       const BlockState &state,
                                       Random &random) {
  if (!leavesDecaying(state))
    return RandomTickResult::Applied;
  if (!level.dropBlockResources(pos, state, random))
    return RandomTickResult::Unsupported;
  level.removeBlock(pos, false);
  return RandomTickResult::Applied;
}

// `LeavesBlock.updateShape`（`LeavesBlock.java:95-104`）：只在“邻居距离 +1 需要更新”时
// 排 1 刻。原版条件是 `distanceFromNeighbor != 1 || state.DISTANCE != distanceFromNeighbor`，
// 即“邻接原木（0+1=1）且自己已经是 1”时不排刻，其余一律排刻。
BlockState leavesUpdateShape(World &world, Pos pos, const BlockState &state,
                             Direction dir, Pos neighborPos,
                             const BlockState &neighbor) {
  return plant_sim::leavesUpdateShapeT(world, pos, state, dir, neighborPos,
                                       neighbor);
}

// `LeavesBlock.tick`（`LeavesBlock.java:81-84`）：`setBlock(pos, updateDistance(...), 3)`。
// 写回后若已经 `decaying`，这次 `setBlock` 会把该状态登记为随机刻候选；真正移除仍由
// `randomTick` 完成，与原版完全一致（`tick` 本身不 drop / 不 remove）。
void leavesTick(World &world, Pos pos, const BlockState &state, Random &) {
  plant_sim::leavesTickT(world, pos, state);
}

// `LeavesBlock.getStateForPlacement`（`LeavesBlock.java:161-166`）：`persistent = true`
// + `WATERLOGGED = replacedFluidState.is(Fluids.WATER)`，随后 `updateDistance`。
BlockState leavesPlacementState(BlockState defaultState, World &world, Pos pos) {
  return plant_sim::leavesPlacementStateT(defaultState, world, pos);
}

} // namespace tuff
