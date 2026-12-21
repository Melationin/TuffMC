#pragma once
// 随机刻世界访问抽象接口：将随机刻方块逻辑（草方块蔓延、火蔓延、树苗生长、蘑菇存活等）
// 与 `World` 存储解耦，并在光照、流体或标签等系统未就绪时通过 `std::nullopt` 显式上报缺失。

#include "tuff/simulation/random_tick_access.hpp"
#include "tuff/world/level/gameevent/game_event.hpp"
#include "tuff/world/level/world.hpp"

namespace tuff {
/// 对应 `Level.environmentAttributes().getValue(EnvironmentAttributes.TURTLE_EGG_HATCH_CHANCE, pos)`：
/// 26.1 `EnvironmentAttributes.TURTLE_EGG_HATCH_CHANCE` 默认 0.002F，
/// `Timelines.OVERWORLD_DAY` 在 `[21062, 21905)` 期间通过 `EasingType.CONSTANT`
/// 与 `FloatModifier.MAXIMUM` 提升为 `1.0F`。
float turtleEggHatchChanceIn(const World &world);

struct FireOdds {
  int ignite = 0;
  int burn = 0;
};

// 对应 26.1 `FireBlock.bootStrap()` 的可燃表（含水状态下均返回 `{0, 0}`）。
FireOdds fireFlammability(const BlockState &state);

// 对应 `Level.environmentAttributes().getValue(EnvironmentAttributes.EYEBLOSSOM_OPEN, pos)`
// 的采样结果：`std::nullopt` 即 `TriState.DEFAULT`。26.1 该属性唯一的 time-based track 是
// `Timelines.OVERWORLD_DAY`（12600 -> TRUE、23401 -> FALSE，period 24000），而该 timeline
// 只挂在 `#minecraft:in_overworld`（nether/end 只含 `#minecraft:universal`）。因此：
//   * 用 Overworld 时钟的维度按 `dayTime % 24000` 在 [12600, 23401) 内为开；
//   * 其它维度返回 `TriState.DEFAULT`，`toBoolean(type.open)` 恒等于当前状态，永不切换。
// 采样语义对齐 `AttributeType.TRI_STATE` 的 `LerpFunction.ofStep(1.0F)`：`TriState`
// 不插值，关键帧之间取起始值，因此区间是左闭右开。
// 对应 `LeavesBlock.updateShape`（`LeavesBlock.java:95-104`）：邻居变化时若
// `getDistanceAt(neighbor) + 1` 与自身 `distance` 不满足“已经是 1 且邻居是原木”，
// 就排 1 刻。含水状态的水刻由 `World::updateShapeState` 统一调度。

// `EyeblossomBlock.tick` 的 `BlockBehaviours::tick` 入口（方块回调层绑定用）。
void eyeblossomTickBlock(World &world, Pos pos, const BlockState &state, Random &random);
// 对应 `LeavesBlock.tick`（`LeavesBlock.java:81-84`）：`setBlock(updateDistance(...), 3)`。
// 衰减移除只发生在 `randomTick`，`tick` 本身不 drop、不 remove。
// 对应 `LeavesBlock.getStateForPlacement`（`LeavesBlock.java:161-166`）：玩家放置的树叶
// 一律 `persistent = true`，再按邻居计算距离。


// 根据周围可燃方块朝向计算在 `pos` 放置普通火（`minecraft:fire`）时的初始附着状态。
BlockState baseFireStateForPlacement(const RandomTickAccess &level, Pos pos);
bool isSolidRenderState(const BlockState &state);
BlockState firePlacementState(World &world, Pos pos);
BlockState fireStateWithAge(World &world, Pos pos, int age);
} // namespace tuff
