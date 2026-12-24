#pragma once
/// @file recipe.hpp
/// @brief 26.1 原版配方注册表与合成/熔炼匹配（`assets/recipe26_1/`）。
///
/// 源码对照：`net.minecraft.world.item.crafting.{RecipeManager,ShapedRecipe,
/// ShapelessRecipe,TransmuteRecipe,ImbueRecipe,RepairItemRecipe,
/// AbstractCookingRecipe,CampfireCookingRecipe,StonecutterRecipe,
/// SmithingTransformRecipe,SmithingTrimRecipe,DyeRecipe,DecoratedPotRecipe,
/// BannerDuplicateRecipe,BookCloningRecipe,FireworkRocketRecipe,
/// FireworkStarRecipe,FireworkStarFadeRecipe,MapExtendingRecipe,
/// ShieldDecorationRecipe}`。

#include "tuff/core/nbt.hpp"
#include "tuff/world/entity/entity_data.hpp"

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <map>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace tuff {

class World;

enum class RecipeKind : std::uint8_t {
  CraftingShaped = 0,
  CraftingShapeless,
  CraftingTransmute,
  CraftingImbue,
  CraftingRepairItem,
  CraftingDye,
  CraftingDecoratedPot,
  CraftingSpecialBannerDuplicate,
  CraftingSpecialBookCloning,
  CraftingSpecialFireworkRocket,
  CraftingSpecialFireworkStar,
  CraftingSpecialFireworkStarFade,
  CraftingSpecialMapExtending,
  CraftingSpecialShieldDecoration,
  Smelting,
  Blasting,
  Smoking,
  CampfireCooking,
  Stonecutting,
  SmithingTransform,
  SmithingTrim,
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
  // CraftingDye / CraftingSpecialFireworkStarFade / CraftingSpecialShieldDecoration
  RecipeIngredient targetIngredient;
  // CraftingDye / CraftingSpecialFireworkStar / CraftingSpecialFireworkStarFade
  RecipeIngredient dyeIngredient;
  // CraftingDecoratedPot
  RecipeIngredient potBack;
  RecipeIngredient potLeft;
  RecipeIngredient potRight;
  RecipeIngredient potFront;
  // CraftingSpecialBannerDuplicate / CraftingSpecialShieldDecoration
  RecipeIngredient bannerIngredient;
  // CraftingSpecialBookCloning / CraftingSpecialMapExtending
  int minAllowedGeneration = 0;
  int maxAllowedGeneration = 1;
  // CraftingSpecialFireworkRocket / CraftingSpecialFireworkStar
  RecipeIngredient shellIngredient;
  RecipeIngredient fuelIngredient;
  RecipeIngredient starIngredient;
  RecipeIngredient trailIngredient;
  RecipeIngredient twinkleIngredient;
  std::map<std::string, RecipeIngredient> fireworkShapes;
  ItemStack result;
  // Keep explicit empty values and removals for templates applied to a source.
  nbt::Tag resultPatch;
};

struct CookingRecipe {
  std::string id;
  RecipeKind kind = RecipeKind::Smelting;
  RecipeIngredient ingredient;
  ItemStack result;
  float experience = 0.0f;
  int cookingTime = 200;
};

struct StonecutterRecipe {
  std::string id;
  RecipeIngredient ingredient;
  ItemStack result;
};

struct SmithingRecipe {
  std::string id;
  RecipeKind kind = RecipeKind::SmithingTransform;
  std::optional<RecipeIngredient> templateIngredient;
  RecipeIngredient baseIngredient;
  std::optional<RecipeIngredient> additionIngredient;
  ItemStack result;
  std::string pattern; // Used by SmithingTrim
  nbt::Tag resultPatch;
};

struct CraftingRecipeMatch {
  std::string recipeId;
  ItemStack result;
  bool repairSpecial = false;
  RecipeKind kind = RecipeKind::CraftingShaped;
};

struct SmithingRecipeMatch {
  std::string recipeId;
  RecipeKind kind = RecipeKind::SmithingTransform;
  ItemStack result;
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
                std::span<const ItemStack> slots,
                const World *world = nullptr) const;

  // 26.1 CrafterBlock uses a separate ten-entry lookup cache.
  std::optional<CraftingRecipeMatch>
  matchCrafter(std::span<const ItemStack> slots, const World &world) const;

  const CookingRecipe *matchCooking(RecipeKind kind,
                                    const ItemStack &input) const;
  float cookingRecipeExperience(std::string_view recipeId) const;

  std::vector<const StonecutterRecipe *>
  matchStonecutting(const ItemStack &input) const;

  std::optional<SmithingRecipeMatch>
  matchSmithing(const ItemStack &templateSlot, const ItemStack &baseSlot,
                const ItemStack &additionSlot) const;

  static std::vector<ItemStack>
  remainingItemsForCrafting(std::span<const ItemStack> slots,
                            bool repairSpecial = false);
  static std::vector<ItemStack>
  remainingItemsForCrafting(std::span<const ItemStack> slots,
                            const CraftingRecipeMatch &match);

  std::size_t craftingRecipeCount() const noexcept {
    return craftingRecipes_.size();
  }
  std::size_t cookingRecipeCount() const noexcept {
    return cookingRecipes_.size();
  }
  const std::vector<CookingRecipe> &cookingRecipes() const noexcept {
    return cookingRecipes_;
  }
  std::size_t stonecutterRecipeCount() const noexcept {
    return stonecutterRecipes_.size();
  }
  const std::vector<StonecutterRecipe> &stonecutterRecipes() const noexcept {
    return stonecutterRecipes_;
  }
  std::size_t smithingRecipeCount() const noexcept {
    return smithingRecipes_.size();
  }
  const std::vector<SmithingRecipe> &smithingRecipes() const noexcept {
    return smithingRecipes_;
  }
  bool hasRepairItemRecipe() const noexcept { return hasRepairItemRecipe_; }
  const Diagnostics &diagnostics() const noexcept { return diagnostics_; }

private:
  std::optional<CraftingRecipeMatch>
  matchCraftingImpl(int gridWidth, int gridHeight,
                    std::span<const ItemStack> slots, const World *world,
                    bool forCrafter) const;
  std::uint64_t craftingRevision_ = 0;
  std::vector<CraftingRecipe> craftingRecipes_;
  std::vector<CookingRecipe> cookingRecipes_;
  std::vector<StonecutterRecipe> stonecutterRecipes_;
  std::vector<SmithingRecipe> smithingRecipes_;
  bool hasRepairItemRecipe_ = false;
  Diagnostics diagnostics_;
};

std::filesystem::path discoverDefaultRecipeDirectory();
const RecipeRegistry &defaultRecipeRegistry();

} // namespace tuff
