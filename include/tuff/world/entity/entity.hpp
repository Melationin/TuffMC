#pragma once
/// @file entity.hpp
/// @brief 定义实体核心基类 `Entity`、方块内效果收集器、流体交互及基础非生物实体（掉落物、点燃的 TNT、下落方块）。
///
/// 该头文件是整个实体子系统的根基，汇总了空间分桶索引（`EntitySectionBucket` 联动）、
/// 物理碰撞、骑乘树、传送门状态机与同步元数据访问等公共契约，并在末尾统一引入各派生实体头文件。
#include "tuff/world/level/world.hpp"
#include "tuff/world/entity/entity_data.hpp"
#include "tuff/core/nbt.hpp"
#include "tuff/world/block/rail.hpp"
#include <array>
#include <cmath>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "tuff/core/hash.hpp"

namespace tuff {
template <int NX, int NY, int NZ> class LocalSectionCache;
// 以空手（无精准采集/时运/剪刀/实体上下文）评估方块的战利品掉落，供无 `World` 上下文的轻量调用使用；
// 若已持有 `World &`，请优先使用 `World::evaluateBlockLoot` / `World::dropBlockLoot`。
std::vector<ItemStack> blockDrops(const BlockState &state,
                                  Random *random = nullptr);
// 对齐 26.1 `BlockBehaviour.Properties.requiresCorrectToolForDrops` 与 `Player.hasCorrectToolForDrops`。
bool blockRequiresCorrectToolForDrops(const BlockState &state);
bool blockCanHarvestWithTool(const BlockState &state, const ItemStack &tool);
// 获取方块的物品形态 ID，用于创造模式物品栏以及矿车/活塞破坏时的掉落物生成。
std::string blockItem(const BlockState &state);
bool isReplaceable(const BlockState &state);
bool isAirState(const BlockState &state);
// 生成符合 RFC 4122 v4 且非全零的 128 位实体 UUID（拆成 4 个 int32，匹配原版 NBT 的 UUID 整数数组）。
// 线程安全：每个线程持有独立 PRNG。公开到实体层是因为世界生成 worker 在构造生成期实体时
// 必须给出可持久化的 UUID，而该路径不允许触碰 `World`（见 docs/spawn 的 S-3 章节）。
std::array<std::int32_t, 4> generateEntityUuid();

/// 原版伤害类型枚举，决定护甲减伤、无敌免疫、实体受击反馈及死亡消息语义。
enum class DamageKind {
  Generic,
  Fire,
  OnFire,
  Lava,
  HotFloor,
  Explosion,
  FallingBlock,
  Anvil,
  FallingStalactite,
  Projectile,
  Magic,
  IndirectMagic,
  Fall,
  FlyIntoWall,
  Attack,
  PlayerAttack,
  MobAttack,
  Cramming,
  Drown,
  Freeze,
  Starve,
  Cactus,
  SweetBerryBush,
  EnderPearl,
  InWall,
  OutOfBorder,
  FellOutOfWorld,
  Wither,
  GenericKill,
  LightningBolt,
  Thorns,
  MaceSmash,
  DryOut,
  Sting,
  SonicBoom
};

struct DamageSource;
class LivingEntity;
class ServerPlayer;

/// 实体移动发起方类型，用于区分自身位移与活塞/潜影盒等外部推动，决定粘滞减速与推挤限幅逻辑。
enum class MoverType : std::uint8_t {
  Self = 0,
  Player = 1,
  Piston = 2,
  ShulkerBox = 3,
  Shulker = 4,
};

/// 实体穿过方块内部时收集的内置状态效果类型（按原版每步合并去重后统一执行）。
enum class InsideBlockEffectType : std::uint8_t {
  Freeze = 0,
  ClearFreeze = 1,
  FireIgnite = 2,
  LavaIgnite = 3,
  Extinguish = 4,
};

/// 方块内部效果应用器抽象接口，用于在沿着位移轨迹遍历方块时延迟收集并按顺序调度内置效果与自定义回调。
class InsideBlockEffectApplier {
public:
  using Callback = std::function<void(Entity &, World &)>;
  virtual ~InsideBlockEffectApplier() = default;
  virtual void apply(InsideBlockEffectType type) = 0;
  virtual void runBefore(InsideBlockEffectType type, Callback effect) = 0;
  virtual void runAfter(InsideBlockEffectType type, Callback effect) = 0;
};

/// 按移动步进（step）合并方块内效果的实现类，对齐原版 `InsideBlockEffectApplier.StepBasedCollector`。
/// 之所以需要按步分批冲刷（`advanceStep` / `flushStep`），是为了在实体高速穿过多个相邻方块时，
/// 避免同一步内重复触发同一种内置效果，并保证“熄火/点火”等前后置回调严格按遍历步序执行。
class StepBasedInsideBlockEffectApplier final : public InsideBlockEffectApplier {
public:
  void advanceStep(int step);
  void applyAndClear(Entity &entity, World &world);
  void apply(InsideBlockEffectType type) override;
  void runBefore(InsideBlockEffectType type, Callback effect) override;
  void runAfter(InsideBlockEffectType type, Callback effect) override;

private:
  void flushStep();
  static constexpr std::size_t kTypeCount = 5;
  std::array<bool, kTypeCount> effectsInStep_{};
  std::array<std::vector<Callback>, kTypeCount> beforeEffectsInStep_{};
  std::array<std::vector<Callback>, kTypeCount> afterEffectsInStep_{};
  struct PendingEffect {
    bool isBuiltin = false;
    InsideBlockEffectType builtin = InsideBlockEffectType::Freeze;
    Callback callback;
  };
  std::vector<PendingEffect> finalEffects_;
  int lastStep_ = -1;
  bool hasAnyPending_ = false;
};

/// 单个流体种类（水或熔岩）在当前刻的沉浸状态与累积流速向量。
struct EntityFluidTracker {
  double height = 0.0;
  bool eyesInside = false;
  Vec3 accumulatedCurrent{};
  int currentCount = 0;

