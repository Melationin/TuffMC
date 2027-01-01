#ifdef TUFF_PLUGIN_LOADER
#include "mods/plugin_loader/bridge/interaction.hpp"
#endif
#include "network/inbound.hpp"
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
  scalarPacket(data_.playClientbound.blockChangedAck, ScalarPayload::varInt(sequence));
}

void Session::creativeSlot(const InboundPacket &in) {
  const bool creativeMode =
      playerEntity_ ? playerEntity_->creative : (playerMode() == 1);
  if (!creativeMode)
    return;
  const auto &[slot, count, name, components, hasUnsupportedComponent] =
      in.get<inbound::CreativeSlot>();
  ItemStack item;
  if (count > 0) {
    item = itemStack(name, count);
    ItemComponentData compData = components;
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
#ifdef TUFF_PLUGIN_LOADER
  plugin::Action creative(*world_, playerEntity_.get(), TP_CREATIVE_SLOT);
  if (creative && ((slot >= 5 && slot <= 45) || slot == -1)) {
    creative.flags = static_cast<uint32_t>(slot);
    creative.text = item.id();
    creative.value = item.count;
    if (!creative.allow()) {
      sendPlayerInventoryContent();
      return;
    }
  }
#endif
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
        world_->isChunkLoaded(chunkCoord(playerPos().x),
                              chunkCoord(playerPos().z))) {
      dropSpam_ += 20;
      dropFromHand(item);
#ifdef TUFF_PLUGIN_LOADER
      creative.finish(true);
#endif
    }
  }
#ifdef TUFF_PLUGIN_LOADER
  if (slot >= 5 && slot <= 45) creative.finish(true);
#endif
}

void MenuController::dropFromHand(const ItemStack &stack) {
  if (playerEntity_) {
    playerEntity_->drop(*world_, stack, false, true);
    return;
  }
  // Protocol-only sessions have no LivingEntity or thrower UUID.
  if (!stack.empty()) {
    auto item = std::make_shared<ItemEntity>(
        *world_, playerPos() + Vec3{0, 1.3, 0}, stack);
    item->pickupDelay = 40;
    world_->addEntity(std::move(item));
  }
}

ServerPlayerGameMode &Session::actions() {
  // Protocol-only sessions have no ServerPlayer. Keep their controller local
  // to this connection and never carry it into another dimension or login.
  if (playerEntity_)
    protocolGameMode_.reset();
  else if (!protocolGameMode_ || &protocolGameMode_->world() != world_)
    protocolGameMode_ = std::make_unique<ServerPlayerGameMode>(*world_, nullptr, playerSelectedSlot());
  auto &mode = playerEntity_ ? playerEntity_->gameModeController(*world_) : *protocolGameMode_;
  // Closing a vehicle menu can re-enter actions() after disconnect cleanup.
  // Never reinstall connection callbacks on the departing player.
  if (playerEntity_ && detachingFromWorld_)
    return mode;
  mode.selected = playerSelectedSlot();
  mode.permission = options_.commandPermissionLevel;
  mode.gameMaster = canUseGameMasterBlocks();
  mode.breakerId = playerEntity_ ? playerEntity_->id : options_.playerId;
  if (!playerEntity_)
    mode.eye = playerPos() + Vec3{0, playerShift() ? 1.27 : 1.62, 0};
  mode.yaw = playerYaw();
  mode.pitch = playerPitch();
  mode.sneaking = playerShift();
  // Bind the session once per attachment. Re-entering actions() during a
  // callback must not replace the std::function currently being executed.
  if (mode.refresh)
    return mode;
  // Attached players publish inventory changes via onInventorySlotChanged.
  if (!playerEntity_) {
    mode.slot = [this](int i) -> const ItemStack & { return playerInventory()[i]; };
    mode.setSlot = [this](int i, ItemStack item) { setSlot(i, std::move(item)); };
  }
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
  if (world_ && playerEntity_) {
    auto &mode = playerEntity_->gameModeController(*world_);
    mode.clearBlockBreaking();
    if (detachingFromWorld_)
      mode.resetCallbacks();
  }
  if (protocolGameMode_)
    protocolGameMode_->clearBlockBreaking();
}

