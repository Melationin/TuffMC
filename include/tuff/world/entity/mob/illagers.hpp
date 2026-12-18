#pragma once
#include "tuff/world/entity/mob/monster.hpp"
/// @file illagers.hpp
/// @brief 26.1 巡逻者/袭击者与灾厄村民体系：
///        `EvokerFangs`、`PatrollingMonster`、`Raider`、`AbstractIllager`、`SpellcasterIllager`、
///        `Pillager`、`Vindicator`、`Evoker`、`Vex`、`Illusioner`、`Ravager`。

#include "tuff/world/entity/ai/goal/ranged_and_special_goals.hpp"
#include "tuff/world/entity/mob_base.hpp"
#include "tuff/world/item/item.hpp"

#include <array>
#include <cstdint>
#include <memory>
#include <optional>
#include <string_view>
#include <vector>

namespace tuff {

class Raid;
class Sheep;

/// 唤魔者尖牙实体（`minecraft:evoker_fangs`），对应原版 `EvokerFangs.java`。
/// 延迟 `Warmup` 刻后触发咬合，对范围内非友方实体造成 6.0 点魔法伤害并在 22 刻生命周期结束后销毁。
class EvokerFangs final : public Entity {
public:
  explicit EvokerFangs(std::string_view typeId = "minecraft:evoker_fangs");
  EvokerFangs(double x, double y, double z, float rotationRadians,
              int warmupDelayTicks, LivingEntity *owner);

  int warmupDelayTicks() const noexcept { return warmupDelayTicks_; }
  void setWarmupDelayTicks(int ticks) noexcept { warmupDelayTicks_ = ticks; }
  int lifeTicks() const noexcept { return lifeTicks_; }

  void setOwner(const LivingEntity *owner);
  LivingEntity *getOwner(World &world) const;
  const std::array<std::int32_t, 4> &ownerUuid() const noexcept {
    return ownerUuid_;
  }

  void tick(World &world) override;
  bool hurtServer(World &world, const DamageSource &source,
                  float amount) override {
    (void)world;
    (void)source;
    (void)amount;
    return false;
  }

  void addAdditionalSaveData(nbt::Tag &compound) const override;
  void readAdditionalSaveData(const nbt::Tag &compound) override;

protected:
  bool isAllowedAdditionalSaveField(std::string_view name) const;

private:
  void dealDamageTo(World &world, LivingEntity &target);

  int warmupDelayTicks_ = 0;
  bool sentSpikeEvent_ = false;
  int lifeTicks_ = 22;
  int ownerId_ = 0;
  std::array<std::int32_t, 4> ownerUuid_{};
};

/// 巡逻怪物基类（`PatrollingMonster.java`），负责巡逻目标、队长旗帜与远距离巡逻。
class PatrollingMonster : public Monster {
public:
  explicit PatrollingMonster(std::string_view typeId);
  ~PatrollingMonster() override = default;

  std::optional<Pos> patrolTarget() const noexcept { return patrolTarget_; }
  void setPatrolTarget(Pos target) noexcept {
    patrolTarget_ = target;
    patrolling_ = true;
  }
  bool hasPatrolTarget() const noexcept { return patrolTarget_.has_value(); }
  void findPatrolTarget(Random &random);

  bool isPatrolLeader() const noexcept { return patrolLeader_; }
  void setPatrolLeader(bool isLeader) noexcept {
    patrolLeader_ = isLeader;
    patrolling_ = true;
  }
  virtual bool canBeLeader() const noexcept { return true; }
  virtual bool canJoinPatrol() const { return true; }
  bool isPatrolling() const noexcept { return patrolling_; }
  void setPatrolling(bool value) noexcept { patrolling_ = value; }

  bool removeWhenFarAway(double distSqr) const override {
    return !patrolling_ || distSqr > 16384.0;
  }

  using Monster::finalizeSpawn;
  SpawnGroupData finalizeSpawn(World &world, SpawnGroupData groupData,
                               EntitySpawnReason reason) override;
  void addAdditionalSaveData(nbt::Tag &compound) const override;
  void readAdditionalSaveData(const nbt::Tag &compound) override;

protected:
  void registerGoals() override;
  bool isAllowedAdditionalSaveField(std::string_view name) const override;

private:
  std::optional<Pos> patrolTarget_;
  bool patrolLeader_ = false;
  bool patrolling_ = false;
};

/// 袭击者抽象基类（`net.minecraft.world.entity.raid.Raider`），维护所属 `Raid`、波次、庆祝姿态与灾厄队长逻辑。
class Raider : public PatrollingMonster {
public:
  static constexpr std::uint8_t kDataCelebratingId = 16;