  void reset() {
    height = 0.0;
    eyesInside = false;
    accumulatedCurrent = {};
    currentCount = 0;
  }
  void accumulateCurrent(Vec3 flow) {
    accumulatedCurrent += flow;
    ++currentCount;
  }
  void applyCurrentTo(Entity &entity, double scale) const;
};

/// 聚合实体的水/熔岩浸入高度、眼部浸没标记与流体推力状态，供物理移动、溺水与熄火逻辑复用。
class EntityFluidInteraction {
public:
  void update(World &world, const Entity &entity, bool ignoreCurrent);
  void applyCurrentTo(bool lava, Entity &entity, double scale) const;
  double getFluidHeight(bool lava) const {
    return lava ? lava_.height : water_.height;
  }
  bool isInFluid(bool lava) const { return getFluidHeight(lava) > 0.0; }
  bool isEyeInFluid(bool lava) const {
    return lava ? lava_.eyesInside : water_.eyesInside;
  }

private:
  EntityFluidTracker water_;
  EntityFluidTracker lava_;
};

class Projectile;

/// 弹射物偏转策略（对应原版 26.1 `ProjectileDeflection`）。
enum class ProjectileDeflection : std::uint8_t {
  None = 0,
  Reverse = 1,
  AimDeflect = 2,
  MomentumDeflect = 3,
};

/// 所有游戏实体的抽象基类，对齐原版 26.1 `net.minecraft.world.entity.Entity`。
/// 承担位置/速度积分、方块与实体碰撞、骑乘树、传送门冷却与元数据同步等基础能力。
class Entity : public std::enable_shared_from_this<Entity> {
public:
  static constexpr int kFlagOnFire = 0;
  static constexpr int kFlagShiftKeyDown = 1;
  static constexpr int kFlagSprinting = 3;
  static constexpr int kFlagSwimming = 4;
  static constexpr int kFlagInvisible = 5;
  static constexpr int kFlagGlowing = 6;
  static constexpr int kFlagFallFlying = 7;

  static constexpr std::uint8_t kDataSharedFlagsId = 0;
  static constexpr std::uint8_t kDataAirSupplyId = 1;
  static constexpr std::uint8_t kDataCustomNameId = 2;
  static constexpr std::uint8_t kDataCustomNameVisibleId = 3;
  static constexpr std::uint8_t kDataSilentId = 4;
  static constexpr std::uint8_t kDataNoGravityId = 5;
  static constexpr std::uint8_t kDataPoseId = 6;
  static constexpr std::uint8_t kDataTicksFrozenId = 7;
  static constexpr int kTotalAirSupply = 300;
  static constexpr int kBaseTicksRequiredToFreeze = 140;
  static constexpr int kBoardingCooldown = 60;

  explicit Entity(std::string type);
  virtual ~Entity() = default;
  Entity(const Entity &) = delete;
  Entity &operator=(const Entity &) = delete;

