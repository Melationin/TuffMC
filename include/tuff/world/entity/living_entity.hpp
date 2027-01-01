#pragma once
/// @file living_entity.hpp
/// @brief 定义生物基类 `LivingEntity`、装备槽位、伤害源/护甲减伤规则以及盔甲架 `ArmorStand`。
///
/// 在 `Entity` 之上扩展生命值、属性系统、药水效果、装备栏、受伤无敌帧、
/// 攀爬与流体/空中运动等原版 26.1 生物共有语义。

#include "tuff/world/entity/entity_base.hpp"
#include "tuff/world/entity/attributes.hpp"
#include "tuff/world/entity/entity_event.hpp"
#include "tuff/world/entity/mob_effects.hpp"
#include "tuff/core/hash.hpp"

#include <array>
#include <cstdint>
#include <optional>
#include <span>

namespace tuff {
class ItemEntity;

/// 伤害随难度缩放规则，对应原版 26.1 `net.minecraft.world.damagesource.DamageScaling`。
enum class DamageScaling : std::uint8_t {
  Never = 0,
  WhenCausedByLivingNonPlayer = 1,
  Always = 2
};

/// 伤害来源上下文：同时携带致伤类型、直接/间接施害实体、来源位置以及各类穿透标志，
/// 供 `LivingEntity::hurtServer` 与 `ArmorStand::hurtServer` 精确判定护甲、抗性与击退行为。
struct DamageSource {
  DamageKind kind = DamageKind::Generic;
  DamageScaling scaling = DamageScaling::WhenCausedByLivingNonPlayer;
  Entity *causingEntity = nullptr;
  Entity *directEntity = nullptr;
  std::optional<Vec3> sourcePosition;
  bool bypassesArmor = false;
  bool bypassesInvulnerability = false;
  bool bypassesEffects = false;
  bool bypassesResistance = false;
  bool bypassesEnchantments = false;
  bool bypassesCooldown = false;
  bool noKnockback = false;
  bool noImpact = false;
  bool damagesHelmet = false;
  bool isExplosion = false;
  bool isFire = false;
  bool isFall = false;
  bool isFreezing = false;
  bool isProjectile = false;
  bool isLightning = false;
  bool isCreativePlayer = false;
  bool alwaysKillsArmorStands = false;
  bool canBreakArmorStand = false;
  bool alwaysHurtsEnderDragons = false;
  // The attack handler invokes post-attack enchantments on successful hits.
  bool handlesPostAttackEffects = false;
  float foodExhaustion = 0.0f;

  /// 对应 26.1 `DamageSource.scalesWithDifficulty()`。
  bool scalesWithDifficulty() const noexcept;

  // Preserve the holder when several damage types share one simulation kind.
  std::string explicitType;
  std::string_view typePath() const noexcept;
  /// 对应 26.1 `#minecraft:panic_environmental_causes`。
  bool isPanicEnvironmentalCause() const noexcept;
  /// 对应 26.1 `#minecraft:panic_causes`。
  bool isPanicCause() const noexcept;

/// 按 `DamageKind` 构造默认标志完备的 `DamageSource`，避免调用方遗漏原版穿透规则（如窒息/虚空无视护甲）。
  static DamageSource fromKind(DamageKind kind, Entity *causing = nullptr,
                               Entity *direct = nullptr,
                               std::optional<Vec3> pos = std::nullopt,
                               std::string type = {});
};

/// 原版战斗伤害折算规则，分别计算护甲/韧性减伤与附魔保护点减伤。
struct CombatRules {
  static float getDamageAfterAbsorb(float damage, float totalArmor,
                                    float armorToughness);
  static float getDamageAfterMagicAbsorb(float damage, float enchantPoints);
};

/// 生物实体基类，对齐原版 26.1 `net.minecraft.world.entity.LivingEntity`。
class LivingEntity : public Entity {
public:
  ~LivingEntity() override;

  static constexpr std::uint8_t kDataLivingFlagsId = 8;
  static constexpr std::uint8_t kDataHealthId = 9;
  static constexpr std::uint8_t kDataEffectParticlesId = 10;
  static constexpr std::uint8_t kDataEffectAmbienceId = 11;
  static constexpr std::uint8_t kDataArrowCountId = 12;
  static constexpr std::uint8_t kDataStingerCountId = 13;
  static constexpr std::uint8_t kDataSleepingPosId = 14;