  explicit Raider(std::string_view typeId);
  ~Raider() override = default;

  virtual void applyRaidBuffs(World &world, int wave, bool always) = 0;

  bool canJoinRaid() const noexcept { return canJoinRaid_; }
  void setCanJoinRaid(bool canJoin) noexcept { canJoinRaid_ = canJoin; }
  int wave() const noexcept { return wave_; }
  void setWave(int wave) noexcept { wave_ = wave; }
  int ticksOutsideRaid() const noexcept { return ticksOutsideRaid_; }
  void setTicksOutsideRaid(int ticks) noexcept { ticksOutsideRaid_ = ticks; }

  void setCurrentRaid(Raid *raid) noexcept;
  void setCurrentRaid(const std::shared_ptr<Raid> &raid) noexcept;
  void clearCurrentRaid() noexcept;
  bool isBoundToRaid(const Raid *raid) const noexcept;
  Raid *currentRaid() const noexcept;
  std::shared_ptr<Raid> currentRaidShared() const noexcept;
  bool hasRaid() const noexcept;
  bool hasRaid(const World &world) const;
  bool hasActiveRaid() const;
  bool isCaptain() const;
  void pickUpItem(World &world, ItemEntity &itemEntity) override;

  bool isCelebrating() const {
    return entityData_.get<bool>(kDataCelebratingId);
  }
  void setCelebrating(bool celebrating) {
    entityData_.set(kDataCelebratingId, celebrating);
  }

  bool canJoinPatrol() const override { return !hasActiveRaid(); }
  bool removeWhenFarAway(double distSqr) const override {
    return currentRaid() == nullptr ? PatrollingMonster::removeWhenFarAway(distSqr)
                                    : false;
  }
  bool requiresCustomPersistence() const noexcept override {
    return PatrollingMonster::requiresCustomPersistence() ||
           currentRaid() != nullptr;
  }

  void aiStep(World &world) override;
  bool hurtServer(World &world, const DamageSource &source,
                  float amount) override;
  void die(World &world, const DamageSource &source) override;
  void syncDataFields() override;
  using Monster::finalizeSpawn;
  SpawnGroupData finalizeSpawn(World &world, SpawnGroupData groupData,
                               EntitySpawnReason reason) override;

  void addAdditionalSaveData(nbt::Tag &compound) const override;
  void readAdditionalSaveData(const nbt::Tag &compound) override;

protected:
  void registerGoals() override;
  void dropCustomDeathLoot(World &world, const DamageSource &source,
                           bool killedByPlayer) override;
  bool isAllowedAdditionalSaveField(std::string_view name) const override;

  std::weak_ptr<Raid> raidWeak_;
  int pendingRaidId_ = 0;
  int wave_ = 0;
  bool canJoinRaid_ = false;
  int ticksOutsideRaid_ = 0;
  bool diedInsideRaid_ = false;

private:
  bool pickUpBanner(World &world, ItemEntity &banner);
};

/// 灾厄村民抽象基类（`AbstractIllager.java`）：手臂姿态、`#minecraft:illager_friends` 同盟与禁攻幼年村民。
class AbstractIllager : public Raider {
public:
  enum class IllagerArmPose : std::uint8_t {
    Crossed = 0,
    Attacking,
    Spellcasting,
    BowAndArrow,
    CrossbowHold,
    CrossbowCharge,
    Celebrating,
    Neutral,
  };

  explicit AbstractIllager(std::string_view typeId);
  ~AbstractIllager() override = default;

  virtual IllagerArmPose armPose() const { return IllagerArmPose::Crossed; }
  bool canAttack(const LivingEntity &target) const override;
  bool considersEntityAsAlly(const Entity &other) const override;
};

/// 施法灾厄村民基类（`SpellcasterIllager.java`）：管理 `SpellTicks` 与 `DATA_SPELL_CASTING_ID`。
class SpellcasterIllager : public AbstractIllager {
public:
  static constexpr std::uint8_t kDataSpellCastingId = 17;

  enum class IllagerSpell : std::uint8_t {
    None = 0,
    SummonVex = 1,
    Fangs = 2,
    Wololo = 3,
    Disappear = 4,
    Blindness = 5,
  };

  explicit SpellcasterIllager(std::string_view typeId);
  ~SpellcasterIllager() override = default;

