#include "network/container_menu/menu_internal.hpp"
#include "tuff/world/item/bundle.hpp"
#include "tuff/world/item/item_wire_codec.hpp"

#include <algorithm>
#include <array>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace tuff::net {
namespace {

constexpr int kMenuTypeGeneric9x3 = 2;
constexpr int kMenuTypeLectern = 17;
constexpr std::size_t kMaxSignLineCodeUnits = 384;

std::size_t countUtf16CodeUnits(std::string_view utf8) {
  std::size_t count = 0;
  std::size_t i = 0;
  while (i < utf8.size()) {
    const unsigned char c = static_cast<unsigned char>(utf8[i]);
    if (c < 0x80u) {
      ++count;
      ++i;
    } else if ((c & 0xE0u) == 0xC0u) {
      ++count;
      i += (i + 1 < utf8.size()) ? 2 : 1;
    } else if ((c & 0xF0u) == 0xE0u) {
      ++count;
      i += (i + 2 < utf8.size()) ? 3 : (utf8.size() - i);
    } else {
      count += 2;
      i += (i + 3 < utf8.size()) ? 4 : (utf8.size() - i);
    }
  }
  return count;
}

// 对应 26.1 `ChatFormatting.stripFormatting`：移除 `§` 后紧跟单个格式符（大小写不敏感）。
std::string stripMinecraftFormatting(std::string_view input) {
  std::string out;
  out.reserve(input.size());
  std::size_t i = 0;
  while (i < input.size()) {
    // UTF-8 of U+00A7 ('§') is 0xC2 0xA7.
    if (static_cast<unsigned char>(input[i]) == 0xC2u &&
        i + 1 < input.size() &&
        static_cast<unsigned char>(input[i + 1]) == 0xA7u) {
      i += 2;
      if (i < input.size()) {
        const unsigned char next = static_cast<unsigned char>(input[i]);
        if (next < 0x80u) {
          ++i;
        } else if ((next & 0xE0u) == 0xC0u && i + 1 < input.size()) {
          i += 2;
        } else if ((next & 0xF0u) == 0xE0u && i + 2 < input.size()) {
          i += 3;
        } else if ((next & 0xF8u) == 0xF0u && i + 3 < input.size()) {
          i += 4;
        } else {
          ++i;
        }
      }
      continue;
    }
    const unsigned char ch = static_cast<unsigned char>(input[i]);
    if (ch < 0x20u || ch == 0x7Fu) {
      ++i;
      continue;
    }
    out.push_back(input[i]);
    ++i;
  }
  return out;
}

ItemStack &enderSlotRef(Session *self, ServerPlayer *player,
                        std::array<ItemStack, 27> &fallback, int idx) {
  (void)self;
  if (player)
    return player->enderChest[static_cast<std::size_t>(idx)];
  return fallback[static_cast<std::size_t>(idx)];
}

const ItemStack &enderSlotConstRef(const ServerPlayer *player,
                                   const std::array<ItemStack, 27> &fallback,
                                   int idx) {
  if (player)
    return player->enderChest[static_cast<std::size_t>(idx)];
  return fallback[static_cast<std::size_t>(idx)];
}

} // namespace

void Session::openEnderChestScreen(Pos pos) {
  if (phase_ != Phase::Play || !world_ || !world_->isLoaded(pos))
    return;
  const BlockState state = world_->getBlock(pos);
  if (!state.is(Blocks::ENDER_CHEST))
    return;
  const Pos abovePos = pos.relative(Direction::Up);
  const BlockState aboveState = world_->getBlock(abovePos);
  if (isRedstoneConductor(aboveState))
    return;
  if (!enderChestEntityAt(*world_, pos))
    return;

  closeAnyOpenContainer(false);
  const int cid = nextContainerId_;
  nextContainerId_ = (nextContainerId_ % 100) + 1;

  OpenContainer opened;
  opened.containerId = cid;
  opened.menuTypeId = kMenuTypeGeneric9x3;
  opened.pos = pos;
  opened.type = BlockEntityType::EnderChest;
  opened.slotCount = 27;
  opened.stateId = 1;
  opened.isEnderChestMenu = true;
  openContainer_ = std::move(opened);

  if (!playerEntity_ || !playerEntity_->isSpectator())
    enderChestUpdateOpenCount(*world_, pos, state, +1);

  Writer openOut;
  openOut.varInt(cid);
  openOut.varInt(kMenuTypeGeneric9x3);
  nbtText(openOut, "Ender Chest");
  send("open_screen", std::move(openOut));
  sendEnderOrLecternContent();
}