  static constexpr std::int8_t kLivingFlagIsUsing = 1;
  static constexpr std::int8_t kLivingFlagOffHand = 2;
  static constexpr std::int8_t kLivingFlagSpinAttack = 4;
  static constexpr std::int8_t kLivingFlagAutoSpinAttack = 4;
  static constexpr int kInvulnerableDuration = 20;

  explicit LivingEntity(std::string_view typeId);

  bool isLiving() const override { return true; }
  bool canBeLeashed() const override;
  void tickLeash(World &world) override;
  bool isPickable() const override { return !isRemoved(); }
  bool isPushable() const override { return isAlive() && !isSpectator(); }
  bool canBeCollidedWith() const override { return false; }
  float maxUpStep() const override {
    return static_cast<float>(attributes_.getValue(AttributeId::StepHeight));
  }
  bool isAlive() const override { return !isRemoved() && health() > 0.0f; }
  bool isDeadOrDying() const { return health() <= 0.0f; }

  /// 直接读取本地缓存的生命值，避免在 `isAlive()` / `isPushable()` 等高频热路径上反复检索 `SynchedEntityData`。
  float health() const noexcept { return cachedHealth_; }
  void setHealth(float value);
  float maxHealth() const {
    return static_cast<float>(attributes_.getValue(AttributeId::MaxHealth));
  }
  void heal(float amount);

  float absorptionAmount() const noexcept { return absorptionAmount_; }
  void setAbsorptionAmount(float amount);
  float maxAbsorption() const {
    return static_cast<float>(
        attributes_.getValue(AttributeId::MaxAbsorption));
  }

  AttributeMap &attributes() noexcept { return attributes_; }
  const AttributeMap &attributes() const noexcept { return attributes_; }
  double attributeValue(AttributeId id) const {
    return attributes_.getValue(id);
  }

  virtual bool addEffect(MobEffectInstance instance, Entity *source = nullptr);
  virtual bool canBeAffected(MobEffectId id) const {
    const WorldTagBundle &tags = tagBundle();
    if (tags.hasTag(typeName(), EntityTypeTag::ImmuneToInfested))
      return id != MobEffectId::Infested;
    if (tags.hasTag(typeName(), EntityTypeTag::ImmuneToOozing))
      return id != MobEffectId::Oozing;
    if (tags.hasTag(typeName(), EntityTypeTag::IgnoresPoisonAndRegen))
      return id != MobEffectId::Regeneration && id != MobEffectId::Poison;
    return true;
  }
  bool canFreeze() const override {
    if (isSpectator())
      return false;
    const WorldTagBundle &tags = tagBundle();
    for (EquipmentSlot slot : {EquipmentSlot::Feet, EquipmentSlot::Legs,
                               EquipmentSlot::Chest, EquipmentSlot::Head,
                               EquipmentSlot::Body}) {
      const ItemStack &piece = getItemBySlot(slot);
      if (!piece.empty() && piece.item() != nullptr &&
          tags.hasTag(*piece.item(), ItemTag::FreezeImmuneWearables)) {
        return false;
      }
    }
    return Entity::canFreeze();
  }
  bool isFreezeHurtsExtraType() const noexcept {
    return tagBundle().hasTag(typeName(), EntityTypeTag::FreezeHurtsExtraTypes);
  }
  bool removeEffect(MobEffectId id);
  bool removeAllEffects();
  bool hasEffect(MobEffectId id) const { return activeEffects_.contains(id); }
  const MobEffectInstance *getEffect(MobEffectId id) const;
  const phmap::flat_hash_map<MobEffectId, MobEffectInstance> &
  activeEffects() const noexcept {
    return activeEffects_;
  }
  std::function<void(const MobEffectInstance &)> onMobEffectAdded;
  std::function<void(MobEffectId)> onMobEffectRemoved;

  const ItemStack &getItemBySlot(EquipmentSlot slot) const;
  // 对应 `LivingEntity.getLiquidCollisionShape()`（`LivingEntity.java:2394`）：
  // 默认返回整方块形状；`Strider` 覆写为更薄的立足面
  //（`Strider.java:332`）。`LiquidBlock.getCollisionShape` 用它做
  // `canStandOnFluid` + `isAbove` 判定。
  virtual VoxelShape getLiquidCollisionShape() const;
  virtual void setItemSlot(EquipmentSlot slot, ItemStack stack);
  /// 对应 26.1 `LivingEntity.onEquippedItemBroken`：按槽位广播 `entityEventForEquipmentBreak(slot)`。
  void broadcastBreakEvent(World &world, EquipmentSlot slot);
  /// 对应 26.1 `LivingEntity.randomTeleport(double, double, double, boolean)`。
  bool randomTeleport(World &world, double x, double y, double z,
                      bool showParticles = true);
  int armorValue() const;