  // TODO(perf): 高频热路径后续可评估无虚调用/静态标签或分桶批处理优化
  virtual void tick(World &world) = 0;
  virtual bool fireImmune() const;
  virtual bool hurt(World &world, DamageKind kind, float damage);
  virtual bool hurtServer(World &world, const DamageSource &source, float damage);
  virtual bool causeFallDamage(World &world, double fallDistance,
                               float damageMultiplier, DamageKind kind);
  virtual void checkFallDamage(World &world, double ya, bool onGroundNow);
  virtual bool ignoreExplosion(World &world) const;
  virtual bool ignoreExplosion(World &world, ExplosionInteraction interaction,
                               const Entity *indirectSource) const {
    (void)interaction;
    (void)indirectSource;
    return ignoreExplosion(world);
  }
  virtual std::optional<std::pair<double, double>>
  calculateHorizontalHurtKnockbackDirection(const LivingEntity &victim,
                                            const DamageSource &source) const {
    (void)victim;
    (void)source;
    return std::nullopt;
  }
  virtual void onExplosionHit(World &world, const Entity *directSource) {
    (void)world;
    (void)directSource;
  }
  virtual ProjectileDeflection deflection(const Projectile &projectile) const {
    (void)projectile;
    return tagBundle().hasTag(typeName(), EntityTypeTag::DeflectsProjectiles)
               ? ProjectileDeflection::Reverse
               : ProjectileDeflection::None;
  }
  // TODO(perf): 高频热路径后续可评估无虚调用/静态标签或分桶批处理优化
  virtual bool isPushable() const { return false; }
  virtual bool hasDynamicPushability() const noexcept { return false; }
  virtual bool isVehicleEntity() const noexcept { return false; }
  virtual bool isPickable() const { return false; }
  // TODO(perf): 高频热路径后续可评估无虚调用/静态标签或分桶批处理优化
  virtual bool canBeCollidedWith() const { return false; }
  virtual bool canCollideWith(const Entity &other) const {
    return other.canBeCollidedWith() && !isPassengerOfSameVehicle(other);
  }
  virtual bool isAlive() const { return !isRemoved(); }
  virtual bool isInWall(World &world) const;
  Random &getRandom() noexcept { return random_; }
  // TODO(perf): 高频热路径后续可评估无虚调用/静态标签或分桶批处理优化
  virtual bool isLiving() const { return false; }
  virtual bool isSpectator() const { return false; }
  virtual void doWaterSplashEffect(World &world);
  /// 对应 `Entity.checkDespawn`：基类为空实现，`Mob` 覆盖为原版清除规则。
  /// `ServerLevel.tick` 在每个实体的 tick 之前调用它（`ServerLevel.java:420-421`）。
  virtual void checkDespawn(World &world) { (void)world; }
  bool isPlayer() const noexcept { return isPlayer_; }
  // TODO(perf): 高频热路径后续可评估无虚调用/静态标签或分桶批处理优化
  virtual bool isMinecart() const { return false; }
  // TODO(perf): 高频热路径后续可评估无虚调用/静态标签或分桶批处理优化
  virtual bool isItemEntity() const { return false; }
  // 当实体可能与自身 `canBeCollidedWith()` 为假的对象发生硬碰撞时返回 `true`（例如矿车可碰撞 `isPushable()` 的生物）。
  // 该标志用于告知 `World::collectEntityCollisions` / `hasEntityCollision` 额外扫描空间桶中的 `Pushable` 位平面，
  // 从而避免为常规实体平白增加 `Pushable` 过滤分支的开销。
  // TODO(perf): 高频热路径后续可评估无虚调用/静态标签或分桶批处理优化
  virtual bool hasCustomEntityCollision() const { return false; }
  virtual bool isIgnoringBlockTriggers() const { return false; }
  virtual float maxUpStep() const { return 0.0f; }
  // TODO(perf): 高频热路径后续可评估无虚调用/静态标签或分桶批处理优化
  virtual EntityDimensions getDimensions(Pose pose) const;
  virtual void syncDataFields() {}
  /// 对应原版 `EntityType.canSerialize` 与当前受管区块持久化白名单：
  /// 玩家与尚未接入 `snapshotChunkItemEntities` 的实体返回 `false`，避免静默丢弃或误写玩家进区块实体表。
  // TODO: 待受管区块实体存储扩展至全部通用非 AI 实体后，将其对齐为原版 `EntityType.canSerialize()`（仅玩家/闪电/浮标为 false）。
  virtual bool canSerialize() const { return false; }
  /// 对应原版 `Entity.addAdditionalSaveData`：仅写入本实体子类独有的 NBT 字段（公共基类字段由编解码器统一写入）。
  virtual void addAdditionalSaveData(nbt::Tag &compound) const {
    (void)compound;
  }
  /// 对应原版 `Entity.readAdditionalSaveData`：从 NBT 复合标签恢复本实体子类独有的状态。
  virtual void readAdditionalSaveData(const nbt::Tag &compound) {
    (void)compound;
  }
  /// 严格校验版 `readAdditionalSaveData`：供通用实体编解码器区分 `Corrupt` 与 `Unsupported` 并透传详细错误。
  virtual bool readAdditionalSaveDataChecked(World &world,
                                             const nbt::Tag &compound,
                                             bool &unsupported,
                                             std::string &error) {
    (void)world;
    (void)unsupported;
    (void)error;
    readAdditionalSaveData(compound);
    return true;
  }
  /// 对应原版 `Entity.playerTouch`：玩家拾取包围盒触碰实体时回调（掉落物与经验球覆写）。
  virtual void playerTouch(World &world, ServerPlayer &player) {
    (void)world;
    (void)player;
  }
  /// 对应原版 `Entity.getYHeadRot` / `setYHeadRot`（`Entity.java:2905-2910`）：基类恒为 0，`LivingEntity` 覆写独立头部朝向。
  // TODO(perf): 高频热路径后续可评估无虚调用/静态标签或分桶批处理优化
  virtual float getYHeadRot() const noexcept { return 0.0f; }
  virtual void setYHeadRot(float value) noexcept { (void)value; }
  /// 对应原版 `Entity.interact`：玩家右键交互实体时回调（矿车与船覆写为骑乘）。
  virtual bool interact(World &world, ServerPlayer &player) {
    (void)world;
    (void)player;
    return false;
  }
  /// 对应原版 `Entity.getAddEntityPacket` 携带的整数 data 字段（例如下落方块的状态网络 ID）。
  using BlockStateIdFn = int (*)(const void *, const BlockState &);
  virtual int addEntityPacketData(BlockStateIdFn stateIdOf,
                                  const void *ctx) const {
    (void)stateIdOf;
    (void)ctx;
    return 0;
  }
  template <class Fn>
  int addEntityPacketData(const Fn &stateIdOf) const {
    return addEntityPacketData(
        [](const void *raw, const BlockState &state) -> int {
          return (*static_cast<const Fn *>(raw))(state);
        },
        &stateIdOf);
  }
  /// 对应原版 `Entity.getBlockExplosionResistance`（`Entity.java` / `MinecartTNT.java:176-182`）。
  virtual float getBlockExplosionResistance(const World &world, Pos pos,
                                            const BlockState &state,
                                            const FluidState &fluid,
                                            float resistance) const {
    (void)world;
    (void)pos;
    (void)state;
    (void)fluid;
    return resistance;
  }
  /// 对应原版 `Entity.shouldBlockExplode`（`Entity.java` / `MinecartTNT.java:185-189`）。
  virtual bool shouldBlockExplode(const World &world, Pos pos,
                                  const BlockState &state,
                                  float power) const {
    (void)world;
    (void)pos;
    (void)state;
    (void)power;
    return true;
  }