void Session::openLecternScreen(Pos pos) {
  if (phase_ != Phase::Play || !world_ || !world_->isLoaded(pos))
    return;
  const BlockState state = world_->getBlock(pos);
  if (!state.is(Blocks::LECTERN))
    return;
  if (!state.hasProperty("has_book") || state.getView("has_book", "false") != "true")
    return;
  auto lectern = lecternEntityAt(*world_, pos);
  if (!lectern || !lectern->hasBook())
    return;

  closeAnyOpenContainer(false);
  const int cid = nextContainerId_;
  nextContainerId_ = (nextContainerId_ % 100) + 1;

  OpenContainer opened;
  opened.containerId = cid;
  opened.menuTypeId = kMenuTypeLectern;
  opened.pos = pos;
  opened.type = BlockEntityType::Lectern;
  opened.slotCount = 1;
  opened.stateId = 1;
  opened.isLecternMenu = true;
  opened.lastLecternPage = lectern->page;
  openContainer_ = std::move(opened);

  Writer openOut;
  openOut.varInt(cid);
  openOut.varInt(kMenuTypeLectern);
  nbtText(openOut, "Lectern");
  send("open_screen", std::move(openOut));
  sendEnderOrLecternContent();
  sendLecternMenuData(true);
}

void Session::closeAnyOpenContainer(bool sendPacket) {
  if (!openContainer_)
    return;
  if (openContainer_->isEnderChestMenu || openContainer_->isLecternMenu) {
    closeEnderOrLecternContainer(sendPacket);
  } else {
    closeOpenContainer(sendPacket);
  }
}

void Session::syncAnyOpenContainer() {
  if (!openContainer_)
    return;
  if (openContainer_->isEnderChestMenu || openContainer_->isLecternMenu) {
    syncEnderOrLecternContainer();
  } else {
    syncOpenContainer();
  }
}

void Session::closeEnderOrLecternContainer(bool sendPacket) {
  if (!openContainer_ ||
      (!openContainer_->isEnderChestMenu && !openContainer_->isLecternMenu)) {
    return;
  }
  const int cid = openContainer_->containerId;
  const Pos pos = openContainer_->pos;
  const bool wasEnderChest = openContainer_->isEnderChestMenu;

  if (wasEnderChest && world_ && world_->isLoaded(pos) &&
      (!playerEntity_ || !playerEntity_->isSpectator())) {
    const BlockState state = world_->getBlock(pos);
    if (state.is(Blocks::ENDER_CHEST))
      enderChestUpdateOpenCount(*world_, pos, state, -1);
  }

  openContainer_.reset();
  bundleSelectedItems_.clear();

  if (!carriedItem_.empty()) {
    if (!playerEntity_ || (!playerEntity_->isAlive() && !world_->rules.keepInventory)) {
      if (!EnchantmentHelper::shouldVanishOnDeath(carriedItem_) && world_ &&
          world_->isChunkLoaded(chunkCoord(position_.x), chunkCoord(position_.z))) {
        if (playerEntity_)
          playerEntity_->drop(*world_, carriedItem_, true, false);
        else
          world_->spawnItemAt(position_ + Vec3{0, 1.3, 0}, carriedItem_);
      }
      carriedItem_ = {};
    } else {
      returnItemToInventory(std::move(carriedItem_));
      carriedItem_ = {};
      if (playerEntity_)
        playerEntity_->syncInventoryFromSession(inventory_, selectedSlot_);
    }
  }

  if (sendPacket && phase_ == Phase::Play) {
    Writer out;
    out.varInt(cid);
    send("container_close", std::move(out));
    sendPlayerInventoryContent();
  }
}

