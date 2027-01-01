#pragma once
/// @file player.hpp
/// @brief 定义玩家继承链 Avatar → Player → `ServerPlayer`、饥饿饱食度状态 `PlayerFoodData`、物品冷却器 `ItemCooldowns` 与全员睡眠判定。
///
/// 玩家实体虽不依赖服务端 AI，但需要处理客户端权威移动包（`applyClientMovement`）、
/// 物品/经验球拾取、旁观者空间桶位同步与床铺睡眠进度等原版 26.1 服务端玩家逻辑。

#include "tuff/core/codec.hpp"
#include "tuff/core/hash.hpp"
#include "tuff/world/entity/living_entity.hpp"

#include <array>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace tuff {
class ServerPlayer;
class ServerPlayerGameMode;
struct PlayerProgression;
struct PlayerMenuState;

struct ProfileProperty {
  std::string name;
  std::string value;
  std::optional<std::string> signature;
};

/// 记录玩家在单个进度节点下已解锁的准则与完成状态。
struct AdvancementProgress {
  std::set<std::string> obtainedCriteria;
  bool done = false;
};

/// 对应原版 26.1 玩家饥饿与饱和度系统（`net.minecraft.world.food.FoodData`），驱动自然回血与饥饿掉血。
struct PlayerFoodData {
  int foodLevel = 20;
  float saturationLevel = 5.0f;
  float exhaustionLevel = 0.0f;
  int tickTimer = 0;

  void add(int nutrition, float saturation);
  void addExhaustion(float amount);
  bool needsFood() const noexcept { return foodLevel < 20; }
  bool hasEnoughFood() const noexcept { return foodLevel > 6; }
  void tick(World &world, ServerPlayer &player, bool naturalRegen = true,
            bool peaceful = false, bool hardDifficulty = false);
};

/// 对应原版 26.1 按物品 ID 追踪的冷却计时器（`net.minecraft.world.item.ItemCooldowns`），
/// 使用 `AnkerlStringHash` 与 `std::equal_to<>` 透明比较器以支持 `std::string_view` 零分配查询。
class ItemCooldowns {
public:
  void tick();
  static std::string cooldownGroupFor(const ItemStack &stack);
  bool isOnCooldown(std::string_view itemId) const;
  bool isOnCooldown(const ItemStack &stack) const;
  int remainingTicks(std::string_view itemId) const;
  void addCooldown(std::string itemId, int ticks);
  void addCooldown(const ItemStack &stack, int ticks);
  void removeCooldown(std::string_view itemId);
  std::function<void(std::string_view itemId, int ticks)> onCooldownChanged;

private:
  std::int64_t tickCount_ = 0;
  phmap::flat_hash_map<std::string, std::int64_t, AnkerlStringHash, std::equal_to<>>
      endTicks_;
};

/// 对应原版 26.1 `net.minecraft.world.entity.monster.warden.WardenSpawnTracker`。
struct WardenSpawnTracker {
  static constexpr int kMaxWarningLevel = 4;
  static constexpr double kPlayerSearchRadius = 16.0;
  static constexpr int kDecreaseWarningLevelInterval = 12000;
  static constexpr int kWarningLevelIncreaseCooldown = 200;

  int ticksSinceLastWarning = 0;
  int warningLevel = 0;
  int cooldownTicks = 0;

  void tick() noexcept;
  void reset() noexcept {
    ticksSinceLastWarning = 0;
    warningLevel = 0;
    cooldownTicks = 0;
  }
  bool onCooldown() const noexcept { return cooldownTicks > 0; }
  void setWarningLevel(int level) noexcept;
  void increaseWarningLevel() noexcept;
  void copyFrom(const WardenSpawnTracker &other) noexcept;
  static std::optional<int> tryWarn(World &world, Pos pos,
                                    ServerPlayer &triggerPlayer);

  friend bool operator==(const WardenSpawnTracker &,
                         const WardenSpawnTracker &) = default;
};