  void startUsingItem(EquipmentSlot hand, ItemStack stack, int durationTicks);
  void stopUsingItem();
  virtual void completeUsingItem(World &world);
  bool isUsingItem() const noexcept {
    return (cachedLivingFlags_ & kLivingFlagIsUsing) != 0;
  }
  bool isUsingOffHand() const noexcept {
    return isUsingItem() && (cachedLivingFlags_ & kLivingFlagOffHand) != 0;
  }
  int useItemRemainingTicks() const noexcept { return useItemRemainingTicks_; }
  int ticksUsingItem() const noexcept {
    return isUsingItem()
               ? std::max(0, useItemDuration_ - useItemRemainingTicks_)
               : 0;
  }
  const ItemStack &useItem() const noexcept { return useItem_; }
  EquipmentSlot usedItemHand() const noexcept { return usedItemHand_; }
  bool isBlocking() const noexcept;

  void startAutoSpinAttack(int ticks, float dmg, ItemStack weapon);
  bool isAutoSpinAttack() const noexcept {
    return (cachedLivingFlags_ & kLivingFlagAutoSpinAttack) != 0;
  }
  int autoSpinAttackTicks() const noexcept { return autoSpinAttackTicks_; }

  virtual void setSpeed(float value) noexcept { speed_ = value; }
  float speed() const noexcept { return speed_; }

  bool hasLineOfSight(World &world, const Entity &target) const;
  /// 对应 26.1 `LivingEntity.getVisibilityPercent(Entity)`（潜行、隐身护甲覆盖、头颅伪装）。
  virtual double getVisibilityPercent(const Entity *lookingEntity) const;
  /// 对应 26.1 `LivingEntity.getLastDamageSource()`（40 刻有效窗口）。
  const DamageSource *getLastDamageSource(const World &world) const noexcept;
  void recordLastDamageSource(const World &world, const DamageSource &source);
  bool canBeSeenByAnyone() const { return !isSpectator() && isAlive(); }
  virtual bool canBeSeenAsEnemy() const {
    return canBeSeenByAnyone();
  }
  virtual bool canAttack(World &world, const LivingEntity &target) const;
  virtual bool canAttack(const LivingEntity &target) const {
    return target.canBeSeenAsEnemy();
  }

  /// 对应 `LivingEntity.isEffectiveAi`：`Mob` 在 `NoAI` 时返回 false，
  /// 从而跳过 `serverAiStep`（与 26.1 一致：`NoAI` 生物不推进 `noActionTime`）。
  virtual bool isEffectiveAi() const { return true; }
  /// 对应 `Entity.getYHeadRot` / `LivingEntity.getYHeadRot`：
  /// 头部朝向独立于躯干 `yaw`，由 `ClientboundRotateHeadPacket` 同步。
  float getYHeadRot() const noexcept override { return yHeadRot; }
  void setYHeadRot(float value) noexcept override { yHeadRot = value; }
  float getYHeadRotO() const noexcept { return yHeadRotO; }

  bool isInWall(World &world) const override {
    return !isSleeping() && Entity::isInWall(world);
  }
  bool isSleeping() const { return sleepingPos().has_value(); }
  std::optional<Pos> sleepingPos() const {
    return entityData_.get<std::optional<Pos>>(kDataSleepingPosId);
  }
  void setSleepingPos(std::optional<Pos> pos) {
    entityData_.set(kDataSleepingPosId, pos);
  }
  void setPosToBed(Pos bedPos);
  bool checkBedExists(const World &world) const;
  virtual void startSleeping(World &world, Pos bedPos);
  virtual void stopSleeping(World &world);
  virtual void stopSleeping();
  void stopRiding() override;
  virtual void indicateDamage(World &world, double xd, double zd);
  float hurtDir() const noexcept { return hurtDir_; }

