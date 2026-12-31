#include "tuff/world/entity/entity_section_manager.hpp"
#include "network/container_menu/menu_internal.hpp"
#include "tuff/world/entity/local_player_menu.hpp"
#include "tuff/world/entity/mob/equine.hpp"
#include "tuff/world/entity/mob/villager.hpp"
#include "tuff/world/entity/vehicles.hpp"
#include "tuff/world/entity/npc/merchant_offers.hpp"
#include <sstream>

namespace tuff::net {

bool MenuController::hasChunk(Pos p) const {
  return client_ ? client_->hasChunk(p) : world_->isLoaded(p);
}
bool MenuController::isWithinBlockInteractionRange(Pos p, double buffer) const {
  if (client_)
    return client_->isWithinBlockInteractionRange(p, buffer);
  return playerEntity_ && inBlockRange(playerEntity_->eyePosition(), p,
                                      playerEntity_->blockInteractionRange() + buffer);
}
ServerPlayerGameMode MenuController::actions() {
  if (client_)
    return client_->actions();
  return ServerPlayerGameMode(*world_, playerEntity_.get(), selectedSlot_);
}
void MenuController::send(std::string_view name, Writer &&out) {
  if (client_)
    client_->send(name, std::move(out));
}
void MenuController::stack(Writer &out, const ItemStack &item) const {
  if (client_)
    client_->stack(out, item);
}
void MenuController::writeExactComponents(Writer &out, const ItemStack &item) const {
  if (client_)
    client_->writeExactComponents(out, item);
}
void MenuController::sendExperience() {
  if (client_)
    client_->sendExperience();
}
void MenuController::sendSyncedPacket(const Bytes &bytes) {
  if (client_)
    client_->sendSyncedPacket(bytes);
}
void MenuController::setSlot(int i, ItemStack item) {
  if (client_)
    return client_->setSlot(i, std::move(item));
  inventory_.at(i) = std::move(item);
  playerEntity_->setInventoryItem(i, inventory_[i]);
}

namespace {
std::string display(const ItemStack &item) {
  return item.empty() ? "-" : std::string(item.id()) + "*" + std::to_string(item.count);
}

class LocalMenus final : public LocalPlayerMenu, private MenuController {
public:
  LocalMenus(World &world, ServerPlayer &player)
      : MenuController(world, nullptr, player.position) {
    // The player owns this adapter. Borrowing through an empty control block
    // avoids a reference cycle and leaves enable_shared_from_this untouched.
    playerEntity_ = std::shared_ptr<ServerPlayer>(std::shared_ptr<ServerPlayer>{}, &player);
    phase_ = Phase::Play;
    pull();
  }

  void tick() override {
    if (openContainer_)
      validate();
  }
  void close() override {
    pull();
    closeCurrentContainer(false);
  }
  void openBlock(Pos pos) override {
    close();
    const auto state = world_->getBlock(pos);
    if (state.is(Blocks::ENDER_CHEST))
      openEnderChestScreen(pos);
    else if (state.is(Blocks::LECTERN))
      openLecternScreen(pos);
    else
      openContainerScreen(pos, state);
  }
  void openTrade(AbstractVillager &merchant) override {
    close();
    openMerchantScreen(merchant);
  }
  bool openVehicle(Entity &vehicle) override {
    pull();
    auto e = world_->entitySectionManager().findById(vehicle.id);
    return e.get() == &vehicle && openVehicleInventory(e);
  }

  // Snapshot only real player-owned inputs. Outputs are previews and storage
  // slots (including the ender chest) already have their own persistence.
  std::vector<ItemStack> pending() const override {
    auto out = unreturnedOverflowItems_;
    auto add = [&](const ItemStack &item) {
      if (!item.empty())
        out.push_back(item);
    };
    add(carriedItem_);
    for (const auto &item : craftingGrid_)
      add(item);
    if (!openContainer_)
      return out;
    const auto &m = *openContainer_;
    if (m.isMerchantMenu) {
      add(m.merchantSlots[0]);
      add(m.merchantSlots[1]);
    } else if (m.isCraftingMenu) {
      for (int i = 1; i < 10; ++i)
        add(m.craftingSlots[i]);
    } else if (m.isEnchantmentMenu) {
      for (const auto &item : m.transientSlots)
        add(item);
    } else if (m.isBeaconMenu) {
      add(m.stationSlots[0]);
    } else if (isTransientStationMenu(m.stationKind)) {
      for (int i = 0; i < stationResultSlot(m.stationKind); ++i)
        add(m.stationSlots[i]);
    }
    return out;
  }