  /// 移动发声/振动发射策略（对应原版 26.1 `Entity.MovementEmission`）。
  struct MovementEmission {
    bool sounds = false;
    bool events = false;

    constexpr bool emitsAnything() const noexcept { return events || sounds; }
    constexpr bool emitsEvents() const noexcept { return events; }
    constexpr bool emitsSounds() const noexcept { return sounds; }
    constexpr bool operator==(const MovementEmission &) const noexcept =
        default;

    static const MovementEmission None;
    static const MovementEmission Sounds;
    static const MovementEmission Events;
    static const MovementEmission All;
  };

  virtual MovementEmission getMovementEmission() const;
  virtual bool isFlapping() const { return false; }
  virtual void onFlap(World &world) { (void)world; }
  virtual bool isOnRails() const { return false; }

  const EntityType &type() const { return *type_; }
  const std::string &typeName() const { return type_->name; }
  const WorldTagBundle &tagBundle() const noexcept {
    return lastWorld_ ? lastWorld_->tagBundle() : *vanillaTagBundle();
  }
  int id = 0;
  // 持久化 UUID；仅用于存档与命令引用，绝不作为运行时网络协议或追踪会话的实体 ID。
  std::array<std::int32_t, 4> uuid{};
  // `EntitySectionStorage` 空间索引缓存：记录当前实体所属区块段（`SectionPos.asLong`）
  // 以及在 `EntitySectionBucket` 紧凑数组中的精确槽位下标，便于 O(1) 原位更新或移除。
  static constexpr std::uint32_t kInvalidSectionIndex =
      std::numeric_limits<std::uint32_t>::max();
  std::uint64_t entitySection = 0;
  std::uint32_t entitySectionIndex = kInvalidSectionIndex;
  // 速度脉冲单调版本号；使每个网络追踪会话（`TrackedEntity`）都能独立观测速度变化，而不破坏其他客户端的同步状态。
  std::uint64_t motionRevision = 0;
  bool blocksBuilding = false;
  bool hurtMarked = false;
  Vec3 position;
  Vec3 oldPosition;
  Vec3 deltaMovement;
  float yaw = 0, pitch = 0;
  float oldYaw = 0, oldPitch = 0;
  int tickCount = 0;
  bool onGround = false;
  bool horizontalCollision = false;
  bool verticalCollision = false;
  bool verticalCollisionBelow = false;
  bool minorHorizontalCollision = false;
  bool noPhysics = false;
  // 缓存的骑乘/玩家状态标志：用于在实体推挤热循环、空间查询与存档遍历时直接进行 O(1) 无锁判断，
  // 避免频繁对 `weak_ptr` 执行 `lock()`/`expired()` 或依赖 `dynamic_cast`/虚函数分发。
  bool hasVehicle_ = false;
  bool hasPassengers_ = false;
  bool isPlayer_ = false;
  int remainingFireTicks = 0;
  int portalCooldown = 0;
  int boardingCooldown = 0;
  double fallDistance = 0.0;
  double moveDist = 0.0;
  double flyDist = 0.0;
  float nextStep = 1.0f;
  float nextFlap = 1.0f;
  bool isInPowderSnow = false;
  bool wasInPowderSnow = false;
  bool wasTouchingWater = false;
  bool wasEyeInWater = false;
  std::optional<Pos> mainSupportingBlockPos;
  /// 指令标签（对应原版 `Entity.tags`，由 `/tag` 与 `@e[tag=...]` 读写）。
  phmap::flat_hash_set<std::string, AnkerlStringHash, std::equal_to<>>
      commandTags;
  /// 无损保留尚未显式建模的原版实体 NBT 字段（如 `Brain` / `Team` / `leash` / `DeathLootTable`）。
  std::unique_ptr<nbt::Tag> extraNbt;

  /// 记录实体停留在下界/末地传送门或末地折跃门方块内的蓄力进度与入口位置，用于跨维度或同维度传送判定。
  struct PortalProcessState {
    bool active = false;
    PortalKind kind = PortalKind::NetherPortal;
    Pos entryPosition{};
    int portalTime = 0;
    bool insidePortalThisTick = false;
  };

