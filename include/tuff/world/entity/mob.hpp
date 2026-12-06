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
#include "tuff/world/entity/entity.hpp"
#include "tuff/world/entity/ai/control/body_rotation_control.hpp"
#include "tuff/world/entity/ai/control/jump_control.hpp"
#include "tuff/world/entity/ai/control/look_control.hpp"
#include "tuff/world/entity/ai/control/move_control.hpp"
#include "tuff/world/entity/ai/goal/goal_selector.hpp"
#include "tuff/world/entity/ai/navigation/path_navigation.hpp"
#include "tuff/world/entity/ai/pathfinder/path_type.hpp"
#include "tuff/world/entity/ai/sensing/sensing.hpp"

#include <cstdint>
#include <memory>
#include <optional>
#include <string_view>
#include <vector>

namespace tuff {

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

/// S-5：`SpawnGroupData` 的统一 C++ 形态。26.1 的 Java 版本是多态接口
/// （AgeableMobGroupData / ZombieGroupData / SpiderEffectsGroupData），本实现只用
/// 一个值类型并保留 `provided` 位区分「原版 null」与「已有组数据」。
///
/// 语义（源码对照 `AgeableMob.AgeableMobGroupData` / `Zombie.ZombieGroupData`）：
///   * 幼体只在组内已有成员（groupSize > 0）后按 babySpawnChance（默认 5%）判定；
///   * 僵尸使用自己的组数据：每个僵尸独立 5% 幼体、幼体再 5% 尝试鸡骑士；
///   * 组大小每次 finalizeSpawn 自增 1。
struct SpawnGroupData {
  bool provided = false;      // false = 原版传入 null
  bool isBaby = false;        // 僵尸组数据显式携带的幼体标记
  bool shouldSpawnBaby = true;
  float babySpawnChance = 0.05f;
  int groupSize = 0;
  bool canSpawnJockey = true;
  bool isZombieGroup = false; // Zombie.ZombieGroupData 的等价标记

  void increaseGroupSizeByOne() noexcept { ++groupSize; }
};

/// S-5：SpawnGroupData 的仓库内默认值（AgeableMob 的 5% 幼体概率）。
constexpr SpawnGroupData defaultAgeableGroupData() {
  return SpawnGroupData{true, false, true, 0.05f, 0, true, false};
}

/// 单一生物品种的默认基础属性（对应 26.1 `DefaultAttributes.java` / 各品种 `createAttributes()`）。
struct MobDefaultAttributes {
  double maxHealth = 20.0;
  double movementSpeed = 0.7;
  double followRange = 16.0;
  double attackDamage = 2.0;
  double armor = 0.0;
  double stepHeight = 0.6;
};

/// 幼体碰撞箱规则：默认按 `scale`（0.5）缩放成年体尺寸；若 `fixedWidth > 0` 则直接使用固定尺寸；
/// 若 `eyeHeightOverride >= 0` 则覆写缩放后的眼高。
struct MobBabyDimensionsSpec {
  float scale = 0.5f;
  float fixedWidth = 0.0f;
  float fixedHeight = 0.0f;
  float eyeHeightOverride = -1.0f;