void Session::sendEnderOrLecternContent() {
  if (!openContainer_ || phase_ != Phase::Play || !world_)
    return;
  if (openContainer_->isEnderChestMenu) {
    Writer out;
    out.varInt(openContainer_->containerId);
    out.varInt(openContainer_->stateId);
    out.varInt(27 + 36);
    for (int i = 0; i < 27; ++i) {
      stack(out, enderSlotConstRef(playerEntity_.get(), enderChestFallback_, i));
    }
    for (int i = 9; i <= 35; ++i)
      stack(out, inventory_[static_cast<std::size_t>(i)]);
    for (int i = 0; i <= 8; ++i)
      stack(out, inventory_[static_cast<std::size_t>(i)]);
    stack(out, carriedItem_);
    send("container_set_content", std::move(out));
    return;
  }
  if (openContainer_->isLecternMenu) {
    auto lectern = lecternEntityAt(*world_, openContainer_->pos);
    if (!lectern || !lectern->hasBook()) {
      closeEnderOrLecternContainer(true);
      return;
    }
    Writer out;
    out.varInt(openContainer_->containerId);
    out.varInt(openContainer_->stateId);
    out.varInt(1);
    stack(out, lectern->book);
    stack(out, carriedItem_);
    send("container_set_content", std::move(out));
  }
}

void Session::sendLecternMenuData(bool force) {
  if (!openContainer_ || !openContainer_->isLecternMenu ||
      phase_ != Phase::Play || !world_) {
    return;
  }
  auto lectern = lecternEntityAt(*world_, openContainer_->pos);
  if (!lectern)
    return;
  if (force || lectern->page != openContainer_->lastLecternPage) {
    openContainer_->lastLecternPage = lectern->page;
    Writer out;
    out.varInt(openContainer_->containerId);
    out.i16(0);
    out.i16(static_cast<std::int16_t>(lectern->page));
    send("container_set_data", std::move(out));
  }
}

void Session::syncEnderOrLecternContainer() {
  if (!openContainer_ || phase_ != Phase::Play || !world_)
    return;
  if (!world_->isLoaded(openContainer_->pos) || !hasChunk(openContainer_->pos) ||
      !isWithinBlockInteractionRange(openContainer_->pos, 4.0)) {
    closeEnderOrLecternContainer(true);
    return;
  }
  const BlockState state = world_->getBlock(openContainer_->pos);
  if (openContainer_->isEnderChestMenu) {
    if (!state.is(Blocks::ENDER_CHEST) ||
        !enderChestEntityAt(*world_, openContainer_->pos)) {
      closeEnderOrLecternContainer(true);
    }
    return;
  }
  if (openContainer_->isLecternMenu) {
    auto lectern = lecternEntityAt(*world_, openContainer_->pos);
    if (!state.is(Blocks::LECTERN) ||
        state.getView("has_book", "false") != "true" || !lectern ||
        !lectern->hasBook()) {
      closeEnderOrLecternContainer(true);
      return;
    }
    sendLecternMenuData(false);
  }
}