/// Avatar.java: 主手、模型部件与各姿态尺寸。
class Avatar : public LivingEntity {
public:
  ~Avatar() override = 0;
  static constexpr std::uint8_t kDataPlayerMainHandId = 15;
  static constexpr std::uint8_t kDataPlayerModeCustomisationId = 16;
  EntityDimensions getDimensions(Pose pose) const override;

  int getMainArm() const { return entityData_.get<int>(kDataPlayerMainHandId); }
  void setMainArm(int arm) { entityData_.set(kDataPlayerMainHandId, arm); }
  bool isModelPartShown(std::uint8_t mask) const {
    const auto parts = static_cast<std::uint8_t>(
        entityData_.get<std::int8_t>(kDataPlayerModeCustomisationId));
    return (parts & mask) == mask;
  }

protected:
  explicit Avatar(std::string_view typeId);
};

/// Player.java: 玩家状态、装备与背包映射、移动和共用刻。
class Player : public Avatar {
public:
  static constexpr std::uint8_t kDataPlayerAbsorptionId = 17;
  static constexpr std::uint8_t kDataScoreId = 18;
  static constexpr std::uint8_t kDataShoulderParrotLeftId = 19;
  static constexpr std::uint8_t kDataShoulderParrotRightId = 20;

  static constexpr int kSleepDurationTicks = 100;

  bool isSpectator() const override { return spectator; }
  bool isSteppingCarefully() const { return isShiftKeyDown(); }
  MovementEmission getMovementEmission() const override {
    return (flying || (onGround && (isDiscrete() || isSteppingCarefully())))
               ? MovementEmission::None
               : MovementEmission::All;
  }
  void doWaterSplashEffect(World &world) override {
    if (!isSpectator())
      Entity::doWaterSplashEffect(world);
  }
  bool isPickable() const override { return !isRemoved() && !spectator; }
  bool isPushable() const override { return isAlive() && !spectator; }
  void updateSwimming(World &world) override;
  bool isPushedByFluid() const override { return !flying; }
  bool isAffectedByFluids() const override { return !flying; }
  bool canBeSeenAsEnemy() const override {
    return !creative && LivingEntity::canBeSeenAsEnemy();
  }
  bool canSerialize() const override { return false; }

  // 26.1 Player.getDimensionChangingDelay (Player.java:391-393)
  int dimensionChangingDelay() const override { return 10; }
  // 26.1 NetherPortalBlock.getPortalTransitionTime (NetherPortalBlock.java:121-129)
  int portalTransitionTime(const World &world) const override;

  void syncDataFields() override;
  void setSprinting(bool value) override;
  void setItemSlot(EquipmentSlot slot, ItemStack stack) override;

  const ItemStack &getInventoryItem(int slot) const;
  void setInventoryItem(int slot, ItemStack stack);
  void setSelectedSlot(int slot);
  const ItemStack &getEnderChestItem(int slot) const;
  void setEnderChestItem(int slot, ItemStack stack);
  std::array<ItemStack, 27> &enderChestInventory() noexcept {
    return enderChest;
  }
  const std::array<ItemStack, 27> &enderChestInventory() const noexcept {
    return enderChest;
  }
  void refreshInventoryEquipment();
  // 批量恢复背包及装备，不触发逐槽回调。登录和存档解码共用。
  void syncInventoryFromSession(const std::array<ItemStack, 41> &inv,
                                int selected);
  void tick(World &world) override;
  void travel(World &world, Vec3 input) override;
  void hurtArmor(const DamageSource &source, float damage) override;
  void hurtHelmet(const DamageSource &source, float damage) override;
  bool causeFallDamage(World &world, double distance, float damageMultiplier,
                       DamageKind kind) override;
  bool shouldDropLoot(const World &) const override { return false; }
  bool isAlwaysExperienceDropper() const override { return true; }
  int getBaseExperienceReward(World &world) const override;
  void stopSleeping(World &world) override;
  void stopSleeping() override;
  void addAdditionalSaveData(nbt::Tag &compound) const override;
  void readAdditionalSaveData(const nbt::Tag &compound) override;

