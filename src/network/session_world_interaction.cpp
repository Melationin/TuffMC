#include "tuff/world/entity/entity.hpp"
#include "tuff/world/entity/player_block_interaction.hpp"
#include "tuff/world/entity/item/item_entity.hpp"
#include "network/session_internal.hpp"
#include "tuff/network/session_progression.hpp"
#include "tuff/world/block/entity/storage_entities.hpp"
#include "tuff/world/item/item_special_use.hpp"
#include "tuff/world/item/item_wire_codec.hpp"
#include "tuff/world/level/map_data.hpp"
#include "tuff/world/level/world_observers.hpp"
#include <limits>

#ifdef TUFF_SERVUX
#include "mods/servux/placement.hpp"
#endif

namespace tuff {
void trackSignEditor(World &world, const std::shared_ptr<SignBlockEntity> &sign);
}

namespace tuff::net {
void Session::acknowledge(int sequence) {
  if (sequence < 0)
    throw ProtocolError("negative prediction sequence");
  Writer out;
  out.varInt(sequence);
  send("block_changed_ack", out);
}

void Session::creativeSlot(Reader &in) {
  const bool creativeMode =
      playerEntity_ ? playerEntity_->creative : (gameMode_ == 1);
  if (!creativeMode)
    return;
  const int slot = in.i16(), count = in.varInt();
  ItemStack item;
  if (count < 0 || count > 99)
    throw ProtocolError("invalid stack count");
  if (count > 0) {
    item = itemStack(data_.registry.itemName(in.varInt()), count);
    ItemComponentData compData;
    bool hasUnsupportedComponent = false;
    decodeComponentPatch(in, data_.registry, true, compData,
                         hasUnsupportedComponent);
    const bool removedEggData =
        item.item() && item.item()->behavior() == ItemBehaviorKind::SpawnEgg &&
        compData.isComponentRemoved("minecraft:entity_data");
    if (!compData.empty())
      item = withItemComponents(std::move(item), std::move(compData));
    // Spawn egg prototypes still store their entity type in ItemMetadata.
    // Preserve the wire removal while that default lives outside the patch codec.
    if (removedEggData) {
      ItemComponentData patch = item.components ? *item.components : ItemComponentData{};
      patch.markComponentRemoved("minecraft:entity_data");
      item.components = std::make_shared<ItemComponentData>(std::move(patch));
    }
    const Item *itemDef = item.item();
    if (hasUnsupportedComponent || !itemDef ||
        !isCreativeItemSupported(*itemDef)) {
      item = {};
      if (diagnostic)
        diagnostic("TODO: unsupported creative item or custom components");
    } else if (count > item.maxStackSize()) {
      throw ProtocolError("stack exceeds item maximum");
    }
  }
  if (!in.empty())
    throw ProtocolError("trailing creative slot data");
  if (slot >= 5 && slot <= 8)
    setSlot(39 - (slot - 5), item);
  else if (slot >= 36 && slot <= 44)
    setSlot(slot - 36, item);
  else if (slot >= 9 && slot <= 35)
    setSlot(slot, item);
  else if (slot == 45)
    setSlot(40, item);
  else if (slot == -1) {
    if (!item.empty() && dropSpam_ < 200 && !teleportPending_ &&
        world_->isChunkLoaded(chunkCoord(position_.x),
                              chunkCoord(position_.z))) {
      dropSpam_ += 20;
      dropFromHand(item);
    }
  }
}

void MenuController::dropFromHand(const ItemStack &stack) {
  if (playerEntity_) {
    playerEntity_->drop(*world_, stack, false, true);
    return;
  }
  // Protocol-only sessions have no LivingEntity or thrower UUID.
  if (!stack.empty()) {
    auto item = std::make_shared<ItemEntity>(
        *world_, position_ + Vec3{0, 1.3, 0}, stack);
    item->pickupDelay = 40;
    world_->addEntity(std::move(item));
  }
}

ServerPlayerGameMode Session::actions() {
  ServerPlayerGameMode mode(*world_, playerEntity_.get(), selectedSlot_);
  mode.permission = options_.commandPermissionLevel;
  mode.gameMaster = canUseGameMasterBlocks();
  mode.breakerId = playerEntity_ ? playerEntity_->id : options_.playerId;
  mode.eye = position_ + Vec3{0, sneaking_ ? 1.27 : 1.62, 0};
  mode.yaw = yaw_;
  mode.pitch = pitch_;
  mode.sneaking = sneaking_;
  mode.slot = [this](int i) -> const ItemStack & { return inventory_[i]; };
  mode.setSlot = [this](int i, ItemStack item) { setSlot(i, std::move(item)); };
  mode.canVisit = [this](Pos p) { return world_->isLoaded(p) && hasChunk(p); };
  mode.canInteract = [this](Pos p) { return canInteract(p); };
  mode.protectedBlock = [this](Pos p) { return isUnderSpawnProtection(p); };
  mode.protectionMessage = [this](Pos p) { sendSpawnProtectionMessage(p); };
  mode.refresh = [this](Pos p) { sendBlockUpdate(p); };
  mode.mined = [this](const Block &block) {
    if (progression_)
      progression_->onBlockMined(block, &world_->tagBundle());
  };
  return mode;
}

void Session::clearBlockDestructionProgress() {
  if (world_ && breaking_.active())
    actions().clear(breaking_);
}

void Session::playerAction(Reader &in) {
  const int action = in.varInt();
  const Pos p = in.position();
  const int face = in.u8(), sequence = in.varInt();
  if (face > 5 || action < 0 || sequence < 0 || !in.empty())
    throw ProtocolError("invalid action");
  if (action <= 2) {
    actions().handleBlockBreak(breaking_, static_cast<DigAction>(action),
                               p, static_cast<Direction>(face));
    sendBlockUpdate(p);
    acknowledge(sequence);
  } else if (action == 5) {
    if (activeUse_) {
      const ActiveItemUse active = *activeUse_;
      cancelActiveUse();
      if (!active.isConsumable && !teleportPending_ && active.handSlot >= 0 &&
          active.handSlot < static_cast<int>(inventory_.size())) {
        ItemStack held = inventory_[active.handSlot];
        if (!held.empty() && held.id() == active.itemId) {
          const std::int64_t currentTick = active.useDurationTicks == 0
                                               ? world_->gameTime() : connectionTicks_;
          const int useTicks = static_cast<int>(std::clamp<std::int64_t>(
              currentTick - active.startTick, 0, std::numeric_limits<int>::max()));
          actions().releaseItem(active.handSlot, useTicks);
        }
      }
    } else if (playerEntity_ && playerEntity_->isUsingItem()) {
      playerEntity_->stopUsingItem();
    }
  } else if (action == 6) {
    cancelActiveUse();
    actions().swapHands();
  } else if (action == 7) {
    // Protocol 775 ServerboundPlayerActionPacket.Action.STAB (26.1 spear piercing attack).
    if (playerEntity_ && !playerEntity_->spectator) {
      playerEntity_->performPiercingAttack(*world_, EquipmentSlot::MainHand);
    }
  } else if (action == 3 || action == 4) {
    if (playerEntity_ ? playerEntity_->isSpectator() : gameMode_ == 3)
      return;
    if (activeUse_ && activeUse_->handSlot == selectedSlot_)
      cancelActiveUse();
    auto item = inventory_[selectedSlot_];
    if (!item.empty() && !teleportPending_ &&
        world_->isChunkLoaded(chunkCoord(position_.x),
                              chunkCoord(position_.z))) {
      if (playerEntity_) {
        actions().dropSlot(selectedSlot_, action == 3);
        return;
      }
      int count = action == 3 ? item.count : 1;
      ItemStack dropped = item;
      dropped.count = count;
      dropFromHand(dropped);
      item.count -= count;
      setSlot(selectedSlot_, item.count > 0 ? std::move(item) : ItemStack{});
    }
  } else if (diagnostic) {
    diagnostic("TODO: unsupported player action");
  }
}

void Session::useItemOn(Reader &in) {
  const int hand = in.varInt();
  const Pos clicked = in.position();
  const int faceId = in.varInt();
  float hitX = in.f32();
  const float hitY = in.f32(), hitZ = in.f32();
  const bool inside = in.bool_();
  (void)in.bool_();
  const int sequence = in.varInt();
#ifdef TUFF_SERVUX
  // Only a negotiated placement client can encode extra bits. Keep the
  // ordinary hit vector bounded for item-use and non-placement callbacks.
  const float encodedX = hitX;
  if (hitX >= 2 && hitX < 65538)
    hitX -= std::floor(hitX);
#endif
  if (hand < 0 || hand > 1 || faceId < 0 || faceId > 5 || !in.empty() ||
      sequence < 0 || !std::isfinite(hitX) || !std::isfinite(hitY) ||
      !std::isfinite(hitZ) || std::abs(hitX - .5) > 1.0000001 ||
      std::abs(hitY - .5) > 1.0000001 || std::abs(hitZ - .5) > 1.0000001)
    throw ProtocolError("invalid block hit");
  const Direction face = static_cast<Direction>(faceId);
  const int handSlot = hand ? 40 : selectedSlot_;
  PlayerBlockInteraction use(actions());
#ifdef TUFF_SERVUX
  if (encodedX >= 2) {
    if (!servuxPlacementEnabled()) {
      acknowledge(sequence);
      return;
    }
    use.adjustPlacement = [encodedX](World &level, const BlockPlaceContext &ctx,
                                     BlockState state) {
      return servux::applyPlacement(level, ctx, state, encodedX);
    };
  }
#endif
  use.fallbackPosition = position_;
  use.fallbackGameMode = gameMode_;
  use.fallbackTextFiltering = textFilteringEnabled_;
  use.syncEquipment = [this] { syncHeldEquipment(); };
  use.openMenu = [this](Pos p, const BlockState &state) {
    if (state.is(Blocks::ENDER_CHEST) &&
        !(playerEntity_ ? playerEntity_->spectator : gameMode_ == 3)) {
      openEnderChestScreen(p);
    } else if (state.is(Blocks::LECTERN)) {
      openLecternScreen(p);
    } else {
      closeEnderOrLecternContainer(false);
      openContainerScreen(p, state);
    }
  };
  use.clocks = worldClocks_;
  use.dimensionId = currentDimensionId_;
  use.bedMessage = [this](std::string_view key) {
    if (key != "block.minecraft.set_spawn")
      return sendOverlayTranslation(key);
    Writer chat;
    nbtTranslate(chat, std::string(key), {});
    chat.bool_(false);
    send("system_chat", std::move(chat));
  };
  use.onSleep = [this] {
    position_ = playerEntity_->position;
    wasSleeping_ = true;
  };
  use.editExistingSign = [this](Pos p, const BlockState &state) {
    tryOpenSignEditorAfterUse(p, state);
    if (auto sign = world_->getBlockEntity<SignBlockEntity>(p))
      trackSignEditor(*world_, sign);
  };
  use.editNewSign = [this](Pos p) {
    if (auto sign = world_->getBlockEntity<SignBlockEntity>(p)) {
      if (playerEntity_)
        sign->playerWhoMayEdit = playerEntity_->uuid;
      trackSignEditor(*world_, sign);
      sendSignEditorPacket(p, true);
    }
  };
  use.onItemUsed = [this, hand](const ItemUseResult &res, const ItemStack &held, int handSlot) {
    for (Pos p : res.updatedBlocks)
      sendBlockUpdate(p);
    if (res.useDurationTicks > 0 && !activeUse_) {
      activeUse_ = ActiveItemUse{handSlot, connectionTicks_, std::string(held.id()),
                                 res.useDurationTicks, false};
      setLivingUseFlags(true, hand == 1);
    }
    if (res.serverSwing && playerEntity_ && !playerEntity_->isRemoved()) {
      const std::uint8_t action = hand == 0 ? 0 : 3;
      const int playerId = playerEntity_->id;
      if (world_->observers().entityAnimateObserver)
        world_->observers().entityAnimateObserver(playerId, action);
      // sendAnimate filters the local player for client-initiated swings.
      Writer animation;
      animation.varInt(playerId);
      animation.u8(action);
      packet(data_.playClientbound.animate, std::move(animation));
    }
  };
  use.extraPlayerBoxes = [this] {
    std::vector<Aabb> boxes;
    for (Session *peer : collectPeerSessions()) {
      if (!peer || peer == this || &peer->world() != world_ ||
          peer->playerEntity() || peer->gameMode() == 3)
        continue;
      const Vec3 p = peer->playerPosition();
      boxes.push_back({p.x - .3, p.y, p.z - .3, p.x + .3, p.y + 1.8, p.z + .3});
    }
    return boxes;
  };
  use.onPlaced = [this](const BlockState &installed) {
    if (!progression_)
      return;
    if (playerEntity_)
      progression_->onBlockPlaced(installed, *playerEntity_,
                                  &world_->tagBundle());
    else
      progression_->onBlockPlaced(installed.name(),
                                  &world_->tagBundle());
  };
  use.message = [this](std::string_view msg) { sendSystemChat(msg); };
  use.diagnostic = diagnostic;

  const auto result = use.useOn({clicked, face, hitX, hitY, hitZ, inside}, handSlot);
  sendBlockUpdate(clicked);
  if (result.refreshTarget)
    sendBlockUpdate(result.target);
  if (result.notifyTarget != result.target && result.notifyTarget != clicked)
    sendBlockUpdate(result.notifyTarget);
  acknowledge(sequence);
}

void Session::useItem(Reader &in) {
  const int hand = in.varInt();
  const int sequence = in.varInt();
  const float yaw = in.f32();
  const float pitch = in.f32();
  if (hand < 0 || hand > 1 || sequence < 0 || !in.empty() ||
      !std::isfinite(yaw) || !std::isfinite(pitch))
    throw ProtocolError("invalid item use");
  yaw_ = yaw;
  pitch_ = pitch;
  const int handSlot = hand ? 40 : selectedSlot_;
  const auto held = inventory_[handSlot];
  if (!held.empty() && !teleportPending_ &&
      (!playerEntity_ || !playerEntity_->spectator)) {
    const auto use = actions().useItem(handSlot);
    const auto &res = use.result;
    if (res.consumesAction()) {
      if (held.is(Items::KNOWLEDGE_BOOK) && res.outcome == InteractionOutcome::Success && progression_) {
        progression_->awardRecipes(use.recipes, true);
        progression_->stats().increment(StatCategory::Used, "minecraft:knowledge_book", 1);
        for (const Bytes &frame : progression_->flushDirtyFrames(data_, world_->rules.showAdvancementMessages))
          sendSyncedPacket(frame);
      }
      if (use.openBook) {
        Writer ob;
        ob.varInt(hand);
        send("open_book", std::move(ob));
      }
      if (use.map)
        if (const auto *map = world_->getMapData(*use.map))
          sendMapItemData(*use.map, *map);
      if (!activeUse_ && (res.useDurationTicks > 0 || use.charge)) {
        activeUse_ = ActiveItemUse{handSlot, use.charge ? world_->gameTime() : connectionTicks_,
                                   std::string(held.id()), res.useDurationTicks, use.consumable};
        setLivingUseFlags(true, hand == 1);
      }
    }
    if (playerEntity_ && !playerEntity_->isRemoved() &&
        (playerEntity_->position - position_).lengthSqr() > 1.0e-6) {
      position_ = playerEntity_->position;
      teleportPending_ = true;
      ++pendingTeleportId_;
      Writer tp;
      tp.varInt(pendingTeleportId_);
      positionPacket(tp, position_, {}, yaw_, pitch_);
      send("player_position", std::move(tp));
    }
    for (Pos p : res.updatedBlocks)
      sendBlockUpdate(p);
  }
  acknowledge(sequence);
}

void Session::sendOverlayTranslation(std::string_view key) {
  if (phase_ != Phase::Play || closed())
    return;
  Writer out;
  nbtTranslate(out, std::string(key), {});
  out.bool_(true); // overlay = true
  send("system_chat", std::move(out));
}

void Session::setLivingUseFlags(bool active, bool offHand) {
  if (!playerEntity_)
    return;
  std::int8_t flags = playerEntity_->entityData().get<std::int8_t>(
      LivingEntity::kDataLivingFlagsId);
  if (active) {
    flags = static_cast<std::int8_t>(flags | LivingEntity::kLivingFlagIsUsing);
    if (offHand)
      flags = static_cast<std::int8_t>(flags | LivingEntity::kLivingFlagOffHand);
    else
      flags = static_cast<std::int8_t>(flags & ~LivingEntity::kLivingFlagOffHand);
  } else {
    flags = static_cast<std::int8_t>(
        flags & ~(LivingEntity::kLivingFlagIsUsing |
                  LivingEntity::kLivingFlagOffHand));
  }
  playerEntity_->entityData().set(LivingEntity::kDataLivingFlagsId, flags);
}

void Session::cancelActiveUse() {
  activeUse_.reset();
  if (playerEntity_)
    playerEntity_->stopUsingItem();
  setLivingUseFlags(false, false);
}

} // namespace tuff::net
