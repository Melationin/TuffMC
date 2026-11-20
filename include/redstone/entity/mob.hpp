#pragma once
/// @file mob.hpp
/// @brief 26.1 生物基类 `Mob`：清除规则、生成判定、持久化标志与受支持生物的通用工厂。
///
/// **S-1 边界**：本阶段只提供「统一 `Mob` 骨架 + 关闭 AI 的物理推进」。品种差异（碰撞尺寸、
/// `MobCategory`、和平模式可见性、免疫方块）全部来自 `EntityType` 元数据，因此不为每个品种
/// 建子类；寻路、目标选择、拴绳物理、掉落表与逐品种 `DefaultAttributes` 仍是 `// TODO`，
/// 详见 docs/spawn/mob_spawning_implementation.md 的 S-1 章节。
// 与 vehicles.hpp 相同的循环包含方式：entity.hpp 末尾会再 include 本文件，
// pragma once 保证这里先展开 Entity/LivingEntity 的定义。
#include "redstone/entity.hpp"

#include <cstdint>
#include <memory>
#include <optional>
#include <string_view>
#include <vector>

namespace redstone {

/// 对应 26.1 `net.minecraft.world.entity.EntitySpawnReason`。
/// 枚举序 = Java 声明顺序；NBT 与网络协议都不携带该值，它只在服务端生命周期内传递。
enum class EntitySpawnReason : std::uint8_t {
  Natural = 0,
  ChunkGeneration,
  Spawner,
  Structure,
  Breeding,
  MobSummoned,
  Jockey,
  Event,
  Conversion,
  Reinforcement,
  Triggered,
  Bucket,
  SpawnItemUse,
  Command,
  Dispenser,
  Patrol,
  TrialSpawner,
  Load,
  DimensionTravel,
};

/// `EntitySpawnReason.isSpawner`：SPAWNER / TRIAL_SPAWNER 跳过「脚下方块 isValidSpawn」判定。
constexpr bool entitySpawnReasonIsSpawner(EntitySpawnReason reason) noexcept {
  return reason == EntitySpawnReason::Spawner ||
         reason == EntitySpawnReason::TrialSpawner;
}

/// `EntitySpawnReason.ignoresLightRequirements`：26.1 仅试炼刷怪笼忽略光照需求。
constexpr bool entitySpawnReasonIgnoresLightRequirements(
    EntitySpawnReason reason) noexcept {
  return reason == EntitySpawnReason::TrialSpawner;
}

/// S-1 受支持的生物类型（资源 ID）。覆盖 `assets/worldgen26_1` 中全部出现在群系
/// `spawners` 与结构 `spawn_overrides` 里的 50 种生物；不在表内的实体在通用工厂里被显式拒绝，
/// 不会退化成「什么都能装」的通用实体。
const std::vector<std::string_view> &supportedMobTypeIds();

/// 判断资源 ID（可省略 `minecraft:` 前缀）是否是 S-1 受支持的生物类型。
bool isSupportedMobType(std::string_view typeId);

/// 对应原版 26.1 `net.minecraft.world.entity.Mob` 的通用骨架。
///
/// 之所以把全部品种装进同一个类，是因为 S-1 尚未实现任何 AI：行为差异只剩
/// 「尺寸/分类/和平模式/免疫」这些完全由 `EntityType` 描述的部分。通用工厂
/// `createMob` 只会在 `isSupportedMobType` 通过时构造实例。
class Mob : public LivingEntity {
public:
  /// 对应 `Mob.DATA_MOB_FLAGS_ID`（26.1 为 15；ArmorStand/ServerPlayer 的 15 号槽属于
  /// 各自独立的类层级，与本类不冲突）。
  static constexpr std::uint8_t kDataMobFlagsId = 15;
  static constexpr std::int8_t kMobFlagNoAi = 1;
  static constexpr std::int8_t kMobFlagLeftHanded = 2;
  /// 对应 `Mob.DATA_MOB_FLAGS_ID` 的 aggressive 位：S-1 无目标选择器，暂不置位。
  static constexpr std::int8_t kMobFlagAggressive = 4;
  /// `Mob.RANDOM_SPAWN_BONUS_ID`：`finalizeSpawn` 添加的追随范围永久修饰符 ID。
  static constexpr std::string_view kRandomSpawnBonusId =
      "minecraft:random_spawn_bonus";
  /// `Mob.checkDespawn` 的随机清除阈值（刻）。
  static constexpr int kNoActionTimeDespawnThreshold = 600;

