#include "tuff/world/entity/mob/piglin.hpp"
#include "network/container_menu/menu_internal.hpp"
#include "tuff/network/beacon_menu.hpp"
#include "tuff/network/session_progression.hpp"
#include "tuff/world/entity/mob/villager.hpp"
#include "tuff/world/item/bundle.hpp"
#include "tuff/world/item/item_wire_codec.hpp"

#include <algorithm>
#include <array>
#include <mutex>
#include <vector>

namespace tuff::net {

namespace {
struct TrackedOpenContainerEntities {
  std::weak_ptr<ContainerBlockEntity> first;
  std::weak_ptr<ContainerBlockEntity> second;
};
std::mutex gOpenContainerEntitiesMutex;
phmap::flat_hash_map<const Session *, TrackedOpenContainerEntities>
    gOpenContainerEntities;
} // namespace

void Session::sendContainerContent() {
  if (!openContainer_ || phase_ != Phase::Play)
    return;
  if (openContainer_->isEnchantmentMenu) {
    Writer out;
    out.varInt(openContainer_->containerId);
    out.varInt(openContainer_->stateId);
    out.varInt(2 + 36);
    stack(out, openContainer_->transientSlots[0]);
    stack(out, openContainer_->transientSlots[1]);
    for (int i = 9; i <= 35; ++i)
      stack(out, inventory_[i]);
    for (int i = 0; i <= 8; ++i)
      stack(out, inventory_[i]);
    stack(out, carriedItem_);
    send("container_set_content", std::move(out));
    return;
  }
  if (openContainer_->isMerchantMenu) {
    Writer out;
    out.varInt(openContainer_->containerId);
    out.varInt(openContainer_->stateId);
    out.varInt(3 + 36);
    for (int i = 0; i < 3; ++i)
      stack(out, openContainer_->merchantSlots[static_cast<std::size_t>(i)]);
    for (int i = 9; i <= 35; ++i)
      stack(out, inventory_[i]);
    for (int i = 0; i <= 8; ++i)
      stack(out, inventory_[i]);
    stack(out, carriedItem_);
    send("container_set_content", std::move(out));
    return;
  }
  if (openContainer_->isCraftingMenu) {
    Writer out;
    out.varInt(openContainer_->containerId);
    out.varInt(openContainer_->stateId);
    out.varInt(10 + 36);
    for (int i = 0; i < 10; ++i)
      stack(out, openContainer_->craftingSlots[static_cast<std::size_t>(i)]);
    for (int i = 9; i <= 35; ++i)
      stack(out, inventory_[i]);
    for (int i = 0; i <= 8; ++i)
      stack(out, inventory_[i]);
    stack(out, carriedItem_);
    send("container_set_content", std::move(out));
    return;
  }
  if (openContainer_->isBeaconMenu) {
    Writer out;
    out.varInt(openContainer_->containerId);
    out.varInt(openContainer_->stateId);
    out.varInt(1 + 36);
    stack(out, openContainer_->stationSlots[0]);
    for (int i = 9; i <= 35; ++i)
      stack(out, inventory_[i]);
    for (int i = 0; i <= 8; ++i)
      stack(out, inventory_[i]);
    stack(out, carriedItem_);
    send("container_set_content", std::move(out));
    return;
  }
  if (isTransientStationMenu(openContainer_->stationKind)) {
    const int n = openContainer_->slotCount;
    Writer out;
    out.varInt(openContainer_->containerId);
    out.varInt(openContainer_->stateId);
    out.varInt(n + 36);
    for (int i = 0; i < n; ++i)
      stack(out, openContainer_->stationSlots[static_cast<std::size_t>(i)]);
    for (int i = 9; i <= 35; ++i)
      stack(out, inventory_[i]);
    for (int i = 0; i <= 8; ++i)
      stack(out, inventory_[i]);
    stack(out, carriedItem_);
    send("container_set_content", std::move(out));
    return;
  }
  ResolvedContainerView view =
      resolveContainerView(*world_, openContainer_->pos, false);
  if (!view.valid() || view.size() != openContainer_->slotCount) {
    closeOpenContainer(true);
    return;
  }
  const int n = openContainer_->slotCount;
  Writer out;
  out.varInt(openContainer_->containerId);
  out.varInt(openContainer_->stateId);
  if (openContainer_->stationKind == StationMenuKind::Crafter) {
    out.varInt(46);
    for (int i = 0; i < 9; ++i)
      stack(out, view.getItem(i));
    for (int i = 9; i <= 35; ++i)
      stack(out, inventory_[i]);
    for (int i = 0; i <= 8; ++i)
      stack(out, inventory_[i]);
    stack(out, computeCrafterPreview(view));
    stack(out, carriedItem_);
    send("container_set_content", std::move(out));
    openContainer_->lastSeenModCount = viewModSignature(view);
    return;
  }
  out.varInt(n + 36);
  for (int i = 0; i < n; ++i)
    stack(out, view.getItem(i));
  for (int i = 9; i <= 35; ++i)
    stack(out, inventory_[i]);
  for (int i = 0; i <= 8; ++i)
    stack(out, inventory_[i]);
  stack(out, carriedItem_);
  send("container_set_content", std::move(out));
  openContainer_->lastSeenModCount = viewModSignature(view);
}

void Session::openContainerScreen(Pos pos, const BlockState &state) {
  if (state.is(Blocks::ENCHANTING_TABLE)) {
    if (openContainer_)
      closeOpenContainer(false);
    const int cid = nextContainerId_;
    nextContainerId_ = (nextContainerId_ % 100) + 1;
    OpenContainer opened;
    opened.containerId = cid;
    opened.menuTypeId = 13; // MenuType.ENCHANTMENT
    opened.pos = pos;
    opened.slotCount = 2;
    opened.stateId = 1;
    opened.stationKind = StationMenuKind::Enchantment;
    opened.isEnchantmentMenu = true;
    opened.enchantmentSeed =
        playerEntity_ ? playerEntity_->enchantmentSeed
                      : static_cast<int>(world_->random.nextInt());
    openContainer_ = std::move(opened);
    Writer openOut;
    openOut.varInt(cid);
    openOut.varInt(13);
    // `EnchantingTableBlockEntity.getName()`：有自定义名就用它，否则退回
    // `DEFAULT_NAME`（`Component.translatable("container.enchant")`）。
    // 默认标题沿用本仓库既有的 `"Enchant"` 字面量，避免改变既有协议行为。
    const auto tableEntity = enchantingTableEntityAt(*world_, pos);
    if (tableEntity && tableEntity->hasCustomName()) {
      writeComponentTag(openOut, *tableEntity->customName);
    } else {
      nbtText(openOut, "Enchant");
    }
    send("open_screen", std::move(openOut));
    sendContainerContent();
    sendEnchantmentMenuData();
    return;
  }
  if (state.is(Blocks::CRAFTING_TABLE)) {
    if (openContainer_)
      closeOpenContainer(false);
    const int cid = nextContainerId_;
    nextContainerId_ = (nextContainerId_ % 100) + 1;
    OpenContainer opened;
    opened.containerId = cid;
    opened.menuTypeId = 12; // MenuType.CRAFTING
    opened.pos = pos;
    opened.slotCount = 10;
    opened.stateId = 1;
    opened.stationKind = StationMenuKind::Crafting;
    opened.isCraftingMenu = true;
    openContainer_ = std::move(opened);
    Writer openOut;
    openOut.varInt(cid);
    openOut.varInt(12);
    nbtText(openOut, "Crafting");
    send("open_screen", std::move(openOut));
    sendContainerContent();
    return;
  }
  auto openTransientStation = [&](StationMenuKind kind, int menuTypeId,
                                  int slotCount, std::string_view title) {
    if (openContainer_)
      closeOpenContainer(false);
    const int cid = nextContainerId_;
    nextContainerId_ = (nextContainerId_ % 100) + 1;
    OpenContainer opened;
    opened.containerId = cid;
    opened.menuTypeId = menuTypeId;
    opened.pos = pos;
    opened.slotCount = slotCount;
    opened.stateId = 1;
    opened.stationKind = kind;
    openContainer_ = std::move(opened);
    Writer openOut;
    openOut.varInt(cid);
    openOut.varInt(menuTypeId);
    nbtText(openOut, std::string(title));
    send("open_screen", std::move(openOut));
    sendContainerContent();
  };
  if (isAnvilBlock(state)) {
    openTransientStation(StationMenuKind::Anvil, 8, 3, "Repair & Name");
    sendAnvilMenuData();
    return;
  }
  if (state.is(Blocks::GRINDSTONE)) {
    openTransientStation(StationMenuKind::Grindstone, 15, 3,
                         "Repair & Disenchant");
    return;
  }
  if (state.is(Blocks::STONECUTTER)) {
    openTransientStation(StationMenuKind::Stonecutter, 24, 2, "Stonecutter");
    sendStonecutterMenuData();
    return;
  }
  if (state.is(Blocks::SMITHING_TABLE)) {
    openTransientStation(StationMenuKind::Smithing, 21, 4, "Upgrade Gear");
    sendSmithingMenuData();
    return;
  }
  if (state.is(Blocks::LOOM)) {
    openTransientStation(StationMenuKind::Loom, 18, 4, "Loom");
    sendLoomMenuData();
    return;
  }
  if (state.is(Blocks::CARTOGRAPHY_TABLE)) {
    openTransientStation(StationMenuKind::Cartography, 23, 3,
                         "Cartography Table");
    return;
  }
  if (state.is(Blocks::BEACON)) {
    if (openContainer_)
      closeOpenContainer(false);
    const int cid = nextContainerId_;
    nextContainerId_ = (nextContainerId_ % 100) + 1;
    OpenContainer opened;
    opened.containerId = cid;
    opened.menuTypeId = 9; // MenuType.BEACON
    opened.pos = pos;
    opened.type = BlockEntityType::Beacon;
    opened.slotCount = 1;
    opened.stateId = 1;
    opened.isBeaconMenu = true;
    openContainer_ = std::move(opened);
    Writer openOut;
    openOut.varInt(cid);
    openOut.varInt(9);
    // `BeaconBlockEntity.getName()`：自定义名优先，否则 `container.beacon` 的默认标题。
    const auto beacon = beaconEntityAt(*world_, pos);
    if (beacon && beacon->hasCustomName())
      writeComponentTag(openOut, *beacon->customName);
    else
      nbtText(openOut, "Beacon");
    send("open_screen", std::move(openOut));
    sendContainerContent();
    sendBeaconMenuData(true);
    return;
  }
  const BlockEntityType beType = blockEntityTypeForBlock(state);
  const BlockEntityTypeDesc &desc = blockEntityTypeDesc(beType);
  if (!desc.isContainer())
    return;
  ensureContainerBlockEntity(*world_, pos, state);
  ResolvedContainerView view =
      resolveContainerView(*world_, pos, false, false);
  if (!view.valid())
    return;
  if (playerEntity_ && playerEntity_->spectator &&
      ((view.first && view.first->lootTable.has_value()) ||
       (view.second && view.second->lootTable.has_value()))) {
    return;
  }
  if (view.first)
    view.first->unpackLootTable(*world_, playerEntity_.get());
  if (view.second)
    view.second->unpackLootTable(*world_, playerEntity_.get());
  if (openContainer_)
    closeOpenContainer(false);

  const int slotCount = view.size();
  const int menuId = desc.menuTypeId(slotCount);
  const int cid = nextContainerId_;
  nextContainerId_ = (nextContainerId_ % 100) + 1;

  OpenContainer opened;
  opened.containerId = cid;
  opened.menuTypeId = menuId;
  opened.pos = pos;
  opened.type = beType;
  opened.slotCount = slotCount;
  opened.stateId = 1;
  opened.lastSeenModCount = viewModSignature(view);
  if (beType == BlockEntityType::Crafter)
    opened.stationKind = StationMenuKind::Crafter;
  openContainer_ = std::move(opened);
  {
    std::lock_guard lock(gOpenContainerEntitiesMutex);
    gOpenContainerEntities[this] =
        TrackedOpenContainerEntities{view.first, view.second};
  }

  const double interactionRange =
      playerEntity_ ? playerEntity_->attributes().getValue(
                          AttributeId::BlockInteractionRange)
                    : 4.5;
  containerUpdateOpenCount(*world_, view, +1, playerEntity_.get(),
                           interactionRange);
  if (playerEntity_ && !playerEntity_->creative && !playerEntity_->spectator &&
      isGuardedByPiglins(*world_, state)) {
    PiglinAi::angerNearbyPiglins(*world_, *playerEntity_, true);
  }

  Writer openOut;
  openOut.varInt(cid);
  openOut.varInt(menuId);
  nbtText(openOut, std::string(desc.menuTitle(slotCount)));
  send("open_screen", std::move(openOut));
  sendContainerContent();
  if (beType == BlockEntityType::BrewingStand)
    sendBrewingStandMenuData(true);
  else if (isFurnaceType(beType))
    sendFurnaceMenuData(true);
  else if (beType == BlockEntityType::Crafter)
    sendCrafterMenuData(true);
}

ItemStack Session::returnItemToInventory(ItemStack stack) {
  if (stack.empty())
    return {};
  for (int i = 0; i <= 35 && !stack.empty(); ++i) {
    if (!inventory_[i].empty() &&
        inventory_[i].isSameItemSameComponents(stack) &&
        inventory_[i].count < inventory_[i].maxStackSize()) {
      const int add = std::min(stack.count,
                               inventory_[i].maxStackSize() - inventory_[i].count);
      inventory_[i].count += add;
      stack.count -= add;
    }
  }
  for (int i = 0; i <= 35 && !stack.empty(); ++i) {
    if (inventory_[i].empty()) {
      const int take = std::min(stack.count, stack.maxStackSize());
      ItemStack placed = stack;
      placed.count = take;
      inventory_[i] = std::move(placed);
      stack.count -= take;
    }
  }
  if (stack.empty())
    return {};
  if (world_ &&
      world_->isChunkLoaded(chunkCoord(position_.x),
                            chunkCoord(position_.z))) {
    if (playerEntity_) {
      if (playerEntity_->drop(*world_, stack, false, false) != nullptr)
        return {};
    } else {
      world_->spawnItemAt(position_ + Vec3{0, 1.3, 0}, std::move(stack));
      return {};
    }
  }
  // Inventory is full and the target chunk is unloaded: return leftover so
  // callers never silently discard unreturned items.
  return stack;
}

void Session::closeOpenContainer(bool sendPacket) {
  if (!openContainer_)
    return;
  const int cid = openContainer_->containerId;
  const Pos pos = openContainer_->pos;
  std::array<ItemStack, 2> returnedEnchantSlots;
  const bool wasEnchantmentMenu = openContainer_->isEnchantmentMenu;
  if (wasEnchantmentMenu)
    returnedEnchantSlots = std::move(openContainer_->transientSlots);
  const bool wasMerchantMenu = openContainer_->isMerchantMenu;
  std::array<ItemStack, 2> returnedMerchantSlots;
  AbstractVillager *merchant = wasMerchantMenu ? findOpenMerchant() : nullptr;
  if (wasMerchantMenu) {
    returnedMerchantSlots[0] = std::move(openContainer_->merchantSlots[0]);
    returnedMerchantSlots[1] = std::move(openContainer_->merchantSlots[1]);
  }
  const bool wasCraftingMenu = openContainer_->isCraftingMenu;
  std::array<ItemStack, 9> returnedCraftingSlots;
  if (wasCraftingMenu) {
    for (int i = 0; i < 9; ++i) {
      returnedCraftingSlots[static_cast<std::size_t>(i)] = std::move(
          openContainer_->craftingSlots[static_cast<std::size_t>(i + 1)]);
    }
  }
  const bool wasBeaconMenu = openContainer_->isBeaconMenu;
  ItemStack returnedBeaconPayment;
  if (wasBeaconMenu)
    returnedBeaconPayment = std::move(openContainer_->stationSlots[0]);
  const StationMenuKind wasStationKind = openContainer_->stationKind;
  std::array<ItemStack, 3> returnedStationInputs;
  int returnedStationCount = 0;
  if (isTransientStationMenu(wasStationKind)) {
    returnedStationCount = stationResultSlot(wasStationKind);
    for (int i = 0; i < returnedStationCount; ++i) {
      returnedStationInputs[static_cast<std::size_t>(i)] =
          std::move(openContainer_->stationSlots[static_cast<std::size_t>(i)]);
    }
  }
  openContainer_.reset();
  TrackedOpenContainerEntities trackedEntities;
  bool hasTrackedEntities = false;
  {
    std::lock_guard lock(gOpenContainerEntitiesMutex);
    if (auto it = gOpenContainerEntities.find(this);
        it != gOpenContainerEntities.end()) {
      trackedEntities = std::move(it->second);
      gOpenContainerEntities.erase(it);
      hasTrackedEntities = true;
    }
  }
  bundleSelectedItems_.clear();
  const bool keepInv = world_ && world_->rules.keepInventory;
  auto returnOrDrop = [&](ItemStack &s, bool keepInPlaceIfUnreturned) {
    if (s.empty())
      return;
    if (playerEntity_ && !playerEntity_->isAlive() && !keepInv) {
      if (EnchantmentHelper::shouldVanishOnDeath(s)) {
        s = {};
      } else if (world_ &&
                 world_->isChunkLoaded(chunkCoord(position_.x),
                                       chunkCoord(position_.z)) &&
                 playerEntity_->drop(*world_, s, true, false) != nullptr) {
        s = {};
      } else if (!keepInPlaceIfUnreturned) {
        unreturnedOverflowItems_.push_back(std::move(s));
        s = {};
      }
    } else {
      ItemStack rem = returnItemToInventory(std::move(s));
      if (keepInPlaceIfUnreturned) {
        s = std::move(rem);
      } else {
        if (!rem.empty())
          unreturnedOverflowItems_.push_back(std::move(rem));
        s = {};
      }
    }
  };
  if (wasEnchantmentMenu) {
    for (ItemStack &s : returnedEnchantSlots)
      returnOrDrop(s, false);
  }
  if (wasMerchantMenu) {
    if (merchant)
      merchant->setTradingPlayer(nullptr);
    for (ItemStack &s : returnedMerchantSlots)
      returnOrDrop(s, false);
  }
  if (wasCraftingMenu) {
    for (ItemStack &s : returnedCraftingSlots)
      returnOrDrop(s, false);
  }
  for (int i = 0; i < returnedStationCount; ++i)
    returnOrDrop(returnedStationInputs[static_cast<std::size_t>(i)], false);
  // BeaconMenu.java:60-68: closing a Beacon menu always drops any unused
  // payment item at the player instead of returning it to inventory.
  if (wasBeaconMenu && !returnedBeaconPayment.empty()) {
    if (playerEntity_ && !playerEntity_->isAlive() && !keepInv &&
        EnchantmentHelper::shouldVanishOnDeath(returnedBeaconPayment)) {
      returnedBeaconPayment = {};
    } else if (world_ &&
               world_->isChunkLoaded(chunkCoord(position_.x),
                                     chunkCoord(position_.z))) {
      if (playerEntity_) {
        if (playerEntity_->drop(*world_, returnedBeaconPayment, false, false) ==
            nullptr) {
          unreturnedOverflowItems_.push_back(std::move(returnedBeaconPayment));
        }
      } else {
        world_->spawnItemAt(position_ + Vec3{0, 1.3, 0},
                            std::move(returnedBeaconPayment));
      }
      returnedBeaconPayment = {};
    } else {
      unreturnedOverflowItems_.push_back(std::move(returnedBeaconPayment));
      returnedBeaconPayment = {};
    }
  }
  if (!carriedItem_.empty())
    returnOrDrop(carriedItem_, true);
  if (world_ && wasStationKind == StationMenuKind::None && !wasEnchantmentMenu &&
      !wasMerchantMenu && !wasCraftingMenu && !wasBeaconMenu) {
    Entity *closer = playerEntity_.get();
    if (hasTrackedEntities) {
      if (auto first = trackedEntities.first.lock())
        containerUpdateOpenCount(*world_, *first, -1, closer);
      if (auto second = trackedEntities.second.lock())
        containerUpdateOpenCount(*world_, *second, -1, closer);
    } else if (world_->isLoaded(pos)) {
      const BlockState state = world_->getBlock(pos);
      if (isContainerBlockEntityType(blockEntityTypeForBlock(state)))
        containerUpdateOpenCount(*world_, pos, state, -1, closer);
    }
  }
  if (sendPacket && phase_ == Phase::Play && !closed() &&
      !detachingFromWorld_) {
    Writer out;
    out.varInt(cid);
    send("container_close", std::move(out));
  }
  // Sync player hotbar/main inventory after closing a container menu.
  if (detachingFromWorld_ || closed()) {
    syncHeldEquipment();
  } else {
    for (int i = 0; i <= 35; ++i)
      setSlot(i, inventory_[i]);
  }
}

void Session::syncOpenContainer() {
  if (!openContainer_ || phase_ != Phase::Play)
    return;
  if (openContainer_->isBeaconMenu) {
    if (!world_->isLoaded(openContainer_->pos) ||
        !hasChunk(openContainer_->pos) ||
        !isWithinBlockInteractionRange(openContainer_->pos, 4.0) ||
        !world_->getBlock(openContainer_->pos).is(Blocks::BEACON)) {
      closeOpenContainer(true);
      return;
    }
    sendBeaconMenuData(false);
    return;
  }
  if (openContainer_->isMerchantMenu) {
    AbstractVillager *merchant = findOpenMerchant();
    if (!merchant || !merchant->isAlive() || !playerEntity_ ||
        merchant->getTradingPlayer().get() != playerEntity_.get() ||
        (merchant->position - playerEntity_->position).lengthSqr() > 64.0) {
      closeOpenContainer(true);
      return;
    }
    const int level = [&]() {
      if (const auto *v = dynamic_cast<const Villager *>(merchant))
        return v->getVillagerData().level;
      return 1;
    }();
    const int xp = merchant->getVillagerXp();
    const std::size_t offerCount = merchant->offers().offers.size();
    const std::uint64_t offersRev = merchant->offersRevision();
    if (offerCount != openContainer_->lastMerchantOffersCount ||
        xp != openContainer_->lastMerchantXp ||
        level != openContainer_->lastMerchantLevel ||
        offersRev != openContainer_->lastSeenModCount) {
      const ItemStack prevResult = openContainer_->merchantSlots[2];
      updateMerchantSellItem();
      sendMerchantOffers(*merchant);
      if (openContainer_->merchantSlots[2] != prevResult) {
        ++openContainer_->stateId;
        sendContainerContent();
      }
    }
    return;
  }
  if (!world_->isLoaded(openContainer_->pos) || !hasChunk(openContainer_->pos) ||
      !isWithinBlockInteractionRange(openContainer_->pos, 4.0)) {
    closeOpenContainer(true);
    return;
  }
  const BlockState state = world_->getBlock(openContainer_->pos);
  if (openContainer_->isEnchantmentMenu) {
    if (!state.is(Blocks::ENCHANTING_TABLE))
      closeOpenContainer(true);
    return;
  }
  if (openContainer_->isCraftingMenu) {
    if (!state.is(Blocks::CRAFTING_TABLE))
      closeOpenContainer(true);
    return;
  }
  if (openContainer_->stationKind == StationMenuKind::Anvil) {
    if (!isAnvilBlock(state))
      closeOpenContainer(true);
    return;
  }
  if (openContainer_->stationKind == StationMenuKind::Grindstone) {
    if (!state.is(Blocks::GRINDSTONE))
      closeOpenContainer(true);
    return;
  }
  if (openContainer_->stationKind == StationMenuKind::Stonecutter) {
    if (!state.is(Blocks::STONECUTTER))
      closeOpenContainer(true);
    return;
  }
  if (openContainer_->stationKind == StationMenuKind::Smithing) {
    if (!state.is(Blocks::SMITHING_TABLE))
      closeOpenContainer(true);
    return;
  }
  if (openContainer_->stationKind == StationMenuKind::Loom) {
    if (!state.is(Blocks::LOOM))
      closeOpenContainer(true);
    return;
  }
  if (openContainer_->stationKind == StationMenuKind::Cartography) {
    if (!state.is(Blocks::CARTOGRAPHY_TABLE))
      closeOpenContainer(true);
    return;
  }
  const BlockEntityType beType = blockEntityTypeForBlock(state);
  if (!isContainerBlockEntityType(beType) || beType != openContainer_->type) {
    closeOpenContainer(true);
    return;
  }
  const ResolvedContainerView view =
      resolveContainerView(*world_, openContainer_->pos, false);
  if (!view.valid() || view.size() != openContainer_->slotCount ||
      !isWithinBlockInteractionRange(view.first->pos, 4.0) ||
      (view.second && !isWithinBlockInteractionRange(view.second->pos, 4.0))) {
    closeOpenContainer(true);
    return;
  }
  const std::uint64_t sig = viewModSignature(view);
  if (sig != openContainer_->lastSeenModCount) {
    ++openContainer_->stateId;
    sendContainerContent();
  }
  if (openContainer_->type == BlockEntityType::BrewingStand)
    sendBrewingStandMenuData(false);
  else if (isFurnaceType(openContainer_->type))
    sendFurnaceMenuData(false);
  else if (openContainer_->type == BlockEntityType::Crafter)
    sendCrafterMenuData(false);
}

void Session::containerClose(Reader &in) {
  const int cid = in.varInt();
  if (!in.empty())
    throw ProtocolError("invalid container_close");
  if (openContainer_ && cid == openContainer_->containerId) {
    closeOpenContainer(false);
  } else if (cid == 0 && !openContainer_) {
    bundleSelectedItems_.clear();
    invStateId_ = 0;
    closePlayerInventoryMenu();
  }
}

int Session::activeMenuSlotCount() const noexcept {
  if (!openContainer_)
    return 46;
  if (openContainer_->stationKind == StationMenuKind::Crafter)
    return 46;
  int externalCount = 0;
  if (openContainer_->isEnchantmentMenu)
    externalCount = 2;
  else if (openContainer_->isMerchantMenu)
    externalCount = 3;
  else if (openContainer_->isCraftingMenu)
    externalCount = 10;
  else if (openContainer_->isBeaconMenu)
    externalCount = 1;
  else
    externalCount = openContainer_->slotCount;
  return externalCount + 36;
}

ItemStack Session::activeMenuSlotItem(int slotId) const {
  const int totalSlots = activeMenuSlotCount();
  if (slotId < 0 || slotId >= totalSlots)
    return {};
  MenuClickContext ctx;
  ctx.isPlayerInv = !openContainer_;
  if (!ctx.isPlayerInv) {
    ctx.stationKind = openContainer_->stationKind;
    ctx.isEnchantmentMenu = openContainer_->isEnchantmentMenu;
    ctx.isMerchantMenu = openContainer_->isMerchantMenu;
    ctx.isCraftingMenu = openContainer_->isCraftingMenu;
    ctx.isBeaconMenu = openContainer_->isBeaconMenu;
    if (ctx.isEnchantmentMenu)
      ctx.externalCount = 2;
    else if (ctx.isMerchantMenu)
      ctx.externalCount = 3;
    else if (ctx.isCraftingMenu)
      ctx.externalCount = 10;
    else if (ctx.isBeaconMenu)
      ctx.externalCount = 1;
    else
      ctx.externalCount = openContainer_->slotCount;
    const bool needsView =
        (!ctx.isEnchantmentMenu && !ctx.isMerchantMenu && !ctx.isCraftingMenu &&
         !ctx.isBeaconMenu && !isTransientStationMenu(ctx.stationKind)) &&
        (slotId < ctx.externalCount ||
         (ctx.stationKind == StationMenuKind::Crafter && slotId == 45));
    if (needsView) {
      if (!world_)
        return {};
      ctx.view = resolveContainerView(*world_, openContainer_->pos, false);
      if (!ctx.view.valid() || ctx.view.size() != ctx.externalCount)
        return {};
    }
  }
  ctx.totalSlots = totalSlots;
  return getMenuSlot(ctx, slotId);
}

ItemStack Session::getMenuSlot(const MenuClickContext &ctx, int menuSlot) const {
  if (ctx.isPlayerInv) {
    if (menuSlot == 0)
      return craftingOutput_;
    if (menuSlot >= 1 && menuSlot <= 4)
      return craftingGrid_[static_cast<std::size_t>(menuSlot - 1)];
    if (menuSlot >= 5 && menuSlot <= 8)
      return inventory_[39 - (menuSlot - 5)];
    if (menuSlot >= 9 && menuSlot <= 35)
      return inventory_[menuSlot];
    if (menuSlot >= 36 && menuSlot <= 44)
      return inventory_[menuSlot - 36];
    if (menuSlot == 45)
      return inventory_[40];
    return {};
  }
  if (menuSlot >= 0 && menuSlot < ctx.externalCount) {
    if (ctx.isEnchantmentMenu)
      return openContainer_->transientSlots[static_cast<std::size_t>(menuSlot)];
    if (ctx.isMerchantMenu)
      return openContainer_->merchantSlots[static_cast<std::size_t>(menuSlot)];
    if (ctx.isCraftingMenu)
      return openContainer_->craftingSlots[static_cast<std::size_t>(menuSlot)];
    if (ctx.isBeaconMenu)
      return openContainer_->stationSlots[0];
    if (isTransientStationMenu(ctx.stationKind))
      return openContainer_->stationSlots[static_cast<std::size_t>(menuSlot)];
    return ctx.view.getItem(menuSlot);
  }
  if (ctx.stationKind == StationMenuKind::Crafter && menuSlot == 45)
    return computeCrafterPreview(ctx.view);
  if (menuSlot >= ctx.externalCount && menuSlot < ctx.externalCount + 27)
    return inventory_[9 + (menuSlot - ctx.externalCount)];
  if (menuSlot >= ctx.externalCount + 27 && menuSlot < ctx.externalCount + 36)
    return inventory_[menuSlot - (ctx.externalCount + 27)];
  return {};
}

void Session::setMenuSlot(MenuClickContext &ctx, int menuSlot,
                          const ItemStack &val) {
  if (ctx.isPlayerInv) {
    if (menuSlot == 0)
      return;
    if (menuSlot >= 1 && menuSlot <= 4)
      craftingGrid_[static_cast<std::size_t>(menuSlot - 1)] = val;
    else if (menuSlot >= 5 && menuSlot <= 8)
      inventory_[39 - (menuSlot - 5)] = val;
    else if (menuSlot >= 9 && menuSlot <= 35)
      inventory_[menuSlot] = val;
    else if (menuSlot >= 36 && menuSlot <= 44)
      inventory_[menuSlot - 36] = val;
    else if (menuSlot == 45)
      inventory_[40] = val;
    return;
  }
  if (ctx.stationKind == StationMenuKind::Crafter && menuSlot == 45)
    return;
  if (menuSlot >= 0 && menuSlot < ctx.externalCount) {
    if (ctx.isEnchantmentMenu) {
      openContainer_->transientSlots[static_cast<std::size_t>(menuSlot)] = val;
    } else if (ctx.isMerchantMenu) {
      openContainer_->merchantSlots[static_cast<std::size_t>(menuSlot)] = val;
    } else if (ctx.isCraftingMenu) {
      if (menuSlot == 0)
        return;
      openContainer_->craftingSlots[static_cast<std::size_t>(menuSlot)] = val;
    } else if (ctx.isBeaconMenu) {
      if (menuSlot != 0 || !openContainer_->stationSlots[0].isSameItem(val))
        ctx.slot0Mutated = true;
      openContainer_->stationSlots[0] = val;
    } else if (isTransientStationMenu(ctx.stationKind)) {
      if (menuSlot == stationResultSlot(ctx.stationKind))
        return;
      if (menuSlot == 0 &&
          !openContainer_->stationSlots[0].isSameItem(val)) {
        ctx.slot0Mutated = true;
      }
      openContainer_->stationSlots[static_cast<std::size_t>(menuSlot)] = val;
    } else {
      ctx.view.setItem(*world_, menuSlot, val);
    }
    ctx.containerMutated = true;
  } else if (menuSlot >= ctx.externalCount &&
             menuSlot < ctx.externalCount + 27) {
    inventory_[9 + (menuSlot - ctx.externalCount)] = val;
  } else if (menuSlot >= ctx.externalCount + 27 &&
             menuSlot < ctx.externalCount + 36) {
    inventory_[menuSlot - (ctx.externalCount + 27)] = val;
  }
}

bool Session::canPlaceInMenuSlot(const MenuClickContext &ctx, int menuSlot,
                                 const ItemStack &st) const {
  if (st.empty())
    return true;
  if (ctx.isPlayerInv) {
    if (menuSlot == 0)
      return false;
    if (menuSlot >= 5 && menuSlot <= 8)
      return canEquipInPlayerArmorSlot(menuSlot, st);
    return true;
  }
  if (ctx.stationKind == StationMenuKind::Crafter && menuSlot == 45)
    return false;
  if (menuSlot >= ctx.externalCount && menuSlot < ctx.externalCount + 36)
    return true;
  if (menuSlot < 0 || menuSlot >= ctx.externalCount)
    return false;
  if (ctx.isEnchantmentMenu) {
    if (menuSlot == 1)
      return st.is(Items::LAPIS_LAZULI);
    return true;
  }
  if (ctx.isMerchantMenu)
    return menuSlot == 0 || menuSlot == 1;
  if (ctx.isCraftingMenu)
    return menuSlot != 0;
  if (ctx.isBeaconMenu)
    return menuSlot == 0 && BeaconMenu::isPaymentItem(st);
  if (ctx.stationKind == StationMenuKind::Anvil)
    return menuSlot == 0 || menuSlot == 1;
  if (ctx.stationKind == StationMenuKind::Grindstone)
    return (menuSlot == 0 || menuSlot == 1) &&
           (st.isDamageableItem() || EnchantmentHelper::hasAnyEnchantments(st));
  if (ctx.stationKind == StationMenuKind::Stonecutter)
    return menuSlot == 0;
  if (ctx.stationKind == StationMenuKind::Smithing) {
    if (menuSlot == 0)
      return smithingTemplateAccepts(st);
    if (menuSlot == 1)
      return smithingBaseAccepts(st);
    if (menuSlot == 2)
      return smithingAdditionAccepts(st);
    return false;
  }
  if (ctx.stationKind == StationMenuKind::Loom) {
    if (menuSlot == 0)
      return st.item() && st.item()->behavior() == ItemBehaviorKind::Banner;
    if (menuSlot == 1)
      return isLoomDyeItem(st);
    if (menuSlot == 2)
      return isLoomPatternItem(st);
    return false;
  }
  if (ctx.stationKind == StationMenuKind::Cartography) {
    if (menuSlot == 0)
      return mapIdOfStack(st).has_value();
    if (menuSlot == 1)
      return st.is(Items::PAPER) || st.is(Items::MAP) ||
             st.is(Items::GLASS_PANE);
    return false;
  }
  if (ctx.stationKind == StationMenuKind::Crafter) {
    const auto *crafter =
        blockEntityCast<CrafterBlockEntity>(ctx.view.first.get());
    return crafter && !crafter->isSlotDisabled(menuSlot);
  }
  if (openContainer_->type == BlockEntityType::ShulkerBox &&
      isShulkerBoxItem(st)) {
    return false;
  }
  if (openContainer_->type == BlockEntityType::BrewingStand ||
      isFurnaceType(openContainer_->type)) {
    return canPlaceInStationSlot(openContainer_->type, menuSlot, st);
  }
  return true;
}

bool Session::canTakeFromMenuSlot(const MenuClickContext &ctx,
                                  int menuSlot) const {
  if (ctx.isPlayerInv && menuSlot >= 5 && menuSlot <= 8 && !ctx.creativeMode) {
    if (EnchantmentHelper::hasBindingCurse(getMenuSlot(ctx, menuSlot)))
      return false;
  }
  if (ctx.isMerchantMenu && menuSlot == 2) {
    return !openContainer_->merchantSlots[2].empty() &&
           openContainer_->activeMerchantOfferIdx.has_value();
  }
  if ((ctx.isPlayerInv || ctx.isCraftingMenu) && menuSlot == 0)
    return !getMenuSlot(ctx, 0).empty();
  if (ctx.stationKind == StationMenuKind::Crafter && menuSlot == 45)
    return false;
  if (isTransientStationMenu(ctx.stationKind) &&
      menuSlot == stationResultSlot(ctx.stationKind)) {
    return canTakeStationResult(menuSlot);
  }
  return true;
}

int Session::menuSlotMaxStack(const MenuClickContext &ctx, int menuSlot,
                              const ItemStack &st) const {
  if (ctx.isPlayerInv && menuSlot >= 5 && menuSlot <= 8)
    return 1;
  if (ctx.isEnchantmentMenu && menuSlot == 0)
    return 1;
  if (!ctx.isPlayerInv && ctx.isBeaconMenu && menuSlot == 0)
    return 1;
  if (!ctx.isPlayerInv && !ctx.isEnchantmentMenu && !ctx.isMerchantMenu &&
      !ctx.isCraftingMenu && !ctx.isBeaconMenu &&
      !isTransientStationMenu(ctx.stationKind) && openContainer_) {
    if (openContainer_->type == BlockEntityType::BrewingStand &&
        menuSlot >= 0 && menuSlot <= 2) {
      return 1;
    }
    // FurnaceFuelSlot.java:21-23: empty buckets have max stack size 1 in fuel slot.
    if (isFurnaceType(openContainer_->type) && menuSlot == 1 &&
        st.is(Items::BUCKET)) {
      return 1;
    }
  }
  return st.maxStackSize();
}

void Session::insertMenuRange(MenuClickContext &ctx, ItemStack &moving,
                              int startSlot, int endExclusive, bool reverse) {
  auto mergeSlot = [&](int s) {
    if (!canPlaceInMenuSlot(ctx, s, moving))
      return;
    ItemStack cur = getMenuSlot(ctx, s);
    const int maxS = menuSlotMaxStack(ctx, s, cur);
    if (!cur.empty() && cur.isSameItemSameComponents(moving) &&
        cur.count < maxS) {
      const int add = std::min(moving.count, maxS - cur.count);
      if (add > 0) {
        cur.count += add;
        moving.count -= add;
        if (moving.count <= 0)
          moving = {};
        setMenuSlot(ctx, s, cur);
      }
    }
  };
  auto fillSlot = [&](int s) {
    if (!canPlaceInMenuSlot(ctx, s, moving))
      return;
    if (getMenuSlot(ctx, s).empty()) {
      const int maxS = menuSlotMaxStack(ctx, s, moving);
      if (moving.count <= maxS) {
        setMenuSlot(ctx, s, moving);
        moving = {};
      } else {
        ItemStack part = moving;
        part.count = maxS;
        moving.count -= maxS;
        setMenuSlot(ctx, s, std::move(part));
      }
    }
  };
  if (!reverse) {
    for (int s = startSlot; s < endExclusive && !moving.empty(); ++s)
      mergeSlot(s);
    for (int s = startSlot; s < endExclusive && !moving.empty(); ++s)
      fillSlot(s);
  } else {
    for (int s = endExclusive - 1; s >= startSlot && !moving.empty(); --s)
      mergeSlot(s);
    for (int s = endExclusive - 1; s >= startSlot && !moving.empty(); --s)
      fillSlot(s);
  }
}

int Session::spaceForMenuStackInRange(const MenuClickContext &ctx,
                                      const ItemStack &st, int startSlot,
                                      int endExclusive) const {
  if (st.empty())
    return 0;
  int room = 0;
  for (int s = startSlot; s < endExclusive; ++s) {
    const ItemStack cur = getMenuSlot(ctx, s);
    if (cur.empty()) {
      room += menuSlotMaxStack(ctx, s, st);
    } else if (cur.isSameItemSameComponents(st)) {
      const int maxS = menuSlotMaxStack(ctx, s, cur);
      if (cur.count < maxS)
        room += maxS - cur.count;
    }
  }
  return room;
}

void Session::handleMenuPickupClick(MenuClickContext &ctx, int slotNum,
                                    int buttonNum) {
  if ((ctx.isPlayerInv || ctx.isCraftingMenu) && slotNum == 0 &&
      canTakeFromMenuSlot(ctx, 0)) {
    handleCraftingPickupOutput(ctx, buttonNum);
    return;
  }
  if (ctx.isMerchantMenu && slotNum == 2 && canTakeFromMenuSlot(ctx, 2)) {
    handleMerchantPickupOutput(buttonNum);
    return;
  }
  if (isTransientStationMenu(ctx.stationKind) &&
      slotNum == stationResultSlot(ctx.stationKind)) {
    if (canTakeFromMenuSlot(ctx, slotNum))
      handleStationResultPickup(ctx, buttonNum);
    return;
  }
  if (slotNum == -999 && !carriedItem_.empty() &&
      world_->isChunkLoaded(chunkCoord(position_.x),
                            chunkCoord(position_.z))) {
    const int dropCount = (buttonNum == 0) ? carriedItem_.count : 1;
    ItemStack drop = carriedItem_;
    drop.count = dropCount;
    world_->spawnItemAt(position_ + Vec3{0, 1.3, 0}, std::move(drop));
    carriedItem_.count -= dropCount;
    if (carriedItem_.count <= 0)
      carriedItem_ = {};
    return;
  }
  if (slotNum < 0 || slotNum >= ctx.totalSlots) {
    return;
  }
  ItemStack slotStack = getMenuSlot(ctx, slotNum);
  if (!slotStack.empty() && !canTakeFromMenuSlot(ctx, slotNum)) {
    return;
  }
  if ((buttonNum == 0 || buttonNum == 1) &&
      (isBundleItem(carriedItem_) || isBundleItem(slotStack))) {
    const auto selIt = bundleSelectedItems_.find(slotNum);
    const int selectedIdx =
        (selIt != bundleSelectedItems_.end()) ? selIt->second : -1;
    ItemStack carriedBefore = carriedItem_;
    ItemStack slotBefore = slotStack;
    if (bundleHandleSlotClick(carriedItem_, slotStack, buttonNum == 1,
                              selectedIdx)) {
      if (slotBefore.empty() && !slotStack.empty()) {
        if (!canPlaceInMenuSlot(ctx, slotNum, slotStack)) {
          carriedItem_ = std::move(carriedBefore);
          return;
        }
        const int maxS = menuSlotMaxStack(ctx, slotNum, slotStack);
        if (maxS <= 0) {
          carriedItem_ = std::move(carriedBefore);
          return;
        }
        if (slotStack.count > maxS) {
          ItemStack excess = slotStack;
          excess.count -= maxS;
          (void)bundleTryInsert(carriedItem_, excess);
          if (!excess.empty()) {
            carriedItem_ = std::move(carriedBefore);
            return;
          }
          slotStack.count = maxS;
        }
      } else if (!slotBefore.empty() && !slotStack.empty() &&
                 isBundleItem(slotBefore) && !carriedBefore.empty() &&
                 !canPlaceInMenuSlot(ctx, slotNum, slotStack)) {
        carriedItem_ = std::move(carriedBefore);
        return;
      }
      setMenuSlot(ctx, slotNum, slotStack);
      if (buttonNum == 1)
        bundleSelectedItems_.erase(slotNum);
      return;
    }
  }
  // AbstractContainerMenu.java:445-473 + Slot.java:98-152:
  if (buttonNum == 0 || buttonNum == 1) {
    if (slotStack.empty()) {
      if (!carriedItem_.empty() &&
          canPlaceInMenuSlot(ctx, slotNum, carriedItem_)) {
        const int amount = (buttonNum == 0) ? carriedItem_.count : 1;
        const int maxS = menuSlotMaxStack(ctx, slotNum, carriedItem_);
        const int add = std::min(std::min(amount, carriedItem_.count), maxS);
        if (add > 0) {
          ItemStack part = carriedItem_;
          part.count = add;
          carriedItem_.count -= add;
          if (carriedItem_.count <= 0)
            carriedItem_ = {};
          setMenuSlot(ctx, slotNum, std::move(part));
        }
      }
    } else if (carriedItem_.empty()) {
      const int take =
          (buttonNum == 0) ? slotStack.count : ((slotStack.count + 1) / 2);
      ItemStack taken = slotStack;
      taken.count = take;
      carriedItem_ = std::move(taken);
      slotStack.count -= take;
      setMenuSlot(ctx, slotNum, slotStack.count > 0 ? slotStack : ItemStack{});
    } else if (canPlaceInMenuSlot(ctx, slotNum, carriedItem_)) {
      if (slotStack.isSameItemSameComponents(carriedItem_)) {
        const int amount = (buttonNum == 0) ? carriedItem_.count : 1;
        const int maxS = menuSlotMaxStack(ctx, slotNum, carriedItem_);
        const int add = std::min(std::min(amount, carriedItem_.count),
                                 maxS - slotStack.count);
        if (add > 0) {
          slotStack.count += add;
          carriedItem_.count -= add;
          if (carriedItem_.count <= 0)
            carriedItem_ = {};
          setMenuSlot(ctx, slotNum, slotStack);
        }
      } else if (carriedItem_.count <=
                 menuSlotMaxStack(ctx, slotNum, carriedItem_)) {
        setMenuSlot(ctx, slotNum, carriedItem_);
        carriedItem_ = slotStack;
      }
    } else if (slotStack.isSameItemSameComponents(carriedItem_)) {
      // Slot.tryRemove with !allowModification: take full output stack if it fits.
      if (carriedItem_.count + slotStack.count <= carriedItem_.maxStackSize()) {
        carriedItem_.count += slotStack.count;
        setMenuSlot(ctx, slotNum, {});
      }
    }
  }
}

void Session::handleMenuQuickMoveClick(MenuClickContext &ctx, int slotNum) {
  if (slotNum < 0 || slotNum >= ctx.totalSlots ||
      !canTakeFromMenuSlot(ctx, slotNum)) {
    return;
  }
  ItemStack moving = getMenuSlot(ctx, slotNum);
  if (moving.empty())
    return;
  if (ctx.isPlayerInv) {
    handlePlayerInvQuickMove(ctx, slotNum, moving);
    return;
  }
  if (ctx.isCraftingMenu) {
    handleCraftingMenuQuickMove(ctx, slotNum, moving);
    return;
  }
  if (ctx.isMerchantMenu) {
    handleMerchantQuickMove(ctx, slotNum, moving);
    return;
  }
  if (ctx.isEnchantmentMenu ||
      isTransientStationMenu(ctx.stationKind) ||
      openContainer_->type == BlockEntityType::BrewingStand ||
      isFurnaceType(openContainer_->type)) {
    handleStationQuickMove(ctx, slotNum, moving);
    return;
  }
  if (ctx.isBeaconMenu) {
    // BeaconMenu.java:83-109
    if (slotNum == 0) {
      insertMenuRange(ctx, moving, 1, 37, /*reverse=*/true);
    } else if (getMenuSlot(ctx, 0).empty() &&
               canPlaceInMenuSlot(ctx, 0, moving) && moving.count == 1) {
      insertMenuRange(ctx, moving, 0, 1, /*reverse=*/false);
    } else if (slotNum >= 1 && slotNum < 28) {
      insertMenuRange(ctx, moving, 28, 37, /*reverse=*/false);
    } else if (slotNum >= 28 && slotNum < 37) {
      insertMenuRange(ctx, moving, 1, 28, /*reverse=*/false);
    } else {
      insertMenuRange(ctx, moving, 1, 37, /*reverse=*/false);
    }
    setMenuSlot(ctx, slotNum, moving);
    return;
  }
  if (ctx.stationKind == StationMenuKind::Crafter) {
    if (slotNum == 45)
      return;
    if (slotNum < 9)
      insertMenuRange(ctx, moving, 9, 45, /*reverse=*/true);
    else
      insertMenuRange(ctx, moving, 0, 9, /*reverse=*/false);
    setMenuSlot(ctx, slotNum, moving);
    return;
  }
  // ChestMenu.java:75-86, ShulkerBoxMenu.java:46-49, DispenserMenu.java:51-54,
  // HopperMenu.java:42-45: shift-clicking OUT searches player inventory in reverse.
  if (slotNum < ctx.externalCount)
    insertMenuRange(ctx, moving, ctx.externalCount, ctx.totalSlots,
                    /*reverse=*/true);
  else
    insertMenuRange(ctx, moving, 0, ctx.externalCount, /*reverse=*/false);
  setMenuSlot(ctx, slotNum, moving);
}

void Session::handleMenuSwapClick(MenuClickContext &ctx, int slotNum,
                                  int buttonNum) {
  if (slotNum < 0 || slotNum >= ctx.totalSlots) {
    return;
  }
  const int invIdx = (buttonNum >= 0 && buttonNum <= 8)
                         ? buttonNum
                         : (buttonNum == 40 ? 40 : -1);
  if (invIdx < 0)
    return;
  if ((ctx.isPlayerInv || ctx.isCraftingMenu) && slotNum == 0) {
    if (canTakeFromMenuSlot(ctx, 0))
      handleCraftingSwapOutput(ctx, invIdx);
    return;
  }
  if (ctx.isMerchantMenu && slotNum == 2) {
    if (canTakeFromMenuSlot(ctx, 2))
      handleMerchantSwapOutput(invIdx);
    return;
  }
  if (isTransientStationMenu(ctx.stationKind) &&
      slotNum == stationResultSlot(ctx.stationKind)) {
    if (canTakeFromMenuSlot(ctx, slotNum))
      handleStationResultSwap(ctx, invIdx);
    return;
  }
  if (ctx.stationKind == StationMenuKind::Crafter && slotNum == 45)
    return;
  // Avoid writing to the same backing slot if slotNum maps to invIdx.
  const int hotbarMenuSlot =
      ctx.isPlayerInv ? (invIdx == 40 ? 45 : 36 + invIdx)
                      : (invIdx <= 8 ? ctx.externalCount + 27 + invIdx : -1);
  if (hotbarMenuSlot == slotNum)
    return;

  // AbstractContainerMenu.java:478-514:
  ItemStack target = getMenuSlot(ctx, slotNum);
  ItemStack source = inventory_[static_cast<std::size_t>(invIdx)];
  if (source.empty() && target.empty())
    return;
  if (source.empty()) {
    if (canTakeFromMenuSlot(ctx, slotNum)) {
      inventory_[static_cast<std::size_t>(invIdx)] = std::move(target);
      setMenuSlot(ctx, slotNum, {});
    }
  } else if (target.empty()) {
    if (canPlaceInMenuSlot(ctx, slotNum, source)) {
      const int maxS = menuSlotMaxStack(ctx, slotNum, source);
      if (maxS <= 0)
        return;
      if (source.count > maxS) {
        ItemStack split = source;
        split.count = maxS;
        source.count -= maxS;
        inventory_[static_cast<std::size_t>(invIdx)] = std::move(source);
        setMenuSlot(ctx, slotNum, std::move(split));
      } else {
        inventory_[static_cast<std::size_t>(invIdx)] = {};
        setMenuSlot(ctx, slotNum, std::move(source));
      }
    }
  } else if (canTakeFromMenuSlot(ctx, slotNum) &&
             canPlaceInMenuSlot(ctx, slotNum, source)) {
    const int maxS = menuSlotMaxStack(ctx, slotNum, source);
    if (maxS <= 0)
      return;
    if (source.count > maxS) {
      ItemStack split = source;
      split.count = maxS;
      source.count -= maxS;
      inventory_[static_cast<std::size_t>(invIdx)] = std::move(source);
      setMenuSlot(ctx, slotNum, std::move(split));
      ItemStack rem = returnItemToInventory(std::move(target));
      if (!rem.empty())
        unreturnedOverflowItems_.push_back(std::move(rem));
    } else {
      inventory_[static_cast<std::size_t>(invIdx)] = std::move(target);
      setMenuSlot(ctx, slotNum, std::move(source));
    }
  }
}

void Session::handleMenuCloneClick(MenuClickContext &ctx, int slotNum) {
  if (!ctx.creativeMode || slotNum < 0 || slotNum >= ctx.totalSlots ||
      !carriedItem_.empty()) {
    return;
  }
  ItemStack s = getMenuSlot(ctx, slotNum);
  if (!s.empty()) {
    ItemStack cloned = s;
    cloned.count = cloned.maxStackSize();
    carriedItem_ = std::move(cloned);
  }
}

void Session::handleMenuThrowClick(MenuClickContext &ctx, int slotNum,
                                   int buttonNum) {
  if (slotNum < 0 || slotNum >= ctx.totalSlots || !carriedItem_.empty() ||
      !canTakeFromMenuSlot(ctx, slotNum)) {
    return;
  }
  ctx.throwButtonNum = buttonNum;
  if ((ctx.isPlayerInv || ctx.isCraftingMenu) && slotNum == 0) {
    handleCraftingThrowOutput(ctx);
    return;
  }
  if (ctx.isMerchantMenu && slotNum == 2) {
    handleMerchantThrowOutput();
    return;
  }
  if (isTransientStationMenu(ctx.stationKind) &&
      slotNum == stationResultSlot(ctx.stationKind)) {
    handleStationResultThrow(ctx);
    return;
  }
  ItemStack s = getMenuSlot(ctx, slotNum);
  if (!s.empty() && world_->isChunkLoaded(chunkCoord(position_.x),
                                          chunkCoord(position_.z))) {
    const int dropCount = (buttonNum == 1) ? s.count : 1;
    ItemStack drop = s;
    drop.count = dropCount;
    world_->spawnItemAt(position_ + Vec3{0, 1.3, 0}, std::move(drop));
    s.count -= dropCount;
    setMenuSlot(ctx, slotNum, s.count > 0 ? s : ItemStack{});
  }
}

void Session::handleMenuQuickCraftClick(MenuClickContext &ctx, int slotNum,
                                        int buttonNum) {
  auto resetQuickCraft = [&]() {
    *ctx.qcMode = -1;
    ctx.qcSlots->clear();
  };
  auto canDragToSlot = [&](int s) -> bool {
    if (s < 0 || s >= ctx.totalSlots)
      return false;
    if ((ctx.isPlayerInv || ctx.isCraftingMenu) && s == 0)
      return false;
    if (ctx.isMerchantMenu && s == 2)
      return false;
    if (isTransientStationMenu(ctx.stationKind) &&
        s == stationResultSlot(ctx.stationKind))
      return false;
    if (ctx.stationKind == StationMenuKind::Crafter && s == 45)
      return false;
    return true;
  };
  auto canItemQuickReplace = [&](int s, const ItemStack &stack) -> bool {
    const ItemStack cur = getMenuSlot(ctx, s);
    if (cur.empty())
      return true;
    return cur.isSameItemSameComponents(stack) &&
           cur.count <= stack.maxStackSize();
  };

  // 对齐 AbstractContainerMenu.java:343-406, 723-754：
  const int expectedStatus = (*ctx.qcMode == 1) ? 1 : 0;
  const int header = buttonNum & 3;
  if ((expectedStatus != 1 || header != 2) && expectedStatus != header) {
    resetQuickCraft();
    return;
  }
  if (carriedItem_.empty()) {
    resetQuickCraft();
    return;
  }
  if (header == 0) {
    const int type = (buttonNum >> 2) & 3;
    const bool validType =
        (type == 0 || type == 1 || (type == 2 && ctx.creativeMode));
    if (validType) {
      *ctx.qcEvent = type;
      *ctx.qcMode = 1;
      ctx.qcSlots->clear();
    } else {
      resetQuickCraft();
    }
  } else if (header == 1) {
    if (slotNum >= 0 && slotNum < ctx.totalSlots &&
        canItemQuickReplace(slotNum, carriedItem_) &&
        canPlaceInMenuSlot(ctx, slotNum, carriedItem_) &&
        (*ctx.qcEvent == 2 ||
         carriedItem_.count > static_cast<int>(ctx.qcSlots->size())) &&
        canDragToSlot(slotNum)) {
      if (std::find(ctx.qcSlots->begin(), ctx.qcSlots->end(), slotNum) ==
          ctx.qcSlots->end()) {
        ctx.qcSlots->push_back(slotNum);
      }
    }
  } else if (header == 2) {
    if (!ctx.qcSlots->empty()) {
      if (ctx.qcSlots->size() == 1) {
        const int singleSlot = (*ctx.qcSlots)[0];
        const int savedType = *ctx.qcEvent;
        resetQuickCraft();
        handleMenuPickupClick(ctx, singleSlot, savedType);
        return;
      }

      ItemStack source = carriedItem_;
      if (source.empty()) {
        resetQuickCraft();
        return;
      }

      int remaining = source.count;
      const int totalDragged = static_cast<int>(ctx.qcSlots->size());
      const int share =
          (*ctx.qcEvent == 0)
              ? (source.count / totalDragged)
              : ((*ctx.qcEvent == 1) ? 1 : source.maxStackSize());

      for (int s : *ctx.qcSlots) {
        if (s >= 0 && s < ctx.totalSlots &&
            canItemQuickReplace(s, carriedItem_) &&
            canPlaceInMenuSlot(ctx, s, carriedItem_) &&
            (*ctx.qcEvent == 2 || carriedItem_.count >= totalDragged) &&
            canDragToSlot(s)) {
          const ItemStack cur = getMenuSlot(ctx, s);
          const int carry = cur.empty() ? 0 : cur.count;
          const int maxSize = std::min(source.maxStackSize(),
                                       menuSlotMaxStack(ctx, s, source));
          const int newCount = std::min(share + carry, maxSize);
          remaining -= (newCount - carry);
          ItemStack placed = source;
          placed.count = newCount;
          setMenuSlot(ctx, s, std::move(placed));
        }
      }

      if (remaining > 0) {
        source.count = remaining;
        carriedItem_ = std::move(source);
      } else {
        carriedItem_ = {};
      }
    }
    resetQuickCraft();
  } else {
    resetQuickCraft();
  }
}

void Session::handleMenuPickupAllClick(MenuClickContext &ctx, int slotNum,
                                       int buttonNum) {
  if (carriedItem_.empty() || slotNum < 0 || slotNum >= ctx.totalSlots)
    return;
  // AbstractContainerMenu.java:545: only collect when clicked slot is empty or
  // cannot be picked up (!slot.hasItem() || !slot.mayPickup(player)).
  const ItemStack clicked = getMenuSlot(ctx, slotNum);
  if (!clicked.empty() && canTakeFromMenuSlot(ctx, slotNum))
    return;
  auto canTakeItemForPickAll = [&](int s) -> bool {
    if (ctx.isMerchantMenu)
      return false;
    if ((ctx.isPlayerInv || ctx.isCraftingMenu) && s == 0)
      return false;
    if (isTransientStationMenu(ctx.stationKind) &&
        s == stationResultSlot(ctx.stationKind))
      return false;
    if (ctx.stationKind == StationMenuKind::Crafter && s == 45)
      return false;
    return true;
  };
  const int start = (buttonNum == 0) ? 0 : (ctx.totalSlots - 1);
  const int step = (buttonNum == 0) ? 1 : -1;
  for (int pass = 0; pass < 2; ++pass) {
    for (int s = start;
         s >= 0 && s < ctx.totalSlots &&
         carriedItem_.count < carriedItem_.maxStackSize();
         s += step) {
      if (!canTakeFromMenuSlot(ctx, s) || !canTakeItemForPickAll(s))
        continue;
      ItemStack cur = getMenuSlot(ctx, s);
      if (cur.empty() || !cur.isSameItemSameComponents(carriedItem_))
        continue;
      if (pass == 0 && cur.count == cur.maxStackSize())
        continue;
      const int take = std::min(
          cur.count, carriedItem_.maxStackSize() - carriedItem_.count);
      carriedItem_.count += take;
      cur.count -= take;
      setMenuSlot(ctx, s, cur.count > 0 ? cur : ItemStack{});
    }
  }
}

void Session::containerClick(Reader &in) {
  const int cid = in.varInt();
  const int clientStateId = in.varInt();
  const int slotNum = in.i16();
  const int buttonNum = static_cast<int>(static_cast<std::int8_t>(in.u8()));
  const int input = in.varInt();
  const int changedCount = in.varInt();
  if (changedCount < 0 || changedCount > 128)
    throw ProtocolError("invalid container_click slot count");
  std::vector<std::pair<int, HashedStack>> changedSlots;
  changedSlots.reserve(static_cast<std::size_t>(changedCount));
  for (int i = 0; i < changedCount; ++i) {
    const int changedSlot = in.i16();
    changedSlots.emplace_back(changedSlot, readHashedStack(in));
  }
  const HashedStack clientCarried = readHashedStack(in);
  if (!in.empty())
    throw ProtocolError("trailing container_click data");

  const bool isPlayerInv = (cid == 0 && !openContainer_);
  if (!isPlayerInv && (!openContainer_ || cid != openContainer_->containerId))
    return;

  MenuClickContext ctx;
  ctx.isPlayerInv = isPlayerInv;
  ctx.stationKind =
      isPlayerInv ? StationMenuKind::None : openContainer_->stationKind;
  ctx.isEnchantmentMenu = !isPlayerInv && openContainer_->isEnchantmentMenu;
  ctx.isMerchantMenu = !isPlayerInv && openContainer_->isMerchantMenu;
  ctx.isCraftingMenu = !isPlayerInv && openContainer_->isCraftingMenu;
  ctx.isBeaconMenu = !isPlayerInv && openContainer_->isBeaconMenu;
  if (!isPlayerInv) {
    if (ctx.isMerchantMenu) {
      AbstractVillager *merchant = findOpenMerchant();
      if (!merchant || !merchant->isAlive() || !playerEntity_ ||
          merchant->getTradingPlayer().get() != playerEntity_.get() ||
          (merchant->position - playerEntity_->position).lengthSqr() > 64.0) {
        closeOpenContainer(true);
        return;
      }
      ctx.externalCount = 3;
    } else if (!world_->isLoaded(openContainer_->pos) ||
               !hasChunk(openContainer_->pos) ||
               !isWithinBlockInteractionRange(openContainer_->pos, 4.0)) {
      closeOpenContainer(true);
      return;
    } else if (ctx.isEnchantmentMenu) {
      if (!world_->getBlock(openContainer_->pos).is(Blocks::ENCHANTING_TABLE)) {
        closeOpenContainer(true);
        return;
      }
      ctx.externalCount = 2;
    } else if (ctx.isCraftingMenu) {
      if (!world_->getBlock(openContainer_->pos).is(Blocks::CRAFTING_TABLE)) {
        closeOpenContainer(true);
        return;
      }
      ctx.externalCount = 10;
    } else if (ctx.isBeaconMenu) {
      if (!world_->getBlock(openContainer_->pos).is(Blocks::BEACON)) {
        closeOpenContainer(true);
        return;
      }
      ctx.externalCount = 1;
    } else if (isTransientStationMenu(ctx.stationKind)) {
      const BlockState st = world_->getBlock(openContainer_->pos);
      const bool blockValid =
          (ctx.stationKind == StationMenuKind::Anvil && isAnvilBlock(st)) ||
          (ctx.stationKind == StationMenuKind::Grindstone &&
           st.is(Blocks::GRINDSTONE)) ||
          (ctx.stationKind == StationMenuKind::Stonecutter &&
           st.is(Blocks::STONECUTTER)) ||
          (ctx.stationKind == StationMenuKind::Smithing &&
           st.is(Blocks::SMITHING_TABLE)) ||
          (ctx.stationKind == StationMenuKind::Loom &&
           st.is(Blocks::LOOM)) ||
          (ctx.stationKind == StationMenuKind::Cartography &&
           st.is(Blocks::CARTOGRAPHY_TABLE));
      if (!blockValid) {
        closeOpenContainer(true);
        return;
      }
      ctx.externalCount = openContainer_->slotCount;
    } else {
      const BlockState state = world_->getBlock(openContainer_->pos);
      const BlockEntityType beType = blockEntityTypeForBlock(state);
      if (!isContainerBlockEntityType(beType) ||
          beType != openContainer_->type) {
        closeOpenContainer(true);
        return;
      }
      ctx.view = resolveContainerView(*world_, openContainer_->pos, false);
      if (!ctx.view.valid() || ctx.view.size() != openContainer_->slotCount ||
          !isWithinBlockInteractionRange(ctx.view.first->pos, 4.0) ||
          (ctx.view.second &&
           !isWithinBlockInteractionRange(ctx.view.second->pos, 4.0))) {
        closeOpenContainer(true);
        return;
      }
      ctx.externalCount = openContainer_->slotCount;
    }
  }

  ctx.totalSlots = isPlayerInv
                       ? 46
                       : (ctx.stationKind == StationMenuKind::Crafter
                              ? 46
                              : ctx.externalCount + 36);
  ctx.creativeMode =
      playerEntity_ ? playerEntity_->creative : (gameMode_ == 1);
  ctx.qcMode =
      isPlayerInv ? &invQuickCraftMode_ : &openContainer_->quickCraftMode;
  ctx.qcEvent =
      isPlayerInv ? &invQuickCraftEvent_ : &openContainer_->quickCraftEvent;
  ctx.qcSlots =
      isPlayerInv ? &invQuickCraftSlots_ : &openContainer_->quickCraftSlots;

  const int furnaceSlot2Before =
      (!isPlayerInv && openContainer_ && isFurnaceType(openContainer_->type))
          ? ([&]() {
              const ItemStack st = getMenuSlot(ctx, 2);
              return st.empty() ? 0 : st.count;
            }())
          : 0;
  const bool isBrewingStand =
      !isPlayerInv && openContainer_ && !ctx.isEnchantmentMenu &&
      !ctx.isMerchantMenu && !ctx.isCraftingMenu && !ctx.isBeaconMenu &&
      !isTransientStationMenu(ctx.stationKind) &&
      openContainer_->type == BlockEntityType::BrewingStand;
  std::array<ItemStack, 3> brewingBottlesBefore{};
  if (isBrewingStand) {
    for (int b = 0; b < 3; ++b)
      brewingBottlesBefore[static_cast<std::size_t>(b)] = getMenuSlot(ctx, b);
  }

  if (input != 5 && *ctx.qcMode != -1) {
    // AbstractContainerMenu.java:407-408: non-QUICK_CRAFT click resets active drag.
    *ctx.qcMode = -1;
    ctx.qcSlots->clear();
  } else {
    switch (input) {
    case 0: // PICKUP
      handleMenuPickupClick(ctx, slotNum, buttonNum);
      break;
    case 1: // QUICK_MOVE
      handleMenuQuickMoveClick(ctx, slotNum);
      break;
    case 2: // SWAP
      handleMenuSwapClick(ctx, slotNum, buttonNum);
      break;
    case 3: // CLONE
      handleMenuCloneClick(ctx, slotNum);
      break;
    case 4: // THROW
      handleMenuThrowClick(ctx, slotNum, buttonNum);
      break;
    case 5: // QUICK_CRAFT
      handleMenuQuickCraftClick(ctx, slotNum, buttonNum);
      break;
    case 6: // PICKUP_ALL
      handleMenuPickupAllClick(ctx, slotNum, buttonNum);
      break;
    default:
      break;
    }
  }

  awardFurnaceXpOnOutputTake(furnaceSlot2Before, ctx);
  // BrewingStandMenu.java:174-182: trigger BREWED_POTION when taking a potion
  // from bottle slots 0..2.
  if (isBrewingStand && progression_ && progression_->advancementRegistry()) {
    bool brewedTriggered = false;
    for (int b = 0; b < 3; ++b) {
      const ItemStack &before =
          brewingBottlesBefore[static_cast<std::size_t>(b)];
      const auto *beforePc = before.components
                                 ? before.components->get<ComponentId::PotionContents>()
                                 : nullptr;
      if (before.empty() || !beforePc || beforePc->potionId.empty()) {
        continue;
      }
      const ItemStack after = getMenuSlot(ctx, b);
      if (after.empty() || !before.isSameItemSameComponents(after) ||
          after.count < before.count) {
        TriggerContext trigCtx;
        trigCtx.potionId = beforePc->potionId;
        CriteriaTriggerEngine::onBrewedPotion(
            *progression_->advancementRegistry(), progression_->advancements(),
            trigCtx, world_ ? &world_->tagBundle() : nullptr);
        brewedTriggered = true;
      }
    }
    if (brewedTriggered) {
      for (const Bytes &frame : progression_->flushDirtyFrames(
               data_, world_ ? world_->rules.showAdvancementMessages : true)) {
        sendSyncedPacket(frame);
      }
    }
  }
  syncHeldEquipment();
  if (isPlayerInv) {
    updateCraftingOutput();
  } else {
    if (ctx.isEnchantmentMenu) {
      if (ctx.containerMutated)
        updateEnchantmentMenuSlots();
    } else if (ctx.isMerchantMenu) {
      if (ctx.containerMutated)
        updateMerchantSellItem();
    } else if (ctx.isCraftingMenu) {
      if (ctx.containerMutated)
        updateCraftingOutput();
    } else if (isTransientStationMenu(ctx.stationKind)) {
      if (ctx.containerMutated)
        updateOpenStationAfterMutation(ctx.slot0Mutated);
    } else if (ctx.containerMutated) {
      ctx.view.setChanged(*world_);
    }
  }

  const int expectedStateId = isPlayerInv ? invStateId_ : openContainer_->stateId;
  const bool hasClientHashes =
      !changedSlots.empty() || clientCarried.present;
  const bool sendFullResync =
      !hasClientHashes || clientStateId != expectedStateId ||
      !hashedStackMatches(data_.registry, clientCarried, carriedItem_) ||
      std::any_of(changedSlots.begin(), changedSlots.end(), [&](const auto &entry) {
        const auto &[slot, hashed] = entry;
        return slot < 0 || slot >= ctx.totalSlots ||
               !hashedStackMatches(data_.registry, hashed, getMenuSlot(ctx, slot));
      });

  if (isPlayerInv) {
    if (sendFullResync) {
      invStateId_ = (invStateId_ + 1) & 0x7FFF;
      if (phase_ == Phase::Play) {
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
    }
  } else {
    if (sendFullResync) {
      ++openContainer_->stateId;
      sendContainerContent();
    }
    if (isFurnaceType(openContainer_->type))
      sendFurnaceMenuData(false);
    else if (openContainer_->type == BlockEntityType::Crafter)
      sendCrafterMenuData(false);
  }
}

} // namespace tuff::net
