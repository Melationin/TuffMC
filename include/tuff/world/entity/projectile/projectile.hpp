#pragma once
/// @file projectile.hpp
/// @brief 定义弹射物实体体系（`Projectile`、箭矢家族 `AbstractArrow`/`Arrow`/`SpectralArrow`/`ThrownTrident`
/// 与投掷物 `ThrowableItemProjectile`、风弹 `WindCharge`）。
///
/// 统一实现射线碰撞检测（方块与实体）、离开发射者判定、标靶方块红石脉冲时长差异
/// 以及末影珍珠区块加载票据续期等原版 26.1 弹射物语义。

#include "tuff/core/hash.hpp"
#include "tuff/world/entity/mob_effects.hpp"
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace tuff {

/// 弹射物基类，维护发射者引用（运行时 ID 与持久化 UUID）、离体检测以及命中方块/实体分发。
class Projectile : public Entity {
public:
  explicit Projectile(std::string typeName);

  void setOwner(const Entity *owner);
  void setOwnerUuid(const std::array<std::int32_t, 4> &id) {
    ownerCache_.reset();
    ownerId_ = 0;
    ownerUuid_ = id;
  }
  Entity *getOwner(World &world) const;
  Entity *getEffectSource(World &world);
  int ownerId() const noexcept { return ownerId_; }
  const std::array<std::int32_t, 4> &ownerUuid() const noexcept {
    return ownerUuid_;
  }
  bool hasLeftOwner() const noexcept { return leftOwner_; }
  bool hasBeenShot() const noexcept { return hasBeenShot_; }

  void shoot(World &world, double dx, double dy, double dz, float velocity,
             float inaccuracy);
  void shootFromRotation(World &world, float pitch, float yaw, float roll,
                         float velocity, float inaccuracy);
  void tick(World &world) override;
  void onAboveBubbleColumn(World &world, bool dragDown, Pos pos) override;
  void onInsideBubbleColumn(World &world, bool dragDown) override;
  void addAdditionalSaveData(nbt::Tag &compound) const override;
  void readAdditionalSaveData(const nbt::Tag &compound) override;
  /// 命中标靶方块时输出的红石脉冲时长：普通投掷物为 8 刻，箭矢类覆写为 20 刻（对齐原版 `TargetBlock`）。
  virtual int targetBlockPulseTicks() const { return 8; }
  /// 对齐 26.1 `Projectile.getDimensionChangingDelay()`（`Projectile.java:386-389`）：弹射物传送门冷却为 2 刻。
  int dimensionChangingDelay() const override { return 2; }
  /// 对齐 26.1 `Projectile.calculateHorizontalHurtKnockbackDirection`（`Projectile.java:380-384`）：
  /// 始终返回当前水平速度 `(dx, dz)`（垂直入射时返回 `(0, 0)`，由 `LivingEntity::hurtServer` 走随机方向分支）。
  std::optional<std::pair<double, double>>
  calculateHorizontalHurtKnockbackDirection(
      const LivingEntity &victim, const DamageSource &source) const override;
  bool isPickable() const override {
    return !isRemoved() &&
           tagBundle().hasTag(typeName(),
                              EntityTypeTag::RedirectableProjectile);
  }
  /// 对齐 26.1 `Projectile.deflect`（`Projectile.java:272-282`）：
  /// 显式传递 `newOwner`（独立于瞄准/偏转者 `deflectingEntity`）；主动偏转（`byAttack == true`）
  /// 始终写入 `setOwner(newOwner)`（含 `nullptr` 清空旧发射者），被动偏转保持原发射者不变。
  virtual bool deflect(World &world, ProjectileDeflection deflection,
                       const Entity *deflectingEntity, const Entity *newOwner,
                       bool byAttack);
  bool deflect(World &world, ProjectileDeflection deflection,
               Entity *deflectingEntity, bool byAttack = false) {
    return deflect(world, deflection, deflectingEntity,
                   byAttack ? deflectingEntity : getOwner(world), byAttack);
  }
  bool tryDeflectEntityHit(World &world, const EntityHitResult &hit);
  ProjectileDeflection hitTargetOrDeflectSelf(World &world,
                                              const EntityHitResult &hit);
  ProjectileDeflection hitTargetOrDeflectSelf(World &world,
                                              const BlockHitResult &hit,
                                              bool isWorldBorderHit = false);
  static bool isWorldBorderClipHit(World &world, Vec3 from, Vec3 to,
                                   const BlockHitResult &hit);

protected:
  void checkLeftOwner(World &world);
  virtual bool shouldBounceOnWorldBorder() const { return false; }
  virtual void onDeflection(bool byAttack) { (void)byAttack; }
  void updateRotation();
  virtual bool canHitEntity(const Entity &target) const;
  virtual void onHitBlock(World &world, const BlockHitResult &hit);
  virtual void onHitEntity(World &world, const EntityHitResult &hit);
  // Java onHit overrides continue here after super.onHit emits PROJECTILE_LAND.
  struct Impact {
    Vec3 location;
    Entity *entity;
    const BlockHitResult *block;
  };
  virtual void afterHit(World &, const Impact &) {}

  /// 同时保存运行时 `ownerId_` 与持久化 `ownerUuid_`，使发射者查找既能在本会话 O(1) 命中，也能跨存档恢复。
  mutable std::weak_ptr<Entity> ownerCache_;
  mutable int ownerId_ = 0;
  std::array<std::int32_t, 4> ownerUuid_{};
  /// 标记弹射物是否已完全飞离发射者碰撞箱，避免发射瞬间立刻击中自身。
  bool leftOwner_ = false;
  bool leftOwnerChecked_ = false;
  bool hasBeenShot_ = false;
  int lastDeflectedById_ = 0;
};

/// 箭矢与三叉戟的抽象基类，支持插墙/插地滞留检测、1200 刻自然消失、暴击粒子标志及穿透列表。
class AbstractArrow : public Projectile {
public:
  enum class Pickup : std::uint8_t {
    Disallowed = 0,
    Allowed = 1,
    CreativeOnly = 2,
  };

  static constexpr std::uint8_t kDataFlagsId = 8;
  static constexpr std::uint8_t kDataPierceLevelId = 9;
  static constexpr std::uint8_t kDataInGroundId = 10;
  static constexpr std::uint8_t kFlagCrit = 1;
  static constexpr std::uint8_t kFlagNoPhysics = 2;

  explicit AbstractArrow(std::string typeName = "minecraft:arrow");

  void tick(World &world) override;
  void onAboveBubbleColumn(World &world, bool dragDown, Pos pos) override;
  void onInsideBubbleColumn(World &world, bool dragDown) override;
  MovementEmission getMovementEmission() const override {
    return MovementEmission::None;
  }
  void syncDataFields() override;
  void addAdditionalSaveData(nbt::Tag &compound) const override;
  void readAdditionalSaveData(const nbt::Tag &compound) override;

  bool isInGround() const noexcept { return inGround_; }
  void setInGround(bool value) {
    inGround_ = value;
    entityData_.set(kDataInGroundId, value);
  }
  bool isCritArrow() const noexcept { return crit_; }
  void setCritArrow(bool value);
  bool isNoPhysics() const noexcept { return noPhysics; }
  void setNoPhysics(bool value);
  std::uint8_t pierceLevel() const noexcept { return pierceLevel_; }
  void setPierceLevel(std::uint8_t value) {
    pierceLevel_ = value;
    entityData_.set(kDataPierceLevelId, static_cast<std::int8_t>(value));
  }
  double baseDamage() const noexcept { return baseDamage_; }
  void setBaseDamage(double damage) { baseDamage_ = damage; }
  int life() const noexcept { return life_; }
  void setLife(int value) noexcept { life_ = value; }
  int inGroundTime() const noexcept { return inGroundTime_; }
  void playerTouch(World &world, ServerPlayer &player) override;
  std::optional<Pos> inBlockPos() const noexcept { return inBlockPos_; }
  void setFiredFromWeapon(ItemStack weapon) {
    firedFromWeapon_ = std::move(weapon);
  }
  const std::optional<ItemStack> &firedFromWeapon() const noexcept {
    return firedFromWeapon_;
  }
  /// 对齐 26.1 `AbstractArrow.getWeaponItem()`：普通箭矢返回发射武器 `firedFromWeapon_`，
  /// `ThrownTrident` 覆写为返回自身 `pickupItemStack_`。
  virtual const ItemStack *weaponItem() const noexcept {
    return (firedFromWeapon_ && !firedFromWeapon_->empty())
               ? &(*firedFromWeapon_)
               : nullptr;
  }
  virtual void setPickupItemStack(ItemStack item) {
    pickupItemStack_ = std::move(item);
    if (!pickupItemStack_.empty())
      pickupItemStack_.count = 1;
  }
  const ItemStack &pickupItemStack() const noexcept { return pickupItemStack_; }

  Pickup pickup = Pickup::Disallowed;
  int shakeTime = 0;

protected:
  bool shouldBounceOnWorldBorder() const override { return true; }
  bool canHitEntity(const Entity &target) const override;
  virtual std::vector<EntityHitResult>
  findHitEntities(World &world, Vec3 from, Vec3 to) const;
  ProjectileDeflection
  hitTargetsOrDeflectSelf(World &world,
                          const std::vector<EntityHitResult> &hits);
  void onHitBlock(World &world, const BlockHitResult &hit) override;
  void onHitEntity(World &world, const EntityHitResult &hit) override;
  virtual ItemStack defaultPickupItem() const;
  virtual bool tryPickup(ServerPlayer &player);
  virtual bool shouldDespawnOnLife() const { return true; }
  void doKnockback(World &world, LivingEntity &mob,
                   const DamageSource &damageSource);
  virtual void doPostHurtEffects(World &world, LivingEntity &target) {
    (void)world;
    (void)target;
  }
  int targetBlockPulseTicks() const override { return 20; }
  /// 水中惯性系数：普通箭矢为 0.6，三叉戟覆写为 0.99 以保持水下高速飞行。
  virtual double waterInertia() const { return 0.6; }

private:
  /// 检查所嵌入的方块是否已被破坏或无碰撞支撑，若是则触发 `startFalling()` 重新受重力下落。
  bool shouldFall(const World &world) const;
  void startFalling(World &world);

  bool inGround_ = false;
  bool crit_ = false;
  std::uint8_t pierceLevel_ = 0;
  int inGroundTime_ = 0;
  int life_ = 0;
  double baseDamage_ = 2.0;
  std::optional<Pos> inBlockPos_;
  std::optional<BlockState> inBlockState_;
  std::optional<ItemStack> firedFromWeapon_;
  ItemStack pickupItemStack_;
  /// 已穿透过的实体 ID 集合，防止带有穿透附魔的箭矢在连续游戏刻中重复伤害同一目标。
  phmap::flat_hash_set<int> piercingIgnoreIds_;
};

/// 普通箭与药水箭（`minecraft:arrow`），以 `pickupItemStack_` 的 `potion_contents` 为单一真源，
/// 同步计算药水粒子颜色（`kDataEffectColorId`）、时长缩放与插地 600 刻退化。
class Arrow final : public AbstractArrow {
public:
  static constexpr std::uint8_t kDataEffectColorId = 11;

  Arrow();
  void tick(World &world) override;
  void syncDataFields() override;
  void setPickupItemStack(ItemStack item) override;
  void addEffect(MobEffectInstance effect);
  float potionDurationScale() const noexcept;
  int effectColor = -1;
  std::vector<MobEffectInstance> customEffects;

protected:
  void doPostHurtEffects(World &world, LivingEntity &target) override;

private:
  void refreshPotionStateFromPickupStack(bool recordMirror);
  std::vector<MobEffectInstance> mirroredFromPickup_;
};

/// 光灵箭（`minecraft:spectral_arrow`），命中目标后施加发光效果（默认持续 `duration` = 200 刻）。
class SpectralArrow final : public AbstractArrow {
public:
  SpectralArrow();
  void addAdditionalSaveData(nbt::Tag &compound) const override;
  void readAdditionalSaveData(const nbt::Tag &compound) override;
  int duration = 200;

protected:
  void doPostHurtEffects(World &world, LivingEntity &target) override;
  ItemStack defaultPickupItem() const override;
};

/// 投掷出的三叉戟（`minecraft:trident`），保留忠诚等级与附魔光效标志，并覆写水中阻力以在水中畅行；
/// 支持忠诚回返、引雷落雷及持久化状态保存。
class ThrownTrident final : public AbstractArrow {
public:
  static constexpr std::uint8_t kDataLoyaltyId = 11;
  static constexpr std::uint8_t kDataFoilId = 12;

  ThrownTrident();
  void tick(World &world) override;
  void syncDataFields() override;
  void setPickupItemStack(ItemStack item) override;
  const ItemStack *weaponItem() const noexcept override;
  void playerTouch(World &world, ServerPlayer &player) override;
  void addAdditionalSaveData(nbt::Tag &compound) const override;
  void readAdditionalSaveData(const nbt::Tag &compound) override;

  bool dealtDamage() const noexcept { return dealtDamage_; }
  void setDealtDamage(bool value) noexcept { dealtDamage_ = value; }

  std::uint8_t loyalty = 0;
  bool foil = false;
  int clientSideReturnTridentTickCount = 0;

protected:
  double waterInertia() const override { return 0.99; }
  bool canHitEntity(const Entity &target) const override;
  std::vector<EntityHitResult>
  findHitEntities(World &world, Vec3 from, Vec3 to) const override;
  bool shouldDespawnOnLife() const override;
  ItemStack defaultPickupItem() const override;
  bool tryPickup(ServerPlayer &player) override;
  void onHitBlock(World &world, const BlockHitResult &hit) override;
  void onHitEntity(World &world, const EntityHitResult &hit) override;

private:
  void refreshTridentEnchantState();
  void tryTriggerChanneling(World &world, Pos targetPos, bool isLightningRodBlock);
  bool dealtDamage_ = false;
};

/// 携带展示物品栈的可投掷弹射物基类（雪球、鸡蛋、末影珍珠、附魔之瓶共用）。
class ThrowableItemProjectile : public Projectile {
public:
  ThrowableItemProjectile(std::string typeName, ItemStack stack);

  static constexpr std::uint8_t kDataItemStackId = 8;

  void tick(World &world) override;
  void syncDataFields() override;
  void addAdditionalSaveData(nbt::Tag &compound) const override;
  void readAdditionalSaveData(const nbt::Tag &compound) override;

  ItemStack item;

protected:
  virtual double getDefaultGravity() const { return 0.03; }

private:
  void handleFirstTickBubbleColumn(World &world);
  void applyInertia(World &world);
};

/// 雪球（`minecraft:snowball`），命中实体造成 0 点投掷物击退/受击响应并销毁。
class Snowball final : public ThrowableItemProjectile {
public:
  Snowball();

protected:
  void afterHit(World &world, const Impact &hit) override;
  void onHitEntity(World &world, const EntityHitResult &hit) override;
};

/// 投掷出的鸡蛋（`minecraft:egg`），命中时触发 0 点投掷物受击响应并销毁。
class ThrownEgg final : public ThrowableItemProjectile {
public:
  ThrownEgg();

protected:
  void afterHit(World &world, const Impact &hit) override;
  void onHitEntity(World &world, const EntityHitResult &hit) override;

private:
  void hatchAndDiscard(World &world, Vec3 hitPos);
};

/// 投掷出的末影珍珠（`minecraft:ender_pearl`），命中时将发射者传送至落点，
/// 并通过 `ticketTimer_` / 上次区块坐标在跨越区块或每隔 39 刻时通知 `World::enderPearlTicketObserver` 续期加载票。
class ThrownEnderpearl final : public ThrowableItemProjectile {
public:
  ThrownEnderpearl();
  void tick(World &world) override;
  void onAboveBubbleColumn(World &world, bool dragDown, Pos pos) override;
  void onInsideBubbleColumn(World &world, bool dragDown) override;

protected:
  void afterHit(World &world, const Impact &hit) override;
  void onHitEntity(World &world, const EntityHitResult &hit) override;

private:
  void teleportOwnerOnHit(World &world);
  /// 距离下次续期末影珍珠区块加载票的剩余刻数，跨区块时会立即重发。
  std::int64_t ticketTimer_ = 0;
  int lastTicketChunkX_ = 0;
  int lastTicketChunkZ_ = 0;
  bool hasTicketChunk_ = false;
};

/// 附魔之瓶（`minecraft:experience_bottle`），重力 0.07，碰撞方块或实体后碎裂并按原版面额拆分生成经验球。
class ThrownExperienceBottle final : public ThrowableItemProjectile {
public:
  ThrownExperienceBottle();

protected:
  void afterHit(World &world, const Impact &hit) override;
  double getDefaultGravity() const override { return 0.07; }

private:
  void shatter(World &world, Vec3 hitLocation, Vec3 roughDirection);
};

/// 风弹抽象基类（`AbstractWindCharge`），对应原版 26.1 `AbstractWindCharge.java`：
/// 无重力直线飞行、可击中实体造成 1.0 点风爆直接伤害并触发不破坏方块的红石脉冲与击退。
class AbstractWindCharge : public Projectile {
public:
  explicit AbstractWindCharge(std::string typeName);

  void tick(World &world) override;
  using Entity::push;
  void push(double, double, double) {}

protected:
  void afterHit(World &world, const Impact &hit) override;
  bool canHitEntity(const Entity &target) const override;
  void onHitBlock(World &world, const BlockHitResult &hit) override;
  void onHitEntity(World &world, const EntityHitResult &hit) override;
  virtual void explodeAt(World &world, Vec3 pos) = 0;
};

/// 玩家风弹（`minecraft:wind_charge`），半径 1.2，生成后前 5 刻不可偏转。
class WindCharge final : public AbstractWindCharge {
public:
  WindCharge();
  void tick(World &world) override;
  using AbstractWindCharge::deflect;
  bool deflect(World &world, ProjectileDeflection deflection,
               const Entity *deflectingEntity, const Entity *newOwner,
               bool byAttack) override;

protected:
  void explodeAt(World &world, Vec3 pos) override;

private:
  /// 生成后的不可偏转保护刻数（原版默认 5 刻），防止发射瞬间被玩家自身攻击判定反弹。
  int noDeflectTicks_ = 5;
};

/// 旋风人风弹（`minecraft:breeze_wind_charge`），对应原版 26.1 `BreezeWindCharge.java`，
/// 命中后触发半径 3.0 的风爆击退与红石机关触发。
class BreezeWindCharge final : public AbstractWindCharge {
public:
  static constexpr float kBurstRadius = 3.0f;

  BreezeWindCharge();

protected:
  void explodeAt(World &world, Vec3 pos) override;
};

/// 闪电束（`minecraft:lightning_bolt`），对齐 26.1 `LightningBolt`：
/// 首刻发出雷声/撞击声与游戏事件、生成火焰、充能避雷针与清除铜块氧化层，并对范围内实体造成雷击伤害与引燃。
class LightningBolt final : public Entity {
public:
  LightningBolt();
  void tick(World &world) override;
  bool hurtServer(World &world, const DamageSource &source,
                  float damage) override;
  bool canSerialize() const override { return false; }

  void setVisualOnly(bool value) noexcept { visualOnly = value; }
  void setCause(ServerPlayer *player) noexcept { cause = player; }

  int life = 2;
  std::int64_t seed = 0;
  int flashes = 1;
  bool visualOnly = false;
  ServerPlayer *cause = nullptr;
  int blocksSetOnFire = 0;

private:
  void spawnFire(World &world, int additionalSources);
  void powerLightningRod(World &world);
  void clearCopperOnLightningStrike(World &world, Pos struckPos);
};

/// 钓鱼浮标（`minecraft:fishing_bobber`），对齐 26.1 `FishingHook`：
/// 维护飞行/钩中实体/漂浮咬钩状态机，支持开阔水域判定、诱饵与海之眷顾、收杆拉拽与战利品表垂钓。
class FishingHook final : public Projectile {
public:
  enum class State : std::uint8_t {
    Flying = 0,
    HookedInEntity = 1,
    Bobbing = 2,
  };

  static constexpr std::uint8_t kDataHookedEntityId = 8;
  static constexpr std::uint8_t kDataBitingId = 9;

  FishingHook();
  FishingHook(World &world, ServerPlayer &player, int luck = 0,
              int lureSpeed = 0);

  void tick(World &world) override;
  void onAboveBubbleColumn(World &world, bool dragDown, Pos pos) override;
  void onInsideBubbleColumn(World &world, bool dragDown) override;
  MovementEmission getMovementEmission() const override {
    return MovementEmission::None;
  }
  void syncDataFields() override;
  bool canSerialize() const override { return false; }
  bool canUsePortal(bool allowVehicles = false) const override {
    (void)allowVehicles;
    return false;
  }

  int retrieve(World &world, ItemStack &rodStack);
  bool isOpenWaterFishing() const noexcept { return openWater_; }

  State currentState = State::Flying;
  int luck = 0;
  int lureSpeed = 0;
  int nibble = 0;
  int timeUntilLured = 0;
  int timeUntilHooked = 0;
  int life = 0;
  std::optional<int> hookedInEntityId;
  bool biting = false;

protected:
  bool canHitEntity(const Entity &target) const override;
  void onHitBlock(World &world, const BlockHitResult &hit) override;
  void onHitEntity(World &world, const EntityHitResult &hit) override;

private:
  bool shouldStopFishing(World &world, ServerPlayer &owner);
  void catchingFish(World &world, Pos blockPos);
  bool calculateOpenWater(const World &world, Pos blockPos) const;
  void clearOwnerHook(World &world);

  float fishAngle_ = 0.0f;
  int outOfWaterTime_ = 0;
  bool openWater_ = true;
};

/// 烟花火箭实体（`minecraft:firework_rocket`），对齐 26.1 `FireworkRocketEntity`：
/// 支持附着滑翔玩家推进与自由飞行、碰撞/定时引爆及烟火之星范围伤害。
class FireworkRocketEntity final : public Projectile {
public:
  static constexpr std::uint8_t kDataFireworksItemId = 8;
  static constexpr std::uint8_t kDataAttachedToTargetId = 9;
  static constexpr std::uint8_t kDataShotAtAngleId = 10;

  FireworkRocketEntity();
  FireworkRocketEntity(World &world, Vec3 pos, ItemStack stack);
  FireworkRocketEntity(World &world, Vec3 pos, ItemStack stack,
                       const Entity *owner, bool shotAtAngleValue = false);
  FireworkRocketEntity(World &world, ItemStack stack, LivingEntity &attached);

  void tick(World &world) override;
  std::optional<std::pair<double, double>>
  calculateHorizontalHurtKnockbackDirection(
      const LivingEntity &victim, const DamageSource &source) const override;
  void syncDataFields() override;
  void addAdditionalSaveData(nbt::Tag &compound) const override;
  void readAdditionalSaveData(const nbt::Tag &compound) override;
  void explode(World &world);
  void markLaunchSoundPlayed() noexcept { launchSoundPlayed_ = true; }

  ItemStack item;
  int life = 0;
  int lifetime = 0;
  std::optional<int> attachedToEntityId;
  bool shotAtAngle = false;

protected:
  void onHitBlock(World &world, const BlockHitResult &hit) override;
  void onHitEntity(World &world, const EntityHitResult &hit) override;

private:
  void initFromStack(World &world, const ItemStack &stack);
  void dealExplosionDamage(World &world);
  bool launchSoundPlayed_ = false;
};

/// 末影之眼实体（`minecraft:eye_of_ender`），对应原版 26.1 `EyeOfEnder.java`。
/// 支持 `signalTo` 引导弧线飞行（80 刻后碎裂或掉落 `Item`）及 `Item` NBT 持久化。
class EyeOfEnderEntity final : public Entity {
public:
  static constexpr std::uint8_t kDataItemStackId = 8;
  static constexpr int kMaxLifeTicks = 80;

  EyeOfEnderEntity();
  EyeOfEnderEntity(World &world, double x, double y, double z);

  bool canSerialize() const override { return true; }
  bool hurtServer(World &world, const DamageSource &source,
                  float damage) override {
    (void)world;
    (void)source;
    (void)damage;
    return false;
  }

  ItemStack item() const;
  void setItem(const ItemStack &stack);
  void signalTo(World &world, Vec3 target);

  void setSurviveAfterDeath(bool value) noexcept { surviveAfterDeath_ = value; }
  bool surviveAfterDeath() const noexcept { return surviveAfterDeath_; }
  const std::optional<Vec3> &target() const noexcept { return target_; }
  int life() const noexcept { return life_; }

  void tick(World &world) override;
  void syncDataFields() override;
  void addAdditionalSaveData(nbt::Tag &compound) const override;
  void readAdditionalSaveData(const nbt::Tag &compound) override;

private:
  std::optional<Vec3> target_;
  int life_ = 0;
  bool surviveAfterDeath_ = true;
};

/// 羊驼唾沫弹射物（`minecraft:llama_spit`），对应原版 26.1 `LlamaSpit.java`。
/// 命中生物造成 1.0 点间接伤害，遇水或非空气方块立即销毁。
class LlamaSpitEntity final : public Projectile {
public:
  LlamaSpitEntity();
  LlamaSpitEntity(World &world, const LivingEntity &owner);

  bool canSerialize() const override { return true; }
  void tick(World &world) override;

protected:
  void onHitBlock(World &world, const BlockHitResult &hit) override;
  void onHitEntity(World &world, const EntityHitResult &hit) override;
};

} // namespace tuff
