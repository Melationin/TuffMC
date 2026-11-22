#pragma once
// 26.1 生物生成位置判定层（S-2）。逐条对照的 Java 源码：
//   * world/entity/SpawnPlacementType.java / SpawnPlacementTypes.java
//   * world/level/NaturalSpawner.java:360-367（isValidEmptySpawnBlock）
//   * world/level/block/state/BlockBehaviour.java:550-551, 959-960（isValidSpawn 默认规则）
//   * world/level/block/Blocks.java 的逐方块 isValidSpawn 覆盖
//   * world/entity/EntityType.java:1409-1416（isBlockDangerous）
//   * world/level/pathfinder/NodeEvaluator.java:99-105（isBurningBlock）
//   * world/entity/monster/*.java 与 world/entity/animal/*.java 的静态 spawn 谓词
//
// 本层只做判定，不生成实体、不改动任何方块/流体/光照/红石状态：
// 碰撞、方块标签、流体、光照与红石查询全部经既有 World / BlockState API 完成。
// 未移植的逐品种谓词显式登记为保守基线并带 placeholder 标记（见实现文件与文档），
// 绝不静默返回 true。

#include "redstone/world/block/block.hpp"
#include "redstone/world/level/engine_types.hpp"
#include "redstone/world/fluid/fluid.hpp"
#include "redstone/world/chunk/heightmap.hpp"

#include <cstdint>
#include <optional>
#include <string_view>
#include <vector>

