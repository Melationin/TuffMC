#pragma once
/// @file recipe.hpp
/// @brief 26.1 原版配方注册表与合成/熔炼匹配（`assets/recipe26_1/`）。
///
/// 源码对照：`net.minecraft.world.item.crafting.{RecipeManager,ShapedRecipe,
/// ShapelessRecipe,TransmuteRecipe,ImbueRecipe,RepairItemRecipe,AbstractCookingRecipe}`。

#include "redstone/world/entity/entity_data.hpp"

#include <cstddef>
#include <filesystem>
#include <map>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace redstone {

enum class RecipeKind : std::uint8_t {
  CraftingShaped = 0,
  CraftingShapeless,
  CraftingTransmute,
  CraftingImbue,
  CraftingRepairItem,
  Smelting,
  Blasting,
  Smoking,
};

struct RecipeIngredient {
  std::vector<std::string> itemIds;
  std::vector<std::string> tagIds;

  bool empty() const noexcept { return itemIds.empty() && tagIds.empty(); }
  bool matches(const ItemStack &stack) const;
};

struct CraftingRecipe {
  std::string id;
  RecipeKind kind = RecipeKind::CraftingShaped;
  int width = 0;
  int height = 0;
  int ingredientCount = 0;
  std::vector<std::optional<RecipeIngredient>> shapedSlots;
  std::vector<RecipeIngredient> shapelessIngredients;
  RecipeIngredient transmuteInput;
  RecipeIngredient transmuteMaterial;
  int minMaterialCount = 1;
  int maxMaterialCount = 1;
  bool addMaterialCountToResult = false;
  RecipeIngredient imbueSource;
  RecipeIngredient imbueMaterial;
  ItemStack result;
};

struct CookingRecipe {
  std::string id;
  RecipeKind kind = RecipeKind::Smelting;
  RecipeIngredient ingredient;
  ItemStack result;
  float experience = 0.0f;
  int cookingTime = 200;
};

struct CraftingRecipeMatch {
  std::string recipeId;
  ItemStack result;
  bool repairSpecial = false;
};

class RecipeRegistry {
public:
  struct Diagnostics {
    std::size_t filesScanned = 0;
    std::size_t loadedCount = 0;
    std::size_t parseErrors = 0;
    std::map<std::string, std::size_t> typeCounts;
    std::map<std::string, std::size_t> deferredCounts;
    std::vector<std::string> errors;
  };

  RecipeRegistry() = default;

  bool load(const std::filesystem::path &dir);
  bool loadSingleJson(std::string_view recipeId, std::string_view jsonText,
                      std::string &outError);

  std::optional<CraftingRecipeMatch>
  matchCrafting(int gridWidth, int gridHeight,
                std::span<const ItemStack> slots) const;

  const CookingRecipe *matchCooking(RecipeKind kind,
                                    const ItemStack &input) const;
  float cookingRecipeExperience(std::string_view recipeId) const;

  static std::vector<ItemStack>
  remainingItemsForCrafting(std::span<const ItemStack> slots,
                            bool repairSpecial = false);

  std::size_t craftingRecipeCount() const noexcept {
    return craftingRecipes_.size();
  }
  std::size_t cookingRecipeCount() const noexcept {
    return cookingRecipes_.size();
  }
  bool hasRepairItemRecipe() const noexcept { return hasRepairItemRecipe_; }
  const Diagnostics &diagnostics() const noexcept { return diagnostics_; }

private:
  std::vector<CraftingRecipe> craftingRecipes_;
  std::vector<CookingRecipe> cookingRecipes_;
  bool hasRepairItemRecipe_ = false;
  Diagnostics diagnostics_;
};

std::filesystem::path discoverDefaultRecipeDirectory();
const RecipeRegistry &defaultRecipeRegistry();

} // namespace redstone
