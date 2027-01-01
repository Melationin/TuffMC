#pragma once
/// @file session_progression.hpp
/// @brief 协议 775（Minecraft 26.1）玩家进度、统计与配方书在线会话控制器，以及事务性数据包热重载。
///
/// 严格归属 `tuff_protocol`（不进入 `tuff_core`）。
/// 对外提供无耦合生命周期 API，供 `Session` 与 `server_main.cpp` 直接接入：
/// - `loadForPlayer` / `saveForPlayer` / `saveRecipeBookNbt`
/// - `buildInitialSyncFrames` / `flushDirtyFrames` / `buildStatsResponseFrame`
/// - `handleRecipeBookChangeSettings` / `handleRecipeBookSeenRecipe` / `handleSeenAdvancements` / `handlePlaceRecipe`
/// - `onBlockMined` / `onItemCrafted` / `onItemUsed` / `onEntityKilled` / `onPlayerKilledBy`
///   / `onInventoryChanged` / `onDimensionChanged` / `onConsumeItem` / `onBlockPlaced` / `onTick`
/// - `grantRecipes` / `revokeRecipes`（支持 `/recipe give|take`）
/// - `reloadDataPacksTransactional`（5 类标签 + 进度 + 函数 + `#minecraft:load` / `#minecraft:tick` 事务回滚）

#include "parallel_hashmap/phmap.h"
#include "tuff/core/nbt.hpp"
#include "tuff/network/progression_sync.hpp"
#include "tuff/world/item/item_stack.hpp"
#include "tuff/world/item/recipe.hpp"
#include "tuff/world/entity/player_progression.hpp"

#include <array>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace tuff {
class Block;
class BlockState;
class Item;
class Entity;
class ServerPlayer;
class World;
struct WorldTagBundle;
} // namespace tuff

namespace tuff::net {

/// 单条配方展示目录项（映射 `recipeId <-> displayId` 并携带放置网格信息）。
struct RecipeDisplayCatalogEntry {
  std::string recipeId;
  std::string groupName;
  RecipeDisplayEntry displayEntry;
  bool isSpecial = false;
  bool showNotification = true;
  bool isCrafting = false;
  bool isShaped = false;
  int shapedWidth = 0;
  int shapedHeight = 0;
  std::vector<std::optional<RecipeIngredient>> shapedSlots;
  std::vector<RecipeIngredient> shapelessIngredients;
  ItemStack resultStack;
#ifdef TUFF_SERVUX
  nbt::Tag servuxRecipe;
#endif
};

/// 服务端配方展示目录（对应 `RecipeManager` 的 `allDisplays` + `recipeToDisplay`）。
class RecipeDisplayCatalog {
public:
  RecipeDisplayCatalog() = default;

  void clear();
  bool loadDirectory(const std::filesystem::path &dir);
  bool loadDatapackDirectory(const std::filesystem::path &packRoot);
  bool loadSingleJson(std::string_view recipeId, std::string_view jsonText,
                      std::string *outError = nullptr);
  void addCustomEntry(RecipeDisplayCatalogEntry entry);
  void finalize();

  const RecipeDisplayCatalogEntry *findById(std::string_view recipeId) const;
  const RecipeDisplayCatalogEntry *
  findByDisplayId(std::int32_t displayId) const;
  std::vector<std::string> allUnlockableRecipeIds() const;
  std::size_t size() const noexcept { return entries_.size(); }
  bool empty() const noexcept { return entries_.empty(); }

  static const RecipeDisplayCatalog &defaultCatalog();
#ifdef TUFF_SERVUX
  std::span<const RecipeDisplayCatalogEntry> servuxRecipes() const { return entries_; }
#endif

private:
  std::vector<RecipeDisplayCatalogEntry> entries_;
  phmap::flat_hash_map<std::string, std::size_t> byId_;
  std::vector<std::size_t> byDisplayId_;
};

/// 玩家进度协议适配器。登录前可先加载，绑定后与 ServerPlayer 共享状态。
class SessionProgression {
public:
  SessionProgression();
  explicit SessionProgression(const AdvancementRegistry &registry,
                              const RecipeDisplayCatalog *recipes = nullptr);
  explicit SessionProgression(const AdvancementRegistry *registry,
                              const RecipeDisplayCatalog *recipes = nullptr);

  SessionProgression(const SessionProgression &) = delete;
  SessionProgression &operator=(const SessionProgression &) = delete;

  // Adopt player data or publish pre-login state. Never reload on respawn.
  void bindPlayer(ServerPlayer &player);

  void setAdvancementRegistry(const AdvancementRegistry *registry) {
    advancementRegistry_ = registry;
  }
  const AdvancementRegistry *advancementRegistry() const noexcept {
    return advancementRegistry_;
  }
  void setRecipeCatalog(const RecipeDisplayCatalog *recipes) {
    recipeCatalog_ =
        recipes ? recipes : &RecipeDisplayCatalog::defaultCatalog();
  }
  const RecipeDisplayCatalog &recipeCatalog() const noexcept {
    return recipeCatalog_ ? *recipeCatalog_
                          : RecipeDisplayCatalog::defaultCatalog();
  }