  EntityDimensions resolve(const EntityDimensions &base) const noexcept {
    if (fixedWidth > 0.0f) {
      return EntityDimensions{fixedWidth, fixedHeight,
                              eyeHeightOverride >= 0.0f ? eyeHeightOverride
                                                        : fixedHeight * 0.85f,
                              false};
    }
    EntityDimensions scaled = base.scale(scale);
    if (eyeHeightOverride >= 0.0f)
      scaled = scaled.withEyeHeight(eyeHeightOverride);
    return scaled;
  }
};

/// `MobTypeSpec` 标志位掩码（代替 12 个独立 bool 字段）。
enum class MobSpecFlag : std::uint16_t {
  None = 0,
  Supported = 1u << 0,
  Ageable = 1u << 1,
  ZombieFamily = 1u << 2,
  SlimeFamily = 1u << 3,
  MagmaCube = 1u << 4,
  Piglin = 1u << 5,
  HasSlot16BabyData = 1u << 6,
  WanderingTrader = 1u << 7,
  Spider = 1u << 8,
  BreathesUnderwater = 1u << 9,
  NeverDespawns = 1u << 10,
  CatOrOcelot = 1u << 11,
};

constexpr MobSpecFlag operator|(MobSpecFlag a, MobSpecFlag b) noexcept {
  return static_cast<MobSpecFlag>(static_cast<std::uint16_t>(a) |
                                  static_cast<std::uint16_t>(b));
}

constexpr bool hasMobSpecFlag(MobSpecFlag mask, MobSpecFlag flag) noexcept {
  return (static_cast<std::uint16_t>(mask) &
          static_cast<std::uint16_t>(flag)) != 0;
}

/// 26.1 生物品种单一事实源元数据表项（按规范资源 ID 索引）。
/// 汇总受支持状态、家族标记、水下呼吸、永不清除、刷怪簇上限、刷怪尺寸缩放、幼体碰撞箱与默认基础属性，
/// 消除 `mob.cpp` / `spawn_placement.cpp` / `natural_spawner.cpp` 中多处重复的品种字符串分支。
struct MobTypeSpec {
  std::string_view id;
  MobSpecFlag flags = MobSpecFlag::None;
  int maxSpawnClusterSize = 4;
  float spawnDimensionsScale = 1.0f;
  MobBabyDimensionsSpec babyDimensions{};
  MobDefaultAttributes attributes{};

  constexpr bool has(MobSpecFlag flag) const noexcept {
    return hasMobSpecFlag(flags, flag);
  }
  constexpr bool isSupported() const noexcept { return has(MobSpecFlag::Supported); }
  constexpr bool isAgeable() const noexcept { return has(MobSpecFlag::Ageable); }
  constexpr bool isZombieFamily() const noexcept {
    return has(MobSpecFlag::ZombieFamily);
  }
  constexpr bool isSlimeFamily() const noexcept {
    return has(MobSpecFlag::SlimeFamily);
  }
  constexpr bool isMagmaCube() const noexcept { return has(MobSpecFlag::MagmaCube); }
  constexpr bool isPiglin() const noexcept { return has(MobSpecFlag::Piglin); }
  constexpr bool hasSlot16BabyData() const noexcept {
    return has(MobSpecFlag::HasSlot16BabyData);
  }
  constexpr bool isWanderingTrader() const noexcept {
    return has(MobSpecFlag::WanderingTrader);
  }
  constexpr bool isSpider() const noexcept { return has(MobSpecFlag::Spider); }
  constexpr bool breathesUnderwater() const noexcept {
    return has(MobSpecFlag::BreathesUnderwater);
  }
  constexpr bool neverDespawns() const noexcept {
    return has(MobSpecFlag::NeverDespawns);
  }
  constexpr bool isCatOrOcelot() const noexcept {
    return has(MobSpecFlag::CatOrOcelot);
  }
};

/// 按实体资源 ID（可省略 `minecraft:` 前缀）查找 `MobTypeSpec`；未登记返回 `nullptr`。
const MobTypeSpec *findMobTypeSpec(std::string_view typeId);

/// S-1 受支持的生物类型（资源 ID）。覆盖 `assets/worldgen26_1` 中全部出现在群系
/// `spawners` 与结构 `spawn_overrides` 里的生物及 S-5 特殊刷怪器生物；不在表内的实体在通用工厂里被显式拒绝，
/// 不会退化成「什么都能装」的通用实体。
const std::vector<std::string_view> &supportedMobTypeIds();

/// 判断资源 ID（可省略 `minecraft:` 前缀）是否是 S-1 受支持的生物类型。
bool isSupportedMobType(std::string_view typeId);

/// S-5：是否走 `AgeableMob.finalizeSpawn`（5% 幼体 + 通用幼体尺寸）。
bool isAgeableMobType(std::string_view typeId);
/// S-5：是否走 `Zombie.finalizeSpawn`（5% 幼体 + 0.25% 鸡骑士）。
bool isZombieFamilyMobType(std::string_view typeId);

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
  /// 对应 26.1 `AgeableMob.DATA_BABY_ID` / `Zombie.DATA_BABY_ID` / `Slime.ID_SIZE`（均为槽 16；
  /// `AbstractPiglin` 槽 16 为 `DATA_IMMUNE_TO_ZOMBIFICATION`，`Piglin.DATA_BABY_ID` 为槽 17）。
  static constexpr std::uint8_t kDataBabyId = 16;
  static constexpr std::uint8_t kDataSizeId = 16;
  static constexpr std::uint8_t kDataPiglinImmuneId = 16;
  static constexpr std::uint8_t kDataPiglinBabyId = 17;
  static constexpr std::int8_t kMobFlagNoAi = 1;
  static constexpr std::int8_t kMobFlagLeftHanded = 2;
  static constexpr std::int8_t kMobFlagAggressive = 4;
  /// `Mob.RANDOM_SPAWN_BONUS_ID`：`finalizeSpawn` 添加的追随范围永久修饰符 ID。
  static constexpr std::string_view kRandomSpawnBonusId =
      "minecraft:random_spawn_bonus";
  /// `Mob.checkDespawn` 的随机清除阈值（刻）。
  static constexpr int kNoActionTimeDespawnThreshold = 600;

