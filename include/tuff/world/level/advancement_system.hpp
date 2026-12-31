#pragma once
/// @file advancement_system.hpp
/// @brief 原版 26.1 进度系统（`AdvancementRegistry`、`CriteriaTriggerEngine`、`PlayerAdvancements`）与 JSON 持久化。
///
/// 源码对照：`net/minecraft/advancements/{Advancement,AdvancementProgress,
/// AdvancementRequirements,AdvancementRewards,DisplayInfo,CriteriaTriggers,
/// TreeNodePosition}`、`net/minecraft/server/PlayerAdvancements.java`、
/// `net/minecraft/server/advancements/AdvancementVisibilityEvaluator.java`。
/// 本头文件位于 `tuff_core`，严禁引入任何 `tuff/network/*` 头文件。

#include "tuff/core/nbt.hpp"
#include "tuff/world/item/item_stack.hpp"

#include <cstdint>
#include <filesystem>
#include <functional>
#include <map>
#include <optional>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace tuff {

struct WorldTagBundle;

namespace adv {

/// 进度边框类型（对齐 26.1 `AdvancementType` 枚举序数）。
enum class AdvancementFrame : std::uint8_t {
  Task = 0,
  Challenge = 1,
  Goal = 2,
};

/// 进度展示元数据（对齐 26.1 `DisplayInfo`）。
struct AdvancementDisplay {
  std::string title;
  std::string description;
  bool titleIsTranslation = false;
  bool descriptionIsTranslation = false;
  nbt::Tag titleComponent;
  nbt::Tag descriptionComponent;
  std::string iconItem = "minecraft:stone";
  int iconCount = 1;
  std::map<std::string, nbt::Tag> iconComponents;
  AdvancementFrame frame = AdvancementFrame::Task;
  std::optional<std::string> background;
  bool showToast = true;
  bool announceToChat = true;
  bool hidden = false;
  float x = 0.0f;
  float y = 0.0f;
};

/// 进度完成奖励（对齐 26.1 `AdvancementRewards`）。
struct AdvancementRewards {
  int experience = 0;
  std::vector<std::string> recipes;
  std::vector<std::string> loot;
  std::optional<std::string> function;

  bool empty() const noexcept {
    return experience == 0 && recipes.empty() && loot.empty() && !function;
  }
};

/// 支持的核心原版 26.1 进度触发器类型（`CriteriaTriggers`）。
enum class CriteriaTriggerId : std::uint8_t {
  InventoryChanged = 0,
  PlayerKilledEntity,
  EntityKilledPlayer,
  ConsumeItem,
  PlacedBlock,
  ChangedDimension,
  Location,
  Tick,
  RecipeUnlocked,
  EnterBlock,
  Impossible,
  BredAnimals,
  TameAnimal,
  EffectsChanged,
  UsedTotem,
  NetherTravel,
  EnchantedItem,
  BrewedPotion,
  SummonedEntity,
  HeroOfTheVillage,
  CuredZombieVillager,
  ThrownItemPickedUpByEntity,
  ThrownItemPickedUpByPlayer,
  FishingRodHooked,
  Unknown,
};

std::string_view criteriaTriggerName(CriteriaTriggerId id) noexcept;
CriteriaTriggerId criteriaTriggerIdFromString(std::string_view name) noexcept;

/// 整数区间谓词（对齐 `MinMaxBounds.Ints`）。
struct IntBounds {
  std::optional<int> min;
  std::optional<int> max;

  bool empty() const noexcept { return !min && !max; }
  bool matches(int value) const noexcept {
    if (min && value < *min)
      return false;
    if (max && value > *max)
      return false;
    return true;
  }
};

/// 浮点区间谓词（对齐 `MinMaxBounds.Doubles`）。
struct DoubleBounds {
  std::optional<double> min;
  std::optional<double> max;

