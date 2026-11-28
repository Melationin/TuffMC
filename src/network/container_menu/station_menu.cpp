#include "network/container_menu/menu_internal.hpp"
#include "redstone/world/item/potion_brewing.hpp"

#include <array>
#include <vector>

namespace redstone::net {
namespace menu_internal {

bool canPlaceInStationSlot(BlockEntityType type, int menuSlot,
                           const ItemStack &st) {
  if (type == BlockEntityType::BrewingStand) {
    if (menuSlot == 3)
      return PotionBrewing::isIngredient(st);
    if (menuSlot == 4)
      return PotionBrewing::isBrewingFuel(st);
    return PotionBrewing::isContainer(st) ||
           st.id == "minecraft:glass_bottle";
  }
  if (isFurnaceType(type)) {
    if (menuSlot == 2)
      return false;
    if (menuSlot == 1)
      return isFuelItem(st) || st.id == "minecraft:bucket";
    return true;
  }
  return true;
}

} // namespace menu_internal

void Session::sendEnchantmentMenuData() {
  if (!openContainer_ || !openContainer_->isEnchantmentMenu ||
      phase_ != Phase::Play) {
    return;
  }
  auto sendData = [&](int propId, int val) {
    Writer out;
    out.varInt(openContainer_->containerId);
    out.i16(static_cast<std::int16_t>(propId));
    out.i16(static_cast<std::int16_t>(val));
    send("container_set_data", std::move(out));
  };
  for (int i = 0; i < 3; ++i)
    sendData(i, openContainer_->enchantCosts[static_cast<std::size_t>(i)]);
  sendData(3, openContainer_->enchantmentSeed);
  for (int i = 0; i < 3; ++i)
    sendData(4 + i, openContainer_->enchantClues[static_cast<std::size_t>(i)]);
  for (int i = 0; i < 3; ++i)
    sendData(7 + i,
             openContainer_->enchantLevelClues[static_cast<std::size_t>(i)]);
}

void Session::sendBrewingStandMenuData(bool force) {
  if (!openContainer_ ||
      openContainer_->type != BlockEntityType::BrewingStand ||
      phase_ != Phase::Play || !world_) {
    return;
  }
  auto stand = brewingStandEntityAt(*world_, openContainer_->pos);
  if (!stand)
    return;
  auto sendData = [&](int propId, int val) {
    Writer out;
    out.varInt(openContainer_->containerId);
    out.i16(static_cast<std::int16_t>(propId));
    out.i16(static_cast<std::int16_t>(val));
    send("container_set_data", std::move(out));
  };
  if (force || stand->brewTime != openContainer_->lastBrewTime) {
    openContainer_->lastBrewTime = stand->brewTime;
    sendData(0, stand->brewTime);
  }
  if (force || stand->fuel != openContainer_->lastFuel) {
    openContainer_->lastFuel = stand->fuel;
    sendData(1, stand->fuel);
  }
}

void Session::sendFurnaceMenuData(bool force) {
  if (!openContainer_ || !isFurnaceType(openContainer_->type) ||
      phase_ != Phase::Play || !world_) {
    return;
  }
  auto furnace = furnaceEntityAt(*world_, openContainer_->pos);
  if (!furnace)
    return;
  auto sendData = [&](int propId, int val) {
    Writer out;
    out.varInt(openContainer_->containerId);
    out.i16(static_cast<std::int16_t>(propId));
    out.i16(static_cast<std::int16_t>(val));
    send("container_set_data", std::move(out));
  };
  if (force ||
      furnace->litTimeRemaining != openContainer_->lastFurnaceLitTime) {
    openContainer_->lastFurnaceLitTime = furnace->litTimeRemaining;
    sendData(0, furnace->litTimeRemaining);
  }
  if (force || furnace->litTotalTime != openContainer_->lastFurnaceLitTotal) {
    openContainer_->lastFurnaceLitTotal = furnace->litTotalTime;
    sendData(1, furnace->litTotalTime);
  }
  if (force || furnace->cookingTimer != openContainer_->lastFurnaceCookTime) {
    openContainer_->lastFurnaceCookTime = furnace->cookingTimer;
    sendData(2, furnace->cookingTimer);
  }
  if (force ||
      furnace->cookingTotalTime != openContainer_->lastFurnaceCookTotal) {
    openContainer_->lastFurnaceCookTotal = furnace->cookingTotalTime;
    sendData(3, furnace->cookingTotalTime);
  }
}

void Session::updateEnchantmentMenuSlots() {
  if (!openContainer_ || !openContainer_->isEnchantmentMenu || !world_)
    return;
  const ItemStack &target = openContainer_->transientSlots[0];
  auto &costs = openContainer_->enchantCosts;
  auto &clues = openContainer_->enchantClues;
  auto &levels = openContainer_->enchantLevelClues;
  costs = {0, 0, 0};
  clues = {-1, -1, -1};
  levels = {-1, -1, -1};
  const Item *itemDef = target.item();
  const bool enchantable =
      !target.empty() && itemDef && itemDef->enchantableValue() > 0 &&
      (!target.components || (target.components->enchantments.empty() &&
                              target.components->storedEnchantments.empty())) &&
      target.id != "minecraft:enchanted_book";
  if (enchantable) {
    const int bookcases =
        EnchantmentHelper::countEnchantingTableBookshelves(*world_,
                                                          openContainer_->pos);
    Random rng(static_cast<std::int64_t>(openContainer_->enchantmentSeed));
    for (int i = 0; i < 3; ++i) {
      costs[static_cast<std::size_t>(i)] =
          EnchantmentHelper::getEnchantmentCost(rng, i, bookcases, target);
      if (costs[static_cast<std::size_t>(i)] < i + 1)
        costs[static_cast<std::size_t>(i)] = 0;
    }
    const auto filter = [](const EnchantmentSpec &spec) {
      return enchantmentInTag(spec, "#minecraft:in_enchanting_table");
    };
    for (int i = 0; i < 3; ++i) {
      if (costs[static_cast<std::size_t>(i)] <= 0)
        continue;
      rng.setSeed(static_cast<std::int64_t>(openContainer_->enchantmentSeed) +
                  i);
      std::vector<EnchantmentInstance> list =
          EnchantmentHelper::selectEnchantment(
              rng, target, costs[static_cast<std::size_t>(i)], filter);
      if (target.id == "minecraft:book" && list.size() > 1) {
        const int dropIdx = rng.nextInt(static_cast<int>(list.size()));
        list.erase(list.begin() + dropIdx);
      }
      if (!list.empty()) {
        const EnchantmentInstance &clue = list[static_cast<std::size_t>(
            rng.nextInt(static_cast<int>(list.size())))];
        if (clue.spec) {
          clues[static_cast<std::size_t>(i)] = clue.spec->registryId;
          levels[static_cast<std::size_t>(i)] = clue.level;
        }
      }
    }
  }
  sendEnchantmentMenuData();
}

void Session::containerButtonClick(Reader &in) {
  const int cid = in.varInt();
  const int buttonId = in.varInt();
  if (!in.empty())
    throw ProtocolError("invalid container_button_click");
  if (!openContainer_ || !openContainer_->isEnchantmentMenu ||
      cid != openContainer_->containerId || phase_ != Phase::Play || !world_) {
    return;
  }
  if (buttonId < 0 || buttonId >= 3)
    return;
  ItemStack &target = openContainer_->transientSlots[0];
  ItemStack &currency = openContainer_->transientSlots[1];
  const int enchantmentCost = buttonId + 1;
  const bool creativeMode =
      playerEntity_ ? playerEntity_->creative : (gameMode_ == 1);
  if (!creativeMode && (currency.empty() || currency.count < enchantmentCost))
    return;
  const int cost =
      openContainer_->enchantCosts[static_cast<std::size_t>(buttonId)];
  const int playerLevels = playerEntity_ ? playerEntity_->experienceLevel : 0;
  if (cost <= 0 || target.empty())
    return;
  if (!creativeMode && (playerLevels < enchantmentCost || playerLevels < cost))
    return;

  Random rng(static_cast<std::int64_t>(openContainer_->enchantmentSeed) +
             buttonId);
  const auto filter = [](const EnchantmentSpec &spec) {
    return enchantmentInTag(spec, "#minecraft:in_enchanting_table");
  };
  std::vector<EnchantmentInstance> chosen =
      EnchantmentHelper::selectEnchantment(rng, target, cost, filter);
  if (target.id == "minecraft:book" && chosen.size() > 1) {
    const int dropIdx = rng.nextInt(static_cast<int>(chosen.size()));
    chosen.erase(chosen.begin() + dropIdx);
  }
  if (chosen.empty())
    return;

  if (playerEntity_) {
    playerEntity_->onEnchantmentPerformed(*world_, enchantmentCost);
    openContainer_->enchantmentSeed = playerEntity_->enchantmentSeed;
  } else {
    openContainer_->enchantmentSeed = world_->random.nextInt();
  }

  const bool isBook = (target.id == "minecraft:book");
  ItemComponentData comp =
      target.components ? *target.components : ItemComponentData{};
  ItemStack enchanted =
      isBook
          ? withItemComponents(
                itemStack("minecraft:enchanted_book", target.count),
                std::move(comp))
          : std::move(target);
  ItemComponentData nextData =
      enchanted.components ? *enchanted.components : ItemComponentData{};
  for (const auto &inst : chosen) {
    if (!inst.spec)
      continue;
    if (isBook)
      nextData.storedEnchantments[std::string(inst.spec->id)] = inst.level;
    else
      nextData.enchantments[std::string(inst.spec->id)] = inst.level;
  }
  target = withItemComponents(std::move(enchanted), std::move(nextData));

  if (!creativeMode) {
    currency.count -= enchantmentCost;
    if (currency.count <= 0)
      currency = {};
  }

  ++openContainer_->stateId;
  updateEnchantmentMenuSlots();
  sendContainerContent();
  if (playerEntity_)
    sendExperience();
}

void Session::handleStationQuickMove(MenuClickContext &ctx, int slotNum,
                                     ItemStack &moving) {
  if (ctx.isEnchantmentMenu) {
    if (slotNum == 0 || slotNum == 1) {
      insertMenuRange(ctx, moving, ctx.externalCount, ctx.totalSlots);
    } else if (moving.id == "minecraft:lapis_lazuli") {
      insertMenuRange(ctx, moving, 1, 2);
    } else if (getMenuSlot(ctx, 0).empty()) {
      ItemStack single = moving;
      single.count = 1;
      setMenuSlot(ctx, 0, std::move(single));
      --moving.count;
      if (moving.count <= 0)
        moving = {};
    }
    setMenuSlot(ctx, slotNum, moving);
    return;
  }
  if (openContainer_->type == BlockEntityType::BrewingStand) {
    if (slotNum < ctx.externalCount) {
      insertMenuRange(ctx, moving, ctx.externalCount, ctx.totalSlots);
    } else if (PotionBrewing::isBrewingFuel(moving)) {
      insertMenuRange(ctx, moving, 4, 5);
      if (!moving.empty() && PotionBrewing::isIngredient(moving))
        insertMenuRange(ctx, moving, 3, 4);
    } else if (PotionBrewing::isIngredient(moving)) {
      insertMenuRange(ctx, moving, 3, 4);
    } else if (PotionBrewing::isContainer(moving) ||
               moving.id == "minecraft:glass_bottle") {
      insertMenuRange(ctx, moving, 0, 3);
    } else if (slotNum < ctx.externalCount + 27) {
      insertMenuRange(ctx, moving, ctx.externalCount + 27, ctx.totalSlots);
    } else {
      insertMenuRange(ctx, moving, ctx.externalCount, ctx.externalCount + 27);
    }
    setMenuSlot(ctx, slotNum, moving);
    return;
  }
  // Furnace / BlastFurnace / Smoker
  if (slotNum == 2) {
    insertMenuRange(ctx, moving, ctx.externalCount, ctx.totalSlots,
                    /*reverse=*/true);
  } else if (slotNum == 0 || slotNum == 1) {
    insertMenuRange(ctx, moving, ctx.externalCount, ctx.totalSlots);
  } else if (defaultRecipeRegistry().matchCooking(
                 furnaceRecipeKind(openContainer_->type), moving) != nullptr) {
    insertMenuRange(ctx, moving, 0, 1);
  } else if (isFuelItem(moving)) {
    insertMenuRange(ctx, moving, 1, 2);
  } else if (slotNum < ctx.externalCount + 27) {
    insertMenuRange(ctx, moving, ctx.externalCount + 27, ctx.totalSlots);
  } else {
    insertMenuRange(ctx, moving, ctx.externalCount, ctx.externalCount + 27);
  }
  setMenuSlot(ctx, slotNum, moving);
}

void Session::awardFurnaceXpOnOutputTake(int furnaceSlot2Before,
                                         const MenuClickContext &ctx) {
  if (ctx.isPlayerInv || !openContainer_ ||
      !isFurnaceType(openContainer_->type)) {
    return;
  }
  const ItemStack after = getMenuSlot(ctx, 2);
  const int furnaceSlot2After = after.empty() ? 0 : after.count;
  if (furnaceSlot2After < furnaceSlot2Before) {
    if (auto furnace = furnaceEntityAt(*world_, openContainer_->pos)) {
      awardFurnaceXpAndClear(
          *world_, *furnace,
          playerEntity_ ? playerEntity_->position : position_);
    }
  }
}

} // namespace redstone::net