  explicit Mob(std::string_view typeId);

  void tick(World &world) override;
  void serverAiStep(World &world) override;
  bool isEffectiveAi() const override;
  void syncDataFields() override;

  /// 对应 `Mob.checkDespawn`（26.1 `Mob.java:667-690`）。
  void checkDespawn(World &world) override;
  /// `Mob.requiresCustomPersistence` = isPassenger() || isLeashed()。
  virtual bool requiresCustomPersistence() const;
  /// `Mob.removeWhenFarAway(double)` 默认 true。
  virtual bool removeWhenFarAway(double distSqr) const;
  /// `Mob.getMaxSpawnClusterSize` 默认 4。
  virtual int getMaxSpawnClusterSize() const { return 4; }
  /// `Mob.isMaxGroupSizeReached` 默认 false（`SpawnPlacements` 在 S-2 使用）。
  virtual bool isMaxGroupSizeReached(int groupSize) const {
    (void)groupSize;
    return false;
  }
  /// `Mob.checkSpawnRules` 默认 true（逐品种谓词属于 S-2 `SpawnPlacements`）。
  virtual bool checkSpawnRules(World &world, EntitySpawnReason reason) const;
  /// `Mob.checkSpawnObstruction` = 包围盒内无液体 && 无阻挡实体（`Level.isUnobstructed`）。
  virtual bool checkSpawnObstruction(World &world) const;

  /// 对应 `Mob.finalizeSpawn`：记录生成原因、5% 左手、追随范围三角分布加成。
  /// 返回 void：26.1 的 `SpawnGroupData` 汇总属于 S-4（群体生成）范围内的后续工作。
  void finalizeSpawn(World &world, EntitySpawnReason reason);
  /// 不依赖 `World` 的重载：对应 26.1 `finalizeSpawn` 里的 `level.getRandom()`。
  /// 世界生成 worker 用它在生成期随机源上推进，绝不读取主线程的 `World::random`（S-3）。
  void finalizeSpawn(Random &random, EntitySpawnReason reason);

  void setPersistenceRequired() noexcept { persistenceRequired = true; }
  bool isPersistenceRequired() const noexcept { return persistenceRequired; }
  bool isNoAi() const noexcept { return noAi; }
  void setNoAi(bool value) noexcept { noAi = value; }
  bool isLeftHanded() const noexcept { return leftHanded; }
  void setLeftHanded(bool value) noexcept { leftHanded = value; }
  /// S-1 只记录拴绳状态（豁免清除），绳的物理连接属于 S-5。
  bool isLeashed() const noexcept { return leashed; }
  void setLeashed(bool value) noexcept { leashed = value; }
  bool canPickUpLoot() const noexcept { return canPickUpLoot_; }
  void setCanPickUpLoot(bool value) noexcept { canPickUpLoot_ = value; }
  EntitySpawnReason spawnReason() const noexcept { return spawnReason_; }
  void setSpawnReason(EntitySpawnReason reason) noexcept { spawnReason_ = reason; }

  int getMaxHeadXRot() const { return 40; }
  int getMaxHeadYRot() const { return 75; }
  /// 把头部朝向钳制在躯干朝向 ±getMaxHeadYRot() 内（对应 `Mob.clampHeadRotationToBody`）。
  void clampHeadRotationToBody();

  bool persistenceRequired = false;
  int noActionTime = 0;

private:
  EntitySpawnReason spawnReason_ = EntitySpawnReason::Natural;
  bool leftHanded = false;
  bool leashed = false;
  bool noAi = false;
  bool canPickUpLoot_ = false;
};

/// 通用生物工厂：按 `EntityType` 元数据构造受支持的 `Mob`。
/// 不属于 Mob 或不在 S-1 支持表内的类型返回 `nullptr`，并向 stderr 记录一行原因
///（实体层没有日志框架，且该路径只应出现在数据包/存档越界场景）。
std::shared_ptr<Mob> createMob(World &world, std::string_view typeId);

/// 不依赖 `World` 的通用工厂（S-3 世界生成 worker 使用）。
/// 语义与 `World` 版本完全相同：只按类型构造**本地**实例，不注册进任何世界容器。
/// 调用方拿到实例后要么立刻 `encodeEntityNbt` 成标签，要么丢弃；绝不把它留在全局表里。
std::shared_ptr<Mob> createMob(std::string_view typeId);

} // namespace redstone
