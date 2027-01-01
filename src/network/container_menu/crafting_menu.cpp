#ifdef TUFF_PLUGIN_LOADER
#include "mods/plugin_loader/bridge/production.hpp"
#endif
#include "network/inbound.hpp"
#include "network/container_menu/menu_internal.hpp"
#include "tuff/network/progression_sync.hpp"
#include "tuff/network/session_progression.hpp"
#include "tuff/world/item/item_use.hpp"
#include "tuff/world/level/map_data.hpp"

#include <algorithm>
#include <optional>
#include <span>

namespace tuff::net {
namespace {

void consumeCraftingIngredients(std::span<ItemStack> grid,
                                const CraftingRecipeMatch &match,
                                const auto &returnRemainder) {
  auto remainders = RecipeRegistry::remainingItemsForCrafting(grid, match);
  for (std::size_t i = 0; i < grid.size(); ++i) {
    auto &ingredient = grid[i];
    if (!ingredient.empty() && --ingredient.count <= 0)
      ingredient = {};
    if (i >= remainders.size() || remainders[i].empty())
      continue;
    auto &remainder = remainders[i];
    if (ingredient.empty()) {
      ingredient = std::move(remainder);
    } else if (ingredient.isSameItemSameComponents(remainder) &&
               ingredient.count + remainder.count <= ingredient.maxStackSize()) {
      ingredient.count += remainder.count;
    } else {
      returnRemainder(std::move(remainder));
    }
  }
}

bool isSpecialCraftingRecipe(const CraftingRecipeMatch &match) noexcept {
  if (match.repairSpecial)
    return true;
  switch (match.kind) {
  case RecipeKind::CraftingRepairItem:
  case RecipeKind::CraftingDecoratedPot:
  case RecipeKind::CraftingSpecialBannerDuplicate:
  case RecipeKind::CraftingSpecialBookCloning:
  case RecipeKind::CraftingSpecialFireworkRocket:
  case RecipeKind::CraftingSpecialFireworkStar:
  case RecipeKind::CraftingSpecialFireworkStarFade:
  case RecipeKind::CraftingSpecialMapExtending:
  case RecipeKind::CraftingSpecialShieldDecoration:
    return true;
  default:
    return false;
  }
}

// CraftingMenu.java:62 + RecipeCraftingHolder.java:29-35:
// Enforce doLimitedCrafting gamerule for non-special crafting recipes.
bool isCraftingRecipeAllowed(const CraftingRecipeMatch &match,
                             const World *world,
                             const SessionProgression *progression) {
  if (!world || !world->rules.limitedCrafting)
    return true;
  if (isSpecialCraftingRecipe(match))
    return true;
  return progression != nullptr &&
         progression->recipeBook().contains(match.recipeId);
}

} // namespace

void MenuController::updateCraftingOutput() {
  if (openContainer_ && openContainer_->isCraftingMenu) {
    std::span<const ItemStack> grid(openContainer_->craftingSlots.data() + 1, 9);
    auto match = defaultRecipeRegistry().matchCrafting(3, 3, grid, world_);
    if (match && !isCraftingRecipeAllowed(*match, world_, progression_))
      match.reset();
    openContainer_->craftingSlots[0] =
        match ? std::move(match->result) : ItemStack{};
    return;
  }
  auto match = defaultRecipeRegistry().matchCrafting(2, 2, craftingGrid_, world_);
  if (match && !isCraftingRecipeAllowed(*match, world_, progression_))
    match.reset();
  craftingOutput_ = match ? std::move(match->result) : ItemStack{};
}

void MenuController::sendPlayerInventoryContent() {
  syncHeldEquipment();
  if (phase_ != Phase::Play)
    return;
  updateCraftingOutput();
  if (!client())
    return;
  Writer out;
  out.varInt(0);
  out.varInt(invStateId_);
  out.varInt(46);
  stack(out, craftingOutput_);
  for (int i = 0; i < 4; ++i)
    stack(out, craftingGrid_[static_cast<std::size_t>(i)]);
  for (int i = 5; i <= 8; ++i)
    stack(out, playerInventory()[39 - (i - 5)]);
  for (int i = 9; i <= 35; ++i)
    stack(out, playerInventory()[i]);
  for (int i = 0; i <= 8; ++i)
    stack(out, playerInventory()[i]);
  stack(out, playerInventory()[40]);
  stack(out, carriedItem_);
  send("container_set_content", std::move(out));
}

void MenuController::closePlayerInventoryMenu() {
  if (!carriedItem_.empty()) {
    returnItemToInventory(std::move(carriedItem_));
    carriedItem_ = {};
  }
  for (auto &craftSlot : craftingGrid_) {
    if (!craftSlot.empty()) {
      returnItemToInventory(std::move(craftSlot));
      craftSlot = {};
    }
  }
  craftingOutput_ = {};
  invQuickCraftMode_ = -1;
  invQuickCraftSlots_.clear();
  sendPlayerInventoryContent();
}

void Session::handlePlaceRecipe(const InboundPacket &in) {
  const auto &pkt = in.get<PlaceRecipePacket>();
  if (!progression_ || !playerEntity_ || !world_ || phase_ != Phase::Play)
    return;
  if (playerEntity_->isSpectator() || playerMode() == 3)
    return;

  const bool isPlayerInv = !openContainer_.has_value();
  int gridWidth = 0;
  int gridHeight = 0;
  std::span<ItemStack> activeGrid;
  if (isPlayerInv) {
    if (pkt.containerId != 0)
      return;
    gridWidth = 2;
    gridHeight = 2;
    activeGrid = std::span<ItemStack>(craftingGrid_);
  } else {
    if (!openContainer_->isCraftingMenu ||
        pkt.containerId != openContainer_->containerId) {
      return;
    }
    if (!world_->isLoaded(openContainer_->pos) ||
        !hasChunk(openContainer_->pos) ||
        !isWithinBlockInteractionRange(openContainer_->pos, 4.0) ||
        !world_->getBlock(openContainer_->pos).is(Blocks::CRAFTING_TABLE)) {
      closeOpenContainer(true);
      return;
    }
    gridWidth = 3;
    gridHeight = 3;
    activeGrid =
        std::span<ItemStack>(openContainer_->craftingSlots.data() + 1, 9);
  }

  syncHeldEquipment();
  syncingPlayerEquipment_ = true;
  const SessionProgression::PlaceRecipeOutcome outcome =
      progression_->placeRecipeIntoGrid(pkt, *playerEntity_, *world_,
                                        world_->rules.limitedCrafting,
                                        gridWidth, gridHeight, activeGrid);
  syncingPlayerEquipment_ = false;

  if (outcome.mutated) {
    syncHeldEquipment();
    updateCraftingOutput();
    if (isPlayerInv) {
      invStateId_ = (invStateId_ + 1) & 0x7FFF;
      sendPlayerInventoryContent();
    } else {
      ++openContainer_->stateId;
      sendContainerContent();
    }
  }
  if (outcome.sendGhostRecipe && outcome.ghostDisplay) {
    sendSyncedPacket(
        encodePlaceGhostRecipe(data_, pkt.containerId, *outcome.ghostDisplay));
  }
}

std::optional<ItemStack> MenuController::performOneCraft(MenuClickContext &ctx) {
  if (!ctx.isPlayerInv && !ctx.isCraftingMenu)
    return std::nullopt;
  std::span<ItemStack> grid =
      ctx.isCraftingMenu
          ? std::span<ItemStack>(openContainer_->craftingSlots.data() + 1, 9)
          : std::span<ItemStack>(craftingGrid_);
  const int gridSize = ctx.isCraftingMenu ? 3 : 2;
  auto match = defaultRecipeRegistry().matchCrafting(gridSize, gridSize, grid,
                                                     world_);
  if (!match || match->result.empty() ||
      !isCraftingRecipeAllowed(*match, world_, progression_)) {
    return std::nullopt;
  }
#ifdef TUFF_PLUGIN_LOADER
  plugin::Production craft;
  const Pos pos = ctx.isCraftingMenu ? openContainer_->pos
                                     : playerEntity_ ? playerEntity_->blockPosition() : Pos{};
  if (world_ && !craft.allow(*world_, playerEntity_.get(), TP_CRAFT, pos,
                             match->result.id(), match->recipeId, gridSize,
                             match->result.count, match->result.count))
    return std::nullopt;
#endif
  if (world_ && match->result.is(Items::FILLED_MAP))
    applyMapPostProcessing(*world_, match->result);
  consumeCraftingIngredients(
      grid, *match,
      [&](ItemStack stack) { returnItemToInventory(std::move(stack)); });
  if (ctx.isCraftingMenu)
    ctx.containerMutated = true;
  updateCraftingOutput();
#ifdef TUFF_PLUGIN_LOADER
  craft.finish(true);
#endif
  return std::move(match->result);
}

void MenuController::handleCraftingPickupOutput(MenuClickContext &ctx, int buttonNum) {
  const ItemStack preview = getMenuSlot(ctx, 0);
  const bool canHold =
      carriedItem_.empty() ||
      (!itemHasComponent(preview, "minecraft:map_post_processing") &&
       carriedItem_.isSameItemSameComponents(preview) &&
       carriedItem_.count + preview.count <= carriedItem_.maxStackSize());
  if ((buttonNum == 0 || buttonNum == 1) && canHold) {
    if (auto crafted = performOneCraft(ctx)) {
      if (carriedItem_.empty())
        carriedItem_ = std::move(*crafted);
      else
        carriedItem_.count += crafted->count;
    }
  }
}

void MenuController::handleCraftingSwapOutput(MenuClickContext &ctx, int invIdx) {
  if (!playerInventory()[invIdx].empty())
    return;
  if (auto crafted = performOneCraft(ctx))
    playerInventory()[invIdx] = std::move(*crafted);
}

void MenuController::handleCraftingThrowOutput(MenuClickContext &ctx) {
  if (!world_->isChunkLoaded(chunkCoord(playerPos().x),
                             chunkCoord(playerPos().z))) {
    return;
  }
  auto crafted = performOneCraft(ctx);
  if (!crafted || crafted->empty())
    return;
  const ItemStack first = *crafted;
  dropFromHand(*crafted);
  // AbstractContainerMenu.java:531-541: Ctrl+Q (button 1) repeats while the
  // refreshed crafting output remains the same item/components.
  if (ctx.throwButtonNum != 1)
    return;
  constexpr int kMaxThrowBatches = 128;
  for (int iter = 1; iter < kMaxThrowBatches && canTakeFromMenuSlot(ctx, 0);
       ++iter) {
    const ItemStack nextPreview = getMenuSlot(ctx, 0);
    if (nextPreview.empty() || !nextPreview.isSameItemSameComponents(first))
      break;
    auto nextCrafted = performOneCraft(ctx);
    if (!nextCrafted || nextCrafted->empty())
      break;
    dropFromHand(*nextCrafted);
  }
}

void MenuController::handlePlayerInvQuickMove(MenuClickContext &ctx, int slotNum,
                                       ItemStack &moving) {
  if (slotNum == 0) {
    std::optional<ItemStack> expected;
    while (canTakeFromMenuSlot(ctx, 0)) {
      const ItemStack preview = getMenuSlot(ctx, 0);
      if (preview.empty())
        break;
      if (expected && !preview.isSameItemSameComponents(*expected))
        break;
      // InventoryMenu.java:115-163: partial fit (>= 1 item) still crafts and
      // drops any leftover remainder of that craft batch at the player.
      if (spaceForMenuStackInRange(ctx, preview, 9, 45) == 0)
        break;
      auto crafted = performOneCraft(ctx);
      if (!crafted || crafted->empty())
        break;
      if (!expected)
        expected = preview;
      insertMenuRange(ctx, *crafted, 9, 45, /*reverse=*/true);
      if (!crafted->empty()) {
        if (world_ && world_->isChunkLoaded(chunkCoord(playerPos().x),
                                            chunkCoord(playerPos().z))) {
          if (playerEntity_)
            playerEntity_->drop(*world_, *crafted, false, false);
          else
            world_->spawnItemAt(playerPos() + Vec3{0, 1.3, 0}, *crafted);
        } else {
          unreturnedOverflowItems_.push_back(std::move(*crafted));
        }
      }
    }
    return;
  }
  if ((slotNum >= 1 && slotNum <= 8) || slotNum == 45) {
    insertMenuRange(ctx, moving, 9, 45);
    setMenuSlot(ctx, slotNum, moving);
    return;
  }
  // InventoryMenu.java:129-148: equip humanoid armor into empty armor slot,
  // else equip offhand-equippable item (e.g. shield) into empty offhand slot 45,
  // else move between main inventory (9..35) and hotbar (36..44).
  bool movedToArmor = false;
  for (int a = 5; a <= 8 && !moving.empty(); ++a) {
    if (getMenuSlot(ctx, a).empty() && canPlaceInMenuSlot(ctx, a, moving)) {
      insertMenuRange(ctx, moving, a, a + 1);
      movedToArmor = true;
      break;
    }
  }
  if (!movedToArmor) {
    if (itemEquipmentSlot(moving) == EquipSlotKind::OffHand &&
        getMenuSlot(ctx, 45).empty()) {
      insertMenuRange(ctx, moving, 45, 46);
    } else if (slotNum < 36) {
      insertMenuRange(ctx, moving, 36, 45);
    } else {
      insertMenuRange(ctx, moving, 9, 36);
    }
  }
  setMenuSlot(ctx, slotNum, moving);
}

void MenuController::handleCraftingMenuQuickMove(MenuClickContext &ctx, int slotNum,
                                          ItemStack &moving) {
  if (slotNum == 0) {
    std::optional<ItemStack> expected;
    std::span<ItemStack> grid(openContainer_->craftingSlots.data() + 1, 9);
    while (canTakeFromMenuSlot(ctx, 0)) {
      auto match = defaultRecipeRegistry().matchCrafting(3, 3, grid, world_);
      if (!match || match->result.empty() ||
          !isCraftingRecipeAllowed(*match, world_, progression_)) {
        break;
      }
      const ItemStack &preview = match->result;
      if (expected && !preview.isSameItemSameComponents(*expected))
        break;
      if (spaceForMenuStackInRange(ctx, preview, ctx.externalCount,
                                   ctx.totalSlots) == 0) {
        break;
      }
      ItemStack crafted = preview;
#ifdef TUFF_PLUGIN_LOADER
      plugin::Production craft;
      if (!craft.allow(*world_, playerEntity_.get(), TP_CRAFT, openContainer_->pos,
                       crafted.id(), match->recipeId, 3, crafted.count, preview.count))
        break;
#endif
      const int batch = crafted.count;
      if (crafted.is(Items::FILLED_MAP))
        applyMapPostProcessing(*world_, crafted);
      insertMenuRange(ctx, crafted, ctx.externalCount, ctx.totalSlots,
                      /*reverse=*/true);
      if (crafted.count == batch)
        break;
      if (!expected)
        expected = preview;
      consumeCraftingIngredients(
          grid, *match,
          [&](ItemStack stack) { returnItemToInventory(std::move(stack)); });
      ctx.containerMutated = true;
      updateCraftingOutput();
      if (!crafted.empty()) {
        if (playerEntity_)
          playerEntity_->drop(*world_, crafted, false, false);
        else
          world_->spawnItemAt(playerPos() + Vec3{0, 1.3, 0}, crafted);
      }
#ifdef TUFF_PLUGIN_LOADER
      craft.finish(true);
#endif
    }
    return;
  }
  if (slotNum < ctx.externalCount) {
    insertMenuRange(ctx, moving, ctx.externalCount, ctx.totalSlots);
    setMenuSlot(ctx, slotNum, moving);
    return;
  }
  const int beforeCount = moving.count;
  insertMenuRange(ctx, moving, 1, ctx.externalCount);
  if (moving.count == beforeCount) {
    if (slotNum < ctx.externalCount + 27)
      insertMenuRange(ctx, moving, ctx.externalCount + 27, ctx.totalSlots);
    else
      insertMenuRange(ctx, moving, ctx.externalCount, ctx.externalCount + 27);
  }
  setMenuSlot(ctx, slotNum, moving);
}

} // namespace tuff::net
