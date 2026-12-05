#pragma once
/// @file progression_sync.hpp
/// @brief 协议 775（Minecraft 26.1）进度、统计与配方书同步编解码器（严格归属 `tuff_protocol`）。
///
/// 所有包 ID 均通过 `ProtocolData::packet(...)` 从 `assets/protocol775/packet_ids.tsv` 动态查询。
/// 线格式严格对照 Java 26.1：
/// - `ClientboundUpdateAdvancementsPacket` (`play/clientbound/update_advancements`)
/// - `ClientboundAwardStatsPacket` (`play/clientbound/award_stats`)
/// - `ClientboundRecipeBookSettingsPacket` (`play/clientbound/recipe_book_settings`)
/// - `ClientboundRecipeBookAddPacket` (`play/clientbound/recipe_book_add`)
/// - `ClientboundRecipeBookRemovePacket` (`play/clientbound/recipe_book_remove`)
/// - `ServerboundRecipeBookChangeSettingsPacket` (`play/serverbound/recipe_book_change_settings`)
/// - `ServerboundRecipeBookSeenRecipePacket` (`play/serverbound/recipe_book_seen_recipe`)
/// - `ServerboundSeenAdvancementsPacket` (`play/serverbound/seen_advancements`)
/// - `ServerboundPlaceRecipePacket` (`play/serverbound/place_recipe`)

#include "tuff/core/tag_registry.hpp"
#include "tuff/network/session.hpp"
#include "tuff/network/wire.hpp"
#include "tuff/world/item/item_stack.hpp"
#include "tuff/world/level/advancement_system.hpp"
#include "tuff/world/level/recipe_book.hpp"
#include "tuff/world/level/stats_counter.hpp"

#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace tuff::net {

// ---------------------------------------------------------------------------
// 1. Recipe Display Wire Types (`RecipeDisplayEntry`, `RecipeDisplay`, `SlotDisplay`)
// ---------------------------------------------------------------------------

/// 26.1 `BuiltInRegistries.RECIPE_BOOK_CATEGORY` 序数（0..12）。
enum class RecipeBookCategoryId : std::int32_t {
  CraftingBuildingBlocks = 0,
  CraftingRedstone = 1,
  CraftingEquipment = 2,
  CraftingMisc = 3,
  FurnaceFood = 4,
  FurnaceBlocks = 5,
  FurnaceMisc = 6,
  BlastFurnaceBlocks = 7,
  BlastFurnaceMisc = 8,
  SmokerFood = 9,
  Stonecutter = 10,
  Smithing = 11,
  Campfire = 12,
};

/// 26.1 `BuiltInRegistries.SLOT_DISPLAY` 类型序数（0..10）。
enum class SlotDisplayKind : std::int32_t {
  Empty = 0,
  AnyFuel = 1,
  WithAnyPotion = 2,
  OnlyWithComponent = 3,
  Item = 4,
  ItemStack = 5,
  Tag = 6,
  Dyed = 7,
  SmithingTrim = 8,
  WithRemainder = 9,
  Composite = 10,
};

/// 26.1 `SlotDisplay` 树形线格式描述。
struct SlotDisplay {
  SlotDisplayKind kind = SlotDisplayKind::Empty;
  std::string itemId;               // Item
  tuff::ItemStack itemStack;        // ItemStack (ItemStackTemplate)
  std::string tag;                  // Tag
  std::string componentName;        // OnlyWithComponent
  std::string trimPattern;          // SmithingTrim
  std::vector<SlotDisplay> children; // Composite / unary / binary sub-displays

  static SlotDisplay empty() { return SlotDisplay{}; }
  static SlotDisplay anyFuel() {
    SlotDisplay d;
    d.kind = SlotDisplayKind::AnyFuel;
    return d;
  }
  static SlotDisplay item(std::string id) {
    SlotDisplay d;
    d.kind = SlotDisplayKind::Item;
    d.itemId = std::move(id);
    return d;
  }
  static SlotDisplay stack(tuff::ItemStack s) {
    SlotDisplay d;
    d.kind = SlotDisplayKind::ItemStack;
    d.itemStack = std::move(s);
    return d;
  }
  static SlotDisplay itemTag(std::string tagId) {
    SlotDisplay d;
    d.kind = SlotDisplayKind::Tag;
    d.tag = std::move(tagId);
    return d;
  }
  static SlotDisplay composite(std::vector<SlotDisplay> items) {
    SlotDisplay d;
    d.kind = SlotDisplayKind::Composite;
    d.children = std::move(items);
    return d;
  }
};

/// 26.1 `BuiltInRegistries.RECIPE_DISPLAY` 类型序数（0..4）。
enum class RecipeDisplayKind : std::int32_t {
  CraftingShapeless = 0,
  CraftingShaped = 1,
  Furnace = 2,
  Stonecutter = 3,
  Smithing = 4,
};