  virtual bool isAffectedByFluids() const { return true; }
  virtual bool isSensitiveToWater() const { return false; }
  // TODO(perf): 高频热路径后续可评估无虚调用/静态标签或分桶批处理优化
  virtual bool canBreatheUnderwater() const { return false; }
  virtual bool isInvertedHealAndHarm() const {
    return tagBundle().hasTag(typeName(),
                              EntityTypeTag::InvertedHealingAndHarm);
  }
  virtual float getSecondsToDisableBlocking() const { return 0.0f; }
  virtual float getWaterSlowDown() const { return 0.8f; }
  virtual double getFluidJumpThreshold() const {
    return static_cast<double>(eyeHeight_) < 0.4 ? 0.0 : 0.4;
  }

  void tick(World &world) override;
  void baseTick(World &world);
  void rideTick(World &world) override;
  int noActionTime = 0;
  void onBelowWorld(World &world) override;
  virtual void aiStep(World &world);
  virtual void serverAiStep(World &world) { (void)world; }
  virtual void travel(World &world, Vec3 input);
  virtual bool onClimbable(World &world);
  virtual bool canClimbWithoutClimbableBlocks() const noexcept { return false; }
  bool onClimbableCached(World &world);
  void igniteForTicks(int ticks) override;
  float getBlockSpeedFactor(World &world) const override;
  virtual float getBlockJumpFactor(World &world) const;
  virtual void stopFallFlying(World &world);
  void updateLocationEnchantments(World &world);

  void kill(World &world) override;
  bool hurt(World &world, DamageKind kind, float amount) override;
  /// 服务端伤害入口，使用完整的 `DamageSource` 语义（与 `Entity::hurt` 区分以兼容原版 26.1）。
  bool hurtServer(World &world, const DamageSource &source,
                  float amount) override;
  virtual void knockback(World &world, double power, double xd, double zd);
  bool causeFallDamage(World &world, double distance, float damageMultiplier,
                       DamageKind kind) override;
  void checkFallDamage(World &world, double ya, bool onGroundNow) override;
  void syncDataFields() override;
  void addAdditionalSaveData(nbt::Tag &compound) const override;
  void readAdditionalSaveData(const nbt::Tag &compound) override;

  int invulnerableTime = 0;
  int hurtTime = 0;
  int hurtDuration = 0;
  int deathTime = 0;
  float lastHurt = 0.0f;
  bool jumping = false;
  float xxa = 0.0f;
  float yya = 0.0f;
  float zza = 0.0f;
  int noJumpDelay = 0;
  /// 对应 `LivingEntity.yHeadRot` / `yHeadRotO`；构造与载入时对齐到 `yaw`。
  float yHeadRot = 0.0f;
  float yHeadRotO = 0.0f;
  /// 对应 `LivingEntity.yBodyRot` / `yBodyRotO`；供 `BodyRotationControl` 同步躯干朝向。
  float yBodyRot = 0.0f;
  float yBodyRotO = 0.0f;

  void setLastHurtMob(Entity &target);
  std::shared_ptr<LivingEntity> lastHurtMob() const noexcept {
    return lastHurtMob_.lock();
  }
  int lastHurtMobTimestamp() const noexcept { return lastHurtMobTimestamp_; }
  std::shared_ptr<LivingEntity> lastHurtByMob() const noexcept {
    auto locked = lastHurtByMob_.lock();
    if (locked && locked->isRemoved())
      return nullptr;
    return locked;
  }
  void setLastHurtByMob(const std::shared_ptr<LivingEntity> &attacker) noexcept {
    lastHurtByMob_ = attacker;
    lastHurtByMobTimestamp_ = tickCount;
  }
  int lastHurtByMobTimestamp() const noexcept { return lastHurtByMobTimestamp_; }
  std::shared_ptr<Entity> lastHurtByPlayer() const;
  int lastHurtByPlayerMemoryTime() const noexcept {
    return lastHurtByPlayerMemoryTime_;
  }
  void setLastHurtByPlayer(const std::shared_ptr<Entity> &player,
                           int memoryTicks = 100) noexcept {
    lastHurtByPlayerUuid_ = player ? std::optional{player->uuid} : std::nullopt;
    lastHurtByPlayer_ = player;
    lastHurtByPlayerMemoryTime_ = memoryTicks;
  }

