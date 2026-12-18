// `EyeblossomBlock` / `FlowerPotBlock`（26.1 眼花昼夜切换）的方块语义实现。
//
// `randomTick`、`tick` 与花盆变体共用同一份状态机与邻近重排刻算法，因此集中在此文件；
// 采样退化为「维度 + 游戏刻」判定，理由见 `block_eyeblossom.hpp`。

#include "tuff/world/block/block_eyeblossom.hpp"
#include "tuff/simulation/blocks/leaves_and_eyeblossom_core.hpp"
#include "tuff/world/entity/entity_base.hpp"
#include "tuff/world/level/gameevent/game_event.hpp"
#include "world/block/blocks/plant_world_traits.hpp"

#include <array>
#include <cmath>

namespace tuff {
namespace {
// 26.1 的 `EyeblossomBlock` 只读取一个环境属性 `EnvironmentAttributes.EYEBLOSSOM_OPEN`
// （`EnvironmentAttributes.java:128-130`，`TriState`，默认 `TriState.DEFAULT`）。
// 该属性的唯一数据源是 `Timelines.OVERWORLD_DAY` 的 time-based track
// （`Timelines.java:142`：12600 -> TRUE、23401 -> FALSE，`period_ticks = 24000`）；
// `#minecraft:in_overworld` 是唯一引用该 timeline 的维度标签
// （`in_nether`/`in_end` 只含 `#minecraft:universal`），因此：
//   * 用 Overworld 时钟的维度按 `dayTime % 24000` 在 [12600, 23401) 内为开；
//   * 其它维度保持 `TriState.DEFAULT`，`toBoolean(type.open)` 恒等于当前状态，永不切换。
// 采样语义对齐 `AttributeType.TRI_STATE` 的 `LerpFunction.ofStep(1.0F)`：`TriState`
// 不插值，关键帧之间取起始值，因此区间是左闭右开。

bool eyeblossomIsOpenVariant(const BlockState &state) {
  return plant_sim::eyeblossomIsOpenVariant(state);
}

// `EyeblossomBlock.Type.transform()` / `FlowerPotBlock.opposite(state)`。
BlockState eyeblossomOppositeState(const BlockState &state) {
  return plant_sim::eyeblossomOppositeState(state);
}

// 属性缺省（`TriState.DEFAULT`）时折叠为 `type.open`，等价于“不切换”。
bool eyeblossomShouldBeOpen(const BlockState &state,
                            std::optional<bool> attribute) {
  return plant_sim::eyeblossomShouldBeOpen(state, attribute);
}

// `randomTick` 只拿到只读的 `RandomTickAccess`，`tick` 拿到 `World`。
// 为避免两份状态切换逻辑漂移，共享 `plant_sim::eyeblossomTryChangeStateT`。
struct RandomTickEyeblossomHost {
  RandomTickAccess &level;
  std::optional<bool> open() const { return level.eyeblossomOpen(); }
  BlockState blockAt(Pos pos) const { return level.getBlock(pos); }
  void setBlock(Pos pos, BlockState state) { level.setBlock(pos, state, 3); }
  void scheduleTick(Pos pos, const Block &block, int delay) {
    level.scheduleTick(pos, block, delay);
  }
  void gameEventBlockChange(Pos pos, const BlockState &state) {
    level.gameEvent(GameEventId::BlockChange, pos, GameEventContext::of(state));
  }
  void spawnTransformParticle(Pos, bool, Random &random) {
    // 保持与原版一致的 4 次 `nextDouble()` 消费；TODO: `RandomTickAccess` 尚未提供粒子广播接口。
    (void)random.nextDouble();
    (void)random.nextDouble();
    (void)random.nextDouble();
    (void)random.nextDouble();
  }
};

// `EyeblossomBlock.randomTick`（`EyeblossomBlock.java:57-62`）。
// 26.1 的 `randomTick` 没有 `nextInt(n) == 0` 门控：`isRandomlyTicking` 由
// `Blocks.OPEN_EYEBLOSSOM ... .randomTicks()` 决定，随机刻调度本身就是概率门。
} // namespace

RandomTickResult eyeblossomRandomTick(RandomTickAccess &level, Pos pos,
                                      const BlockState &state,
                                      Random &random) {
  RandomTickEyeblossomHost host{level};
  plant_sim::eyeblossomTryChangeStateT(host, pos, state, random);
  return RandomTickResult::Applied;
}

// `FlowerPotBlock.randomTick`（`FlowerPotBlock.java:139-155`）：同一属性判据，
// 但只替换花盆方块，不扩散、不排邻近刻。
RandomTickResult pottedEyeblossomRandomTick(RandomTickAccess &level, Pos pos,
                                            const BlockState &state,
                                            Random &random) {
  RandomTickEyeblossomHost host{level};
  const bool isOpen = eyeblossomIsOpenVariant(state);
  if (eyeblossomShouldBeOpen(state, host.open()) == isOpen)
    return RandomTickResult::Applied;
  host.setBlock(pos, eyeblossomOppositeState(state));
  host.spawnTransformParticle(pos, !isOpen, random);
  // TODO: `RandomTickAccess` 尚未提供 `playSound` 接口以播放 `longSwitchSound`。
  return RandomTickResult::Applied;
}

// `EyeblossomBlock.tick`（`EyeblossomBlock.java:64-69`）；`super.tick(...)`
// 是 `BlockBehaviour.tick` 的空实现。26.1 的 `updateShape` 没有覆写，继承
// `VegetationBlock` 的支撑检查，因此这里也不额外绑定 `updateShape`。
void eyeblossomTick(World &world, Pos pos, const BlockState &state,
                    Random &random) {
  plant_sim::eyeblossomTickWithRandomT(world, pos, state, random);
}


// `EyeblossomBlock.entityInside`（`EyeblossomBlock.java:100-115`）：
// 非和平模式下，蜜蜂接触具有 `#minecraft:bee_attractive`（且未含水）的眼花且尚未中毒时，
// 施加 25 刻中毒效果。
void eyeblossomEntityInside(World &world, Pos, const BlockState &state,
                            Entity &entity) {
  if (world.difficulty == Difficulty::Peaceful)
    return;
  if (!entity.isLiving() || entity.typeName() != "minecraft:bee")
    return;
  if (!world.hasTag(state, BlockTag::BeeAttractive) || waterloggedOf(state))
    return;
  if (state.is(Blocks::SUNFLOWER) && state.getView("half") != "upper")
    return;
  auto &bee = static_cast<LivingEntity &>(entity);
  if (!bee.hasEffect(MobEffectId::Poison)) {
    bee.addEffect(MobEffectInstance{MobEffectId::Poison, 25, 0});
  }
}

// 属性采样：随机刻抽象、方块 `tick` 与 `updateShape` 都走这唯一一份实现。
std::optional<bool> eyeblossomOpenIn(const World &world) {
  return EnvironmentAttributes::eyeblossomOpen(world.dimension(),
                                               world.dayTime());
}


} // namespace tuff