namespace redstone {

class Random;
class World;

template <int NX, int NY, int NZ> class LocalSectionCache;

namespace worldgen {
class WorldgenRegistries;
class WorldGenRegion;
} // namespace worldgen

// 对应 26.1 EntitySpawnReason（定义在 entity/mob.hpp）。此处前置声明，
// 让判定层不必反向包含实体层头文件；底层类型必须与 mob.hpp 一致。
enum class EntitySpawnReason : std::uint8_t;

// 对应 26.1 SpawnPlacementType：四种位置约束（SpawnPlacementTypes.NO_RESTRICTIONS /
// IN_WATER / IN_LAVA / ON_GROUND）。
enum class SpawnPlacementType : std::uint8_t {
  NoRestrictions = 0,
  InWater = 1,
  InLava = 2,
  OnGround = 3,
};

std::string_view spawnPlacementTypeName(SpawnPlacementType type) noexcept;
std::optional<SpawnPlacementType>
spawnPlacementTypeFromName(std::string_view name) noexcept;

// 对应 WorldBorder.isWithinBounds(BlockPos)：内置默认世界边界（中心 0，尺寸 59999968），
// 即 x/z 都落在 [-29999984, 29999984) 内。自定义世界边界尚未建模（World 没有 border 状态）。
bool isWithinWorldBorder(Pos pos) noexcept;

// 对应 Level.getFluidState(pos)：读取位置处的流体状态（含水宿主方块返回水源状态）。
FluidState spawnFluidStateAt(World &world, Pos pos);

// 对应 BlockAndLightGetter.canSeeSky / LevelReader.canSeeSkyFromBelowWater。
bool canSeeSky(World &world, Pos pos);
bool canSeeSkyFromBelowWater(World &world, Pos pos);

// 对应 Level.getBrightness(LightLayer, pos)。没有光照数据（区块未照明）时原版读到 0，
// 这里显式按 0 处理，不用合成值冒充。
int skyLightAt(World &world, Pos pos);
int blockLightAt(World &world, Pos pos);

// 对应 BlockStateBase.isCollisionShapeFullBlock(level, pos)（MOVING_PISTON 走动态形状）。
bool isCollisionShapeFullBlock(World &world, Pos pos, const BlockState &state);

// 对应 BlockStateBase.isValidSpawn(level, pos, type)（BlockBehaviour.java:550-551）：
// 默认 isFaceSturdy(UP) && lightEmission < 14，并按 Blocks.java 的逐方块覆盖修正。
bool stateIsValidSpawn(const BlockState &state, World &world, Pos pos,
                       const EntityType &type);

// 对应 NodeEvaluator.isBurningBlock：FIRE 标签、LAVA、MAGMA_BLOCK、点燃的营火、LAVA_CAULDRON。
bool isBurningBlock(const BlockState &state);

// 对应 EntityType.isBlockDangerous：immuneTo 命中返回 false；否则非 fireImmune 且
// isBurningBlock，或 wither_rose / sweet_berry_bush / cactus / powder_snow。
bool entityTypeIsBlockDangerous(const EntityType &type, const BlockState &state);

// 对应 NaturalSpawner.isValidEmptySpawnBlock。
bool isValidEmptySpawnBlock(World &world, Pos pos, const BlockState &state,
                            const FluidState &fluid, const EntityType &type);

// 对应 SpawnPlacements.isSpawnPositionOk（按注册的 SpawnPlacementType 分派）。
bool isSpawnPositionOk(World &world, Pos pos, const EntityType &type);
bool isSpawnPositionOk(World &world, Pos pos, const EntityType &type,
                       const LocalSectionCache<3, 2, 3> *cache);

// 对应 SpawnPlacementType.adjustSpawnPosition：仅 ON_GROUND 有实现（下方可寻路则下移一格）。
Pos adjustSpawnPosition(World &world, Pos pos, const EntityType &type);

// 对应 26.1 WorldgenRandom.seedSlimeChunk(chunkX, chunkZ, seed, 987234911L).nextInt(10) == 0：
// 史莱姆区块判定（S-3 的区块生成期生成与 S-4 的运行期刷怪共用）。
bool isSlimeChunk(std::int64_t worldSeed, int chunkX, int chunkZ);

// ---- 26.1 光照规则（Monster.java:86-119）----

// Monster.isDarkEnoughToSpawn：SKY > nextInt(32) 拒绝；BLOCK > limit 拒绝（limit < 15 时）；
// 否则比较 maxLocalRawBrightness(pos[, 10]) <= monsterSpawnLightTest.sample(random)。
// 雷暴分支读取 World::thundering（天气系统未实现时恒 false，见 engine.hpp 注释）。
bool isDarkEnoughToSpawn(World &world, Pos pos, Random &random);

// Monster.checkMobSpawnRules：非 SPAWNER 时必须脚下方块 isValidSpawn。
bool checkMobSpawnRules(const EntityType &type, World &world,
                        EntitySpawnReason reason, Pos pos);
// Monster.checkMonsterSpawnRules / checkAnyLightMonsterSpawnRules /
// checkSurfaceMonstersSpawnRules。
bool checkMonsterSpawnRules(const EntityType &type, World &world,
                            const worldgen::WorldgenRegistries *registries,
                            EntitySpawnReason reason, Pos pos, Random &random);
bool checkAnyLightMonsterSpawnRules(const EntityType &type, World &world,
                                    const worldgen::WorldgenRegistries *registries,
                                    EntitySpawnReason reason, Pos pos,
                                    Random &random);
bool checkSurfaceMonstersSpawnRules(const EntityType &type, World &world,
                                    const worldgen::WorldgenRegistries *registries,
                                    EntitySpawnReason reason, Pos pos,
                                    Random &random);

// 对应 Animal.checkAnimalSpawnRules：脚下方块在 animals_spawnable_on 标签、且
// getRawBrightness(pos, 0) > 8（TRIAL_SPAWNER 忽略光照需求）。
bool checkAnimalSpawnRules(const EntityType &type, World &world,
                           const worldgen::WorldgenRegistries *registries,
                           EntitySpawnReason reason, Pos pos, Random &random);

// ---- SpawnPlacements 注册表（对应 Entity/SpawnPlacements.java 的 DATA_BY_TYPE）----

// 逐品种谓词的统一签名：26.1 的 SpawnPredicate.test(EntityType, ServerLevelAccessor,
// EntitySpawnReason, BlockPos, RandomSource)。
// registries 只在需要生物群系标签的谓词里使用（Slime / PolarBear / TropicalFish）；
// 为空表示调用方没有世界生成注册表，此时这些谓词只走不依赖标签的分支（各分支上方已注明）。
using SpawnRule = bool (*)(const EntityType &type, World &world,
                           const worldgen::WorldgenRegistries *registries,
                           EntitySpawnReason reason, Pos pos, Random &random);
using SpawnRuleCached = bool (*)(const EntityType &type, World &world,
                                 const worldgen::WorldgenRegistries *registries,
                                 EntitySpawnReason reason, Pos pos,
                                 Random &random,
                                 const LocalSectionCache<3, 2, 3> *cache);

// 生成期（`WorldGenRegion`）谓词形态（S-3）。世界生成 worker 没有 `World`，
// 因此 26.1 的逐品种谓词在这里被参数化为「形态 + 脚下标签」，由 S-2 的**同一张**
// 注册表驱动，避免出现第二份逐品种表（两份表必然漂移）。
//
// `Unavailable` 表示该谓词依赖运行期 World 状态（难度 / 光照引擎 / 结构管理器），
// 在生成期**显式拒绝**而不是返回 true：26.1 的区块生成期只抽 `MobCategory.CREATURE`，
// 而 26.1 自带的 CREATURE 表只包含动物类谓词（见实现文件的登记）。数据包若把怪物
// 放进 CREATURE，该条目在生成期会被保守拒绝并记录一次，不会越权刷怪。
enum class SpawnRegionRule : std::uint8_t {
  Unavailable = 0,
  // 对应 `Animal.checkAnimalSpawnRules` / `MushroomCow` / Armadillo / Camel / Fox /
  // Frog / Goat / Parrot / Rabbit / Wolf 等：脚下 ∈ 标签 && getRawBrightness(pos, 0) > 8。
  TagAndBrightness,
  // 对应 `Axolotl`：只查脚下标签（26.1 CREATURE 表中不出现，登记以备数据包）。
  TagOnly,
  PolarBear,
  Turtle,
  Strider,
  Ocelot,
  // 未注册类型（原版 `data == null` 分支恒真）。
  AlwaysTrue,
};

struct SpawnPlacementEntry {
  std::string_view typeId;
  SpawnPlacementType placementType = SpawnPlacementType::OnGround;
  // 默认 MOTION_BLOCKING_NO_LEAVES；Parrot / Ocelot 在 26.1 注册为 MOTION_BLOCKING。
  HeightmapType heightmap = HeightmapType::MotionBlockingNoLeaves;
  SpawnRule rule = nullptr;
  SpawnRuleCached cachedRule = nullptr;
  // true = 26.1 的逐品种谓词尚未移植，登记的是保守基线 checkMobSpawnRules（脚下方块
  // isValidSpawn），并在实现文件里带 TODO(S-5)。测试与文档据此逐条列出未移植项。
  bool placeholder = false;
  // 生成期（worker）等价形态；`Unavailable` 表示生成期不可用（显式拒绝）。
  SpawnRegionRule regionRule = SpawnRegionRule::Unavailable;
  // `TagAndBrightness` / `TagOnly` 的脚下方块标签（26.1 `BlockTags` 名）。
  std::string_view spawnableTag{};
};

class SpawnPlacements {
public:
  static const SpawnPlacements &instance();