  virtual bool isBaby() const noexcept { return false; }
  bool wasExperienceConsumed() const noexcept { return experienceConsumed_; }
  void skipDropExperience() noexcept { experienceConsumed_ = true; }
  virtual bool shouldDropExperience() const { return !isBaby(); }
  virtual bool isAlwaysExperienceDropper() const { return false; }
  virtual int getBaseExperienceReward(World &world) const {
    (void)world;
    return 0;
  }
  int getExperienceReward(World &world, Entity *killer = nullptr) const;
  virtual bool shouldDropLoot(const World &world) const;
  virtual std::string getLootTableId() const;
  void dropFromLootTable(
      World &world, const DamageSource &source, bool playerKilled,
      std::string_view lootTableId,
      const std::function<void(ItemStack)> &dropConsumer = {});
  void dropFromShearingLootTable(
      World &world, std::string_view lootTableId, const ItemStack &tool,
      const std::function<void(ItemStack)> &dropConsumer = {});
  ItemEntity *drop(World &world, const ItemStack &stack, bool randomly = false,
                   bool thrownFromHand = false);

  using Entity::fudgePositionAfterSizeChange;
  void triggerOnDeathMobEffects(World &world);
  virtual void die(World &world, const DamageSource &source);

protected:
  void onSyncedDataUpdated(std::uint8_t id) override;
  virtual int increaseAirSupply(int current) const;
  virtual void tickDeath(World &world);
  void finishDeath(World &world);
  virtual void dropAllDeathLoot(World &world, const DamageSource &source);
  virtual void dropEquipment(World &world) { (void)world; }
  virtual void dropExperience(World &world, Entity *killer);
  virtual void dropCustomDeathLoot(World &world, const DamageSource &source,
                                   bool killedByPlayer) {
    (void)world;
    (void)source;
    (void)killedByPlayer;
  }
  virtual void dropFromLootTable(World &world, const DamageSource &source,
                                 bool playerKilled);
  virtual void actuallyHurt(World &world, const DamageSource &source,
                            float damage);
  virtual float getDamageAfterArmorAbsorb(const DamageSource &source,
                                          float damage);
  virtual float getDamageAfterMagicAbsorb(const DamageSource &source,
                                          float damage);
  virtual void hurtHelmet(const DamageSource &source, float damage) {
    (void)source;
    (void)damage;
  }
  virtual void hurtArmor(const DamageSource &source, float damage) {
    (void)source;
    (void)damage;
  }
  void doHurtEquipment(const DamageSource &source, float damage,
                       std::span<const EquipmentSlot> slots);
  virtual float applyItemBlocking(World &world, const DamageSource &source,
                                  float damage) {
    (void)world;
    (void)source;
    (void)damage;
    return 0.0f;
  }
  virtual void blockedByItem(World &world, LivingEntity &defender);
  virtual void pushEntities(World &world);
  virtual void doPush(Entity &other);
  virtual void onAttributeUpdated(AttributeId id);