  PlayerAdvancements &advancements() noexcept { return state_->advancements; }
  const PlayerAdvancements &advancements() const noexcept {
    return state_->advancements;
  }
  ServerStatsCounter &stats() noexcept { return state_->stats; }
  const ServerStatsCounter &stats() const noexcept { return state_->stats; }
  ServerRecipeBook &recipeBook() noexcept { return state_->recipeBook; }
  const ServerRecipeBook &recipeBook() const noexcept { return state_->recipeBook; }
  const std::optional<std::string> &selectedAdvancementTab() const noexcept {
    return state_->selectedAdvancementTab;
  }

  /// 重置内部运行态并重新绑定进度奖励/播报回调。
  void resetForSession();

  // --- 生命周期持久化 ---
  void loadForPlayer(const std::filesystem::path &worldDir,
                     std::string_view uuidStr,
                     const nbt::Tag *playerDataRoot);
  void saveForPlayer(const std::filesystem::path &worldDir,
                     std::string_view uuidStr) const;
  nbt::Tag saveRecipeBookNbt() const;

  // --- 协议同步与入站处理器 ---
  std::vector<Bytes> buildInitialSyncFrames(const ProtocolData &protocol,
                                            bool showAdvancements);
  std::vector<Bytes> flushDirtyFrames(const ProtocolData &protocol,
                                      bool showAdvancements);
  Bytes buildStatsResponseFrame(const ProtocolData &protocol);

  std::vector<Bytes> handleRecipeBookChangeSettings(const ProtocolData &protocol,
                                                    Reader &in);
  std::vector<Bytes> handleRecipeBookChangeSettings(const ProtocolData &protocol,
                                                    const RecipeBookChangeSettingsPacket &pkt);
  void handleRecipeBookSeenRecipe(Reader &in);
  void handleRecipeBookSeenRecipe(const RecipeBookSeenRecipePacket &pkt);
  void handleSeenAdvancements(Reader &in);
  void handleSeenAdvancements(const SeenAdvancementsPacket &pkt);

  struct PlaceRecipeOutcome {
    bool mutated = false;
    bool sendGhostRecipe = false;
    std::optional<RecipeDisplay> ghostDisplay;
    ItemStack craftingOutput;
  };

  PlaceRecipeOutcome placeRecipeIntoGrid(const PlaceRecipePacket &pkt,
                                         ServerPlayer &player, World &world,
                                         bool limitedCrafting, int gridWidth,
                                         int gridHeight,
                                         std::span<ItemStack> craftingGrid);
  std::vector<Bytes> handlePlaceRecipe(const ProtocolData &protocol, Reader &in,
                                       ServerPlayer &player, World &world,
                                       bool limitedCrafting);
  std::vector<Bytes> handlePlaceRecipe(const ProtocolData &protocol, Reader &in,
                                       ServerPlayer &player, World &world,
                                       bool limitedCrafting, int gridWidth,
                                       int gridHeight,
                                       std::span<ItemStack> craftingGrid,
                                       std::int32_t stateId = 1,
                                       const ItemStack &carriedItem = {});

  // --- 玩法事件钩子（同步更新 StatsCounter + CriteriaTriggerEngine） ---
  void onBlockMined(std::string_view blockId,
                    const WorldTagBundle *tags = nullptr);
  void onBlockMined(const Block &block, const WorldTagBundle *tags = nullptr);

  void onItemCrafted(std::string_view itemId, int count = 1,
                     const ServerPlayer *player = nullptr,
                     const WorldTagBundle *tags = nullptr);
  void onItemCrafted(const Item &item, int count = 1,
                     const ServerPlayer *player = nullptr,
                     const WorldTagBundle *tags = nullptr);

  void onItemUsed(std::string_view itemId, int count = 1,
                  const WorldTagBundle *tags = nullptr);
  void onItemUsed(const Item &item, int count = 1,
                  const WorldTagBundle *tags = nullptr);