  float getCurrentItemAttackStrengthDelay() const noexcept;
  float getAttackStrengthScale(float adjustTicks = 0.5f) const noexcept;
  void resetAttackStrengthTicker() noexcept { attackStrengthTicker = 0; }
  bool cannotAttackWithItem(const ItemStack &stack,
                            int tolerance = 0) const noexcept;
  double blockInteractionRange() const {
    return attributeValue(AttributeId::BlockInteractionRange);
  }
  double entityInteractionRange() const {
    return attributeValue(AttributeId::EntityInteractionRange);
  }
  float sweepingDamageRatio() const {
    return static_cast<float>(attributeValue(AttributeId::SweepingDamageRatio));
  }
  float getDestroySpeed(const BlockState &state,
                        const WorldTagBundle *tags = nullptr) const;
  bool isWithinEntityInteractionRange(const Entity &entity,
                                      double buffer = 0.0) const;
  bool isWithinEntityInteractionRange(const Aabb &box,
                                      double buffer = 0.0) const;
  void updatePlayerPose(World &world);
  Pose getDesiredPose() const;
  bool canPlayerFitWithinBlocksAndEntitiesWhen(World &world, Pose pose) const;
  bool canGlideWithChest() const;
  bool tryToStartFallFlying(World &world);
  void stopFallFlying(World &world) override;
  void causeFoodExhaustion(float amount);

  int getXpNeededForNextLevel() const noexcept;
  void giveExperiencePoints(int points);
  void giveExperienceLevels(int levels);
  void onEnchantmentPerformed(World &world, int levelCost);

  /// 尝试在 `bedPos` 处的床方块上开始入睡，成功返回 `true`。
  bool sleepInBedAt(World &world, Pos bedPos);

  std::string username;
  std::vector<ProfileProperty> profileProperties;
  bool creative = true;
  bool spectator = false;
  bool adventure = false;
  int effectiveGameMode() const noexcept {
    if (spectator)
      return 3;
    if (creative)
      return 1;
    return adventure ? 2 : 0;
  }
  bool flying = false;
  bool mayBuild = true;
  int attackStrengthTicker = 0;
  int fallFlyTicks = 0;
  int sleepCounter = 0;
  // S-5：TIME_SINCE_REST 统计的受限替代（本仓库没有 stats 系统）。
  // 语义对照 ServerPlayer.tick 的 awardStat(Stats.TIME_SINCE_REST)：
  // 非睡眠状态每 tick +1，startSleeping 归零。
  std::int64_t timeSinceRest = 0;
  int totalExperience = 0;
  int experienceLevel = 0;
  float experienceProgress = 0.0f;
  int enchantmentSeed = 0;
  int takeXpDelay = 0;
  PlayerFoodData foodData;
  ItemCooldowns cooldowns;
  bool isItemOnCooldown(const ItemStack &stack) const {
    return cooldowns.isOnCooldown(stack);
  }
  std::optional<int> fishingHookId;
  std::array<ItemStack, 41> inventory{};
  // Shared inventory menu and current container, allocated on first attach.
  std::shared_ptr<PlayerMenuState> menus;
  int selectedSlot = 0;
  std::array<ItemStack, 27> enderChest{};

  /// 41 格玩家背包任意槽位被世界系统或指令修改时通知会话层同步。
  std::function<void(int, const ItemStack &)> onInventorySlotChanged;
  /// 装备/手持槽位被世界系统修改（如 Mending 修补、Thorns 耗耐久、/enchant）时通知会话层同步背包。
  std::function<void(EquipmentSlot, const ItemStack &)> onEquipmentChanged;
  std::function<void()> onExperienceChanged;
  std::function<void()> onStopSleeping;

protected:
  Player(World &world, Vec3 pos, std::string name);
  void actuallyHurt(World &world, const DamageSource &source,
                    float damage) override;