  // 未注册类型按原版默认：NO_RESTRICTIONS / MOTION_BLOCKING_NO_LEAVES / 规则恒真。
  const SpawnPlacementEntry *find(std::string_view typeId) const;
  const SpawnPlacementEntry *find(const EntityType &type) const {
    return find(type.name);
  }
  SpawnPlacementType placementType(const EntityType &type) const;
  HeightmapType heightmapType(const EntityType &type) const;
  // 原版方法名的等价别名（SpawnPlacements.getPlacementType / getHeightmapType）。
  SpawnPlacementType getPlacementType(const EntityType &type) const {
    return placementType(type);
  }
  HeightmapType getHeightmapType(const EntityType &type) const {
    return heightmapType(type);
  }
  // 对应 SpawnPlacements.checkSpawnRules：未注册类型返回 true（原版 data == null 分支）。
  bool checkSpawnRules(const EntityType &type, World &world,
                       const worldgen::WorldgenRegistries *registries,
                       EntitySpawnReason reason, Pos pos,
                       Random &random) const;
  bool checkSpawnRules(const EntityType &type, World &world,
                       const worldgen::WorldgenRegistries *registries,
                       EntitySpawnReason reason, Pos pos, Random &random,
                       const LocalSectionCache<3, 2, 3> *cache) const;
  // 生成期（worker）版本：在只读 `WorldGenRegion` 上执行同一张注册表的 regionRule 形态。
  // 生成期没有 `World`（因此没有难度/光照引擎/数据包方块标签），语义边界见实现文件。
  bool checkSpawnRulesInRegion(const EntityType &type,
                               const worldgen::WorldGenRegion &region,
                               const worldgen::WorldgenRegistries *registries,
                               EntitySpawnReason reason, Pos pos,
                               Random &random) const;
  // 便捷重载：使用 World::random（对应 NaturalSpawner 使用 level.random）。
  bool checkSpawnRules(const EntityType &type, World &world,
                       EntitySpawnReason reason, Pos pos) const;

