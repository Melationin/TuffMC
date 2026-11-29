#pragma once
// 对应 26.1 `net/minecraft/world/level/block/BonemealableBlock` 的两段式契约辅助层：
// 邻居蔓延位置搜索（`hasSpreadableNeighbourPos` / `findSpreadableNeighbourPos`）与
// 水下骨粉（`BoneMealItem.growWaterPlant`）。
#include "redstone/world/block/block.hpp"

#include <optional>

namespace redstone {

// 对应 `BonemealableBlock.hasSpreadableNeighbourPos(LevelReader, BlockPos, BlockState)`：
// 按 `Direction.Plane.HORIZONTAL` 的枚举顺序（north, east, south, west）查找第一个
// 「`isEmptyBlock` 成立且 `toPlace.canSurvive` 成立」的邻居位置。
//
// 参数取 `const World&` 以对齐原版的 `LevelReader`（只读视图）。本引擎只有一个
// `World` 类型，而 `Block::canSurvive` 需要非 const 引用，因此内部做一次
// `const_cast`——与 `Block::canSurvive` 自身的常量性限制一致，不会驱逐任何状态。
bool hasSpreadableNeighbourPos(const World &world, Pos pos,
                               const BlockState &toPlace);

// 对应 `BonemealableBlock.findSpreadableNeighbourPos(Level, BlockPos, BlockState)`：
// 与上面相同，但按 `Direction.Plane.HORIZONTAL.shuffledCopy(level.getRandom())`
// 打乱方向顺序（Fisher-Yates，取 `random.nextInt(i + 1)`）。取随机会改变随机序列，
// 因此签名保留非 const `World&`。
std::optional<Pos> findSpreadableNeighbourPos(World &world, Pos pos,
                                              const BlockState &toPlace);

// 对应 `BoneMealItem.growWaterPlant(ItemStack, Level, BlockPos, Direction)`
//（`BoneMealItem.java:83-144`）。返回 true 表示骨粉已被消耗（物品栈由调用方 shrink）。
//
// 与原版一致：本函数只在水下生效（目标格必须是满格水源），内部执行 128 次尝试，
// 依据 `#minecraft:underwater_bonemeals` / `#minecraft:wall_corals` 标签与
// `minecraft:produces_corals_from_bonemeal` 生物群系标签选择要生成的海草/珊瑚，
// 并在 `random.nextInt(10) == 0` 时催熟已存在的海草。
bool growWaterPlant(World &world, Pos pos, std::optional<Direction> clickedFace);

} // namespace redstone