void Session::handleLecternButtonClick(int buttonId) {
  if (!openContainer_ || !openContainer_->isLecternMenu ||
      phase_ != Phase::Play || !world_) {
    return;
  }
  const Pos pos = openContainer_->pos;
  if (!world_->isLoaded(pos) || !hasChunk(pos) ||
      !isWithinBlockInteractionRange(pos, 4.0)) {
    closeEnderOrLecternContainer(true);
    return;
  }
  const BlockState state = world_->getBlock(pos);
  auto lectern = lecternEntityAt(*world_, pos);
  if (!state.is(Blocks::LECTERN) || !lectern || !lectern->hasBook()) {
    closeEnderOrLecternContainer(true);
    return;
  }
  if (buttonId >= 100) {
    const int pageToSet = buttonId - 100;
    lectern->setPage(*world_, pos, pageToSet);
    sendLecternMenuData(true);
    return;
  }
  switch (buttonId) {
  case 1:
    lectern->setPage(*world_, pos, lectern->page - 1);
    sendLecternMenuData(true);
    return;
  case 2:
    lectern->setPage(*world_, pos, lectern->page + 1);
    sendLecternMenuData(true);
    return;
  case 3: {
    const bool mayBuild =
        playerEntity_ ? playerEntity_->mayBuild : (gameMode_ == 0 || gameMode_ == 1);
    if (!mayBuild)
      return;
    ItemStack book = std::move(lectern->book);
    lectern->book = {};
    lectern->page = 0;
    lecternResetBookState(*world_, pos, state, playerEntity_.get(), false);
    storageSetChanged(*world_, pos, BlockEntityType::Lectern);
    if (!book.empty()) {
      returnItemToInventory(std::move(book));
      if (playerEntity_)
        playerEntity_->syncInventoryFromSession(inventory_, selectedSlot_);
    }
    closeEnderOrLecternContainer(true);
    return;
  }
  default:
    return;
  }
}

void Session::handleEnderOrLecternContainerClose(Reader &in) {
  const int cid = in.varInt();
  if (!in.empty())
    throw ProtocolError("invalid container close");
  if (openContainer_ && cid == openContainer_->containerId)
    closeEnderOrLecternContainer(false);
}

