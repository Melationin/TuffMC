#pragma once
#include "tuff/world/entity/mob/overworld_monsters.hpp"
#include "tuff/world/entity/mob/ageable_mob.hpp"
/// @file villager.hpp
/// @brief 26.1 村民与僵尸村民体系：`AbstractVillager`、`Villager`、`VillagerAi` 与 `ZombieVillager`。
///
/// 源码对照：`net.minecraft.world.entity.npc.villager.{AbstractVillager,Villager}`、
/// `net.minecraft.world.entity.ai.behavior.VillagerGoalPackages`、
/// `net.minecraft.world.entity.monster.zombie.ZombieVillager`。

#include "tuff/core/nbt.hpp"
#include "tuff/world/entity/ai/brain/brain.hpp"
#include "tuff/world/entity/ai/brain/villager_schedule.hpp"
#include "tuff/world/entity/ai/gossip/gossip_container.hpp"
#include "tuff/world/entity/npc/merchant_offers.hpp"
#include "tuff/world/level/poi.hpp"

#include <array>
#include <cstdint>
#include <memory>
#include <optional>
#include <string_view>
#include <vector>

namespace tuff {

std::optional<Pos> villagerPoiInWorld(const Brain &brain, MemoryModuleType slot,
                                      const World &world);

class ServerPlayer;
class Villager;

/// 对齐 26.1 `net.minecraft.world.entity.ai.village.ReputationEventType`。
enum class ReputationEventType : std::uint8_t {
  ZombieVillagerCured = 0,
  GolemKilled = 1,
  Trade = 2,
  VillagerHurt = 3,
  VillagerKilled = 4,
};

/// 交易型生物公共抽象基类，对齐 26.1 `net.minecraft.world.entity.npc.villager.AbstractVillager`。
class AbstractVillager : public AgeableMob {
public:
  static constexpr std::uint8_t kDataUnhappyCounter = 18;
  static constexpr std::size_t kInventorySize = 8;

  explicit AbstractVillager(std::string_view typeId);

  int getUnhappyCounter() const;
  void setUnhappyCounter(int value);
  virtual int getVillagerXp() const { return 0; }
  virtual bool canRestock() const { return false; }

  MerchantOffers &getOffers(World &world);
  const MerchantOffers &offers() const noexcept { return offers_; }
  MerchantOffers &mutableOffers() noexcept { return offers_; }
  std::uint64_t offersRevision() const noexcept { return offersRevision_; }
  void setOffers(MerchantOffers offers) {
    offers_ = std::move(offers);
    ++offersRevision_;
  }

  virtual void setTradingPlayer(std::shared_ptr<ServerPlayer> player);
  std::shared_ptr<ServerPlayer> getTradingPlayer() const;
  bool isTrading() const;

  const std::vector<ItemStack> &inventory() const noexcept { return inventory_; }
  std::vector<ItemStack> &mutableInventory() noexcept { return inventory_; }
  ItemStack addToInventory(ItemStack stack);
  bool canAddToInventory(const ItemStack &stack) const;
  int countItemInInventory(std::string_view itemId) const;
  int removeItemTypeFromInventory(std::string_view itemId, int maxCount);
  void clearInventory();

  virtual void notifyTrade(World &world, MerchantOffer &offer,
                           ServerPlayer *player = nullptr);
  virtual void updateTrades(World &world) = 0;

  /// 服务端交易执行 API（供 Protocol 775 Merchant UI 与自动化测试直接调用）。
  bool executeTrade(World &world, std::size_t offerIndex, ItemStack &slotA,
                    ItemStack &slotB, ItemStack &outResult,
                    ServerPlayer *player = nullptr);

  void syncDataFields() override;
  void die(World &world, const DamageSource &source) override;
  void addAdditionalSaveData(nbt::Tag &compound) const override;
  void readAdditionalSaveData(const nbt::Tag &compound) override;

  using AgeableMob::finalizeSpawn;
  SpawnGroupData finalizeSpawn(Random &random, float specialMultiplier,
                               SpawnGroupData groupData,
                               EntitySpawnReason reason) override;

protected:
  virtual void rewardTradeXp(World &world, const MerchantOffer &offer,
                             ServerPlayer *player) {
    (void)world;
    (void)offer;
    (void)player;
  }
  virtual void stopTrading();
  bool isAllowedAdditionalSaveField(std::string_view name) const override;

  MerchantOffers offers_;
  std::uint64_t offersRevision_ = 0;
  std::weak_ptr<ServerPlayer> tradingPlayer_;
  std::vector<ItemStack> inventory_;
};

/// 村民实体（`minecraft:villager`），对齐 26.1 `Villager.java`。
/// 由 `Brain` + `VillagerSchedule` + `PoiStorage` 驱动日常工作、睡眠、集会八卦、
/// 食物分享、繁殖、农夫耕作、交易声誉升级与铁傀儡召唤。
class Villager final : public AbstractVillager {
public:
  static constexpr std::uint8_t kDataVillagerData = 19;
  static constexpr std::uint8_t kDataVillagerDataFinalized = 20;