  IllagerArmPose armPose() const override;
  bool isCastingSpell() const noexcept { return spellCastingTickCount_ > 0; }
  int spellCastingTime() const noexcept { return spellCastingTickCount_; }
  void setSpellCastingTime(int ticks) noexcept {
    spellCastingTickCount_ = ticks;
  }
  IllagerSpell currentSpell() const noexcept { return currentSpell_; }
  void setIsCastingSpell(IllagerSpell spell);

  void customServerAiStep(World &world) override;
  void syncDataFields() override;
  void addAdditionalSaveData(nbt::Tag &compound) const override;
  void readAdditionalSaveData(const nbt::Tag &compound) override;

protected:
  bool isAllowedAdditionalSaveField(std::string_view name) const override;

  int spellCastingTickCount_ = 0;
  IllagerSpell currentSpell_ = IllagerSpell::None;
};

/// 掠夺者（`minecraft:pillager`），对应原版 `Pillager.java`：弩远程射击、5 格背包与袭击附魔弩。
class Pillager final : public AbstractIllager, public RangedAttackMob {
public:
  static constexpr std::uint8_t kDataIsChargingCrossbowId = 17;
  static constexpr std::size_t kInventorySize = 5;

  explicit Pillager(std::string_view typeId = "minecraft:pillager");

  bool isChargingCrossbow() const {
    return entityData_.get<bool>(kDataIsChargingCrossbowId);
  }
  void setChargingCrossbow(bool isCharging) {
    entityData_.set(kDataIsChargingCrossbowId, isCharging);
  }
  IllagerArmPose armPose() const override;

  const std::array<ItemStack, kInventorySize> &inventory() const noexcept {
    return inventory_;
  }
  std::array<ItemStack, kInventorySize> &inventory() noexcept {
    return inventory_;
  }
  bool addToInventory(const ItemStack &stack);

  void performRangedAttack(World &world, LivingEntity &target,
                           float distanceFactor) override;
  void applyRaidBuffs(World &world, int wave, bool always) override;
  using Monster::finalizeSpawn;
  SpawnGroupData finalizeSpawn(World &world, SpawnGroupData groupData,
                               EntitySpawnReason reason) override;

  void syncDataFields() override;
  void addAdditionalSaveData(nbt::Tag &compound) const override;
  void readAdditionalSaveData(const nbt::Tag &compound) override;

protected:
  void registerGoals() override;
  bool isAllowedAdditionalSaveField(std::string_view name) const override;

private:
  std::array<ItemStack, kInventorySize> inventory_{};
};

/// 卫道士（`minecraft:vindicator`），对应原版 `Vindicator.java`：铁斧近战、破门、`Johnny` 全敌意与袭击锋利斧。
class Vindicator final : public AbstractIllager {
public:
  explicit Vindicator(std::string_view typeId = "minecraft:vindicator");

  bool isJohnny() const noexcept { return isJohnny_; }
  void setJohnny(bool johnny) noexcept { isJohnny_ = johnny; }
  void setCustomName(std::optional<std::string> name) override;
  IllagerArmPose armPose() const override;

  void applyRaidBuffs(World &world, int wave, bool always) override;
  void customServerAiStep(World &world) override;
  using Monster::finalizeSpawn;
  SpawnGroupData finalizeSpawn(World &world, SpawnGroupData groupData,
                               EntitySpawnReason reason) override;

  void addAdditionalSaveData(nbt::Tag &compound) const override;
  void readAdditionalSaveData(const nbt::Tag &compound) override;

protected:
  void registerGoals() override;
  bool isAllowedAdditionalSaveField(std::string_view name) const override;

private:
  bool isJohnny_ = false;
};

/// 唤魔者（`minecraft:evoker`），对应原版 `Evoker.java`：尖牙法术、召唤 3 只恼鬼、Wololo 染红蓝羊、死亡掉落不死图腾。
class Evoker final : public SpellcasterIllager {
public:
  explicit Evoker(std::string_view typeId = "minecraft:evoker");

  bool considersEntityAsAlly(const Entity &other) const override;
  void applyRaidBuffs(World &world, int wave, bool always) override {
    (void)world;
    (void)wave;
    (void)always;
  }

  Sheep *wololoTarget() const noexcept { return wololoTarget_.lock().get(); }
  void setWololoTarget(std::shared_ptr<Sheep> target) noexcept {
    wololoTarget_ = std::move(target);
  }

protected:
  void registerGoals() override;

private:
  std::weak_ptr<Sheep> wololoTarget_;
};

/// 恼鬼（`minecraft:vex`），对应原版 `Vex.java`：无碰撞穿墙飞行、蓄力冲锋近战、`bound_pos` 与 `life_ticks` 寿命饥饿。
class Vex final : public Monster {
public:
  static constexpr std::uint8_t kDataFlagsId = 16;
  static constexpr std::int8_t kFlagIsCharging = 1;