  bool empty() const noexcept { return !min && !max; }
  bool matches(double value) const noexcept {
    if (min && value < *min)
      return false;
    if (max && value > *max)
      return false;
    return true;
  }
};

/// 物品条件谓词（对齐 `ItemPredicate` 核心字段）。
struct AdvItemPredicate {
  std::vector<std::string> items;
  std::optional<std::string> tag;
  IntBounds count;
  std::optional<std::string> potion;
};

/// 实体条件谓词（对齐 `EntityPredicate` 核心字段）。
struct AdvEntityPredicate {
  std::vector<std::string> types;
  std::optional<std::string> typeTag;
  std::optional<bool> isBaby;
  std::optional<bool> inOpenWater;
};

/// 方块条件谓词（对齐 `BlockPredicate` 核心字段）。
struct AdvBlockPredicate {
  std::vector<std::string> blocks;
  std::optional<std::string> tag;
  std::map<std::string, std::string> stateProperties;
};

/// 位置条件谓词（对齐 `LocationPredicate` 核心字段）。
struct AdvLocationPredicate {
  std::optional<std::string> dimension;
  std::vector<std::string> biomes;
  std::vector<std::string> structures;
  DoubleBounds x;
  DoubleBounds y;
  DoubleBounds z;
  std::optional<AdvBlockPredicate> block;
};

/// 伤害来源条件谓词（对齐 `DamageSourcePredicate` 核心字段）。
struct AdvDamageSourcePredicate {
  std::vector<std::string> tags;
  std::optional<AdvEntityPredicate> directEntity;
  std::optional<AdvEntityPredicate> sourceEntity;
  std::optional<bool> blocked;
};

/// 距离条件谓词（对齐 `DistancePredicate`）。
struct AdvDistancePredicate {
  DoubleBounds horizontal;
  DoubleBounds vertical;
  DoubleBounds absolute;
};

/// 玩家自身条件谓词（对齐 `SimpleCriterionTrigger.SimpleInstance.player()`）。
struct AdvPlayerPredicate {
  std::optional<AdvLocationPredicate> location;
  std::vector<std::string> effectIds;
};

/// 触发器条件集合（对应各 `CriterionTriggerInstance` 的谓词字段）。
struct CriterionConditions {
  // SimpleCriterionTrigger common `player` predicate
  std::optional<AdvPlayerPredicate> player;
  // VanillaNetherAdvancements: four inverted armor-slot tests.
  bool excludePiglinSafeArmor = false;

  // inventory_changed
  std::vector<AdvItemPredicate> items;
  IntBounds emptySlots;
  IntBounds fullSlots;
  IntBounds occupiedSlots;

  // fishing_rod_hooked
  std::optional<AdvItemPredicate> rod;

  // consume_item / used_totem / enchanted_item
  std::optional<AdvItemPredicate> item;
  IntBounds levels;

  // player_killed_entity / entity_killed_player / tame_animal / summoned_entity
  std::optional<AdvEntityPredicate> entity;
  std::optional<AdvDamageSourcePredicate> killingBlow;

  // bred_animals
  std::optional<AdvEntityPredicate> parent;
  std::optional<AdvEntityPredicate> partner;
  std::optional<AdvEntityPredicate> child;

  // cured_zombie_villager
  std::optional<AdvEntityPredicate> zombie;
  std::optional<AdvEntityPredicate> villager;

  // enter_block / placed_block
  std::optional<AdvBlockPredicate> block;

  // location / tick / placed_block / player predicate
  std::optional<AdvLocationPredicate> location;

  // nether_travel
  std::optional<AdvLocationPredicate> startPosition;
  std::optional<AdvDistancePredicate> distance;

  // changed_dimension
  std::optional<std::string> fromDimension;
  std::optional<std::string> toDimension;

  // recipe_unlocked
  std::optional<std::string> recipeId;

  // brewed_potion
  std::optional<std::string> potionId;

  // effects_changed
  std::vector<std::string> effectIds;
};

/// 单条进度判据定义。
struct AdvancementCriterion {
  std::string name;
  CriteriaTriggerId trigger = CriteriaTriggerId::Impossible;
  CriterionConditions conditions;
};

/// 进度完整静态定义（对齐 26.1 `Advancement` + `AdvancementHolder`）。
struct AdvancementDefinition {
  std::string id;
  std::optional<std::string> parent;
  std::optional<AdvancementDisplay> display;
  std::map<std::string, AdvancementCriterion> criteria;
  /// CNF 合取范式：外层为 AND，内层为 OR（空时默认按所有 criteria 全集 AND 展开）。
  std::vector<std::vector<std::string>> requirements;
  AdvancementRewards rewards;
  bool sendsTelemetry = false;