  SynchedEntityData &entityData() noexcept { return entityData_; }
  const SynchedEntityData &entityData() const noexcept { return entityData_; }
  bool getSharedFlag(int flag) const noexcept {
    return (cachedSharedFlags_ & (1 << flag)) != 0;
  }
  void setSharedFlag(int flag, bool value);
  bool isOnFire() const {
    return remainingFireTicks > 0 || getSharedFlag(kFlagOnFire);
  }
  bool isShiftKeyDown() const { return getSharedFlag(kFlagShiftKeyDown); }
  bool isSteppingCarefully() const { return isShiftKeyDown(); }
  // 对应 `Entity.isDescending()`（`Entity.java:2641-2643`）：`return isShiftKeyDown()`。
  // `CollisionContext.of(entity)` / `placementContext(player)` 依赖它给
  // `isDescending()` 赋值（脚手架与细雪的碰撞形状据此判定）。
  virtual bool isDescending() const { return isShiftKeyDown(); }
  void setShiftKeyDown(bool value) { setSharedFlag(kFlagShiftKeyDown, value); }
  virtual bool isCrouching() const { return pose() == Pose::Crouching; }
  virtual bool isDiscrete() const { return isCrouching(); }
  virtual bool dampensVibrations() const { return false; }
  bool isSprinting() const { return getSharedFlag(kFlagSprinting); }
  virtual void setSprinting(bool value) { setSharedFlag(kFlagSprinting, value); }
  bool isSwimming() const { return getSharedFlag(kFlagSwimming); }
  void setSwimming(bool value) { setSharedFlag(kFlagSwimming, value); }
  bool isInvisible() const { return getSharedFlag(kFlagInvisible); }
  void setInvisible(bool value) { setSharedFlag(kFlagInvisible, value); }
  bool isGlowing() const {
    return hasGlowingTag_ || getSharedFlag(kFlagGlowing);
  }
  bool hasGlowingTag() const noexcept { return hasGlowingTag_; }
  void setGlowingTag(bool value) {
    hasGlowingTag_ = value;
    setSharedFlag(kFlagGlowing, value);
  }
  bool hasVisualFire() const noexcept { return hasVisualFire_; }
  void setHasVisualFire(bool value) {
    hasVisualFire_ = value;
    setSharedFlagOnFire(remainingFireTicks > 0);
  }
  bool isFallFlying() const { return getSharedFlag(kFlagFallFlying); }
  void setSharedFlagOnFire(bool value) {
    setSharedFlag(kFlagOnFire, value || hasVisualFire_);
  }
  bool isSilent() const noexcept { return cachedSilent_; }
  void setSilent(bool value) {
    if (value == cachedSilent_)
      return;
    cachedSilent_ = value;
    entityData_.set(kDataSilentId, value);
  }
  bool isNoGravity() const noexcept { return cachedNoGravity_; }
  void setNoGravity(bool value) {
    if (value == cachedNoGravity_)
      return;
    cachedNoGravity_ = value;
    entityData_.set(kDataNoGravityId, value);
  }
  int airSupply() const noexcept { return cachedAirSupply_; }
  virtual int maxAirSupply() const { return kTotalAirSupply; }
  void setAirSupply(int value) {
    if (value == cachedAirSupply_)
      return;
    cachedAirSupply_ = value;
    entityData_.set(kDataAirSupplyId, value);
  }
  int ticksFrozen() const noexcept { return cachedTicksFrozen_; }
  void setTicksFrozen(int value) {
    const int clamped = std::max(0, value);
    if (clamped == cachedTicksFrozen_)
      return;
    cachedTicksFrozen_ = clamped;
    entityData_.set(kDataTicksFrozenId, clamped);
  }
  virtual int ticksRequiredToFreeze() const { return kBaseTicksRequiredToFreeze; }
  virtual bool canFreeze() const {
    return !isRemoved() &&
           !tagBundle().hasTag(typeName(),
                               EntityTypeTag::FreezeImmuneEntityTypes);
  }
  float getPercentFrozen() const {
    const int ticksToFreeze = ticksRequiredToFreeze();
    if (ticksToFreeze <= 0)
      return 0.0f;
    return static_cast<float>(std::min(ticksFrozen(), ticksToFreeze)) /
           static_cast<float>(ticksToFreeze);
  }
  bool isFullyFrozen() const {
    return ticksFrozen() >= ticksRequiredToFreeze();
  }
  void clearFreeze() { setTicksFrozen(0); }
  Pose pose() const noexcept { return cachedPose_; }
  void setPose(Pose p) {
    if (p == cachedPose_)
      return;
    cachedPose_ = p;
    entityData_.set(kDataPoseId, p);
  }
  const std::optional<std::string> &customName() const {
    return entityData_.get<std::optional<std::string>>(kDataCustomNameId);
  }
  virtual void setCustomName(std::optional<std::string> name) {
    if (name.has_value())
      customNameComponent_ = nbt::Tag::makeString(*name);
    else
      customNameComponent_.reset();
    entityData_.set(kDataCustomNameId, std::move(name));
  }
  const std::optional<nbt::Tag> &customNameComponent() const noexcept {
    return customNameComponent_;
  }
  void setCustomNameComponent(std::optional<nbt::Tag> component);
  bool isCustomNameVisible() const {
    return entityData_.get<bool>(kDataCustomNameVisibleId);
  }
  void setCustomNameVisible(bool value) {
    entityData_.set(kDataCustomNameVisibleId, value);
  }