  void tickEffects(World &world);
  void updateEffectFlags();
  void removeFrost();
  void tryAddFrost(World &world);
  /// 消费 `AttributeMap` 中变脏的属性 ID 并触发生物状态联动（如最大血量下降时钳位当前生命值）。
  void refreshDirtyAttributes();
  int calculateFallDamage(double distance, float damageMultiplier) const;
  double getEffectiveGravity() const;
  Vec3 getFluidFallingAdjustedMovement(double baseGravity, bool isFalling,
                                       Vec3 movement) const;
  Vec3 handleOnClimbable(World &world, Vec3 delta);
  void moveRelative(float amount, Vec3 input);
  void travelInAir(World &world, Vec3 input);
  void travelInFluid(World &world, Vec3 input);
  void travelInWater(World &world, Vec3 input, double baseGravity,
                     bool isFalling, double oldY);
  void travelInLava(World &world, Vec3 input, double baseGravity,
                    bool isFalling, double oldY);
  void travelFallFlying(World &world, Vec3 input);
  Vec3 updateFallFlyingMovement(Vec3 movement) const;
  void handleFallFlyingCollisions(World &world, double moveHorLength,
                                  double newMoveHorLength);
  void jumpOutOfFluid(World &world, double oldY);
  float getJumpPower(World &world, float multiplier = 1.0f) const;
  virtual void jumpFromGround(World &world);
  void jumpInLiquid(bool isWater);
  void dismountVehicle(World &world, Entity &vehicle);
  void setLivingFlag(std::int8_t flag, bool value);
  void updatingUsingItem(World &world);
  void checkAutoSpinAttack(World &world, const Aabb &oldBox,
                           const Aabb &currentBox);
  virtual void doAutoAttackOnTouch(World &world, LivingEntity &target);

public:
  bool wasRecentlyStabbed(const Entity &target, int allowedTime,
                          std::int64_t gameTime) const;
  void rememberStabbedEntity(const Entity &target, std::int64_t gameTime);
  void clearStabbedEntities() { recentKineticEnemies_.clear(); }
  int stabbedEntityCount() const noexcept {
    return static_cast<int>(recentKineticEnemies_.size());
  }
  virtual bool stabAttack(World &world, EquipmentSlot weaponSlot,
                          Entity &target, float baseDamage,
                          bool dealsDamage = true, bool dealsKnockback = true,
                          bool dismounts = false);
  virtual void postPiercingAttack(World &world,
                                  EquipmentSlot slot = EquipmentSlot::MainHand);
  virtual Vec3 knownSpeed() const { return deltaMovement; }
  void applyPostImpulseGraceTime(int ticks) noexcept {
    currentImpulseContextResetGraceTime_ =
        std::max(currentImpulseContextResetGraceTime_, ticks);
  }
  bool isIgnoringFallDamageFromCurrentImpulse() const noexcept {
    return ignoreFallDamageFromCurrentImpulse_;
  }
  void setIgnoreFallDamageFromCurrentImpulse(bool value,
                                             Vec3 impactPos = {}) noexcept {
    ignoreFallDamageFromCurrentImpulse_ = value;
    if (value) {
      applyPostImpulseGraceTime(40);
      currentImpulseImpactPos_ = impactPos;
    } else {
      currentImpulseContextResetGraceTime_ = 0;
    }
  }
  void resetCurrentImpulseContext() noexcept {
    ignoreFallDamageFromCurrentImpulse_ = false;
    currentImpulseContextResetGraceTime_ = 0;
    currentImpulseImpactPos_ = {};
  }
  const Vec3 &currentImpulseImpactPos() const noexcept {
    return currentImpulseImpactPos_;
  }

protected:
  AttributeMap attributes_;
  phmap::flat_hash_map<MobEffectId, MobEffectInstance> activeEffects_;
  std::uint64_t effectsModCount_ = 0;
  std::array<ItemStack, static_cast<std::size_t>(EquipmentSlot::Count)>
      equipment_{};
  std::int8_t cachedLivingFlags_ = 0;
  ItemStack useItem_;
  EquipmentSlot usedItemHand_ = EquipmentSlot::MainHand;
  int useItemDuration_ = 0;
  int useItemRemainingTicks_ = 0;
  bool hadItemInHandAtStart_ = false;
  int autoSpinAttackTicks_ = 0;
  float autoSpinAttackDmg_ = 0.0f;
  ItemStack autoSpinAttackItemStack_;
  std::optional<Pos> lastClimbablePos_;
  Pos cachedClimbablePos_{};
  std::uint64_t cachedClimbableRev_ = 0;
  bool cachedOnClimbable_ = false;
  std::optional<Pos> lastPos_;
  float absorptionAmount_ = 0.0f;
  /// `kDataHealthId` 的本地数值镜像：通过 `setHealth` 与 `onSyncedDataUpdated` 同步更新，
  /// 使 `health()`、`isAlive()` 与空间桶推挤判定无需线性查找 `SynchedEntityData::items_`。
  float cachedHealth_ = 1.0f;
  float speed_ = 0.1f;
  int lastHurtByPlayerMemoryTime_ = 0;
  // EntityReference<Player> retains the UUID even when its player is offline.
  std::optional<EntityUuid> lastHurtByPlayerUuid_;
  mutable std::weak_ptr<Entity> lastHurtByPlayer_;
  std::weak_ptr<LivingEntity> lastHurtMob_;
  int lastHurtMobTimestamp_ = 0;
  std::weak_ptr<LivingEntity> lastHurtByMob_;
  int lastHurtByMobTimestamp_ = 0;
  std::optional<DamageSource> lastDamageSource_;
  std::int64_t lastDamageStamp_ = -1;
  float hurtDir_ = 0.0f;
  bool dead_ = false;
  bool deathEffectsTriggered_ = false;
  bool experienceConsumed_ = false;
  phmap::flat_hash_map<int, std::int64_t> recentKineticEnemies_;
  int currentImpulseContextResetGraceTime_ = 0;
  bool ignoreFallDamageFromCurrentImpulse_ = false;
  Vec3 currentImpulseImpactPos_{};
};

std::optional<Vec3> findBedStandUpPosition(const EntityType &type, World &world,
                                           Pos pos, Direction forward,
                                           float yaw);
std::optional<Vec3> findRespawnAnchorStandUpPosition(const EntityType &type,
                                                     World &world, Pos pos);

} // namespace tuff
