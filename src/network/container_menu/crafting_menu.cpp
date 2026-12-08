#include "network/container_menu/menu_internal.hpp"
#include "tuff/network/progression_sync.hpp"
#include "tuff/network/session_progression.hpp"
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

} // namespace

void Session::updateCraftingOutput() {
  if (openContainer_ && openContainer_->isCraftingMenu) {
    std::span<const ItemStack> grid(openContainer_->craftingSlots.data() + 1, 9);
    auto match = defaultRecipeRegistry().matchCrafting(3, 3, grid, world_);
    openContainer_->craftingSlots[0] =
        match ? std::move(match->result) : ItemStack{};
    return;
  }
  auto match = defaultRecipeRegistry().matchCrafting(2, 2, craftingGrid_, world_);
  craftingOutput_ = match ? std::move(match->result) : ItemStack{};
}

void Session::sendPlayerInventoryContent() {
  syncHeldEquipment();
  if (phase_ != Phase::Play)
    return;
  updateCraftingOutput();
  Writer out;
  out.varInt(0);
  out.varInt(invStateId_);
  out.varInt(46);
  stack(out, craftingOutput_);
  for (int i = 0; i < 4; ++i)
    stack(out, craftingGrid_[static_cast<std::size_t>(i)]);
  for (int i = 5; i <= 8; ++i)
    stack(out, inventory_[39 - (i - 5)]);
  for (int i = 9; i <= 35; ++i)
    stack(out, inventory_[i]);
  for (int i = 0; i <= 8; ++i)
    stack(out, inventory_[i]);
  stack(out, inventory_[40]);
  stack(out, carriedItem_);
  send("container_set_content", std::move(out));
}

void Session::closePlayerInventoryMenu() {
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
  syncHeldEquipment();
  sendPlayerInventoryContent();
}

void Session::handlePlaceRecipe(Reader &in) {
  const PlaceRecipePacket pkt = decodePlaceRecipe(in);
  if (!in.empty())
    throw ProtocolError("trailing bytes in place_recipe");
  if (!progression_ || !playerEntity_ || !world_ || phase_ != Phase::Play)
    return;
  if (playerEntity_->isSpectator() || gameMode_ == 3)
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
    inventory_ = playerEntity_->inventory;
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

std::optional<ItemStack> Session::performOneCraft(MenuClickContext &ctx) {
  if (!ctx.isPlayerInv && !ctx.isCraftingMenu)
    return std::nullopt;
  std::span<ItemStack> grid =
      ctx.isCraftingMenu
          ? std::span<ItemStack>(openContainer_->craftingSlots.data() + 1, 9)
          : std::span<ItemStack>(craftingGrid_);
  const int gridSize = ctx.isCraftingMenu ? 3 : 2;
  auto match = defaultRecipeRegistry().matchCrafting(gridSize, gridSize, grid,
                                                     world_);
  if (!match || match->result.empty())
    return std::nullopt;
  if (world_ && match->result.is(Items::FILLED_MAP))
    applyMapPostProcessing(*world_, match->result);
  consumeCraftingIngredients(
      grid, *match,
      [&](ItemStack stack) { returnItemToInventory(std::move(stack)); });
  if (ctx.isCraftingMenu)
    ctx.containerMutated = true;
  updateCraftingOutput();
  return std::move(match->result);
}

void Session::handleCraftingPickupOutput(MenuClickContext &ctx, int buttonNum) {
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

void Session::handleCraftingSwapOutput(MenuClickContext &ctx, int invIdx) {
  if (!inventory_[invIdx].empty())
    return;
  if (auto crafted = performOneCraft(ctx))
    inventory_[invIdx] = std::move(*crafted);
}

void Session::handleCraftingThrowOutput(MenuClickContext &ctx) {
  if (!world_->isChunkLoaded(chunkCoord(position_.x),
                             chunkCoord(position_.z))) {
    return;
  }
  if (auto crafted = performOneCraft(ctx))
    world_->spawnItemAt(position_ + Vec3{0, 1.3, 0}, std::move(*crafted));
}

void Session::handlePlayerInvQuickMove(MenuClickContext &ctx, int slotNum,
                                       ItemStack &moving) {
  if (slotNum == 0) {
    std::optional<ItemStack> expected;
    while (canTakeFromMenuSlot(ctx, 0)) {
      const ItemStack preview = getMenuSlot(ctx, 0);
      if (expected && !preview.isSameItemSameComponents(*expected))
        break;
      if (spaceForMenuStackInRange(ctx, preview, 9, 45) < preview.count)
        break;
      auto crafted = performOneCraft(ctx);
      if (!crafted)
        break;
      if (!expected)
        expected = preview;
      insertMenuRange(ctx, *crafted, 9, 45, /*reverse=*/true);
      if (!crafted->empty())
        returnItemToInventory(std::move(*crafted));
    }
    return;
  }
  if ((slotNum >= 1 && slotNum <= 8) || slotNum == 45) {
    insertMenuRange(ctx, moving, 9, 45);
    setMenuSlot(ctx, slotNum, moving);
    return;
  }
  // Try equipping into an empty compatible armor slot first.
  for (int a = 5; a <= 8 && !moving.empty(); ++a) {
    if (getMenuSlot(ctx, a).empty() && canPlaceInMenuSlot(ctx, a, moving)) {
      ItemStack one = moving;
      one.count = 1;
      setMenuSlot(ctx, a, std::move(one));
      --moving.count;
      if (moving.count <= 0)
        moving = {};
    }
  }
  if (!moving.empty()) {
    if (slotNum < 36)
      insertMenuRange(ctx, moving, 36, 45);
    else
      insertMenuRange(ctx, moving, 9, 36);
  }
  setMenuSlot(ctx, slotNum, moving);
}

void Session::handleCraftingMenuQuickMove(MenuClickContext &ctx, int slotNum,
                                          ItemStack &moving) {
  if (slotNum == 0) {
    std::optional<ItemStack> expected;
    std::span<ItemStack> grid(openContainer_->craftingSlots.data() + 1, 9);
    while (canTakeFromMenuSlot(ctx, 0)) {
      auto match = defaultRecipeRegistry().matchCrafting(3, 3, grid, world_);
      if (!match || match->result.empty())
        break;
      const ItemStack &preview = match->result;
      if (expected && !preview.isSameItemSameComponents(*expected))
        break;
      if (spaceForMenuStackInRange(ctx, preview, ctx.externalCount,
                                   ctx.totalSlots) == 0) {
        break;
      }
      ItemStack crafted = preview;
      if (crafted.is(Items::FILLED_MAP))
        applyMapPostProcessing(*world_, crafted);
      insertMenuRange(ctx, crafted, ctx.externalCount, ctx.totalSlots,
                      /*reverse=*/true);
      if (crafted.count == preview.count)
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
          world_->spawnItemAt(position_ + Vec3{0, 1.3, 0}, crafted);
      }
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