  explicit Mob(std::string_view typeId);
  ~Mob() override = default;

  void ensureAiInitialized();
  bool isAiInitialized() const noexcept { return aiInitialized_; }

  GoalSelector &goalSelector() {
    ensureAiInitialized();
    return goalSelector_;
  }
  const GoalSelector &goalSelector() const noexcept { return goalSelector_; }
  GoalSelector &targetSelector() {
    ensureAiInitialized();
    return targetSelector_;
  }
  const GoalSelector &targetSelector() const noexcept {
    return targetSelector_;
  }
  MoveControl &moveControl() {
    ensureAiInitialized();
    return *moveControl_;
  }
  const MoveControl &moveControl() const {
    const_cast<Mob *>(this)->ensureAiInitialized();
    return *moveControl_;
  }
  LookControl &lookControl() {
    ensureAiInitialized();
    return *lookControl_;
  }
  const LookControl &lookControl() const {
    const_cast<Mob *>(this)->ensureAiInitialized();
    return *lookControl_;
  }
  JumpControl &jumpControl() {
    ensureAiInitialized();
    return *jumpControl_;
  }
  const JumpControl &jumpControl() const {
    const_cast<Mob *>(this)->ensureAiInitialized();
    return *jumpControl_;
  }
  BodyRotationControl &bodyRotationControl() {
    ensureAiInitialized();
    return *bodyRotationControl_;
  }
  const BodyRotationControl &bodyRotationControl() const {
    const_cast<Mob *>(this)->ensureAiInitialized();
    return *bodyRotationControl_;
  }
  PathNavigation &navigation() {
    ensureAiInitialized();
    return *navigation_;
  }
  const PathNavigation &navigation() const {
    const_cast<Mob *>(this)->ensureAiInitialized();
    return *navigation_;
  }
  Sensing &sensing() {
    ensureAiInitialized();
    return *sensing_;
  }
  const Sensing &sensing() const {
    const_cast<Mob *>(this)->ensureAiInitialized();
    return *sensing_;
  }

  const PathfindingMalusTable &pathfindingMalus() const noexcept {
    return pathfindingMalus_;
  }
  float getPathfindingMalus(PathType type) const noexcept {
    return pathfindingMalus_.get(type);
  }
  void setPathfindingMalus(PathType type, float cost) noexcept {
    pathfindingMalus_.set(type, cost);
  }