  EntityDimensions dimensions() const noexcept { return dimensions_; }
  virtual Aabb boundingBox() const;
  void syncSectionBoundingBox();
  Pos blockPosition() const noexcept {
    return Pos{static_cast<int>(std::floor(position.x)),
               static_cast<int>(std::floor(position.y)),
               static_cast<int>(std::floor(position.z))};
  }
  Vec3 eyePosition() const { return position + Vec3{0, eyeHeight(), 0}; }
  double eyeHeight() const { return eyeHeight_; }
  void refreshDimensions();
  void refreshDimensions(World &world);
  double distanceToSqr(const Vec3 &to) const;
  double distanceToSqr(const Entity &other) const {
    return distanceToSqr(other.position);
  }
  double distanceToSqr(double x, double y, double z) const {
    return distanceToSqr(Vec3{x, y, z});
  }
  void setPos(double x, double y, double z);
  void setPos(const Vec3 &pos) { setPos(pos.x, pos.y, pos.z); }
  void reapplyPosition() { setPos(position); }
  void setDeltaMovement(const Vec3 &value) { deltaMovement = value; }
  void setDeltaMovement(double x, double y, double z) {
    deltaMovement = {x, y, z};
  }
  void addDeltaMovement(const Vec3 &value) { deltaMovement += value; }
  void setOldPosAndRot() {
    oldPosition = position;
    oldYaw = yaw;
    oldPitch = pitch;
  }
  void setOnGroundWithMovement(World &world, bool ground, Vec3 movement);
  void setOnGroundWithMovement(World &world, bool ground,
                               bool horizontalCollided, Vec3 movement);
  void checkSupportingBlock(World &world, bool ground,
                            std::optional<Vec3> movement);
  bool isSupportedBy(Pos pos) const {
    return mainSupportingBlockPos.has_value() && *mainSupportingBlockPos == pos;
  }
  Pos getOnPos(World &world, float yOffset) const;
  Pos getOnPos(World &world) const { return getOnPos(world, 1.0e-5f); }
  Pos getOnPosLegacy(World &world) const { return getOnPos(world, 0.2f); }
  virtual double getBlockPosBelowOffset() const { return 0.500001; }
  virtual Pos getBlockPosBelowThatAffectsMyMovement(World &world) const {
    return getOnPos(world, static_cast<float>(getBlockPosBelowOffset()));
  }
  virtual float getBlockSpeedFactor(World &world) const;
  BlockState getInBlockState(World &world);
  virtual void onAboveBubbleColumn(World &world, bool dragDown, Pos pos);
  virtual void onInsideBubbleColumn(World &world, bool dragDown);
  void makeStuckInBlock(const BlockState &state, Vec3 multiplier);
  void resetFallDistance() { fallDistance = 0.0; }
  bool isRemoved() const { return removed_; }
  void discard();
  virtual void kill(World &world);
  virtual bool is(const Entity &other) const { return this == &other; }
  void setInvulnerable(bool value) noexcept { invulnerable = value; }
  bool isInvulnerable() const noexcept { return invulnerable; }
  virtual void onAddedToWorld(World &world) {
    lastWorld_ = &world;
    unloading_ = false;
  }
  virtual void onRemovedFromWorld(World &world) { (void)world; }
  virtual void onUnloadFromWorld(World &world) {
    unloading_ = true;
    onRemovedFromWorld(world);
  }
  virtual void onSectionChanged(World &world) { (void)world; }

  void baseTick(World &world);
  void checkBelowWorld(World &world);
  virtual void onBelowWorld(World &world);
  virtual int dimensionChangingDelay() const;
  // 26.1 Portal.getPortalTransitionTime / NetherPortalBlock.getPortalTransitionTime:
  // non-player entities transfer immediately (0); ServerPlayer overrides from World game rules.
  virtual int portalTransitionTime(const World &world) const {
    (void)world;
    return 0;
  }
  virtual bool canUsePortal(bool allowVehicles = false) const;
  virtual bool canTeleport(const World &from, const World &to) const;
  bool isOnPortalCooldown() const noexcept { return portalCooldown > 0; }
  void setPortalCooldown() { portalCooldown = dimensionChangingDelay(); }
  void setPortalCooldown(int cooldown) { portalCooldown = cooldown; }
  virtual void processPortalCooldown();
  void setAsInsidePortal(Pos pos, PortalKind kind = PortalKind::NetherPortal);
  void handlePortal(World &world);
  void applyFireBlockEffect(World &world, float fireDamage);
  void clearPortalProcess() noexcept { portalProcess_ = {}; }
  const PortalProcessState &portalProcess() const noexcept {
    return portalProcess_;
  }
  void move(World &world, MoverType moverType, Vec3 movement);
  void move(World &world, Vec3 movement, bool piston = false) {
    move(world, piston ? MoverType::Piston : MoverType::Self, movement);
  }
  void push(double x, double y, double z) {
    if (std::isfinite(x) && std::isfinite(y) && std::isfinite(z)) {
      deltaMovement.x += x;
      deltaMovement.y += y;
      deltaMovement.z += z;
      ++motionRevision;
    }
  }
  void push(const Vec3 &value);
  virtual void push(Entity &entity);
  void igniteForSeconds(float seconds);
  virtual void igniteForTicks(int ticks);
  virtual int getFireImmuneTicks() const { return 1; }
  void clearFire();
  void lavaHurt(World &world);
  void lavaIgnite(World &world);
  bool updateFluidHeightAndDoFluidPushing(World &world, bool lava);
  bool updateFluidInteraction(World &world);
  void updateSwimming();
  void applyEffectsFromBlocks(World &world);
  void applyEffectsFromBlocks(World &world, Vec3 from, Vec3 to);
  void applyEffectsFromBlocksForLastMovements(World &world);
  bool isInWater(World &world) const;
  bool isInLava(World &world) const;
  bool isInRain(const World &world) const;
  bool isInWaterOrRain(const World &world) const {
    return isInWater() || isInRain(world);
  }
  double fluidHeight(World &world, bool lava) const;
  bool isInWater() const { return fluidInteraction_.isInFluid(false); }
  bool isInLava() const { return fluidInteraction_.isInFluid(true); }
  bool isEyeInWater() const { return fluidInteraction_.isEyeInFluid(false); }
  bool isUnderWater() const { return wasEyeInWater && isInWater(); }
  virtual bool isPushedByFluid() const { return true; }
  virtual std::optional<Aabb>
  getFluidInteractionBoxForPassenger(const Entity &passenger) const {
    (void)passenger;
    return std::nullopt;
  }
  bool isFree(World &world, double dx, double dy, double dz) const;
  double fluidHeight(bool lava) const {
    return fluidInteraction_.getFluidHeight(lava);
  }
  void moveTowardsClosestSpace(World &world, double x, double y, double z);
  void spawnAtLocation(World &world, const ItemStack &stack);