  static constexpr int kBreedingFoodThreshold = 12;
  static constexpr int kExcessFoodThreshold = 24;
  static constexpr int kMaxGossipTopics = 10;
  static constexpr int kGossipCooldown = 1200;
  static constexpr int kGossipDecayInterval = 24000;
  static constexpr int kGolemAgreeDistance = 10;
  static constexpr int kGolemNeededGossip = 5;
  static constexpr int kGolemNeededPanic = 3;
  static constexpr std::int64_t kTimeSinceSleepingForGolem = 24000;
  static constexpr float kSpeedModifier = 0.5f;

  explicit Villager(std::string_view typeId = "minecraft:villager");

  Brain &brain() noexcept { return brain_; }
  const Brain &brain() const noexcept { return brain_; }

  VillagerDataValue getVillagerData() const;
  void setVillagerData(VillagerDataValue data);
  VillagerTypeId villagerType() const;
  VillagerProfessionId profession() const;
  int villagerLevel() const;
  void setProfession(VillagerProfessionId profession);
  void setVillagerType(VillagerTypeId type);
  void setVillagerLevel(int level);

  int getVillagerXp() const override { return villagerXp_; }
  void setVillagerXp(int xp) noexcept { villagerXp_ = xp; }
  int foodLevel() const noexcept { return foodLevel_; }
  void setFoodLevel(int level) noexcept {
    foodLevel_ = std::clamp(level, 0, 255);
  }
  bool assignProfessionWhenSpawned() const noexcept {
    return assignProfessionWhenSpawned_;
  }
  void setAssignProfessionWhenSpawned(bool value) noexcept {
    assignProfessionWhenSpawned_ = value;
  }

  GossipContainer &gossips() noexcept { return gossips_; }
  const GossipContainer &gossips() const noexcept { return gossips_; }
  void setGossips(const GossipContainer &other) { gossips_.putAll(other); }

  std::int64_t lastRestockGameTime() const noexcept {
    return lastRestockGameTime_;
  }
  int numberOfRestocksToday() const noexcept { return numberOfRestocksToday_; }
  std::int64_t lastGossipTime() const noexcept { return lastGossipTime_; }
  std::int64_t lastGossipDecayTime() const noexcept {
    return lastGossipDecayTime_;
  }

  void refreshBrain(World &world);
  void updateBrainActivity(World &world);

  // POI 票据生命周期管理
  void releasePoi(World &world, MemoryModuleType slot);
  void releaseAllPois(World &world);
  void validatePois(World &world);

  // 睡眠控制
  void startSleeping(World &world, Pos bedPos) override;
  void stopSleeping(World &world) override;
  void stopSleeping() override;

  // 补货、交易与声誉
  bool canRestock() const override { return true; }
  bool shouldRestock(World &world);
  void restock(World &world);
  int getPlayerReputation(const EntityUuid &playerUuid) const;
  void updateSpecialPrices(const ServerPlayer &player);
  void resetSpecialPrices();
  void setTradingPlayer(std::shared_ptr<ServerPlayer> player) override;
  void notifyTrade(World &world, MerchantOffer &offer,
                   ServerPlayer *player = nullptr) override;
  void onReputationEventFrom(ReputationEventType type, const Entity &source);

  // 食物、繁殖与农夫拾取
  bool canBreed() const;
  bool hungry() const noexcept { return foodLevel_ < kBreedingFoodThreshold; }
  void eatUntilFull();
  void eatAndDigestFood();
  bool hasExcessFood() const;
  bool wantsMoreFood() const;
  int countFoodPointsInInventory() const;
  bool hasFarmSeeds() const;
  bool wantsToPickUp(World &world, const ItemStack &stack) const;
  std::shared_ptr<Villager> getBreedOffspring(World &world,
                                              const Villager &partner) const;

  // 八卦与铁傀儡召唤
  void gossip(World &world, Villager &target, std::int64_t timestamp);
  bool golemSpawnConditionsMet(std::int64_t gameTime) const;
  bool wantsToSpawnGolem(std::int64_t gameTime) const;
  bool spawnGolemIfNeeded(World &world, std::int64_t gameTime,
                          int villagersNeededToAgree);

  // Entity / LivingEntity / Mob 覆写
  void setAge(int newAge) override;
  EntityDimensions getDimensions(Pose pose) const override;
  bool removeWhenFarAway(double distSqr) const override {
    (void)distSqr;
    return false;
  }
  void tick(World &world) override;
  void aiStep(World &world) override;
  void customServerAiStep(World &world) override;
  void travel(World &world, Vec3 input) override;
  bool interact(World &world, ServerPlayer &player) override;
  bool hurtServer(World &world, const DamageSource &source,
                  float amount) override;
  void die(World &world, const DamageSource &source) override;
  void syncDataFields() override;
  void addAdditionalSaveData(nbt::Tag &compound) const override;
  void readAdditionalSaveData(const nbt::Tag &compound) override;

  using AbstractVillager::finalizeSpawn;
  SpawnGroupData finalizeSpawn(World &world, SpawnGroupData groupData,
                               EntitySpawnReason reason) override;
  SpawnGroupData finalizeSpawn(Random &random, float specialMultiplier,
                               SpawnGroupData groupData,
                               EntitySpawnReason reason) override;