  void setSpeed(float value) noexcept override;

  /// 对应 26.1 `Entity.getLightLevelDependentMagicValue` / `Mob.isSunBurnTick` / `Mob.burnUndead`。
  float getLightLevelDependentMagicValue(const World &world) const;
  bool isSunBurnTick(World &world) const;
  void burnUndeadIfSunBurn(World &world);

  bool canBreatheUnderwater() const override;
  void spawnAnim(World &world);
  void tick(World &world) override;
  void aiStep(World &world) override;
  void serverAiStep(World &world) override;
  virtual void customServerAiStep(World &world) { (void)world; }
  virtual void ate(World &world) { (void)world; }
  bool isEffectiveAi() const override;
  /// 幼体/史莱姆尺寸统一在这里缩放；`refreshDimensions()` 在 setAge/setSize 后调用。
  EntityDimensions getDimensions(Pose pose) const override;
  void syncDataFields() override;
  bool canSerialize() const override;
  void addAdditionalSaveData(nbt::Tag &compound) const override;
  void readAdditionalSaveData(const nbt::Tag &compound) override;
  bool readAdditionalSaveDataChecked(World &world, const nbt::Tag &compound,
                                     bool &unsupported,
                                     std::string &error) override;
  const MobTypeSpec *mobSpec() const noexcept { return mobSpec_; }

  /// 对应 `Mob.checkDespawn`（26.1 `Mob.java:667-690`）。
  void checkDespawn(World &world) override;
  /// `Mob.requiresCustomPersistence` = isPassenger() || isLeashed()。
  virtual bool requiresCustomPersistence() const;
  /// `Mob.removeWhenFarAway(double)` 默认 true。
  virtual bool removeWhenFarAway(double distSqr) const;
  /// `Mob.getMaxSpawnClusterSize` 默认 4，品种覆写来自 `MobTypeSpec` 单一事实源表。
  virtual int getMaxSpawnClusterSize() const {
    return mobSpec_ ? mobSpec_->maxSpawnClusterSize : 4;
  }
  /// `Mob.isMaxGroupSizeReached` 默认 false（`SpawnPlacements` 在 S-2 使用）。
  virtual bool isMaxGroupSizeReached(int groupSize) const {
    (void)groupSize;
    return false;
  }
  /// `Mob.checkSpawnRules` 默认 true（逐品种谓词属于 S-2 `SpawnPlacements`）。
  virtual bool checkSpawnRules(World &world, EntitySpawnReason reason) const;
  /// `Mob.checkSpawnObstruction` = 包围盒内无液体 && 无阻挡实体（`Level.isUnobstructed`）。
  virtual bool checkSpawnObstruction(World &world) const;
  /// `Level.isUnobstructed(this)`：仅检查无阻挡建造的碰撞实体（水生/溺尸/炽足兽覆写 `checkSpawnObstruction` 复用）。
  bool isSpawnUnobstructed(World &world) const;

  /// 对应 `Mob.finalizeSpawn`：记录生成原因、5% 左手、追随范围三角分布加成。
  /// 兼容重载：内部用当前难度与空组数据调用下面的 S-5 版本。
  void finalizeSpawn(World &world, EntitySpawnReason reason);
  /// 不依赖 `World` 的重载：对应 26.1 `finalizeSpawn` 里的 `level.getRandom()`。
  /// 世界生成 worker 用它在生成期随机源上推进，绝不读取主线程的 `World::random`（S-3）。
  void finalizeSpawn(Random &random, EntitySpawnReason reason);
  /// S-5：可接收/返回组数据的运行期版本（`level.getCurrentDifficultyAt` 由 World 提供）。
  /// 派生类通过虚分发覆写各自生成后行为（如 `AgeableMob` / `Slime` / `Spider` / `Zombie`）。
  virtual SpawnGroupData finalizeSpawn(World &world, SpawnGroupData groupData,
                                       EntitySpawnReason reason);
  /// S-5：世界生成 worker / 无 World 夹具的版本。
  /// 只做尺寸/幼体/左手/追随范围；骑士需要 World，因此这里不生成乘客。
  virtual SpawnGroupData finalizeSpawn(Random &random, float specialMultiplier,
                                       SpawnGroupData groupData,
                                       EntitySpawnReason reason);