void Session::playerAction(const InboundPacket &in) {
  const auto &[action, p, face, sequence] = in.get<inbound::Action>();
  if (face > 5 || action < 0 || sequence < 0)
    throw ProtocolError("invalid action");
  if (action <= 2) {
    actions().handleBlockBreak(static_cast<DigAction>(action),
                               p, static_cast<Direction>(face));
    sendBlockUpdate(p);
    acknowledge(sequence);
  } else if (action == 5) {
    if (activeUse_) {
      const ActiveItemUse active = *activeUse_;
      cancelActiveUse();
      if (!active.isConsumable && !teleportPending_ && active.handSlot >= 0 &&
          active.handSlot < static_cast<int>(playerInventory().size())) {
        ItemStack held = playerInventory()[active.handSlot];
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
#ifdef TUFF_PLUGIN_LOADER
    plugin::Action swap(*world_, playerEntity_.get(), TP_SWAP_HANDS);
    if (!swap.allow()) {
      sendPlayerInventoryContent();
      return;
    }
#endif
    actions().swapHands();
#ifdef TUFF_PLUGIN_LOADER
    swap.finish(true);
#endif
  } else if (action == 7) {
    // Protocol 775 ServerboundPlayerActionPacket.Action.STAB (26.1 spear piercing attack).
    if (playerEntity_ && !playerEntity_->spectator) {
      playerEntity_->performPiercingAttack(*world_, EquipmentSlot::MainHand);
    }
  } else if (action == 3 || action == 4) {
    if (playerEntity_ ? playerEntity_->isSpectator() : playerMode() == 3)
      return;
    if (activeUse_ && activeUse_->handSlot == playerSelectedSlot())
      cancelActiveUse();
    auto item = playerInventory()[playerSelectedSlot()];
    if (!item.empty() && !teleportPending_ &&
        world_->isChunkLoaded(chunkCoord(playerPos().x),
                              chunkCoord(playerPos().z))) {
      if (playerEntity_) {
#ifdef TUFF_PLUGIN_LOADER
        plugin::Action handDrop(*world_, playerEntity_.get(), TP_HAND_DROP);
        if (handDrop) {
          handDrop.text = item.id();
          handDrop.value = action == 3 ? item.count : 1;
          handDrop.flags = playerSelectedSlot();
          if (!handDrop.allow()) {
            sendPlayerInventoryContent();
            return;
          }
          handDrop.finish(actions().dropSlot(playerSelectedSlot(), action == 3));
          return;
        }
#endif
        actions().dropSlot(playerSelectedSlot(), action == 3);
        return;
      }
      int count = action == 3 ? item.count : 1;
      ItemStack dropped = item;
      dropped.count = count;
      dropFromHand(dropped);
      item.count -= count;
      setSlot(playerSelectedSlot(), item.count > 0 ? std::move(item) : ItemStack{});
    }
  } else if (diagnostic) {
    diagnostic("TODO: unsupported player action");
  }
}

void Session::useItemOn(const InboundPacket &in) {
  const auto &[hand, clicked, faceId, x, hitY, hitZ, inside, border, sequence] =
      in.get<inbound::UseOn>();
  float hitX = x;
#ifdef TUFF_SERVUX
  // Only a negotiated placement client can encode extra bits. Keep the
  // ordinary hit vector bounded for item-use and non-placement callbacks.
  const float encodedX = hitX;
  if (hitX >= 2 && hitX < 65538)
    hitX -= std::floor(hitX);
#endif
  if (hand < 0 || hand > 1 || faceId < 0 || faceId > 5 ||
      sequence < 0 || !std::isfinite(hitX) || !std::isfinite(hitY) ||
      !std::isfinite(hitZ) || std::abs(hitX - .5) > 1.0000001 ||
      std::abs(hitY - .5) > 1.0000001 || std::abs(hitZ - .5) > 1.0000001)
    throw ProtocolError("invalid block hit");
  const Direction face = static_cast<Direction>(faceId);
  const int handSlot = hand ? 40 : playerSelectedSlot();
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
  use.fallbackPosition = playerPos();
  use.fallbackGameMode = playerMode();
  use.fallbackTextFiltering = textFilteringEnabled_;
  use.syncEquipment = [this] { syncHeldEquipment(); };
  use.openMenu = [this](Pos p, const BlockState &state) {
    if (state.is(Blocks::ENDER_CHEST) &&
        !(playerEntity_ ? playerEntity_->spectator : playerMode() == 3)) {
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
    packet(data_.playClientbound.systemChat, std::move(chat));
  };
  use.onSleep = [this] {
    lastReportedPos_ = playerEntity_->position;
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

#ifdef TUFF_PLUGIN_LOADER
  plugin::Prediction prediction(use.mode);
#endif
  const auto result = use.useOn({clicked, face, hitX, hitY, hitZ, inside}, handSlot);
#ifdef TUFF_PLUGIN_LOADER
  if (prediction.denied) {
    Writer out;
    out.varInt(handSlot);
    stack(out, playerInventory()[handSlot]);
    packet(data_.playClientbound.setPlayerInventory, std::move(out));
  }
#endif
  sendBlockUpdate(clicked);
  if (result.refreshTarget)
    sendBlockUpdate(result.target);
  if (result.notifyTarget != result.target && result.notifyTarget != clicked)
    sendBlockUpdate(result.notifyTarget);
  acknowledge(sequence);
}

void Session::useItem(const InboundPacket &in) {
  const auto &[hand, sequence, yaw, pitch] = in.get<inbound::Use>();
  if (hand < 0 || hand > 1 || sequence < 0 ||
      !std::isfinite(yaw) || !std::isfinite(pitch))
    throw ProtocolError("invalid item use");
  playerYaw() = yaw;
  playerPitch() = pitch;
  const int handSlot = hand ? 40 : playerSelectedSlot();
  const auto held = playerInventory()[handSlot];
  if (!held.empty() && !teleportPending_ &&
      (!playerEntity_ || !playerEntity_->spectator)) {
#ifdef TUFF_PLUGIN_LOADER
    plugin::Prediction prediction(actions());
#endif
    const auto use = actions().useItem(handSlot);
#ifdef TUFF_PLUGIN_LOADER
    if (prediction.denied) {
      Writer out;
      out.varInt(handSlot);
      stack(out, playerInventory()[handSlot]);
      packet(data_.playClientbound.setPlayerInventory, std::move(out));
    }
#endif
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
        packet(data_.playClientbound.openBook, std::move(ob));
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
        (playerEntity_->position - lastReportedPos_).lengthSqr() > 1.0e-6) {
      lastReportedPos_ = playerEntity_->position;
      teleportPending_ = true;
      ++pendingTeleportId_;
      Writer tp;
      tp.varInt(pendingTeleportId_);
      positionPacket(tp, playerPos(), {}, playerYaw(), playerPitch());
      packet(data_.playClientbound.playerPosition, std::move(tp));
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
  packet(data_.playClientbound.systemChat, std::move(out));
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
