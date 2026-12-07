// `LeavesBlock`（26.1 `net/minecraft/world/level/block/LeavesBlock.java`）的方块语义实现。
//
// 距离传播、衰减判定、随机刻移除与 `updateShape` / `tick` / `getStateForPlacement`
// 三个回调共用同一组算法，因此集中在同一文件；`random_tick.cpp` 只保留随机刻派发，
// `block_behaviours.cpp` 只保留回调绑定，两者互不依赖对方的内部实现。

#include "tuff/world/block/block_leaves.hpp"
#include "tuff/world/fluid/fluid.hpp"

#include <algorithm>
#include <array>
#include <string_view>

namespace tuff {
namespace {

// `Direction.values()` 的固定顺序。`updateDistance` 必须逐位照抄，
// 不能被 `UPDATE_SHAPE_ORDER` 之类的邻接顺序替换。
constexpr std::array<Direction, 6> kAllDirections{
    Direction::Down, Direction::Up, Direction::North,
    Direction::South, Direction::West, Direction::East};

std::string_view intDigitView(int value) {
  if (value < 0 || value > 9)
    return std::string_view{};
  static constexpr std::array<std::string_view, 10> kDigits{
      "0", "1", "2", "3", "4", "5", "6", "7", "8", "9"};
  return kDigits[static_cast<std::size_t>(value)];
}

int parseIntView(std::string_view view, int fallback = 0) {
  if (view.empty())
    return fallback;
  int out = 0;
  for (char c : view) {
    if (c < '0' || c > '9')
      return fallback;
    out = out * 10 + (c - '0');
  }
  return out;
}

// `BlockTags.PREVENTS_NEARBY_LEAF_DECAY`（原版只由 `#minecraft:logs` 提供）走世界级标签表，
// 以便数据包重载后仍然生效；标签缺失时按原版“不在标签内”处理。
bool preventsNearbyLeafDecay(const World &world, const BlockState &state) {
  return world.hasBlockTag(state, "minecraft:prevents_nearby_leaf_decay")
      .value_or(false);
}

} // namespace

std::optional<int> leavesOptionalDistanceAt(const World &world,
                                            const BlockState &state) {
  if (preventsNearbyLeafDecay(world, state))
    return 0;
  // 26.1 LeavesBlock.DISTANCE (1..7) is distinct from ScaffoldingBlock.DISTANCE
  // (BlockStateProperties.STABILITY_DISTANCE, 0..7); only leaf blocks carry
  // LeavesBlock.DISTANCE.
  if (state.block().isLeaves() && state.hasProperty("distance"))
    return parseIntView(state.getView("distance"), kLeavesDecayDistance);
  return std::nullopt;
}

int leavesDistanceAt(const World &world, const BlockState &state) {
  return leavesOptionalDistanceAt(world, state).value_or(kLeavesDecayDistance);
}

int leavesDistanceOf(const BlockState &state) {
  return parseIntView(state.getView("distance"), kLeavesDecayDistance);
}

// `LeavesBlock.java:106-122` 的 `updateDistance`：六个方向取最小值再加 1，
// 初值 7，取到 1 立即结束。
BlockState leavesUpdateDistance(World &world, Pos pos,
                                const BlockState &state) {
  int newDistance = kLeavesDecayDistance;
  for (Direction direction : kAllDirections) {
    newDistance = std::min(
        newDistance,
        leavesDistanceAt(world, world.getBlock(pos.relative(direction))) + 1);
    if (newDistance == 1)
      break;
  }
  return state.with("distance", intDigitView(newDistance));
}

// `LeavesBlock.java:77-79` 的 `decaying`：`persistent` 为真时永不算 distance、永不衰减。
bool leavesDecaying(const BlockState &state) {
  return state.getView("persistent") != "true" &&
         leavesDistanceOf(state) == kLeavesDecayDistance;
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
                             Direction, Pos, const BlockState &neighbor) {
  const int distanceFromNeighbor = leavesDistanceAt(world, neighbor) + 1;
  if (distanceFromNeighbor != 1 ||
      leavesDistanceOf(state) != distanceFromNeighbor)
    world.scheduleTick(pos, state.block(), 1);
  return state;
}

// `LeavesBlock.tick`（`LeavesBlock.java:81-84`）：`setBlock(pos, updateDistance(...), 3)`。
// 写回后若已经 `decaying`，这次 `setBlock` 会把该状态登记为随机刻候选；真正移除仍由
// `randomTick` 完成，与原版完全一致（`tick` 本身不 drop / 不 remove）。
void leavesTick(World &world, Pos pos, const BlockState &state, Random &) {
  world.setBlock(pos, leavesUpdateDistance(world, pos, state), 3);
}

// `LeavesBlock.getStateForPlacement`（`LeavesBlock.java:161-166`）：`persistent = true`
// + `WATERLOGGED = replacedFluidState.is(Fluids.WATER)`，随后 `updateDistance`。
BlockState leavesPlacementState(BlockState defaultState, World &world, Pos pos) {
  const bool waterlogged =
      fluidStateOf(world.getBlock(pos)).is(Fluids::water());
  BlockState state = defaultState.with("persistent", "true");
  if (state.hasProperty("waterlogged"))
    state = state.with("waterlogged", waterlogged ? "true" : "false");
  return leavesUpdateDistance(world, pos, state);
}

} // namespace tuff