  void setPersistenceRequired() noexcept { persistenceRequired = true; }
  bool isPersistenceRequired() const noexcept { return persistenceRequired; }
  bool isNoAi() const noexcept {
    return (cachedMobFlags_ & kMobFlagNoAi) != 0;
  }
  void setNoAi(bool value) noexcept { setMobFlag(kMobFlagNoAi, value); }
  bool isLeftHanded() const noexcept {
    return (cachedMobFlags_ & kMobFlagLeftHanded) != 0;
  }
  void setLeftHanded(bool value) noexcept {
    setMobFlag(kMobFlagLeftHanded, value);
  }
  /// S-1 只记录拴绳状态（豁免清除），绳的物理连接属于 S-5。
  bool isLeashed() const noexcept { return leashed; }
  void setLeashed(bool value) noexcept {
    leashed = value;
    if (!value)
      leashHolderUuid_.reset();
  }
  const std::optional<EntityUuid> &leashHolderUuid() const noexcept {
    return leashHolderUuid_;
  }
  void setLeashHolderUuid(std::optional<EntityUuid> uuid) noexcept {
    leashHolderUuid_ = uuid;
    if (uuid.has_value())
      leashed = true;
  }
  bool canPickUpLoot() const noexcept { return canPickUpLoot_; }
  void setCanPickUpLoot(bool value) noexcept { canPickUpLoot_ = value; }
  EntitySpawnReason spawnReason() const noexcept { return spawnReason_; }
  void setSpawnReason(EntitySpawnReason reason) noexcept { spawnReason_ = reason; }

  std::shared_ptr<LivingEntity> getTarget() const;
  virtual void setTarget(std::shared_ptr<LivingEntity> target);
  bool isAggressive() const noexcept {
    return (cachedMobFlags_ & kMobFlagAggressive) != 0;
  }
  void setAggressive(bool value) noexcept {
    setMobFlag(kMobFlagAggressive, value);
  }

  bool canAttack(World &world, const LivingEntity &target) const override;
  bool canAttack(const LivingEntity &target) const override;
  virtual bool doHurtTarget(World &world, Entity &target);
  virtual bool isWithinMeleeAttackRange(const Entity &target) const;
  virtual Aabb getAttackBoundingBox(double horizontalExpansion) const;
  void lookAt(const Entity &entity, float yMax, float xMax);

  virtual int getHeadRotSpeed() const { return 10; }
  virtual int getMaxHeadXRot() const { return 40; }
  virtual int getMaxHeadYRot() const { return 75; }
  virtual int getMaxFallDistance() const;
  virtual bool canStandOnFluid(const FluidState &fluid) const {
    (void)fluid;
    return false;
  }
  /// 把头部朝向钳制在躯干朝向 ±getMaxHeadYRot() 内（对应 `Mob.clampHeadRotationToBody`）。
  void clampHeadRotationToBody();

