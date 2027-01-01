#pragma once

#include "parallel_hashmap/phmap.h"
#include "tuff/world/block/entity/block_entity.hpp"
#include "tuff/world/entity/player_game_mode.hpp"
#include <array>
#include <vector>

namespace tuff {
struct StonecutterRecipe;
enum class StationMenuKind : std::uint8_t {
  None = 0,
  Crafting,
  Enchantment,
  Merchant,
  Anvil,
  Stonecutter,
  Smithing,
  Loom,
  Cartography,
  Grindstone,
  Crafter,
};

// Live menu contents and interaction state for both local and connected
// players. The adapter owns window numbering and sends protocol deltas.
struct PlayerMenuState {
  struct OpenContainer {
    int containerId = 0;
    int menuTypeId = 0;
    Pos pos{};
    BlockEntityType type = BlockEntityType::Chest;
    int slotCount = 0;
    int stateId = 1;
    std::uint64_t lastSeenModCount = 0;
    int quickCraftMode = -1;
    int quickCraftEvent = 0;
    std::vector<int> quickCraftSlots;
    StationMenuKind stationKind = StationMenuKind::None;
    bool isEnchantmentMenu = false;
    std::array<ItemStack, 2> transientSlots{};
    std::array<ItemStack, 4> stationSlots{};
    std::optional<std::string> anvilItemName;
    int anvilCost = 0;
    int anvilRepairItemCountCost = 0;
    bool anvilOnlyRenaming = false;
    int stonecutterSelectedRecipe = -1;
    ItemStack stonecutterLastInput;
    std::vector<const StonecutterRecipe *> stonecutterVisibleRecipes;
    std::int64_t stonecutterLastSoundTime = -1;
    int smithingRecipeError = 0;
    int loomSelectedPatternIndex = -1;
    std::vector<std::string> loomSelectablePatterns;
    std::int64_t loomLastSoundTime = -1;
    std::int64_t cartographyLastSoundTime = -1;
    std::array<int, 9> lastCrafterSlotStates{
        {-1, -1, -1, -1, -1, -1, -1, -1, -1}};
    int lastCrafterTriggered = -1;
    std::array<int, 3> enchantCosts{0, 0, 0};
    std::array<int, 3> enchantClues{-1, -1, -1};
    std::array<int, 3> enchantLevelClues{-1, -1, -1};
    int enchantmentSeed = 0;
    int lastBrewTime = -1;
    int lastFuel = -1;
    bool isMerchantMenu = false;
    int merchantEntityId = 0;
    std::array<ItemStack, 3> merchantSlots{};
    int merchantSelectionHint = -1;
    std::optional<std::size_t> activeMerchantOfferIdx;
    std::size_t lastMerchantOffersCount = 0;
    int lastMerchantXp = 0;
    int lastMerchantLevel = 0;
    bool isCraftingMenu = false;
    bool isBeaconMenu = false;
    bool isEnderChestMenu = false;
    bool isLecternMenu = false;
    bool isVehicleInventoryMenu = false;
    bool isMountMenu = false;
    int vehicleEntityId = 0;
    std::vector<ItemStack> vehicleContents;
    int mountInventoryColumns = 0;
    int lastLecternPage = -1;
    std::array<int, 3> lastBeaconData{{-1, -1, -1}};
    std::array<ItemStack, 10> craftingSlots{};
    int lastFurnaceLitTime = -1;
    int lastFurnaceLitTotal = -1;
    int lastFurnaceCookTime = -1;
    int lastFurnaceCookTotal = -1;
  };
  std::optional<OpenContainer> openContainer;
  ItemStack carriedItem;
  phmap::flat_hash_map<int, int> bundleSelectedItems;
  std::array<ItemStack, 4> craftingGrid{};
  ItemStack craftingOutput;
  std::vector<ItemStack> unreturnedOverflowItems;
  int invQuickCraftMode = -1;
  int invQuickCraftEvent = 0;
  std::vector<int> invQuickCraftSlots;
  PlayerContainer playerContainer;
};
} // namespace tuff
