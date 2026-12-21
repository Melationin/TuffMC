#pragma once
/// @file potion_brewing.hpp
/// @brief 定义原版 26.1 酿造配方表 `PotionBrewing` 与燃料/容器判定。
///
/// 源码对照：`net.minecraft.world.item.alchemy.PotionBrewing`。

#include "tuff/world/item/item.hpp"

#include <string_view>

namespace tuff {

/// 原版 26.1 药水酿造配方与容器转换规则查询。
struct BrewingRecipes {
  static constexpr int kBrewingTimeTicks = 400;
  static constexpr int kFuelUses = 20;

  static bool isContainer(const ItemStack &stack);
  static bool isContainerIngredient(const ItemStack &ingredient);
  static bool isPotionIngredient(const ItemStack &ingredient);
  static bool isIngredient(const ItemStack &ingredient);

  static bool hasContainerMix(const ItemStack &source,
                              const ItemStack &ingredient);
  static bool hasPotionMix(const ItemStack &source,
                           const ItemStack &ingredient);
  static bool hasMix(const ItemStack &source, const ItemStack &ingredient);
  static ItemStack mix(const ItemStack &ingredient, const ItemStack &source);
};

// Fuel is a gameplay tag. Standalone hosts supply their own fuel predicate.
struct PotionBrewing : BrewingRecipes {
  static bool isBrewingFuel(const ItemStack &stack);
};

} // namespace tuff