  bool hasHome() const noexcept { return homeRadius_ != -1; }
  Pos homePosition() const noexcept { return homePosition_; }
  int homeRadius() const noexcept { return homeRadius_; }
  void setHomeTo(Pos pos, int radius) noexcept {
    homePosition_ = pos;
    homeRadius_ = radius;
  }
  void clearHome() noexcept { homeRadius_ = -1; }
  float dropChance(EquipmentSlot slot) const noexcept {
    return dropChances_[static_cast<std::size_t>(slot)];
  }
  void setDropChance(EquipmentSlot slot, float chance) noexcept {
    dropChances_[static_cast<std::size_t>(slot)] = chance;
  }
  void setGuaranteedDrop(EquipmentSlot slot) noexcept {
    setDropChance(slot, 2.0f);
  }
  void setItemSlotAndDropWhenKilled(EquipmentSlot slot, ItemStack stack);
  virtual bool canHoldItem(const ItemStack &stack) const {
    (void)stack;
    return true;
  }
  virtual bool wantsToPickUpItem(World &world, const ItemStack &stack) const {
    (void)world;
    return canHoldItem(stack);
  }
  virtual void pickUpItem(World &world, ItemEntity &itemEntity);
  ItemStack equipItemIfPossibleDefault(World &world, const ItemStack &stack);
  int getBaseExperienceReward(World &world) const override;
  bool isWithinHome(Pos pos) const noexcept;
  bool isWithinHome(Vec3 pos) const noexcept;

  bool persistenceRequired = false;
  int noActionTime = 0;
  // 对应 AgeableMob.age（负值 = 幼体）与 Slime.size。
  int age = 0;
  int size = 1;
  // 对应 WanderingTrader.despawnDelay；仅该品种使用，0 表示不计时。
  int despawnDelay = 0;

  static constexpr int kBabyStartAge = -24000;

  int getAge() const noexcept { return age; }
  /// 对应 AgeableMob.setAge：跨过 0 时刷新幼体标记与碰撞箱（由支持幼体的子类覆写）。
  virtual void setAge(int newAge);
  bool isBaby() const noexcept override { return age < 0; }
  virtual void setBaby(bool baby);
  int getSize() const noexcept { return size; }
  /// 对应 Slime.setSize(size, updateHealth)：同步尺寸、生命与岩浆怪的护甲（由 Slime/MagmaCube 覆写）。
  virtual void setSize(int newSize, bool updateHealth);
  int getDespawnDelay() const noexcept { return despawnDelay; }
  void setDespawnDelay(int value) noexcept { despawnDelay = value; }

protected:
  void onSyncedDataUpdated(std::uint8_t id) override;
  void dropCustomDeathLoot(World &world, const DamageSource &source,
                           bool killedByPlayer) override;
  int computeBaseExperienceReward(World &world, int baseXp) const;
  int xpReward_ = 0;
  virtual void registerGoals() {}
  virtual std::unique_ptr<PathNavigation> createNavigation();
  virtual std::unique_ptr<MoveControl> createMoveControl();
  virtual std::unique_ptr<LookControl> createLookControl();
  virtual std::unique_ptr<JumpControl> createJumpControl();
  virtual std::unique_ptr<BodyRotationControl> createBodyControl();
  virtual bool isAllowedAdditionalSaveField(std::string_view name) const {
    (void)name;
    return false;
  }
  int getComfortableFallDistance(float allowedDamage) const noexcept;
  Difficulty cachedDifficulty() const noexcept { return cachedDifficulty_; }
  std::shared_ptr<LivingEntity>
  asValidTarget(std::shared_ptr<LivingEntity> target) const;

  EntityDimensions resolveBabyDimensions() const;
  static void snapToMob(Mob &mob, double x, double y, double z, float yaw);

private:
  void setMobFlag(std::int8_t flag, bool value) noexcept {
    const std::int8_t next =
        value ? static_cast<std::int8_t>(cachedMobFlags_ | flag)
              : static_cast<std::int8_t>(cachedMobFlags_ & ~flag);
    if (next == cachedMobFlags_)
      return;
    cachedMobFlags_ = next;
    entityData_.set(kDataMobFlagsId, next);
  }

  /// `Ocelot.checkSpawnObstruction` 委派（避免改写 `tamable_and_pets.hpp`）。
  bool checkOcelotSpawnObstruction(World &world) const;
  /// 对应 `Mob.updateControlFlags`（`Mob.java:355-361`），每 5 刻更新目标选择控制标志。
  void updateMobControlFlags();