  explicit Vex(std::string_view typeId = "minecraft:vex");

  bool isCharging() const {
    return (entityData_.get<std::int8_t>(kDataFlagsId) & kFlagIsCharging) != 0;
  }
  void setCharging(bool charging);

  std::optional<Pos> boundOrigin() const noexcept { return boundOrigin_; }
  void setBoundOrigin(std::optional<Pos> pos) noexcept { boundOrigin_ = pos; }

  bool hasLimitedLife() const noexcept { return hasLimitedLife_; }
  int limitedLifeTicks() const noexcept { return limitedLifeTicks_; }
  void setLimitedLife(int lifeTicks) noexcept {
    hasLimitedLife_ = true;
    limitedLifeTicks_ = lifeTicks;
  }

  void setOwner(const Mob *owner);
  Mob *getOwner(World &world) const;
  const std::array<std::int32_t, 4> &ownerUuid() const noexcept {
    return ownerUuid_;
  }

  bool isFlapping() const override { return tickCount % 4 == 0; }
  void tick(World &world) override;
  void syncDataFields() override;
  using Monster::finalizeSpawn;
  SpawnGroupData finalizeSpawn(World &world, SpawnGroupData groupData,
                               EntitySpawnReason reason) override;

  void addAdditionalSaveData(nbt::Tag &compound) const override;
  void readAdditionalSaveData(const nbt::Tag &compound) override;

protected:
  void registerGoals() override;
  std::unique_ptr<MoveControl> createMoveControl() override;
  bool isAllowedAdditionalSaveField(std::string_view name) const override;

private:
  int ownerId_ = 0;
  std::array<std::int32_t, 4> ownerUuid_{};
  std::optional<Pos> boundOrigin_;
  bool hasLimitedLife_ = false;
  int limitedLifeTicks_ = 0;
};

/// 幻术师（`minecraft:illusioner`），对应原版 `Illusioner.java`：长弓射击、隐身镜像法术与困难/普通+失明法术。
class Illusioner final : public SpellcasterIllager, public RangedAttackMob {
public:
  explicit Illusioner(std::string_view typeId = "minecraft:illusioner");

  IllagerArmPose armPose() const override;
  void performRangedAttack(World &world, LivingEntity &target,
                           float distanceFactor) override;
  void applyRaidBuffs(World &world, int wave, bool always) override {
    (void)world;
    (void)wave;
    (void)always;
  }
  using Monster::finalizeSpawn;
  SpawnGroupData finalizeSpawn(World &world, SpawnGroupData groupData,
                               EntitySpawnReason reason) override;

protected:
  void registerGoals() override;
};

/// 劫掠兽（`minecraft:ravager`），对应原版 `Ravager.java`：100 HP、践踏树叶/农作物、盾反眩晕 40t -> 吼叫 20t、袭击可乘骑、掉落鞍。
class Ravager final : public Raider {
public:
  static constexpr int kAttackDuration = 10;
  static constexpr int kStunDuration = 40;
  static constexpr int kRoarDuration = 20;

  explicit Ravager(std::string_view typeId = "minecraft:ravager");

  int attackTick() const noexcept { return attackTick_; }
  int stunnedTick() const noexcept { return stunnedTick_; }
  int roarTick() const noexcept { return roarTick_; }

  bool canBeLeader() const noexcept override { return false; }
  void applyRaidBuffs(World &world, int wave, bool always) override {
    (void)world;
    (void)wave;
    (void)always;
  }
  int getMaxHeadYRot() const override { return 45; }

  void aiStep(World &world) override;
  bool doHurtTarget(World &world, Entity &target) override;
  void blockedByItem(World &world, LivingEntity &defender) override;
  void updateControlFlags();
  bool isImmobile() const {
    return isDeadOrDying() || isNoAi() || stunnedTick_ > 0 || roarTick_ > 0;
  }

  void addAdditionalSaveData(nbt::Tag &compound) const override;
  void readAdditionalSaveData(const nbt::Tag &compound) override;

protected:
  void registerGoals() override;
  bool isAllowedAdditionalSaveField(std::string_view name) const override;

private:
  void roar(World &world);
  void strongKnockback(Entity &entity);

  int attackTick_ = 0;
  int stunnedTick_ = 0;
  int roarTick_ = 0;
};

} // namespace tuff