  virtual void tickCooldowns();
  virtual void tickRegeneration(World &world) = 0;
  virtual void finishPlayerTick(World &world);
  virtual void touchNearbyEntities(World &world) = 0;
  virtual void handleShoulderEntities(World &world) = 0;
  ItemStack lastItemInMainHand_;

private:
  void tickGliding(World &world);
  void tickSleep(World &world);
  void aiStep(World &world) override;
  void tickMovement(World &world);
  void applyEquipmentSlotInternal(EquipmentSlot slot, const ItemStack &stack);
};

/// ServerPlayer.java: 世界中注册的玩家，包括服务端模拟的玩家。
class ServerPlayer : public Player {
public:
  std::shared_ptr<PlayerProgression> progression;
  explicit ServerPlayer(World &world, Vec3 pos = {}, std::string name = "Player");
  ~ServerPlayer() override;

  ServerPlayerGameMode &gameModeController(World &world);
  void onRemovedFromWorld(World &world) override;
  void tick(World &world) override;
  bool isClientAuthoritative() const override { return true; }
  /// 切换旁观者模式并立即同步空间桶的 `Pushable` 位平面，确保其他生物推挤遍历立即忽略旁观者。
  void applyGameMode(int mode);
  void setSpectator(bool value) {
    if (value && !spectator && isRegisteredInWorld() && lastWorldPtr())
      removeEntitiesOnShoulder(*lastWorldPtr());
    spectator = value;
    syncSectionPushable();
  }
  // 26.1 ServerPlayer.processPortalCooldown (ServerPlayer.java:1918-1922)
  void processPortalCooldown() override;
  bool isChangingDimension() const noexcept { return changingDimension_; }
  void setChangingDimension(bool value) noexcept { changingDimension_ = value; }
  void hasChangedDimension() noexcept { changingDimension_ = false; }

  void jumpFromGround(World &world) override;
  void onExplosionHit(World &world, const Entity *directSource) override;
  bool hurtServer(World &world, const DamageSource &source,
                  float amount) override;
  bool canHarmPlayer(const World &world, const ServerPlayer &attacker) const noexcept;
  void die(World &world, const DamageSource &source) override;
  void completeUsingItem(World &world) override;
  bool setEntityOnShoulder(World &world, nbt::Tag tag);
  void removeEntitiesOnShoulder(World &world);
  void startAutoSpinAttack(int ticks, float dmg, ItemStack weapon);
  const nbt::Tag &getShoulderEntityLeft() const { return shoulders_[0]; }
  const nbt::Tag &getShoulderEntityRight() const { return shoulders_[1]; }
  void addAdditionalSaveData(nbt::Tag &compound) const override;
  void readAdditionalSaveData(const nbt::Tag &compound) override;
  bool attack(World &world, Entity &target);
  bool stabAttack(World &world, EquipmentSlot slot, Entity &target,
                  float baseDamage, bool dealsDamage = true,
                  bool dealsKnockback = true, bool dismounts = false) override;
  bool performPiercingAttack(World &world,
                             EquipmentSlot slot = EquipmentSlot::MainHand);
  void postPiercingAttack(
      World &world, EquipmentSlot slot = EquipmentSlot::MainHand) override;
  Vec3 knownSpeed() const override;
  Vec3 knownMovement() const;
  bool canUseGameMasterBlocks() const noexcept {
    return creative && permissionLevel >= 2;
  }
  void resetForRespawn(Vec3 spawnPos, float newYaw, float newPitch);
  void checkMovementStatistics(World &world, double dx, double dy, double dz);

  /// 根据客户端权威移动数据包更新位置与朝向，并沿移动轨迹执行踩踏方块、方块内效果与实体拾取检查。
  void applyClientMovement(World &world, Vec3 pos, float newYaw, float newPitch,
                           bool onGroundNow,
                           std::optional<Vec3> resolvedMovement = std::nullopt);