  bool isRoot() const noexcept { return !parent.has_value(); }
  std::vector<std::vector<std::string>> effectiveRequirements() const;
  bool validate(std::string *outError = nullptr) const;
};

/// 进度注册表：管理原版内建进度树与数据包 `data/<ns>/advancement/*.json` 加载。
class AdvancementRegistry {
public:
  struct LoadStats {
    std::size_t loadedCount = 0;
    std::size_t parseErrors = 0;
    std::vector<std::string> errors;
  };

  AdvancementRegistry() = default;

  /// 构建并预置原版 26.1 核心进度树（story/nether/end/adventure/husbandry）。
  static AdvancementRegistry createBuiltinVanilla();
  void registerBuiltinVanilla();

  bool add(AdvancementDefinition def, std::string *outError = nullptr);
  bool loadSingleJson(std::string_view advancementId, std::string_view jsonText,
                      std::string *outError = nullptr);
  LoadStats loadDatapackDirectory(const std::filesystem::path &dataRoot);
  void computeLayout();

  void clear();
  bool contains(std::string_view id) const;
  const AdvancementDefinition *get(std::string_view id) const;
  const std::map<std::string, AdvancementDefinition> &all() const noexcept {
    return definitions_;
  }
  std::vector<std::string> roots() const;
  std::vector<std::string> childrenOf(std::string_view parentId) const;
  std::string rootOf(std::string_view id) const;
  std::size_t size() const noexcept { return definitions_.size(); }

private:
  std::map<std::string, AdvancementDefinition> definitions_;
};

/// 单条判据进度状态（对齐 `CriterionProgress`）。
struct CriterionProgress {
  bool granted = false;
  std::int64_t obtainedEpochMillis = 0;
  std::string obtainedIsoUtc;
};

/// 单个进度的玩家达成状态（对齐 `AdvancementProgress`）。
struct AdvancementProgress {
  std::map<std::string, CriterionProgress> criteria;
  bool done = false;

  bool isDone() const noexcept { return done; }
  bool hasProgress() const noexcept;
  void recomputeDone(const AdvancementDefinition &def);
};

/// 进度网络同步增量快照（供 `tuff_protocol` 编码 `update_advancements`）。
struct AdvancementSyncUpdate {
  bool reset = false;
  std::vector<std::string> added;
  std::vector<std::string> removed;
  std::map<std::string, AdvancementProgress> progress;

  bool empty() const noexcept {
    return added.empty() && removed.empty() && progress.empty();
  }
};

/// 玩家进度管理器（对齐 26.1 `PlayerAdvancements`）。
class PlayerAdvancements {
public:
  static constexpr std::int32_t kDataVersion = 4786;

  using RewardCallback = std::function<void(const AdvancementDefinition &)>;
  using AnnounceCallback = std::function<void(const AdvancementDefinition &)>;

  PlayerAdvancements() = default;

  void setRewardCallback(RewardCallback cb) { rewardCallback_ = std::move(cb); }
  void setAnnounceCallback(AnnounceCallback cb) {
    announceCallback_ = std::move(cb);
  }

  /// 授予指定进度的单个判据（按 ISO-8601 UTC 时间戳记录）；若状态发生变更返回 true。
  bool grantCriterion(const AdvancementRegistry &registry,
                      std::string_view advancementId,
                      std::string_view criterionName,
                      std::optional<std::int64_t> epochMillis = std::nullopt);

  /// 撤销指定进度的单个判据；若状态发生变更返回 true。
  bool revokeCriterion(const AdvancementRegistry &registry,
                       std::string_view advancementId,
                       std::string_view criterionName);

  /// 授予或撤销整个进度的全部判据。
  bool grantAdvancement(const AdvancementRegistry &registry,
                        std::string_view advancementId,
                        std::optional<std::int64_t> epochMillis = std::nullopt);
  bool revokeAdvancement(const AdvancementRegistry &registry,
                         std::string_view advancementId);

  bool isDone(std::string_view advancementId) const;
  bool hasProgress(std::string_view advancementId) const;
  const AdvancementProgress *
  progressOf(std::string_view advancementId) const;
  const std::map<std::string, AdvancementProgress> &allProgress() const noexcept {
    return progress_;
  }
  const std::set<std::string> &visibleAdvancements() const noexcept {
    return visible_;
  }

