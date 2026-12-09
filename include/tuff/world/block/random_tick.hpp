#pragma once
// 随机刻世界访问抽象接口：将随机刻方块逻辑（草方块蔓延、火蔓延、树苗生长、蘑菇存活等）
// 与 `World` 存储解耦，并在光照、流体或标签等系统未就绪时通过 `std::nullopt` 显式上报缺失。

#include "tuff/world/level/gameevent/game_event.hpp"
#include "tuff/world/level/world.hpp"

namespace tuff {
// 面向未来完整 `ServerLevel` 集成的随机刻查询与写入抽象接口。
// 之所以将其抽象为虚基类而非直接耦合 `World`，一方面是为了隔离尚未完全就绪的子系统，
// 另一方面便于单元测试按场景注入轻量实现。
// 返回 `std::nullopt` 表示所需的注册表、光照、流体或标签信息当前不可用；
// 按照项目约束，决不允许用猜测值代替不可用的光照、流体或标签信息。
class RandomTickAccess {
public:
  virtual ~RandomTickAccess() = default;
  virtual BlockState getBlock(Pos pos) const = 0;
  virtual std::optional<bool> isFullFluid(Pos pos) const = 0;
  virtual std::optional<bool> isWaterFluid(Pos pos) const = 0;
  // 对应 `LightEngine.getLightBlockInto(from, to, UP, to.getLightDampening())`，
  // 计算从 `from` 向上传播到 `above` 位置时的光照衰减量。
  virtual std::optional<int> lightBlockIntoUp(BlockState from, Pos above) const = 0;
  virtual std::optional<int> maxLocalRawBrightness(Pos pos) const = 0;
  // 对应 `LevelReader.getMaxLocalRawBrightness(pos)`（含当前 `skyDarken` 天空变暗），
  // 供草方块/树苗等随机刻方块零 `dynamic_cast` 单次查表读取。
  virtual std::optional<int> darkenedMaxLocalRawBrightness(Pos pos) const {
    return maxLocalRawBrightness(pos);
  }
  virtual std::optional<bool> isSnowySetting(Pos above) const = 0;
  // 草方块/菌丝向目标位置蔓延的判定结果：区分未支持、不可蔓延、普通蔓延与带雪蔓延。
  enum class SpreadTargetResult {
    Unsupported,
    CannotSpread,
    SpreadClear,
    SpreadSnowy,
  };
  virtual std::optional<bool> canSpreadGrassSurvive(BlockState state,
                                                    Pos above) const;
  virtual SpreadTargetResult canSpreadGrassTarget(BlockState spreadDefault,
                                                  Pos targetAbove) const;
  virtual void setBlockAndUpdate(Pos pos, BlockState state) = 0;
  virtual void setBlock(Pos pos, BlockState state, int flags) = 0;
  // 当 `TreeGrower` 或世界生成尚未可用时返回 `std::nullopt`。
  virtual std::optional<bool> growSaplingTree(Pos pos, BlockState state, Random &random) = 0;
  // `MushroomBlock.canSurvive` 依赖当前原始亮度、实心不透明渲染判定以及世界级的
  // `overrides_mushroom_light_requirement` 标签；缺失时返回 `std::nullopt`。
  virtual std::optional<bool> canMushroomSurvive(Pos, BlockState) const {
    return std::nullopt;
  }
  virtual int minY() const { return -64; }
  // 含边界的最高方块 Y 坐标（对应 `LevelHeightAccessor.getMaxY`）。
  virtual int maxBlockY() const { return 319; }
  virtual bool isInsideBuildHeight(int y) const {
    return y >= minY() && y <= maxBlockY();
  }
  virtual bool isLoaded(Pos) const { return false; }
  virtual bool hasChunkAt(Pos) const { return false; }
  virtual std::optional<int> blockBrightness(Pos) const {
    return std::nullopt;
  }
  virtual std::optional<bool> hasBlockTag(BlockState, std::string_view) const {
    return std::nullopt;
  }
  virtual bool isFaceSturdy(Pos, BlockState, Direction) const { return false; }
  // 对应 `MultifaceBlock.canAttachTo(level, dirToNeighbour, neighbourPos, neighbourState)`：
  // 检查 `neighbourPos` 在 `opposite(dirToNeighbour)` 面上的支撑形状或碰撞形状是否为完整面。
  virtual bool isFaceFullBlockSupportOrCollision(Pos, BlockState,
                                                 Direction) const {
    return false;
  }
  virtual bool hasCollisionIntersecting(Pos, double, double, double, double,
                                        double, double) const {
    return false;
  }
  // 判断方块是否具备完整实心遮光渲染（受支持、可遮光且光衰减为 15）。
  virtual bool isSolidRender(BlockState state) const {
    const BlockLightProperties &lp = lightPropertiesOf(state);
    return lp.supported && lp.canOcclude && lp.dampening == 15;
  }
  virtual void removeBlock(Pos pos, bool) {
    setBlock(pos, Blocks::AIR.defaultState(), 3);
  }
  virtual void neighborChanged(Pos, const BlockRef &) {}
  virtual void scheduleTick(Pos, const BlockRef &, int) {}
  virtual void gameEvent(GameEventId, Pos, const GameEventContext &) {}
  virtual bool hasScheduledTick(Pos, const BlockRef &) const { return false; }
  virtual bool canSpreadFireAround(Pos) const { return false; }
  virtual bool spreadVinesEnabled() const { return true; }
  virtual bool waterEvaporates() const { return false; }
  virtual std::optional<bool> isRainingAt(Pos) const { return std::nullopt; }
  // 对应 `NetherPortalBlock.randomTick` 在过界/困难度/玩家距离满足时生成僵尸猪灵。
  // 无实体/维度宿主时返回 `std::nullopt`。
  virtual std::optional<bool> trySpawnNetherPortalPiglin(Pos, Random &) {
    return std::nullopt;
  }
  // 对应 `Block.dropResources(state, level, pos)`（无工具/无挖掘实体，如树叶枯萎、积雪融化）。
  // 返回 `false` 表示当前宿主不支持实体掉落。
  virtual bool dropBlockResources(Pos, const BlockState &, Random &) {
    return false;
  }
  // 对应 `Level.environmentAttributes().getValue(EnvironmentAttributes.EYEBLOSSOM_OPEN, pos)`
  // 返回的 `TriState`：`std::nullopt` 即 `TriState.DEFAULT`，调用方按原版
  // `toBoolean(fallback)` 折叠为当前开合状态。26.1 的 `EyeblossomBlock` 与
  // `FlowerPotBlock` 只读取这一个环境属性，因此本槽位不依赖通用属性系统。
  virtual std::optional<bool> eyeblossomOpen() const { return std::nullopt; }
  // 对应 `Level.environmentAttributes().getValue(EnvironmentAttributes.TURTLE_EGG_HATCH_CHANCE, pos)`：
  // 26.1 默认值为 0.002F，`Timelines.OVERWORLD_DAY` 在 [21062, 21905) 为 1.0F。
  virtual float turtleEggHatchChance() const { return 0.002f; }
  virtual void playSound(std::string_view, SoundSource, Pos, float, float) {}
  virtual void levelEventBlockState(int, Pos, const BlockState &) {}
  virtual bool spawnHatchedTurtle(Pos, int) { return false; }
  virtual bool isContainerOpen(Pos) const { return false; }
};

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