  // 骑乘与载具树接口（对应原版 `Entity.java:2322-2472`）。
  void rideTick(World &world);
  virtual void positionRider(Entity &passenger);
  virtual void onPassengerTurned(Entity &passenger) { (void)passenger; }
  virtual Vec3 getVehicleAttachmentPoint(const Entity &vehicle) const;
  virtual Vec3 getPassengerRidingPosition(const Entity &passenger) const;
  virtual Vec3 getPassengerAttachmentPoint(const Entity &passenger,
                                           EntityDimensions dims,
                                           float scale) const;
  virtual bool startRiding(Entity &vehicle, bool force = false,
                           bool sendEvent = true);
  virtual void stopRiding();
  virtual Vec3 getDismountLocationForPassenger(World &world,
                                               LivingEntity &passenger) const;
  void removeVehicle();
  void ejectPassengers();
  void unRide();
  virtual bool canRide(const Entity &vehicle) const {
    (void)vehicle;
    return !isShiftKeyDown() && boardingCooldown <= 0;
  }
  virtual bool canAddPassenger(const Entity &) const {
    return passengers_.empty();
  }
  virtual bool couldAcceptPassenger() const { return true; }
  bool isPassenger() const { return hasVehicle_ && !vehicle_.expired(); }
  bool isVehicle() const noexcept { return hasPassengers_; }
  virtual bool dismountsUnderwater() const {
    return tagBundle().hasTag(typeName(), EntityTypeTag::DismountsUnderwater);
  }
  std::shared_ptr<Entity> getVehicle() const { return vehicle_.lock(); }
  std::vector<std::shared_ptr<Entity>> getPassengers() const;
  std::shared_ptr<Entity> getFirstPassenger() const;
  virtual std::shared_ptr<Entity> getControllingPassenger() const {
    return {};
  }
  // 26.1 Entity.isClientAuthoritative / isLocalInstanceAuthoritative (Entity.java:3518-3530).
  virtual bool isClientAuthoritative() const;
  bool isLocalInstanceAuthoritative() const;
  Entity &getRootVehicle();
  const Entity &getRootVehicle() const;
  bool hasPassenger(const Entity &e) const;
  bool hasIndirectPassenger(const Entity &e) const;
  int countPlayerPassengers() const;
  bool isPassengerOfSameVehicle(const Entity &other) const {
    if (!isPassenger() && !other.isPassenger())
      return false;
    return &getRootVehicle() == &other.getRootVehicle();
  }
  virtual bool isAlliedTo(const Entity *other) const {
    return other == nullptr
               ? false
               : (this == other || considersEntityAsAlly(*other) ||
                  other->considersEntityAsAlly(*this));
  }
  bool isAlliedTo(const Entity &other) const { return isAlliedTo(&other); }
  virtual bool considersEntityAsAlly(const Entity &other) const {
    (void)other;
    return false;
  }

  /// 实体单次位移片段记录，供每刻结束后沿实际轨迹统一触发方块内效果（如绊线、压力板、火与水）。
  struct Movement {
    Vec3 from;
    Vec3 to;
    std::optional<Vec3> axisDependentOriginalMovement;
  };

  /// 拴绳状态与延迟恢复载荷（对应 26.1 `Leashable.LeashData`）。
  struct LeashData {
    std::weak_ptr<Entity> leashHolder;
    std::optional<EntityUuid> delayedLeashUuid;
    std::optional<Pos> delayedLeashBlockPos;
    double angularMomentum = 0.0;
  };

  const std::optional<LeashData> &getLeashData() const noexcept {
    return leashData_;
  }
  void setLeashData(std::optional<LeashData> data) {
    leashData_ = std::move(data);
  }
  bool hasLeash() const noexcept {
    return leashData_.has_value() &&
           (!leashData_->leashHolder.expired() ||
            leashData_->delayedLeashUuid.has_value() ||
            leashData_->delayedLeashBlockPos.has_value());
  }
  virtual bool canBeLeashed() const { return false; }
  virtual double leashElasticDistance() const { return 6.0; }
  virtual double leashSnapDistance() const { return 12.0; }
  double leashDistanceTo(const Entity &other) const;
  bool canHaveALeashAttachedTo(const Entity &holder) const;
  std::shared_ptr<Entity> getLeashHolder() const;
  void setLeashedTo(Entity &holder, bool sendPacket = true);
  void dropLeash(World &world, bool sendPacket = true, bool dropLead = true);
  void removeLeash(World &world, bool sendPacket = true) {
    dropLeash(world, sendPacket, false);
  }
  virtual void tickLeash(World &world);
  virtual void notifyLeasheeRemoved(Entity &leashee) { (void)leashee; }
  std::function<void(Entity &leashee, Entity *newHolder)> onLeashChanged;