  bool click(int slot, int button, int type) override {
    if (!validate() || (slot != -999 && (slot < 0 || slot >= activeMenuSlotCount())))
      return false;
    if (type == 1 && (slot < 0 || itemAt(slot).empty()))
      return false;
    const auto before = type == 1 ? itemAt(slot) : ItemStack{};
    const auto inventory = type == 1 ? inventory_ : std::array<ItemStack, 41>{};
    MenuClick click;
    click.cid = openContainer_ ? openContainer_->containerId : 0;
    click.slotNum = slot;
    click.buttonNum = button;
    click.input = type;
    applyClick(click);
    return type != 1 || inventory != inventory_ || itemAt(slot) != before;
  }
  bool select(int offer) override {
    if (!validate() || !openContainer_ || !openContainer_->isMerchantMenu)
      return false;
    const auto &offers = findOpenMerchant()->getOffers(*world_).offers;
    if (offer < 0 || static_cast<size_t>(offer) >= offers.size() || offers[offer].isOutOfStock())
      return false;
    selectTrade(offer);
    return openContainer_ && openContainer_->merchantSelectionHint == offer;
  }
  bool button(int id) override {
    if (!validate() || !openContainer_)
      return false;
    const auto &m = *openContainer_;
    bool allowed = false;
    if (m.isLecternMenu)
      allowed = (id >= 1 && id <= 3) || id >= 100;
    else if (m.isEnchantmentMenu)
      allowed = id >= 0 && id < 3 && m.enchantCosts[id] > 0;
    else if (m.stationKind == StationMenuKind::Stonecutter)
      allowed = id >= 0 && static_cast<size_t>(id) < m.stonecutterVisibleRecipes.size();
    else if (m.stationKind == StationMenuKind::Loom)
      allowed = id >= 0 && static_cast<size_t>(id) < m.loomSelectablePatterns.size();
    if (!allowed)
      return false;
    const int seed = playerEntity_->enchantmentSeed;
    const bool enchant = m.isEnchantmentMenu;
    pressButton(m.containerId, id);
    return !enchant || playerEntity_->enchantmentSeed != seed;
  }
  bool rename(const std::string &name) override {
    if (!validate() || !openContainer_ || openContainer_->stationKind != StationMenuKind::Anvil)
      return false;
    renameAnvil(name);
    return openContainer_ && openContainer_->anvilItemName.value_or("") == name;
  }
  bool crafter(int slot, bool enabled) override {
    if (!validate() || !openContainer_ || openContainer_->stationKind != StationMenuKind::Crafter ||
        slot < 0 || slot >= 9)
      return false;
    const auto crafter = crafterEntityAt(*world_, openContainer_->pos);
    if (!crafter || !crafter->getItem(slot).empty())
      return false;
    setCrafterSlot(slot, openContainer_->containerId, enabled);
    return crafter->isSlotDisabled(slot) != enabled;
  }
  bool beacon(int primary, int secondary) override {
    if (!validate() || !openContainer_ || !openContainer_->isBeaconMenu ||
        openContainer_->stationSlots[0].empty())
      return false;
    configureBeacon(primary, secondary < 0 ? std::nullopt : std::optional<int>(secondary));
    return openContainer_ && openContainer_->stationSlots[0].empty();
  }
  std::string describe() override {
    validate();
    std::ostringstream out;
    if (!openContainer_)
      out << "inventory";
    else if (openContainer_->isMerchantMenu)
      out << "merchant";
    else if (openContainer_->isVehicleInventoryMenu)
      out << "vehicle";
    else
      out << world_->getBlock(openContainer_->pos).nameView();
    out << " slots=" << activeMenuSlotCount() << " cursor=" << display(carriedItem_);
    for (int i = 0; i < activeMenuSlotCount(); ++i) {
      auto item = itemAt(i);
      if (!item.empty())
        out << " [" << i << "]=" << display(item);
    }
    if (!openContainer_)
      return out.str();
    const auto &m = *openContainer_;
    if (auto *merchant = findOpenMerchant()) {
      int index = 0;
      for (const auto &o : merchant->getOffers(*world_).offers) {
        out << " offer[" << index++ << "]=" << display(o.getCostA());
        if (!o.costB.empty())
          out << "+" << display(o.costB);
        out << "->" << display(o.result) << " uses=" << o.uses << "/" << o.maxUses;
      }
    } else if (m.isEnchantmentMenu) {
      for (int i = 0; i < 3; ++i)
        out << " enchant[" << i << "]=" << m.enchantCosts[i] << "/" << m.enchantClues[i]
            << "/" << m.enchantLevelClues[i];
    } else if (m.stationKind == StationMenuKind::Anvil) {
      out << " cost=" << m.anvilCost;
    } else if (m.isLecternMenu) {
      out << " page=" << m.lastLecternPage;
    } else if (m.lastFurnaceCookTotal >= 0) {
      out << " burn=" << m.lastFurnaceLitTime << "/" << m.lastFurnaceLitTotal
          << " cook=" << m.lastFurnaceCookTime << "/" << m.lastFurnaceCookTotal;
    } else if (m.lastBrewTime >= 0) {
      out << " brew=" << m.lastBrewTime << " fuel=" << m.lastFuel;
    } else if (m.isBeaconMenu) {
      out << " level=" << m.lastBeaconData[0] << " primary=" << m.lastBeaconData[1]
          << " secondary=" << m.lastBeaconData[2];
    } else if (m.stationKind == StationMenuKind::Crafter) {
      if (auto c = crafterEntityAt(*world_, m.pos))
        for (int i = 0; i < 9; ++i)
          if (c->isSlotDisabled(i))
            out << " disabled=" << i;
    }
    int index = 0;
    for (auto *r : m.stonecutterVisibleRecipes)
      out << " button[" << index++ << "]=" << display(r->result);
    for (const auto &pattern : m.loomSelectablePatterns)
      out << " button[" << index++ << "]=" << pattern;
    return out.str();
  }

private:
  void pull() {
    selectedSlot_ = playerEntity_->selectedSlot;
    inventory_ = playerEntity_->inventory;
    position_ = playerEntity_->position;
    gameMode_ = playerEntity_->creative ? 1 : 0;
  }
  bool validate() {
    pull();
    if (!openContainer_) {
      updateCraftingOutput();
      return true;
    }
    if (openContainer_->isVehicleInventoryMenu)
      syncVehicleInventoryContainer();
    else
      syncAnyOpenContainer();
    // A stale click must not land on the inventory underneath a closed menu.
    return openContainer_.has_value();
  }
  ItemStack itemAt(int slot) const {
    if (!openContainer_ || (!openContainer_->isEnderChestMenu &&
                            !openContainer_->isVehicleInventoryMenu &&
                            !openContainer_->isLecternMenu))
      return activeMenuSlotItem(slot);
    const auto &m = *openContainer_;
    if (slot >= m.slotCount)
      return inventory_.at((slot - m.slotCount + 9) % 36);
    if (m.isEnderChestMenu)
      return playerEntity_->enderChestInventory().at(slot);
    if (m.isLecternMenu) {
      if (auto lectern = lecternEntityAt(*world_, m.pos))
        return lectern->book;
      return {};
    }
    auto *vehicle = findOpenVehicle();
    if (auto *container = dynamic_cast<ContainerEntity *>(vehicle))
      return container->getContainerItem(slot);
    if (auto *horse = dynamic_cast<AbstractHorse *>(vehicle)) {
      if (slot < 2)
        return horse->getItemBySlot(slot ? EquipmentSlot::Body : EquipmentSlot::Saddle);
      if (auto *chested = dynamic_cast<AbstractChestedHorse *>(horse))
        return chested->chestInventory().at(slot - 2);
    }
    return {};
  }
};
} // namespace

std::unique_ptr<LocalPlayerMenu> createLocalMenu(World &world, ServerPlayer &player) {
  return std::make_unique<LocalMenus>(world, player);
}
} // namespace tuff::net