void Session::handleEnderOrLecternContainerClick(Reader &in) {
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

  if (!openContainer_ || cid != openContainer_->containerId ||
      (!openContainer_->isEnderChestMenu && !openContainer_->isLecternMenu)) {
    return;
  }
  if (!world_ || !world_->isLoaded(openContainer_->pos) ||
      !hasChunk(openContainer_->pos) ||
      !isWithinBlockInteractionRange(openContainer_->pos, 4.0)) {
    closeEnderOrLecternContainer(true);
    return;
  }

  const BlockState state = world_->getBlock(openContainer_->pos);
  if (openContainer_->isLecternMenu) {
    auto lectern = lecternEntityAt(*world_, openContainer_->pos);
    if (!state.is(Blocks::LECTERN) || !lectern || !lectern->hasBook()) {
      closeEnderOrLecternContainer(true);
      return;
    }
    const bool hasClientHashes =
        !changedSlots.empty() || clientCarried.present;
    bool hashMismatch = (clientStateId != openContainer_->stateId);
    for (const auto &[changedSlotIdx, hashed] : changedSlots) {
      if (changedSlotIdx != 0 ||
          !hashedStackMatches(data_.registry, hashed, lectern->book)) {
        hashMismatch = true;
        break;
      }
    }
    if (!hashMismatch &&
        !hashedStackMatches(data_.registry, clientCarried, carriedItem_)) {
      hashMismatch = true;
    }
    if (!hasClientHashes || hashMismatch) {
      ++openContainer_->stateId;
      sendEnderOrLecternContent();
    }
    return;
  }

  // EnderChestMenu (27 external + 36 player slots)
  if (!state.is(Blocks::ENDER_CHEST) ||
      !enderChestEntityAt(*world_, openContainer_->pos)) {
    closeEnderOrLecternContainer(true);
    return;
  }

  constexpr int kExternalCount = 27;
  constexpr int kTotalSlots = 63;
  const bool creativeMode =
      playerEntity_ ? playerEntity_->creative : (gameMode_ == 1);

  auto getSlot = [&](int menuSlot) -> ItemStack {
    if (menuSlot >= 0 && menuSlot < kExternalCount) {
      return enderSlotConstRef(playerEntity_.get(), enderChestFallback_,
                               menuSlot);
    }
    if (menuSlot >= kExternalCount && menuSlot < kExternalCount + 27)
      return inventory_[static_cast<std::size_t>(9 + (menuSlot - kExternalCount))];
    if (menuSlot >= kExternalCount + 27 && menuSlot < kTotalSlots)
      return inventory_[static_cast<std::size_t>(menuSlot - (kExternalCount + 27))];
    return {};
  };
  auto setSlotVal = [&](int menuSlot, const ItemStack &val) {
    if (menuSlot >= 0 && menuSlot < kExternalCount) {
      enderSlotRef(this, playerEntity_.get(), enderChestFallback_, menuSlot) = val;
    } else if (menuSlot >= kExternalCount && menuSlot < kExternalCount + 27) {
      inventory_[static_cast<std::size_t>(9 + (menuSlot - kExternalCount))] = val;
    } else if (menuSlot >= kExternalCount + 27 && menuSlot < kTotalSlots) {
      inventory_[static_cast<std::size_t>(menuSlot - (kExternalCount + 27))] = val;
    }
  };
  auto insertRange = [&](ItemStack &moving, int startSlot, int endExclusive,
                         bool reverse) {
    auto mergeSlot = [&](int s) {
      ItemStack cur = getSlot(s);
      const int maxS = cur.maxStackSize();
      if (!cur.empty() && cur.isSameItemSameComponents(moving) &&
          cur.count < maxS) {
        const int add = std::min(moving.count, maxS - cur.count);
        if (add > 0) {
          cur.count += add;
          moving.count -= add;
          if (moving.count <= 0)
            moving = {};
          setSlotVal(s, cur);
        }
      }
    };
    auto fillSlot = [&](int s) {
      if (getSlot(s).empty()) {
        const int maxS = moving.maxStackSize();
        if (moving.count <= maxS) {
          setSlotVal(s, moving);
          moving = {};
        } else {
          ItemStack part = moving;
          part.count = maxS;
          moving.count -= maxS;
          setSlotVal(s, std::move(part));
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
  };

  auto doPickup = [&](int pickupSlot, int pickupButton) {
    if (pickupSlot == -999 && !carriedItem_.empty() &&
        world_->isChunkLoaded(chunkCoord(position_.x), chunkCoord(position_.z))) {
      const int dropCount = (pickupButton == 0) ? carriedItem_.count : 1;
      ItemStack drop = carriedItem_;
      drop.count = dropCount;
      world_->spawnItemAt(position_ + Vec3{0, 1.3, 0}, std::move(drop));
      carriedItem_.count -= dropCount;
      if (carriedItem_.count <= 0)
        carriedItem_ = {};
      return;
    }
    if (pickupSlot < 0 || pickupSlot >= kTotalSlots)
      return;
    ItemStack slotStack = getSlot(pickupSlot);
    if ((pickupButton == 0 || pickupButton == 1) &&
        (isBundleItem(carriedItem_) || isBundleItem(slotStack))) {
      const auto selIt = bundleSelectedItems_.find(pickupSlot);
      const int selectedIdx =
          (selIt != bundleSelectedItems_.end()) ? selIt->second : -1;
      if (bundleHandleSlotClick(carriedItem_, slotStack, pickupButton == 1,
                                selectedIdx)) {
        setSlotVal(pickupSlot, slotStack);
        if (pickupButton == 1)
          bundleSelectedItems_.erase(pickupSlot);
        return;
      }
    }
    if (pickupButton == 0) {
      if (carriedItem_.empty()) {
        if (!slotStack.empty()) {
          carriedItem_ = slotStack;
          setSlotVal(pickupSlot, {});
        }
      } else if (slotStack.empty()) {
        const int maxS = carriedItem_.maxStackSize();
        if (carriedItem_.count <= maxS) {
          setSlotVal(pickupSlot, carriedItem_);
          carriedItem_ = {};
        } else {
          ItemStack part = carriedItem_;
          part.count = maxS;
          carriedItem_.count -= maxS;
          setSlotVal(pickupSlot, std::move(part));
        }
      } else if (slotStack.isSameItemSameComponents(carriedItem_) &&
                 slotStack.count < slotStack.maxStackSize()) {
        const int add = std::min(carriedItem_.count,
                                 slotStack.maxStackSize() - slotStack.count);
        slotStack.count += add;
        carriedItem_.count -= add;
        if (carriedItem_.count <= 0)
          carriedItem_ = {};
        setSlotVal(pickupSlot, slotStack);
      } else if (carriedItem_.count <= carriedItem_.maxStackSize()) {
        setSlotVal(pickupSlot, carriedItem_);
        carriedItem_ = slotStack;
      }
    } else if (pickupButton == 1) {
      if (carriedItem_.empty() && !slotStack.empty()) {
        const int take = (slotStack.count + 1) / 2;
        ItemStack split = slotStack;
        split.count = take;
        carriedItem_ = std::move(split);
        slotStack.count -= take;
        setSlotVal(pickupSlot, slotStack.count > 0 ? slotStack : ItemStack{});
      } else if (!carriedItem_.empty()) {
        if (slotStack.empty()) {
          ItemStack single = carriedItem_;
          single.count = 1;
          setSlotVal(pickupSlot, std::move(single));
          if (--carriedItem_.count <= 0)
            carriedItem_ = {};
        } else if (slotStack.isSameItemSameComponents(carriedItem_) &&
                   slotStack.count < slotStack.maxStackSize()) {
          slotStack.count += 1;
          setSlotVal(pickupSlot, slotStack);
          if (--carriedItem_.count <= 0)
            carriedItem_ = {};
        } else if (carriedItem_.count <= carriedItem_.maxStackSize()) {
          setSlotVal(pickupSlot, carriedItem_);
          carriedItem_ = slotStack;
        }
      }
    }
  };

  if (input != 5 && openContainer_->quickCraftMode != -1) {
    openContainer_->quickCraftMode = -1;
    openContainer_->quickCraftSlots.clear();
  } else {
  switch (input) {
  case 0: { // PICKUP
    doPickup(slotNum, buttonNum);
    break;
  }
  case 1: { // QUICK_MOVE
    if (slotNum < 0 || slotNum >= kTotalSlots)
      break;
    ItemStack moving = getSlot(slotNum);
    if (moving.empty())
      break;
    if (slotNum < kExternalCount)
      insertRange(moving, kExternalCount, kTotalSlots, true);
    else
      insertRange(moving, 0, kExternalCount, false);
    setSlotVal(slotNum, moving);
    break;
  }
  case 2: { // SWAP
    if (slotNum < 0 || slotNum >= kTotalSlots)
      break;
    const int invIdx = (buttonNum >= 0 && buttonNum <= 8)
                           ? buttonNum
                           : (buttonNum == 40 ? 40 : -1);
    if (invIdx < 0)
      break;
    const int hotbarMenuSlot = (invIdx <= 8) ? (kExternalCount + 27 + invIdx) : -1;
    if (hotbarMenuSlot != slotNum) {
      ItemStack a = getSlot(slotNum);
      ItemStack b = inventory_[static_cast<std::size_t>(invIdx)];
      setSlot(invIdx, a);
      setSlotVal(slotNum, b);
    }
    break;
  }
  case 3: { // CLONE
    if (!creativeMode || slotNum < 0 || slotNum >= kTotalSlots ||
        !carriedItem_.empty()) {
      break;
    }
    ItemStack s = getSlot(slotNum);
    if (!s.empty()) {
      s.count = s.maxStackSize();
      carriedItem_ = std::move(s);
    }
    break;
  }
  case 4: { // THROW
    if (slotNum < 0 || slotNum >= kTotalSlots || !carriedItem_.empty())
      break;
    ItemStack s = getSlot(slotNum);
    if (!s.empty() &&
        world_->isChunkLoaded(chunkCoord(position_.x), chunkCoord(position_.z))) {
      const int dropCount = (buttonNum == 1) ? s.count : 1;
      ItemStack drop = s;
      drop.count = dropCount;
      world_->spawnItemAt(position_ + Vec3{0, 1.3, 0}, std::move(drop));
      s.count -= dropCount;
      setSlotVal(slotNum, s.count > 0 ? s : ItemStack{});
    }
    break;
  }
  case 5: { // QUICK_CRAFT
    int &qcMode = openContainer_->quickCraftMode;
    int &qcEvent = openContainer_->quickCraftEvent;
    std::vector<int> &qcSlots = openContainer_->quickCraftSlots;
    auto resetQuickCraft = [&]() {
      qcMode = -1;
      qcSlots.clear();
    };
    auto canItemQuickReplace = [&](int s, const ItemStack &stack) -> bool {
      const ItemStack cur = getSlot(s);
      if (cur.empty())
        return true;
      return cur.isSameItemSameComponents(stack) &&
             cur.count <= stack.maxStackSize();
    };
    const int expectedStatus = (qcMode == 1) ? 1 : 0;
    const int header = buttonNum & 3;
    if ((expectedStatus != 1 || header != 2) && expectedStatus != header) {
      resetQuickCraft();
    } else if (carriedItem_.empty()) {
      resetQuickCraft();
    } else if (header == 0) {
      const int type = (buttonNum >> 2) & 3;
      const bool validType =
          (type == 0 || type == 1 || (type == 2 && creativeMode));
      if (validType) {
        qcEvent = type;
        qcMode = 1;
        qcSlots.clear();
      } else {
        resetQuickCraft();
      }
    } else if (header == 1) {
      if (slotNum >= 0 && slotNum < kTotalSlots &&
          canItemQuickReplace(slotNum, carriedItem_) &&
          (qcEvent == 2 ||
           carriedItem_.count > static_cast<int>(qcSlots.size()))) {
        if (std::find(qcSlots.begin(), qcSlots.end(), slotNum) == qcSlots.end())
          qcSlots.push_back(slotNum);
      }
    } else if (header == 2) {
      if (!qcSlots.empty()) {
        if (qcSlots.size() == 1) {
          const int singleSlot = qcSlots[0];
          const int savedType = qcEvent;
          resetQuickCraft();
          doPickup(singleSlot, savedType);
          break;
        }
        ItemStack source = carriedItem_;
        if (source.empty()) {
          resetQuickCraft();
          break;
        }
        int remaining = source.count;
        const int totalDragged = static_cast<int>(qcSlots.size());
        const int share =
            (qcEvent == 0)
                ? (source.count / totalDragged)
                : ((qcEvent == 1) ? 1 : source.maxStackSize());
        for (int s : qcSlots) {
          if (s >= 0 && s < kTotalSlots &&
              canItemQuickReplace(s, carriedItem_) &&
              (qcEvent == 2 || carriedItem_.count >= totalDragged)) {
            const ItemStack cur = getSlot(s);
            const int carry = cur.empty() ? 0 : cur.count;
            const int maxSize = source.maxStackSize();
            const int newCount = std::min(share + carry, maxSize);
            remaining -= (newCount - carry);
            ItemStack placed = source;
            placed.count = newCount;
            setSlotVal(s, std::move(placed));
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
    break;
  }
  case 6: { // PICKUP_ALL
    if (carriedItem_.empty() || slotNum < 0 || slotNum >= kTotalSlots)
      break;
    const ItemStack clicked = getSlot(slotNum);
    if (!clicked.empty())
      break;
    const int start = (buttonNum == 0) ? 0 : (kTotalSlots - 1);
    const int step = (buttonNum == 0) ? 1 : -1;
    for (int pass = 0; pass < 2; ++pass) {
      for (int s = start;
           s >= 0 && s < kTotalSlots &&
           carriedItem_.count < carriedItem_.maxStackSize();
           s += step) {
        ItemStack cur = getSlot(s);
        if (cur.empty() || !cur.isSameItemSameComponents(carriedItem_))
          continue;
        if (pass == 0 && cur.count == cur.maxStackSize())
          continue;
        const int take =
            std::min(cur.count, carriedItem_.maxStackSize() - carriedItem_.count);
        carriedItem_.count += take;
        cur.count -= take;
        setSlotVal(s, cur.count > 0 ? cur : ItemStack{});
      }
    }
    break;
  }
  default:
    break;
  }
  }

  syncHeldEquipment();

  const bool hasClientHashes = !changedSlots.empty() || clientCarried.present;
  bool hashMismatch = (clientStateId != openContainer_->stateId);
  for (const auto &[changedSlotIdx, hashed] : changedSlots) {
    if (changedSlotIdx < 0 || changedSlotIdx >= kTotalSlots ||
        !hashedStackMatches(data_.registry, hashed, getSlot(changedSlotIdx))) {
      hashMismatch = true;
      break;
    }
  }
  if (!hashMismatch &&
      !hashedStackMatches(data_.registry, clientCarried, carriedItem_)) {
    hashMismatch = true;
  }
  if (!hasClientHashes || hashMismatch) {
    ++openContainer_->stateId;
    sendEnderOrLecternContent();
  }
}

void Session::sendSignEditorPacket(Pos pos, bool isFrontText) {
  if (phase_ != Phase::Play)
    return;
  Writer out;
  out.position(pos);
  out.bool_(isFrontText);
  send("open_sign_editor", std::move(out));
}

void Session::tryOpenSignEditorAfterUse(Pos pos, const BlockState &state) {
  if (phase_ != Phase::Play || !world_)
    return;
  const BlockEntityType beType = state.block().blockEntityType();
  if (!SignBlockEntity::matchesType(beType))
    return;
  auto sign = world_->getBlockEntity<SignBlockEntity>(pos);
  if (!sign || sign->isWaxed)
    return;
  const bool mayBuild =
      playerEntity_ ? playerEntity_->mayBuild : (gameMode_ == 0 || gameMode_ == 1);
  if (!mayBuild || !signCanPlayerEdit(*sign, playerEntity_.get()))
    return;
  const Vec3 playerPos = playerEntity_ ? playerEntity_->position : position_;
  const bool isFront = signIsFacingFront(pos, state, playerPos);
  const bool filtered = playerEntity_ ? playerEntity_->isTextFilteringEnabled()
                                      : textFilteringEnabled_;
  if (signHasClickCommands(*sign, isFront, filtered))
    return;
  if (!signHasEditableText(*sign, isFront, filtered))
    return;
  if (playerEntity_)
    sign->playerWhoMayEdit = playerEntity_->uuid;
  sendSignEditorPacket(pos, isFront);
}

void Session::handleSignUpdatePacket(Reader &in) {
  const Pos pos = in.position();
  const bool isFrontText = in.bool_();
  std::array<std::string, SignTextData::kLines> rawLines;
  for (std::size_t i = 0; i < SignTextData::kLines; ++i) {
    rawLines[i] = in.string(kMaxSignLineCodeUnits);
    if (countUtf16CodeUnits(rawLines[i]) > kMaxSignLineCodeUnits)
      throw ProtocolError("sign line too long");
  }
  if (!in.empty())
    throw ProtocolError("invalid sign_update payload");

  if (phase_ != Phase::Play || !world_)
    return;
  if (!world_->isLoaded(pos) || !hasChunk(pos))
    return;
  if (!isWithinBlockInteractionRange(pos, 4.0))
    return;

  auto sign = world_->getBlockEntity<SignBlockEntity>(pos);
  if (!sign || !SignBlockEntity::matchesType(sign->type))
    return;
  if (sign->isWaxed)
    return;
  const bool mayBuild =
      playerEntity_ ? playerEntity_->mayBuild : (gameMode_ == 0 || gameMode_ == 1);
  if (!mayBuild || !sign->playerWhoMayEdit.has_value() ||
      !signCanPlayerEdit(*sign, playerEntity_.get()))
    return;
  const bool filtered = playerEntity_ ? playerEntity_->isTextFilteringEnabled()
                                      : textFilteringEnabled_;
  if (!signHasEditableText(*sign, isFrontText, filtered))
    return;

  std::array<std::string, SignTextData::kLines> cleaned;
  for (std::size_t i = 0; i < SignTextData::kLines; ++i)
    cleaned[i] = stripMinecraftFormatting(rawLines[i]);

  sign->playerWhoMayEdit.reset();
  sign->text(isFrontText).updateMessages(cleaned, cleaned, filtered);
  storageSetChanged(*world_, pos, sign->type);
}

} // namespace tuff::net