  /// 刷新并消费脏队列，返回下一次 `update_advancements` 所需增量。
  AdvancementSyncUpdate consumeDirtyUpdate(const AdvancementRegistry &registry);

  /// 无副作用构造同步快照：当 `reset == true` 时返回全部可见进度与进度值；
  /// 当 `reset == false` 时仅预览当前未消费的脏增量（不清空脏标记）。
  AdvancementSyncUpdate buildSyncSnapshot(const AdvancementRegistry &registry,
                                          bool reset) const;

  void markAllDirty(const AdvancementRegistry &registry);
  void reset();

  /// 原版 `<worldDir>/advancements/<uuid>.json` 路径工具与 JSON 持久化。
  static std::filesystem::path
  advancementFilePath(const std::filesystem::path &worldDir,
                      std::string_view dashedUuid);

  std::string saveJson() const;
  bool loadJson(std::string_view jsonText, const AdvancementRegistry &registry,
                std::string *outError = nullptr);

  void saveToFile(const std::filesystem::path &path) const;
  bool loadFromFile(const std::filesystem::path &path,
                    const AdvancementRegistry &registry,
                    std::string *outError = nullptr);

  /// 将毫秒时间戳格式化为原版 Java 26.1 进度时间格式（`YYYY-MM-DD HH:MM:SS +0000`）、
  /// 兼容旧版 ISO-8601 UTC（`YYYY-MM-DDTHH:MM:SSZ`）及互转解析。
  static std::string formatObtainedTimestamp(std::int64_t epochMillis);
  static std::string formatIso8601Utc(std::int64_t epochMillis);
  static std::optional<std::int64_t>
  parseTimestampToEpochMillis(std::string_view text);

private:
  void ensureInitialized(const AdvancementRegistry &registry,
                         const AdvancementDefinition &def);
  void markTreeRootDirty(const AdvancementRegistry &registry,
                         std::string_view advancementId);
  static void evaluateVisibilityForRoot(
      const AdvancementRegistry &registry, std::string_view rootId,
      const std::function<bool(std::string_view)> &isDoneFn,
      std::map<std::string, bool> &outVisibility);

  std::map<std::string, AdvancementProgress> progress_;
  std::set<std::string> visible_;
  std::set<std::string> progressChanged_;
  std::set<std::string> rootsToUpdate_;
  bool isFirstSync_ = true;
  RewardCallback rewardCallback_;
  AnnounceCallback announceCallback_;
};

/// 触发器事件上下文：由玩法事件填充并交给 `CriteriaTriggerEngine::dispatch` 匹配判据。
struct TriggerContext {
  // inventory_changed
  std::vector<ItemStack> inventoryItems;
  std::optional<ItemStack> changedStack;
  int emptySlots = 0;
  int fullSlots = 0;
  int occupiedSlots = 0;

  // item-based triggers (consume_item, used_totem, enchanted_item)
  ItemStack item;
  int enchantLevels = 0;

  // entity-based triggers (player_killed_entity, entity_killed_player, tame_animal, summoned_entity)
  std::string entityType;
  // fishing_rod_hooked: item is the rod. Either the hooked item's stack or
  // the complete loot roll can satisfy the item condition.
  std::span<const ItemStack> fishingItems;
  std::optional<bool> fishingOpenWater;
  std::optional<bool> pickupEntityBaby;
  std::optional<bool> wearingPiglinSafeArmor;
  std::vector<std::string> damageTags;
  std::string directDamageEntityType;
  std::string sourceDamageEntityType;
  std::optional<bool> damageBlocked;

  // bred_animals
  std::string parentEntityType;
  std::string partnerEntityType;
  std::string childEntityType;

  // cured_zombie_villager
  std::string zombieEntityType;
  std::string villagerEntityType;

  // block-based triggers (enter_block, placed_block)
  std::string blockId;
  std::map<std::string, std::string> blockStateProperties;

  // location & dimension & travel
  std::string dimension = "minecraft:overworld";
  std::string fromDimension;
  std::string toDimension;
  std::string biome;
  std::string structure;
  double x = 0.0;
  double y = 0.0;
  double z = 0.0;
  bool hasStartPosition = false;
  double startX = 0.0;
  double startY = 0.0;
  double startZ = 0.0;