  /// 以只读方式按玩家碰撞箱与当前位置计算位移 `delta` 的碰撞解析结果，不修改实体位置或速度。
  Vec3 resolveMoveCollision(World &world, Vec3 delta);

  /// 触碰玩家拾取包围盒内的附近掉落物与经验球。
  void touchNearbyEntities(World &world) override;

  bool textFilteringEnabled = false;
  bool isTextFilteringEnabled() const noexcept { return textFilteringEnabled; }
  void setTextFilteringEnabled(bool enabled) noexcept { textFilteringEnabled = enabled; }
  int permissionLevel = 2;
  std::optional<Pos> respawnPos;
  std::string respawnDimensionId = "minecraft:overworld";
  float respawnYaw = 0.0f;
  float respawnPitch = 0.0f;
  bool respawnForced = false;
  bool seenCredits = false;
  bool wonGame = false;
  WardenSpawnTracker wardenSpawnTracker;
  std::map<std::string, AdvancementProgress> advancements;
  /// 物品拾取回调钩子：之所以通过回调解耦，是因为实体核心库不直接持有协议玩家背包，由服务端会话层注入并返还实际收进背包的物品数量。
  std::function<int(const ItemStack &)> onItemPickup;
  // Inventory insertion also serves non-entity sources, e.g. arrows and buckets.
  std::function<void(const ItemStack &, int)> onItemCollected;
  std::function<void(const ItemStack &)> onHandDrop;
  // Synchronous, before the rod takes damage. The entity is the hooked target
  // or the bobber, and the loot view is valid only during the callback.
  std::function<void(const ItemStack &, const Entity &, std::span<const ItemStack>)>
      onFishingRodHooked;
  std::function<void()> onFishCaught;
  std::function<void(const ItemStack &, const Entity &)> onThrownItemPickedUpByEntity;
  std::function<void(const ItemStack &, const Entity &)> onThrownItemPickedUpByPlayer;
  std::function<void(const DamageSource &)> onDied;
  // Same-level teleport with unchanged rotation and velocity.
  std::function<void(Vec3)> onPositionTeleport;
  std::function<void(int)> onConstructBeacon;

  std::optional<Pos> raidOmenPosition() const noexcept {
    return raidOmenPosition_;
  }
  void setRaidOmenPosition(Pos pos) noexcept { raidOmenPosition_ = pos; }
  void clearRaidOmenPosition() noexcept { raidOmenPosition_.reset(); }

protected:
  void tickDeath(World &world) override;

private:
  void tickCooldowns() override;
  void tickRegeneration(World &world) override;
  void finishPlayerTick(World &world) override;
  void handleShoulderEntities(World &world) override;
  void setShoulderEntity(int slot, nbt::Tag tag);
  std::unique_ptr<ServerPlayerGameMode> gameModeController_;
  std::array<nbt::Tag, 2> shoulders_{nbt::Tag::makeCompound(),
                                     nbt::Tag::makeCompound()};
  std::int64_t timeEntitySatOnShoulder_ = 0;
  bool changingDimension_ = false;
  std::optional<Pos> raidOmenPosition_;
  Vec3 lastClientMovement_{};
  bool clientMovedThisTick_ = false;
};

/// 按 `world.rules.playersSleepingPercentage` 判断当前维度中已有足够数量的存活非旁观者玩家入睡且达到 `ServerPlayer::kSleepDurationTicks`（至少 1 名）。
bool allPlayersSleptThroughNight(const World &world);
/// 判断方块状态是否为床方块（`*_bed`）。
bool isBedBlock(const BlockState &state);

namespace codec {

template <> struct NbtCodec<WardenSpawnTracker> {
  static nbt::Tag encode(const WardenSpawnTracker &value);
  static CodecResult<WardenSpawnTracker> decode(const nbt::Tag &tag);
};

} // namespace codec

} // namespace tuff
