#pragma once

#include "tuff/world/item/potion_brewing.hpp"

#include <array>
#include <string>
#include <utility>

namespace tuff::sim {

// BrewingStandBlockEntity.serverTick. The host owns inventory, dirty flags,
// bottle-state writes, remainder drops and the completion event.
template <class Stand, class Fuel, class Changed, class Drop, class Brewed,
          class SetState>
void tickBrewingStand(Stand &stand, const BlockState &state, Fuel isFuel,
                      Changed changed, Drop drop, Brewed brewed,
                      SetState setState) {
  ItemStack fuelStack = stand.getItem(4);
  if (stand.fuel <= 0 && isFuel(fuelStack)) {
    stand.fuel = BrewingRecipes::kFuelUses;
    --fuelStack.count;
    stand.setItem(4, fuelStack.count > 0 ? fuelStack : ItemStack{});
    changed();
  }

  ItemStack ingredient = stand.getItem(3);
  const bool brewable = [&] {
    if (ingredient.empty() || !BrewingRecipes::isIngredient(ingredient))
      return false;
    for (int dest = 0; dest < 3; ++dest) {
      const ItemStack &bottle = stand.getItem(dest);
      if (!bottle.empty() && BrewingRecipes::hasMix(bottle, ingredient))
        return true;
    }
    return false;
  }();

  const bool isBrewing = stand.brewTime > 0;
  if (isBrewing) {
    --stand.brewTime;
    if (stand.brewTime == 0 && brewable) {
      for (int dest = 0; dest < 3; ++dest) {
        const ItemStack &bottle = stand.getItem(dest);
        if (!bottle.empty())
          stand.setItem(dest, BrewingRecipes::mix(ingredient, bottle));
      }
      // BrewingStandBlockEntity.doBrew queries the item AFTER shrinking.
      // An empty stack resolves to air in ItemStack.typeHolder.
      if (--ingredient.count <= 0) {
        ingredient = {};
      } else if (auto id = ingredient.item()->craftingRemainderItem();
                 !id.empty()) {
        if (auto remainder = itemStack(id, 1); !remainder.empty())
          drop(std::move(remainder));
      }
      stand.setItem(3, ingredient);
      brewed();
    } else if (!brewable || ingredient.id() != stand.brewingIngredient) {
      stand.brewTime = 0;
    }
    changed();
  } else if (brewable && stand.fuel > 0) {
    --stand.fuel;
    stand.brewTime = BrewingRecipes::kBrewingTimeTicks;
    stand.brewingIngredient = std::string(ingredient.id());
    changed();
  }

  const std::array<bool, 3> bottleBits{
      !stand.getItem(0).empty(),
      !stand.getItem(1).empty(),
      !stand.getItem(2).empty(),
  };
  if (!stand.potionCountInitialized ||
      bottleBits != stand.lastPotionCount) {
    stand.potionCountInitialized = true;
    stand.lastPotionCount = bottleBits;
    BlockState updated = state;
    for (int b = 0; b < 3; ++b) {
      updated = updated.with("has_bottle_" + std::to_string(b),
                             bottleBits[b] ? "true" : "false");
    }
    if (updated != state)
      setState(updated);
  }
}

} // namespace tuff::sim