  // recipe_unlocked / brewed_potion / effects_changed
  std::string recipeId;
  std::string potionId;
  std::vector<std::string> activeEffects;

  std::optional<std::int64_t> timestampEpochMillis;
};

/// 判据触发引擎：将事件上下文与注册表中未完成的进度判据逐条匹配并授予达成状态。
class CriteriaTriggerEngine {
public:
  static std::size_t dispatch(CriteriaTriggerId trigger,
                              const AdvancementRegistry &registry,
                              PlayerAdvancements &advancements,
                              const TriggerContext &ctx,
                              const WorldTagBundle *tags = nullptr);

  static bool matchesCriterion(const AdvancementCriterion &criterion,
                               const TriggerContext &ctx,
                               const WorldTagBundle *tags = nullptr);

  static std::size_t onInventoryChanged(const AdvancementRegistry &registry,
                                        PlayerAdvancements &advancements,
                                        const TriggerContext &ctx,
                                        const WorldTagBundle *tags = nullptr) {
    return dispatch(CriteriaTriggerId::InventoryChanged, registry, advancements,
                    ctx, tags);
  }
  static std::size_t onPlayerKilledEntity(const AdvancementRegistry &registry,
                                          PlayerAdvancements &advancements,
                                          const TriggerContext &ctx,
                                          const WorldTagBundle *tags = nullptr) {
    return dispatch(CriteriaTriggerId::PlayerKilledEntity, registry,
                    advancements, ctx, tags);
  }
  static std::size_t onEntityKilledPlayer(const AdvancementRegistry &registry,
                                          PlayerAdvancements &advancements,
                                          const TriggerContext &ctx,
                                          const WorldTagBundle *tags = nullptr) {
    return dispatch(CriteriaTriggerId::EntityKilledPlayer, registry,
                    advancements, ctx, tags);
  }
  static std::size_t onConsumeItem(const AdvancementRegistry &registry,
                                   PlayerAdvancements &advancements,
                                   const TriggerContext &ctx,
                                   const WorldTagBundle *tags = nullptr) {
    return dispatch(CriteriaTriggerId::ConsumeItem, registry, advancements, ctx,
                    tags);
  }
  static std::size_t onPlacedBlock(const AdvancementRegistry &registry,
                                   PlayerAdvancements &advancements,
                                   const TriggerContext &ctx,
                                   const WorldTagBundle *tags = nullptr) {
    return dispatch(CriteriaTriggerId::PlacedBlock, registry, advancements, ctx,
                    tags);
  }
  static std::size_t onChangedDimension(const AdvancementRegistry &registry,
                                        PlayerAdvancements &advancements,
                                        const TriggerContext &ctx,
                                        const WorldTagBundle *tags = nullptr) {
    return dispatch(CriteriaTriggerId::ChangedDimension, registry, advancements,
                    ctx, tags);
  }
  static std::size_t onLocation(const AdvancementRegistry &registry,
                                PlayerAdvancements &advancements,
                                const TriggerContext &ctx,
                                const WorldTagBundle *tags = nullptr) {
    return dispatch(CriteriaTriggerId::Location, registry, advancements, ctx,
                    tags);
  }
  static std::size_t onTick(const AdvancementRegistry &registry,
                            PlayerAdvancements &advancements,
                            const TriggerContext &ctx,
                            const WorldTagBundle *tags = nullptr) {
    return dispatch(CriteriaTriggerId::Tick, registry, advancements, ctx, tags);
  }
  static std::size_t onRecipeUnlocked(const AdvancementRegistry &registry,
                                      PlayerAdvancements &advancements,
                                      const TriggerContext &ctx,
                                      const WorldTagBundle *tags = nullptr) {
    return dispatch(CriteriaTriggerId::RecipeUnlocked, registry, advancements,
                    ctx, tags);
  }
  static std::size_t onEnterBlock(const AdvancementRegistry &registry,
                                  PlayerAdvancements &advancements,
                                  const TriggerContext &ctx,
                                  const WorldTagBundle *tags = nullptr) {
    return dispatch(CriteriaTriggerId::EnterBlock, registry, advancements, ctx,
                    tags);
  }
  static std::size_t onBredAnimals(const AdvancementRegistry &registry,
                                   PlayerAdvancements &advancements,
                                   const TriggerContext &ctx,
                                   const WorldTagBundle *tags = nullptr) {
    return dispatch(CriteriaTriggerId::BredAnimals, registry, advancements, ctx,
                    tags);
  }
  static std::size_t onTameAnimal(const AdvancementRegistry &registry,
                                  PlayerAdvancements &advancements,
                                  const TriggerContext &ctx,
                                  const WorldTagBundle *tags = nullptr) {
    return dispatch(CriteriaTriggerId::TameAnimal, registry, advancements, ctx,
                    tags);
  }
  static std::size_t onEffectsChanged(const AdvancementRegistry &registry,
                                      PlayerAdvancements &advancements,
                                      const TriggerContext &ctx,
                                      const WorldTagBundle *tags = nullptr) {
    return dispatch(CriteriaTriggerId::EffectsChanged, registry, advancements,
                    ctx, tags);
  }
  static std::size_t onUsedTotem(const AdvancementRegistry &registry,
                                 PlayerAdvancements &advancements,
                                 const TriggerContext &ctx,
                                 const WorldTagBundle *tags = nullptr) {
    return dispatch(CriteriaTriggerId::UsedTotem, registry, advancements, ctx,
                    tags);
  }
  static std::size_t onNetherTravel(const AdvancementRegistry &registry,
                                    PlayerAdvancements &advancements,
                                    const TriggerContext &ctx,
                                    const WorldTagBundle *tags = nullptr) {
    return dispatch(CriteriaTriggerId::NetherTravel, registry, advancements,
                    ctx, tags);
  }
  static std::size_t onEnchantedItem(const AdvancementRegistry &registry,
                                     PlayerAdvancements &advancements,
                                     const TriggerContext &ctx,
                                     const WorldTagBundle *tags = nullptr) {
    return dispatch(CriteriaTriggerId::EnchantedItem, registry, advancements,
                    ctx, tags);
  }
  static std::size_t onBrewedPotion(const AdvancementRegistry &registry,
                                    PlayerAdvancements &advancements,
                                    const TriggerContext &ctx,
                                    const WorldTagBundle *tags = nullptr) {
    return dispatch(CriteriaTriggerId::BrewedPotion, registry, advancements,
                    ctx, tags);
  }
  static std::size_t onSummonedEntity(const AdvancementRegistry &registry,
                                      PlayerAdvancements &advancements,
                                      const TriggerContext &ctx,
                                      const WorldTagBundle *tags = nullptr) {
    return dispatch(CriteriaTriggerId::SummonedEntity, registry, advancements,
                    ctx, tags);
  }
  static std::size_t onHeroOfTheVillage(const AdvancementRegistry &registry,
                                        PlayerAdvancements &advancements,
                                        const TriggerContext &ctx,
                                        const WorldTagBundle *tags = nullptr) {
    return dispatch(CriteriaTriggerId::HeroOfTheVillage, registry, advancements,
                    ctx, tags);
  }
  static std::size_t onCuredZombieVillager(const AdvancementRegistry &registry,
                                           PlayerAdvancements &advancements,
                                           const TriggerContext &ctx,
                                           const WorldTagBundle *tags = nullptr) {
    return dispatch(CriteriaTriggerId::CuredZombieVillager, registry,
                    advancements, ctx, tags);
  }
};

} // namespace adv

using adv::AdvBlockPredicate;
using adv::AdvDamageSourcePredicate;
using adv::AdvDistancePredicate;
using adv::AdvEntityPredicate;
using adv::AdvItemPredicate;
using adv::AdvLocationPredicate;
using adv::AdvPlayerPredicate;
using adv::AdvancementCriterion;
using adv::AdvancementDisplay;
using AdvancementEntry = adv::AdvancementDefinition;
using AdvancementProgressEntry = adv::AdvancementProgress;
using adv::AdvancementFrame;
using adv::AdvancementRegistry;
using adv::AdvancementRewards;
using adv::AdvancementSyncUpdate;
using adv::CriteriaTriggerEngine;
using adv::CriteriaTriggerId;
using adv::CriterionConditions;
using adv::CriterionProgress;
using adv::DoubleBounds;
using adv::IntBounds;
using adv::PlayerAdvancements;
using adv::TriggerContext;
using adv::criteriaTriggerIdFromString;
using adv::criteriaTriggerName;

} // namespace tuff
