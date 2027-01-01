#ifdef TUFF_PLUGIN_LOADER
#include "mods/plugin_loader/bridge/production.hpp"
#endif
#include "tuff/world/entity/entity_section_manager.hpp"
#include "network/container_menu/menu_internal.hpp"
#include "tuff/world/entity/mob/villager.hpp"
#include "tuff/world/entity/npc/merchant_offers.hpp"

#include <algorithm>
#include <optional>

namespace tuff::net {

AbstractVillager *MenuController::findOpenMerchant() const {
  if (!openContainer_ || !openContainer_->isMerchantMenu || !world_)
    return nullptr;
  auto entity = world_->entitySectionManager().findById(openContainer_->merchantEntityId);
  return dynamic_cast<AbstractVillager *>(entity.get());
}

void MenuController::openMerchantScreen(AbstractVillager &merchant) {
  if (phase_ != Phase::Play || !world_)
    return;
  if (openContainer_)
    closeOpenContainer(true);
  const int cid = nextContainerId_;
  nextContainerId_ = (nextContainerId_ % 100) + 1;

  OpenContainer opened;
  opened.containerId = cid;
  opened.menuTypeId = 19; // MenuType.MERCHANT
  opened.slotCount = 3;
  opened.stateId = 1;
  opened.stationKind = StationMenuKind::Merchant;
  opened.isMerchantMenu = true;
  opened.merchantEntityId = merchant.id;
  openContainer_ = std::move(opened);

  Writer openOut;
  openOut.varInt(cid);
  openOut.varInt(19);
  nbtText(openOut, merchant.typeName() == "minecraft:wandering_trader"
                       ? "Wandering Trader"
                       : "Villager");
  send("open_screen", std::move(openOut));
  sendMerchantOffers(merchant);
  sendContainerContent();
}

void MenuController::sendMerchantOffers(AbstractVillager &merchant) {
  if (!openContainer_ || !openContainer_->isMerchantMenu ||
      phase_ != Phase::Play || !world_) {
    return;
  }
  const MerchantOffers &offers = merchant.getOffers(*world_);
  const auto *villager = dynamic_cast<const Villager *>(&merchant);
  const int level = villager ? villager->getVillagerData().level : 1;
  const int xp = merchant.getVillagerXp();
  const bool showProgress = (villager != nullptr);
  const bool canRestock = merchant.canRestock();

  if (!client()) {
    openContainer_->lastMerchantOffersCount = offers.offers.size();
    openContainer_->lastMerchantXp = xp;
    openContainer_->lastMerchantLevel = level;
    openContainer_->lastSeenModCount = merchant.offersRevision();
    return;
  }
  auto writeItemCost = [&](Writer &out, const ItemStack &cost) {
    out.varInt(client()->data_.registry.itemId(cost.item()));
    out.varInt(std::max(1, cost.count));
    writeExactComponents(out, cost);
  };

  Writer out;
  out.varInt(openContainer_->containerId);
  out.varInt(static_cast<int>(offers.offers.size()));
  for (const MerchantOffer &offer : offers.offers) {
    writeItemCost(out, offer.baseCostA);
    stack(out, offer.result);
    if (offer.costB.empty()) {
      out.bool_(false);
    } else {
      out.bool_(true);
      writeItemCost(out, offer.costB);
    }
    out.bool_(offer.isOutOfStock());
    out.i32(offer.uses);
    out.i32(offer.maxUses);
    out.i32(offer.xp);
    out.i32(offer.specialPriceDiff);
    out.f32(offer.priceMultiplier);
    out.i32(offer.demand);
  }
  out.varInt(level);
  out.varInt(xp);
  out.bool_(showProgress);
  out.bool_(canRestock);
  send("merchant_offers", std::move(out));

  openContainer_->lastMerchantOffersCount = offers.offers.size();
  openContainer_->lastMerchantXp = xp;
  openContainer_->lastMerchantLevel = level;
  openContainer_->lastSeenModCount = merchant.offersRevision();
}

void MenuController::updateMerchantSellItem() {
  if (!openContainer_ || !openContainer_->isMerchantMenu || !world_)
    return;
  AbstractVillager *merchant = findOpenMerchant();
  if (!merchant) {
    openContainer_->merchantSlots[2] = {};
    openContainer_->activeMerchantOfferIdx.reset();
    return;
  }
  const ItemStack &s0 = openContainer_->merchantSlots[0];
  const ItemStack &s1 = openContainer_->merchantSlots[1];
  ItemStack buyA;
  ItemStack buyB;
  if (s0.empty()) {
    buyA = s1;
  } else {
    buyA = s0;
    buyB = s1;
  }
  if (buyA.empty()) {
    openContainer_->merchantSlots[2] = {};
    openContainer_->activeMerchantOfferIdx.reset();
    return;
  }
  // MerchantContainer.java:89-120 + MerchantOffers.java:35-49:
  // When selectionHint > 0 (valid offer index), test ONLY that offer (no fallback
  // to other offers). When selectionHint <= 0, scan all offers in forward
  // (buyA, buyB) order first, and only try reversed (buyB, buyA) if none match
  // or the match is out of stock.
  const auto &offers = merchant->getOffers(*world_).offers;
  auto getRecipeFor = [&](const ItemStack &a, const ItemStack &b,
                          int selectionHint) -> std::optional<std::size_t> {
    if (selectionHint > 0 &&
        static_cast<std::size_t>(selectionHint) < offers.size()) {
      const auto idx = static_cast<std::size_t>(selectionHint);
      return offers[idx].satisfiedBy(a, b) ? std::optional<std::size_t>(idx)
                                           : std::nullopt;
    }
    for (std::size_t i = 0; i < offers.size(); ++i) {
      if (offers[i].satisfiedBy(a, b))
        return i;
    }
    return std::nullopt;
  };
  const int hint = openContainer_->merchantSelectionHint;
  std::optional<std::size_t> matchedIdx = getRecipeFor(buyA, buyB, hint);
  if (!matchedIdx || offers[*matchedIdx].isOutOfStock()) {
    matchedIdx = getRecipeFor(buyB, buyA, hint);
  }
  if (matchedIdx && !offers[*matchedIdx].isOutOfStock()) {
    openContainer_->merchantSlots[2] = offers[*matchedIdx].assemble();
    openContainer_->activeMerchantOfferIdx = matchedIdx;
  } else {
    openContainer_->merchantSlots[2] = {};
    openContainer_->activeMerchantOfferIdx.reset();
  }
}

void MenuController::selectTrade(int tradeIndex) {
  if (!openContainer_ || !openContainer_->isMerchantMenu || !world_ ||
      phase_ != Phase::Play) {
    return;
  }
  AbstractVillager *merchant = findOpenMerchant();
  if (!merchant) {
    closeOpenContainer(true);
    return;
  }
  openContainer_->merchantSelectionHint = tradeIndex;
  const auto &offers = merchant->getOffers(*world_).offers;
  if (tradeIndex >= 0 && static_cast<std::size_t>(tradeIndex) < offers.size()) {
    auto &items = playerInventory();
    auto moveBackToInv = [&](int paySlot) -> bool {
      ItemStack s =
          openContainer_->merchantSlots[static_cast<std::size_t>(paySlot)];
      if (s.empty())
        return true;
      auto mergeRange = [&](int start, int end) {
        for (int i = start; i <= end && !s.empty(); ++i) {
          if (!items[i].empty() &&
              items[i].isSameItemSameComponents(s) &&
              items[i].count < items[i].maxStackSize()) {
            const int add =
                std::min(s.count, items[i].maxStackSize() - items[i].count);
            items[i].count += add;
            s.count -= add;
          }
        }
      };
      auto emptyRange = [&](int start, int end) {
        for (int i = start; i <= end && !s.empty(); ++i) {
          if (items[i].empty()) {
            const int take = std::min(s.count, s.maxStackSize());
            ItemStack placed = s;
            placed.count = take;
            items[i] = std::move(placed);
            s.count -= take;
          }
        }
      };
      mergeRange(9, 35);
      mergeRange(0, 8);
      emptyRange(9, 35);
      emptyRange(0, 8);
      openContainer_->merchantSlots[static_cast<std::size_t>(paySlot)] =
          s.count > 0 ? std::move(s) : ItemStack{};
      return openContainer_->merchantSlots[static_cast<std::size_t>(paySlot)]
          .empty();
    };

    if (moveBackToInv(0) && moveBackToInv(1)) {
      const MerchantOffer &offer = offers[static_cast<std::size_t>(tradeIndex)];
      auto moveCostFromInv = [&](int paySlot, const ItemStack &cost) {
        if (cost.empty())
          return;
        auto pullRange = [&](int start, int end) {
          for (int i = start; i <= end; ++i) {
            ItemStack &inv = items[i];
            if (inv.empty() || !itemMatchesCost(cost, inv))
              continue;
            ItemStack &cur =
                openContainer_->merchantSlots[static_cast<std::size_t>(paySlot)];
            if (cur.empty() || cur.isSameItemSameComponents(inv)) {
              const int maxS = inv.maxStackSize();
              const int curC = cur.empty() ? 0 : cur.count;
              const int moveC = std::min(maxS - curC, inv.count);
              if (moveC > 0) {
                ItemStack nextCur = inv;
                nextCur.count = curC + moveC;
                cur = std::move(nextCur);
                inv.count -= moveC;
                if (inv.count <= 0)
                  inv = {};
                if (cur.count >= maxS)
                  return;
              }
            }
          }
        };
        pullRange(9, 35);
        pullRange(0, 8);
      };
      moveCostFromInv(0, offer.baseCostA);
      if (!offer.costB.empty())
        moveCostFromInv(1, offer.costB);
    }
  }
  updateMerchantSellItem();
  syncHeldEquipment();
  ++openContainer_->stateId;
  sendContainerContent();
}

std::optional<ItemStack> MenuController::performOneMerchantTrade() {
  AbstractVillager *merchant = findOpenMerchant();
  if (!merchant || !openContainer_->activeMerchantOfferIdx)
    return std::nullopt;
  auto &offers = merchant->mutableOffers().offers;
  const std::size_t idx = *openContainer_->activeMerchantOfferIdx;
  if (idx >= offers.size())
    return std::nullopt;
  MerchantOffer &offer = offers[idx];
  if (offer.isOutOfStock())
    return std::nullopt;
  ItemStack &s0 = openContainer_->merchantSlots[0];
  ItemStack &s1 = openContainer_->merchantSlots[1];
#ifdef TUFF_PLUGIN_LOADER
  const auto &out = offer.getResult();
  const ItemStack &preview = openContainer_->merchantSlots[2];
  if (out.empty() || !out.isSameItemSameComponents(preview) ||
      out.count != preview.count ||
      (!offer.satisfiedBy(s0, s1) && !offer.satisfiedBy(s1, s0)))
    return std::nullopt;
  int yield = out.count;
  plugin::Production trade;
  if (!trade.allow(*world_, playerEntity_.get(), TP_TRADE,
                   merchant->blockPosition(), out.id(), std::to_string(merchant->id),
                   static_cast<uint32_t>(idx), yield, out.count))
    return std::nullopt;
#endif
  if (!offer.take(s0, s1) && !offer.take(s1, s0))
    return std::nullopt;
  ItemStack result = offer.assemble();
#ifdef TUFF_PLUGIN_LOADER
  result.count = yield;
#endif
  merchant->notifyTrade(*world_, offer, playerEntity_.get());
#ifdef TUFF_PLUGIN_LOADER
  trade.finish(true);
#endif
  return result;
}

void MenuController::handleMerchantPickupOutput(int buttonNum) {
  const ItemStack &preview = openContainer_->merchantSlots[2];
  const bool canHold =
      carriedItem_.empty() ||
      (carriedItem_.isSameItemSameComponents(preview) &&
       carriedItem_.count + preview.count <= carriedItem_.maxStackSize());
  if ((buttonNum == 0 || buttonNum == 1) && canHold) {
    if (auto bought = performOneMerchantTrade()) {
      if (carriedItem_.empty())
        carriedItem_ = std::move(*bought);
      else
        carriedItem_.count += bought->count;
      updateMerchantSellItem();
      if (AbstractVillager *merchant = findOpenMerchant())
        sendMerchantOffers(*merchant);
    }
  }
}

void MenuController::handleMerchantQuickMove(MenuClickContext &ctx, int slotNum,
                                      ItemStack &moving) {
  if (slotNum == 2) {
    bool tradedAny = false;
    while (canTakeFromMenuSlot(ctx, 2)) {
      const ItemStack preview = openContainer_->merchantSlots[2];
      if (spaceForMenuStackInRange(ctx, preview, ctx.externalCount,
                                   ctx.totalSlots) < preview.count) {
        break;
      }
      auto bought = performOneMerchantTrade();
      if (!bought)
        break;
      tradedAny = true;
      // MerchantMenu.java:108: result slot quick-move searches player inventory in reverse.
      insertMenuRange(ctx, *bought, ctx.externalCount, ctx.totalSlots,
                      /*reverse=*/true);
      updateMerchantSellItem();
    }
    if (tradedAny) {
      if (AbstractVillager *merchant = findOpenMerchant())
        sendMerchantOffers(*merchant);
    }
    return;
  }
  if (slotNum < ctx.externalCount) {
    insertMenuRange(ctx, moving, ctx.externalCount, ctx.totalSlots);
    setMenuSlot(ctx, slotNum, moving);
    return;
  }
  // MerchantMenu.java:114-121: shift-clicking from player inventory NEVER moves
  // into payment slots 0/1; only moves between main inventory (3..29) and hotbar (30..38).
  if (slotNum < ctx.externalCount + 27)
    insertMenuRange(ctx, moving, ctx.externalCount + 27, ctx.totalSlots);
  else
    insertMenuRange(ctx, moving, ctx.externalCount, ctx.externalCount + 27);
  setMenuSlot(ctx, slotNum, moving);
}

void MenuController::handleMerchantSwapOutput(int invIdx) {
  if (!playerInventory()[invIdx].empty())
    return;
  if (auto bought = performOneMerchantTrade()) {
    playerInventory()[invIdx] = std::move(*bought);
    updateMerchantSellItem();
    if (AbstractVillager *merchant = findOpenMerchant())
      sendMerchantOffers(*merchant);
  }
}

void MenuController::handleMerchantThrowOutput() {
  if (!world_->isChunkLoaded(chunkCoord(playerPos().x),
                             chunkCoord(playerPos().z))) {
    return;
  }
  if (auto bought = performOneMerchantTrade()) {
    dropFromHand(*bought);
    updateMerchantSellItem();
    if (AbstractVillager *merchant = findOpenMerchant())
      sendMerchantOffers(*merchant);
  }
}

} // namespace tuff::net