/// 26.1 `RecipeDisplay` 线格式描述。
struct RecipeDisplay {
  RecipeDisplayKind kind = RecipeDisplayKind::CraftingShapeless;
  int width = 0;
  int height = 0;
  std::vector<SlotDisplay> ingredients; // CraftingShapeless / CraftingShaped
  SlotDisplay input;                    // Furnace / Stonecutter
  SlotDisplay fuel;                     // Furnace
  SlotDisplay templateSlot;             // Smithing
  SlotDisplay baseSlot;                 // Smithing
  SlotDisplay additionSlot;             // Smithing
  SlotDisplay result;
  SlotDisplay craftingStation;
  int duration = 200;
  float experience = 0.0f;
};

/// 26.1 `Ingredient.CONTENTS_STREAM_CODEC`（`HolderSet<Item>`）。
struct RecipeIngredientWire {
  std::optional<std::string> tag;
  std::vector<std::string> items;
};

/// 26.1 `ClientboundRecipeBookAddPacket.Entry` + `RecipeDisplayEntry`。
struct RecipeDisplayEntry {
  std::int32_t id = 0;
  RecipeDisplay display;
  std::optional<std::int32_t> group;
  RecipeBookCategoryId category = RecipeBookCategoryId::CraftingMisc;
  std::optional<std::vector<RecipeIngredientWire>> craftingRequirements;
  bool notification = false;
  bool highlight = true;
};

// ---------------------------------------------------------------------------
// 2. Clientbound Progression Encoders (Framed Packets)
// ---------------------------------------------------------------------------

Bytes encodeUpdateAdvancements(const ProtocolData &protocol, bool reset,
                               const PlayerAdvancements &advancements,
                               const AdvancementRegistry &registry,
                               bool showAdvancements = true);

Bytes encodeUpdateAdvancements(const ProtocolData &protocol,
                               const AdvancementSyncUpdate &update,
                               const AdvancementRegistry &registry,
                               bool showAdvancements = true);

Bytes encodeAwardStats(const ProtocolData &protocol,
                       const ServerStatsCounter &stats);

Bytes encodeAwardStats(const ProtocolData &protocol,
                       std::span<const StatEntry> entries);

Bytes encodeRecipeBookSettings(const ProtocolData &protocol,
                               const ServerRecipeBook &recipeBook);

Bytes encodeRecipeBookSettings(const ProtocolData &protocol,
                               const RecipeBookSettings &settings);

Bytes encodeRecipeBookAdd(const ProtocolData &protocol,
                          const std::vector<RecipeDisplayEntry> &entries,
                          bool replace);

Bytes encodeRecipeBookRemove(const ProtocolData &protocol,
                             const std::vector<std::int32_t> &displayIds);

Bytes encodePlaceGhostRecipe(const ProtocolData &protocol,
                             std::int32_t containerId,
                             const RecipeDisplay &display);

Bytes encodeSelectAdvancementsTab(const ProtocolData &protocol,
                                  const std::optional<std::string> &tab);

Bytes encodePlayUpdateTags(const ProtocolData &protocol,
                           const WorldTagBundle &tags);

Bytes encodeContainerSetContent(const ProtocolData &protocol,
                                std::int32_t containerId,
                                std::int32_t stateId,
                                std::span<const tuff::ItemStack> slots,
                                const tuff::ItemStack &carriedItem);

bool canEncodeStatEntry(const ProtocolData &protocol, const StatEntry &entry);

// ---------------------------------------------------------------------------
// 3. Serverbound Progression Decoders (Payload Readers)
// ---------------------------------------------------------------------------

struct RecipeBookChangeSettingsPacket {
  RecipeBookType bookType = RecipeBookType::Crafting;
  bool open = false;
  bool filtering = false;
};

struct RecipeBookSeenRecipePacket {
  std::int32_t displayId = 0;
};

enum class SeenAdvancementsAction : std::int32_t {
  OpenedTab = 0,
  ClosedScreen = 1,
};

struct SeenAdvancementsPacket {
  SeenAdvancementsAction action = SeenAdvancementsAction::ClosedScreen;
  std::optional<std::string> tab;
};

struct PlaceRecipePacket {
  std::int32_t containerId = 0;
  std::int32_t recipeDisplayId = 0;
  bool useMaxItems = false;
};

RecipeBookChangeSettingsPacket decodeRecipeBookChangeSettings(Reader &in);
RecipeBookSeenRecipePacket decodeRecipeBookSeenRecipe(Reader &in);
SeenAdvancementsPacket decodeSeenAdvancements(Reader &in);
PlaceRecipePacket decodePlaceRecipe(Reader &in);

} // namespace tuff::net