  static int foodPointsForItem(std::string_view itemId) noexcept;
  static bool isPlantableSeed(std::string_view itemId);
  static bool isVillagerPickUpItem(std::string_view itemId);

protected:
  void registerGoals() override;
  void updateTrades(World &world) override;
  void rewardTradeXp(World &world, const MerchantOffer &offer,
                     ServerPlayer *player) override;
  void stopTrading() override;
  bool isAllowedAdditionalSaveField(std::string_view name) const override;

private:
  void ageBoundaryReached(World &world);
  bool needsToRestock() const;
  bool allowedToRestock(std::int64_t gameTime) const;
  void resetNumberOfRestocks(World &world);
  void catchUpDemand(World &world);
  void updateDemand(World &world);
  bool shouldIncreaseLevel() const;
  void increaseMerchantCareer(World &world);
  void maybeDecayGossip(World &world);
  void applyReputationEvent(ReputationEventType type, const EntityUuid &source);
  void tellWitnessesThatIWasMurdered(World &world, const Entity &murderer);

  Brain brain_;
  int updateMerchantTimer_ = 0;
  bool increaseProfessionLevelOnUpdate_ = false;
  std::optional<EntityUuid> lastTradedPlayer_;
  int foodLevel_ = 0;
  GossipContainer gossips_;
  std::int64_t lastGossipTime_ = 0;
  std::int64_t lastGossipDecayTime_ = 0;
  int villagerXp_ = 0;
  std::int64_t lastRestockGameTime_ = 0;
  int numberOfRestocksToday_ = 0;
  std::int64_t lastRestockCheckDay_ = -1;
  bool assignProfessionWhenSpawned_ = false;
  bool brainNeedsRefresh_ = false;
};

/// 村民大脑调度与行为静态辅助入口（实现位于 `villager_ai.cpp`）。
struct VillagerAi {
  static void initBrain(Villager &villager, Brain &brain);
  static void updateActivity(World &world, Villager &villager);
  static std::uint32_t acquirableJobSiteMask(VillagerProfessionId profession);
  static std::uint32_t heldJobSiteMask(VillagerProfessionId profession);
  static bool isValidBedPoi(World &world, Pos pos);
};

/// 僵尸村民实体（`minecraft:zombie_villager`），对齐 26.1 `ZombieVillager.java`。
class ZombieVillager final : public Zombie {
public:
  static constexpr std::uint8_t kDataConvertingId = 19;
  static constexpr std::uint8_t kDataVillagerData = 20;
  static constexpr std::uint8_t kDataVillagerDataFinalized = 21;

  static constexpr int kVillagerConversionWaitMin = 3600;
  static constexpr int kVillagerConversionWaitMax = 6000;
  static constexpr int kMaxSpecialBlocksCount = 14;
  static constexpr int kSpecialBlockRadius = 4;

  explicit ZombieVillager(
      std::string_view typeId = "minecraft:zombie_villager");

  bool isConverting() const;
  int conversionTime() const noexcept { return villagerConversionTime_; }
  void setConversionTime(int ticks) noexcept { villagerConversionTime_ = ticks; }
  const std::optional<EntityUuid> &conversionStarter() const noexcept {
    return conversionStarter_;
  }

  VillagerDataValue getVillagerData() const;
  void setVillagerData(VillagerDataValue data);
  void setGossipsTag(nbt::Tag gossips) { gossipsTag_ = std::move(gossips); }
  void setOffersTag(nbt::Tag offers) { offersTag_ = std::move(offers); }
  int villagerXp() const noexcept { return villagerXp_; }
  void setVillagerXp(int xp) noexcept { villagerXp_ = xp; }

  void startConverting(World &world, std::optional<EntityUuid> starter,
                       int time);
  int getConversionProgress(World &world);
  std::shared_ptr<Villager> finishConversion(World &world);

  void tick(World &world) override;
  bool interact(World &world, ServerPlayer &player) override;
  bool removeWhenFarAway(double distSqr) const override {
    (void)distSqr;
    return !isConverting() && villagerXp_ == 0;
  }
  EntityDimensions getDimensions(Pose pose) const override;
  void syncDataFields() override;
  void addAdditionalSaveData(nbt::Tag &compound) const override;
  void readAdditionalSaveData(const nbt::Tag &compound) override;

  using Zombie::finalizeSpawn;
  SpawnGroupData finalizeSpawn(World &world, SpawnGroupData groupData,
                               EntitySpawnReason reason) override;
  SpawnGroupData finalizeSpawn(Random &random, float specialMultiplier,
                               SpawnGroupData groupData,
                               EntitySpawnReason reason) override;

protected:
  bool isAllowedAdditionalSaveField(std::string_view name) const override;

private:
  int villagerConversionTime_ = -1;
  std::optional<EntityUuid> conversionStarter_;
  std::optional<nbt::Tag> gossipsTag_;
  std::optional<nbt::Tag> offersTag_;
  int villagerXp_ = 0;
};

} // namespace tuff
