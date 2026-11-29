#pragma once
// `EyeblossomBlock` / `FlowerPotBlock`（26.1 眼花昼夜切换）的方块语义。
//
// 原版只读取一个环境属性 `EnvironmentAttributes.EYEBLOSSOM_OPEN`，其唯一 time-based
// track 是 `Timelines.OVERWORLD_DAY`（`Timelines.java:142`：12600 -> TRUE、
// 23401 -> FALSE，period 24000），而该 timeline 只挂在 `#minecraft:in_overworld`。
// 因此本引擎不需要通用属性采样器，退化为按维度 + 游戏刻直接判定。
//
// 抽取到独立文件的原因与 `block_leaves` 相同：`randomTick`、`tick` 与花盆变体共用
// 同一份状态机与邻近重排刻算法，分散到 `random_tick.cpp` 与 `block_behaviours.cpp`
// 两处会各自演化。

#include "redstone/world/block/random_tick.hpp"

namespace redstone {

/// `EnvironmentAttributes.EYEBLOSSOM_OPEN` 的采样结果：`std::nullopt` 即
/// `TriState.DEFAULT`，调用方按原版 `toBoolean(fallback)` 折叠为当前开合状态。
///
/// 采样语义对齐 `AttributeType.TRI_STATE` 的 `LerpFunction.ofStep(1.0F)`：`TriState`
/// 不插值，关键帧之间取起始值，因此开区间为左闭右开
/// `dayTime % 24000` 落在 `[12600, 23401)`。
std::optional<bool> eyeblossomOpenIn(const World &world);

/// `EyeblossomBlock.randomTick`（`EyeblossomBlock.java:57-62`）。
RandomTickResult eyeblossomRandomTick(RandomTickAccess &level, Pos pos,
                                      const BlockState &state, Random &random);

/// `FlowerPotBlock` 中眼花变体的 `randomTick`（只换方块、不排邻近刻）。
RandomTickResult pottedEyeblossomRandomTick(RandomTickAccess &level, Pos pos,
                                            const BlockState &state,
                                            Random &random);

/// `EyeblossomBlock.tick`（`EyeblossomBlock.java:64-69`）。
void eyeblossomTick(World &world, Pos pos, const BlockState &state,
                    Random &random);

} // namespace redstone