  const std::vector<SpawnPlacementEntry> &entries() const noexcept {
    return entries_;
  }

private:
  SpawnPlacements();
  std::vector<SpawnPlacementEntry> entries_;
};

// 自由函数版本（避免调用点反复写 SpawnPlacements::instance()）。
bool spawnCheckSpawnRules(const EntityType &type, World &world,
                          const worldgen::WorldgenRegistries *registries,
                          EntitySpawnReason reason, Pos pos, Random &random);
bool spawnCheckSpawnRules(const EntityType &type, World &world,
                          const worldgen::WorldgenRegistries *registries,
                          EntitySpawnReason reason, Pos pos, Random &random,
                          const LocalSectionCache<3, 2, 3> *cache);

// 对应 SpawnPlacements.getHeightmapType：未注册类型返回 MOTION_BLOCKING_NO_LEAVES。
HeightmapType spawnHeightmapType(const EntityType &type);

// ---- 生成期（WorldGenRegion）判定入口（S-3）----
//
// 与上面的 World 版本一一对应，区别只在数据源：方块/流体/群系/光照全部经区域读取，
// 因此可以在并行生成 worker 上安全调用。生成期不存在 MOVING_PISTON，所以位置敏感的
// 动态形状（faceSturdy(World&,...) / collisionShape(World&,...)）退化为静态形状，
// 与原版 WorldGenRegion 在生成期的可观察行为一致。
bool isSpawnPositionOkInRegion(const worldgen::WorldGenRegion &region, Pos pos,
                               const EntityType &type);
Pos adjustSpawnPositionInRegion(const worldgen::WorldGenRegion &region, Pos pos,
                                const EntityType &type);
bool spawnCheckSpawnRulesInRegion(
    const EntityType &type, const worldgen::WorldGenRegion &region,
    const worldgen::WorldgenRegistries *registries, EntitySpawnReason reason,
    Pos pos, Random &random);

// 对应 Mob.getMaxSpawnClusterSize()：默认 4；26.1 的覆写值见实现
// （Ghast / Pillager = 1、马/驴/羊驼 = 6、鱼/狼 = 8）。S-4 在单点位簇循环里使用它。
int spawnClusterSize(const EntityType &type);

} // namespace redstone