  void onEntityKilled(std::string_view entityTypeId,
                      const std::vector<std::string> &damageTags = {},
                      std::string_view directEntity = {},
                      std::string_view sourceEntity = {},
                      const WorldTagBundle *tags = nullptr);
  void onPlayerKilledBy(std::string_view entityTypeId,
                        const WorldTagBundle *tags = nullptr);
  void onInventoryChanged(const ServerPlayer &player,
                          const WorldTagBundle *tags = nullptr);
  void onInventoryChanged(const ServerPlayer &player,
                          const ItemStack &changedStack,
                          const WorldTagBundle *tags = nullptr);
  void onDimensionChanged(std::string_view from, std::string_view to,
                          const WorldTagBundle *tags = nullptr);
  void onDimensionChanged(std::string_view from, std::string_view to,
                          const ServerPlayer &player,
                          const WorldTagBundle *tags = nullptr);
  void onFishingRodHooked(const ItemStack &rod, const Entity &target,
                          std::span<const ItemStack> loot,
                          const WorldTagBundle *tags = nullptr);
  void onThrownItemPickup(CriteriaTriggerId trigger, const ItemStack &stack,
                          const ServerPlayer &player, const Entity &other,
                          const WorldTagBundle *tags = nullptr);
  void onConsumeItem(const ItemStack &stack,
                     const WorldTagBundle *tags = nullptr);
  void onBlockPlaced(std::string_view blockId,
                     const WorldTagBundle *tags = nullptr);
  void onBlockPlaced(const BlockState &state, const ServerPlayer &player,
                     const WorldTagBundle *tags = nullptr);
  void onSummonedEntity(std::string_view entityTypeId,
                        const WorldTagBundle *tags = nullptr);
  void onCuredZombieVillager(std::string_view zombieTypeId,
                             std::string_view villagerTypeId,
                             const WorldTagBundle *tags = nullptr);
  void onTick(const ServerPlayer &player, const World *world = nullptr);

  // --- `/recipe give|take` 与进度奖励统一配方解锁接口 ---
  std::vector<std::string> awardRecipes(std::span<const std::string> ids,
                                        bool queueForDirtyFlush = true);
  int grantRecipes(const std::vector<std::string> &ids,
                   const ProtocolData &protocol,
                   std::vector<Bytes> &outFrames);
  int revokeRecipes(const std::vector<std::string> &ids,
                    const ProtocolData &protocol,
                    std::vector<Bytes> &outFrames);

  // --- 奖励/状态检查辅助接口 ---
  int takePendingRewardExperience() noexcept;
  std::vector<std::string> takePendingRewardFunctions();
  std::vector<tuff::adv::AdvancementDefinition> takePendingAnnouncements();

  const std::array<ItemStack, 9> &lastPlacedCraftingGrid() const noexcept {
    return lastPlacedGrid_;
  }
  const ItemStack &lastPlacedCraftingOutput() const noexcept {
    return lastPlacedOutput_;
  }

private:
  void bindCallbacks();
  std::vector<std::string> expandRecipeTargets(
      const std::vector<std::string> &ids, bool onlyKnown) const;

  // Remains available for disconnect persistence after entity removal.
  std::shared_ptr<PlayerProgression> state_ = std::make_shared<PlayerProgression>();
  struct Binding {
    SessionProgression &adapter;
  };
  std::shared_ptr<Binding> binding_;
  bool bound_ = false;
  void resetSyncState();
  const AdvancementRegistry *advancementRegistry_ = nullptr;
  const RecipeDisplayCatalog *recipeCatalog_ = nullptr;
  bool tabDirty_ = false;
  std::vector<std::string> pendingAddedRecipes_;
  std::vector<std::int32_t> pendingRemovedDisplayIds_;
  std::array<ItemStack, 9> lastPlacedGrid_{};
  ItemStack lastPlacedOutput_{};
  int lastPlacedGridWidth_ = 0;
  int lastPlacedGridHeight_ = 0;
};

// ---------------------------------------------------------------------------
// 数据包函数与全维事务性 `/reload`
// ---------------------------------------------------------------------------

struct DataPackFunctionLoadResult {
  bool ok = true;
  std::map<std::string, std::vector<std::string>, std::less<>> functions;
  std::map<std::string, std::vector<std::string>, std::less<>> functionTags;
  std::vector<std::string> errors;
};

/// 解析数据包目录列表中的 `data/<ns>/function/**/*.mcfunction` 与 `tags/function/**/*.json`。
DataPackFunctionLoadResult
loadDataPackFunctions(const std::vector<std::filesystem::path> &packs);

struct TransactionalReloadTargets {
  std::vector<World *> worlds;
  AdvancementRegistry *advancements = nullptr;
  RecipeDisplayCatalog *recipeCatalog = nullptr;
  std::vector<std::filesystem::path> previousPacks;
  /// 可选测试/钩子：当需要在指定 World 应用标签后模拟校验失败时注入。
  std::function<bool(World &, const std::vector<std::filesystem::path> &,
                     std::string *)>
      extraWorldValidator;
};

struct TransactionalReloadResult {
  bool applied = false;
  std::vector<std::string> diagnostics;
  std::vector<std::filesystem::path> activePacks;
};

/// 跨全部维度事务性重载 5 类标签（blocks/items/entityTypes/biomes/structures）、
/// 进度注册表 `advancement/**/*.json`、配方目录及函数与函数标签（失败时全部回滚至旧快照）。
TransactionalReloadResult reloadDataPacksTransactional(
    const TransactionalReloadTargets &targets,
    const std::vector<std::filesystem::path> &nextPacks);

} // namespace tuff::net