  const MobTypeSpec *mobSpec_ = nullptr;
  EntitySpawnReason spawnReason_ = EntitySpawnReason::Natural;
  std::int8_t cachedMobFlags_ = 0;
  bool leashed = false;
  std::optional<EntityUuid> leashHolderUuid_;
  bool canPickUpLoot_ = false;
  bool aiInitialized_ = false;
  Difficulty cachedDifficulty_ = Difficulty::Normal;
  Pos homePosition_{};
  int homeRadius_ = -1;
  GoalSelector goalSelector_;
  GoalSelector targetSelector_;
  std::unique_ptr<MoveControl> moveControl_;
  std::unique_ptr<LookControl> lookControl_;
  std::unique_ptr<JumpControl> jumpControl_;
  std::unique_ptr<BodyRotationControl> bodyRotationControl_;
  std::unique_ptr<PathNavigation> navigation_;
  std::unique_ptr<Sensing> sensing_;
  PathfindingMalusTable pathfindingMalus_;
  std::weak_ptr<LivingEntity> target_;
  std::array<float, 9> dropChances_{
      0.085f, 0.085f, 0.085f, 0.085f, 0.085f, 0.085f, 0.085f, 0.085f, 0.085f};
};

/// 通用生物工厂：按 `EntityType` 元数据构造受支持的 `Mob` 及其具体 OOP 子类。
/// 不属于 Mob 或不在 S-1 支持表内的类型返回 `nullptr`，并向 stderr 记录一行原因
///（实体层没有日志框架，且该路径只应出现在数据包/存档越界场景）。
std::shared_ptr<Mob> createMob(World &world, std::string_view typeId);

/// 不依赖 `World` 的通用工厂（S-3 世界生成 worker 使用）。
/// 语义与 `World` 版本完全相同：只按类型构造**本地**实例，不注册进任何世界容器。
/// 调用方拿到实例后要么立刻 `encodeEntityNbt` 成标签，要么丢弃；绝不把它留在全局表里。
std::shared_ptr<Mob> createMob(std::string_view typeId);

} // namespace tuff

#include "tuff/world/entity/mob/pathfinder_mob.hpp"
#include "tuff/world/entity/mob/ageable_mob.hpp"
#include "tuff/world/entity/mob/livestock.hpp"
#include "tuff/world/entity/mob/water_animal.hpp"
#include "tuff/world/entity/mob/monster.hpp"
#include "tuff/world/entity/mob/overworld_monsters.hpp"
#include "tuff/world/entity/mob/nether_mobs.hpp"
#include "tuff/world/entity/mob/piglin.hpp"
#include "tuff/world/entity/mob/end_mobs.hpp"
#include "tuff/world/entity/mob/slime.hpp"
#include "tuff/world/entity/mob/aquatic_mobs.hpp"
#include "tuff/world/entity/mob/illagers.hpp"
#include "tuff/world/entity/mob/flying_and_witch.hpp"
#include "tuff/world/entity/mob/tamable_and_pets.hpp"
#include "tuff/world/entity/mob/wave2_animals.hpp"
#include "tuff/world/entity/mob/golems.hpp"
#include "tuff/world/entity/mob/villager.hpp"
#include "tuff/world/entity/mob/npc.hpp"
#include "tuff/world/entity/mob/warden.hpp"
#include "tuff/world/entity/mob/wither.hpp"
#include "tuff/world/entity/mob/breeze.hpp"
#include "tuff/world/entity/mob/creaking.hpp"
#include "tuff/world/entity/mob/allay.hpp"
#include "tuff/world/entity/mob/sniffer.hpp"
#include "tuff/world/entity/mob/tadpole_and_nautilus.hpp"
#include "tuff/world/entity/mob/equine.hpp"
#include "tuff/world/entity/mob/happy_ghast.hpp"
#include "tuff/world/entity/mob/ender_dragon.hpp"