  World *lastWorldPtr() const noexcept { return lastWorld_; }
  Vec3 getLookAngle() const;
  virtual void signalTo(Vec3 target) { (void)target; }

protected:
  virtual float computeNextStep() const {
    return static_cast<float>(static_cast<int>(moveDist) + 1);
  }
  void applyMovementEmissionAndPlaySound(World &world,
                                         MovementEmission emission,
                                         Vec3 clippedMovement, Pos effectPos,
                                         const BlockState &effectState);
  void processFlappingMovement(World &world);
  virtual void onSyncedDataUpdated(std::uint8_t id);
  Vec3 collide(World &world, Vec3 movement);
  Vec3 limitPistonMovement(World &world, Vec3 movement);
  /// 当姿态或尺度变化导致碰撞箱变大时，尝试将实体挤出卡住的方块空间。
  bool fudgePositionAfterSizeChange(World &world,
                                    const EntityDimensions &previous);
  bool removed_ = false;
  bool unloading_ = false;
  bool firstTick_ = true;
  World *lastWorld_ = nullptr;
  const EntityType *type_ = nullptr;
  EntityDimensions dimensions_;
  float eyeHeight_ = 1.53f;
  SynchedEntityData entityData_;
  EntityFluidInteraction fluidInteraction_{};
  Vec3 stuckSpeedMultiplier_{};
  bool onGroundNoBlocks_ = false;
  bool hasGlowingTag_ = false;
  bool hasVisualFire_ = false;
  bool invulnerable = false;
  std::array<double, 3> pistonDeltas_{};
  std::int64_t pistonDeltasGameTime_ = -1;
  Random random_{};
  // `SynchedEntityData` 高频热字段本地缓存镜像（通过 setter 与 `onSyncedDataUpdated` 双向保持一致），
  // 避免每刻频繁读写触发 `SynchedEntityData::getItem` 线性扫描与无变化 `std::variant` 构造。
  std::int8_t cachedSharedFlags_ = 0;
  int cachedAirSupply_ = kTotalAirSupply;
  int cachedTicksFrozen_ = 0;
  Pose cachedPose_ = Pose::Standing;
  bool cachedNoGravity_ = false;
  bool cachedSilent_ = false;
  std::weak_ptr<Entity> vehicle_;
  std::vector<std::weak_ptr<Entity>> passengers_;
  std::vector<Movement> movementThisTick_;
  std::vector<Movement> finalMovementsThisTick_;
  StepBasedInsideBlockEffectApplier insideEffectCollector_;
  std::optional<BlockState> inBlockState_;
  // 以下同步方法用于原位更新 `EntitySectionBucket` 中的 SOA 缓存与全局计数：
  void syncSectionPushable() noexcept;
  void syncSectionPushState() noexcept;
  void syncSectionHardCollider() noexcept;

private:
  friend struct EntitySectionBucket;
  friend class EntitySectionStorage;
  friend class EntitySectionManager;
  friend class World;
  EntitySectionManager *levelCallback_ = nullptr;
  EntitySectionBucket *sectionBucket_ = nullptr;
  void addPassenger(Entity &passenger);
  void removePassenger(Entity &passenger);
  bool isStateClimbable(const World &world, const BlockState &state) const;
  bool vibrationAndSoundEffectsFromBlock(World &world, Pos pos,
                                         const BlockState &blockState,
                                         bool shouldSound, bool shouldVibrate,
                                         Vec3 clippedMovement);
  void applyEffectsFromBlocksList(World &world,
                                  const std::vector<Movement> &movements);
  int checkInsideBlocksSegment(World &world, Vec3 from, Vec3 to,
                               StepBasedInsideBlockEffectApplier &collector,
                               phmap::flat_hash_set<std::uint64_t> &visitedBlocks,
                               int maxIterations,
                               const LocalSectionCache<2, 2, 2> &cache);
  bool removalObserved_ = false;
  // 仅在无回调碰撞收集与解算阶段复用的临时缓冲区，避免每刻移动检测重复分配堆内存。
  std::vector<ShapeBox> movementColliders_;
  std::vector<ShapeBox> entityColliders_;
  PortalProcessState portalProcess_{};
  std::optional<LeashData> leashData_;
  std::optional<nbt::Tag> customNameComponent_;
};

inline constexpr Entity::MovementEmission Entity::MovementEmission::None{
    false, false};
inline constexpr Entity::MovementEmission Entity::MovementEmission::Sounds{
    true, false};
inline constexpr Entity::MovementEmission Entity::MovementEmission::Events{
    false, true};
inline constexpr Entity::MovementEmission Entity::MovementEmission::All{true,
                                                                        true};

inline Entity::MovementEmission Entity::getMovementEmission() const {
  return MovementEmission::All;
}

/// Clears cross-dimension AI targets, revenge/stabbed state, navigation/sensing,
/// Brain target memories, and source-world Raid membership before moving `entity`
/// out of `sourceWorld` into a different dimension.
void prepareEntityDimensionTransfer(World &sourceWorld, Entity &entity);

/// 统一实体工厂注册表：按规范或短资源 ID 构造全部已建模实体（含非 AI 实体与受支持生物）。
/// `forRestore == true` 时用于存档恢复路径，不消耗 `World::random`。
std::shared_ptr<Entity> createEntityById(World &world, std::string_view typeId,
                                         Vec3 pos = {},
                                         bool forRestore = false);
/// 判断给定资源 ID（可省略 `minecraft:` 前缀）是否已接入统一实体工厂。
bool canCreateEntityById(std::string_view typeId);
/// 返回统一实体工厂支持的所有规范实体 ID（供 `/summon` 补全与元数据校验复用）。
const std::vector<std::string_view> &registeredEntityFactoryIds();

} // namespace tuff

#include "tuff/world/entity/item/item_entity.hpp"
#include "tuff/world/entity/item/primed_tnt.hpp"
#include "tuff/world/entity/item/falling_block.hpp"
#include "tuff/world/entity/decorative_entities.hpp"
#include "tuff/world/entity/area_effect_cloud.hpp"
#include "tuff/world/entity/projectiles.hpp"
#include "tuff/world/entity/vehicles.hpp"
#include "tuff/world/entity/living_entity.hpp"
#include "tuff/world/entity/decoration/armor_stand.hpp"
#include "tuff/world/entity/mob.hpp"
#include "tuff/world/entity/player.hpp"
