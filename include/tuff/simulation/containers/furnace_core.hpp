#pragma once
#include "tuff/simulation/containers/production_decision.hpp"
// Templated 26.1 Furnace / BlastFurnace / Smoker smelting engine and block
// callbacks (zero World / Entity / BlockEntity / tuff_core dependencies):
// shared identically by `World` and `FixedGridWorld`.
#include "tuff/core/pos.hpp"
#include "tuff/simulation/block_behaviour_table.hpp"
#include "tuff/simulation/containers/container_inventory.hpp"
#include "tuff/simulation/containers/storage_blocks_core.hpp"
#include "tuff/world/block/block.hpp"
#include "tuff/world/item/item.hpp"
#include "tuff/world/item/item_stack.hpp"

#include <algorithm>
#include <optional>
#include <string>
#include <string_view>

namespace tuff::sim {

struct SimSmeltingMatch {
  ItemStack result;
  int cookingTime = 200;
  std::string recipeId;
};

template <typename W, typename Traits = ContainerWorldTraits<W>>
inline void furnaceOnPlaceT(W &world, Pos pos, const BlockState &state,
                            const BlockState &, bool) {
  Traits::ensureContainer(world, pos, state);
}

template <typename W, typename Traits = ContainerWorldTraits<W>>
inline void furnaceAffectRemovalT(W &world, Pos pos, const BlockState &state,
                                  bool) {
  Traits::updateNeighbourForOutputSignal(world, pos, state.block());
}

template <typename W, typename Traits = ContainerWorldTraits<W>>
inline void furnaceServerTickT(W &world, Pos pos, const BlockState &state,
                               typename Traits::FurnaceHandle &furnace) {
  bool changed = false;
  bool wasLit = false;
  bool isLit = false;
  if (Traits::furnaceLitTimeRemaining(furnace) > 0) {
    wasLit = true;
    Traits::setFurnaceLitTimeRemaining(
        furnace, Traits::furnaceLitTimeRemaining(furnace) - 1);
    isLit = Traits::furnaceLitTimeRemaining(furnace) > 0;
  }
  ItemStack fuel = Traits::furnaceGetItem(furnace, 1);
  ItemStack ingredient = Traits::furnaceGetItem(furnace, 0);
  const bool hasIngredient = !ingredient.empty();
  const bool hasFuel = !fuel.empty();
  if (isLit || (hasFuel && hasIngredient)) {
    if (hasIngredient) {
      std::optional<SimSmeltingMatch> recipe =
          Traits::matchSmeltingRecipe(world, furnace, ingredient);
      auto canBurn = [&](const ItemStack &burnResult) {
        if (burnResult.empty())
          return false;
        const ItemStack &resultSlot = Traits::furnaceGetItem(furnace, 2);
        if (resultSlot.empty())
          return true;
        if (!resultSlot.isSameItemSameComponents(burnResult))
          return false;
        const int maxResultCount =
            Traits::furnaceMaxStackSize(furnace, burnResult);
        return resultSlot.count + burnResult.count <= maxResultCount;
      };
      if (recipe) {
        if (canBurn(recipe->result)) {
          if (!isLit) {
            int newLitTime = fuel.fuelBurnTime();
            const ContainerKind kind = Traits::furnaceKind(furnace);
            if (kind == ContainerKind::BlastFurnace ||
                kind == ContainerKind::Smoker) {
              newLitTime /= 2;
            }
            auto ignition = productionDecision<Traits>();
            if constexpr (requires { typename Traits::Production; }) {
              if (newLitTime > 0 &&
                  !ignition.fuel(world, pos, fuel, ingredient, newLitTime))
                newLitTime = 0;
            }
            Traits::setFurnaceLitTimeRemaining(furnace, newLitTime);
            Traits::setFurnaceLitTotalTime(furnace, newLitTime);
            if (newLitTime > 0) {
              const Item *fuelItem = fuel.item();
              --fuel.count;
              if (fuel.count <= 0) {
                const std::string_view remId =
                    fuelItem ? fuelItem->craftingRemainderItem()
                             : std::string_view{};
                Traits::setFurnaceSlotItem(
                    world, furnace, 1,
                    remId.empty() ? ItemStack{} : itemStack(remId, 1));
              } else {
                Traits::setFurnaceSlotItem(world, furnace, 1, fuel);
              }
              ignition.finish(true);
              isLit = true;
              changed = true;
            }
          }
          if (isLit) {
            if (Traits::furnaceCookingTotalTime(furnace) <= 0)
              Traits::setFurnaceCookingTotalTime(furnace, recipe->cookingTime);
            Traits::setFurnaceCookingTimer(
                furnace, Traits::furnaceCookingTimer(furnace) + 1);
            if (Traits::furnaceCookingTimer(furnace) ==
                Traits::furnaceCookingTotalTime(furnace)) {
              Traits::setFurnaceCookingTimer(furnace, 0);
              Traits::setFurnaceCookingTotalTime(furnace, recipe->cookingTime);
              auto smelt = productionDecision<Traits>();
              bool accepted = true;
              if constexpr (requires { typename Traits::Production; }) {
                auto &result = recipe->result;
                const int capacity = Traits::furnaceMaxStackSize(furnace, result) -
                                     Traits::furnaceGetItem(furnace, 2).count;
                accepted = smelt.smelt(world, pos, result, recipe->recipeId, capacity);
              }
              // On denial restart cooking without XP, output or a wet-sponge
              // bucket. Already burning fuel still ages normally.
              if (accepted) {
                ItemStack resultSlot = Traits::furnaceGetItem(furnace, 2);
                if (resultSlot.empty()) {
                  Traits::setFurnaceSlotItem(world, furnace, 2, recipe->result);
                } else {
                  resultSlot.count += recipe->result.count;
                  Traits::setFurnaceSlotItem(world, furnace, 2, resultSlot);
                }
                if (ingredient.is(Items::WET_SPONGE) &&
                    Traits::furnaceGetItem(furnace, 1).is(Items::BUCKET)) {
                  Traits::setFurnaceSlotItem(world, furnace, 1,
                                             itemStack(Items::WATER_BUCKET, 1));
                }
                Traits::shrinkFurnaceInput(world, furnace);
                if constexpr (requires {
                                Traits::onFurnaceRecipeCooked(world, furnace,
                                                              recipe->recipeId);
                              }) {
                  Traits::onFurnaceRecipeCooked(world, furnace, recipe->recipeId);
                }
                smelt.finish(true);
              }
              changed = true;
            }
          } else {
            Traits::setFurnaceCookingTimer(furnace, 0);
          }
        } else {
          Traits::setFurnaceCookingTimer(furnace, 0);
        }
      }
    } else {
      Traits::setFurnaceCookingTimer(furnace, 0);
    }
  } else if (Traits::furnaceCookingTimer(furnace) > 0) {
    Traits::setFurnaceCookingTimer(
        furnace, std::clamp(Traits::furnaceCookingTimer(furnace) - 2, 0,
                            Traits::furnaceCookingTotalTime(furnace)));
  }

  if (wasLit != isLit) {
    changed = true;
    world.setBlock(pos, state.with("lit", isLit ? "true" : "false"), 3);
  }
  if (changed && Traits::isContainerStillAt(world, pos, furnace))
    Traits::setFurnaceChanged(world, furnace);
}

template <typename W, typename Traits = ContainerWorldTraits<W>>
inline void registerFurnaceBlockPack(
    BlockBehaviourTable<W> &table,
    BehaviourRegistrationMode mode = BehaviourRegistrationMode::AllowOverride) {
  for (const Block *block :
       {&Blocks::FURNACE, &Blocks::BLAST_FURNACE, &Blocks::SMOKER}) {
    auto beh = table.callbacksForRegistration(*block, mode);
    beh.onPlace = &furnaceOnPlaceT<W, Traits>;
    beh.affectNeighborsAfterRemoval = &furnaceAffectRemovalT<W, Traits>;
    beh.getAnalogOutputSignal = &detail::containerAnalogAdapter<W, Traits>;
    table.registerBlock(*block, beh, mode);
  }
}

} // namespace tuff::sim
