#include "network/session_internal.hpp"
#include "tuff/world/block/entity/storage_entities.hpp"
#include "tuff/world/entity/entity.hpp"
#include "tuff/world/entity/mob/monster.hpp"
#include "tuff/world/entity/mob/villager.hpp"
#include "tuff/world/item/enchantment.hpp"
#include "tuff/world/item/item_nbt_codec.hpp"
#include "tuff/world/item/item_special_use.hpp"
#include "tuff/world/item/item_tags.hpp"
#include "tuff/world/item/item_wire_codec.hpp"
#include "tuff/world/level/gameevent/game_event.hpp"
#include "tuff/world/level/map_data.hpp"
#include "tuff/world/level/world_observers.hpp"

namespace tuff::net {

namespace {

bool stackHasEnchantmentTag(const ItemStack &stack, std::string_view tag) {
  if (!stack.components)
    return false;
  for (const auto &[id, level] : stack.components->enchantments) {
    if (level <= 0)
      continue;
    if (const auto *spec = findEnchantmentSpec(id);
        spec && enchantmentInTag(*spec, tag)) {
      return true;
    }
  }
  return false;
}

} // namespace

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
    if (!compData.empty())
      item = withItemComponents(std::move(item), std::move(compData));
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
      world_->spawnItemAt(position_ + Vec3{0, 1.3, 0}, item);
    }
  }
}

std::optional<ItemStack> Session::findOrConsumeArrow(bool consume) {
  auto isArrow = [](std::string_view id) {
    return id == "minecraft:arrow" || id == "minecraft:spectral_arrow" ||
           id == "minecraft:tipped_arrow";
  };
  auto checkSlot = [&](int slotIdx) -> std::optional<ItemStack> {
    const ItemStack &s = inventory_[slotIdx];
    if (s.empty() || !isArrow(s.id()))
      return std::nullopt;
    ItemStack single = s;
    single.count = 1;
    if (consume) {
      ItemStack next = s;
      --next.count;
      setSlot(slotIdx, next.count > 0 ? std::move(next) : ItemStack{});
    }
    return single;
  };
  if (auto found = checkSlot(40))
    return found;
  for (int i = 0; i <= 35; ++i) {
    if (auto found = checkSlot(i))
      return found;
  }
  return std::nullopt;
}

int Session::breakerEntityId() const noexcept {
  return playerEntity_ ? playerEntity_->id : options_.playerId;
}

float Session::blockDestroyProgress(const BlockState &state,
                                    const ItemStack &held) const {
  const float hardness = state.block().metadata().hardness;
  if (hardness < 0.0f)
    return 0.0f;
  if (hardness == 0.0f)
    return 1.0f;
  float speed = held.empty() ? 1.0f : held.destroySpeed(state);
  if (speed > 1.0f) {
    const int eff = held.enchantmentLevel("minecraft:efficiency");
    if (eff > 0)
      speed += static_cast<float>(eff * eff + 1);
  }
  if (playerEntity_ && playerEntity_->isEyeInWater() &&
      EnchantmentHelper::getEnchantmentLevel(
          *playerEntity_, "minecraft:aqua_affinity") <= 0) {
    speed *= 0.2f;
  }
  if (playerEntity_ && !playerEntity_->onGround)
    speed /= 5.0f;
  // TODO(Batch1): Haste, Mining Fatigue, and BlockBreakSpeed attribute
  // modifiers once those effects/attributes exist.
  const int modifier = blockCanHarvestWithTool(state, held) ? 30 : 100;
  return speed / hardness / static_cast<float>(modifier);
}

void Session::broadcastBlockDestruction(int breakerId, Pos pos, int progress) {
  if (world_ && world_->observers().blockDestructionObserver)
    world_->observers().blockDestructionObserver(breakerId, pos, progress);
}

void Session::clearBlockDestructionProgress() {
  if (!isDestroyingBlock_) {
    lastSentDestroyState_ = -1;
    return;
  }
  const Pos oldPos = destroyPos_;
  isDestroyingBlock_ = false;
  lastSentDestroyState_ = -1;
  broadcastBlockDestruction(breakerEntityId(), oldPos, -1);
}

void Session::playerAction(Reader &in) {
  const int action = in.varInt();
  const Pos p = in.position();
  const int face = in.u8(), sequence = in.varInt();
  if (face > 5 || action < 0 || sequence < 0 || !in.empty())
    throw ProtocolError("invalid action");
  if (action <= 2) {
    const bool creative = !playerEntity_ || playerEntity_->creative;
    const bool spectator = playerEntity_ && playerEntity_->spectator;
    const bool adventure =
        playerEntity_ ? (!playerEntity_->mayBuild && !creative && !spectator)
                      : (gameMode_ == 2);
    const bool survival = !creative && !spectator && !adventure;

    auto currentHeld = [&]() -> ItemStack {
      ItemStack held = inventory_[selectedSlot_];
      if (held.empty() && playerEntity_)
        held = playerEntity_->getItemBySlot(EquipmentSlot::MainHand);
      return held;
    };

    auto destroyBlockNow = [&](Pos targetPos, const BlockState &old) {
      // Capture block entity before removal so shulker box / decorated pot
      // loot can inspect its stored components (ServerLevel / Block.java).
      const auto capturedBe =
          survival ? world_->getBlockEntity(targetPos) : nullptr;
      const ItemStack held = survival ? currentHeld() : ItemStack{};
      BlockState destroyState = old;
      if (survival && old.is(Blocks::DECORATED_POT) && !held.empty() &&
          held.item() &&
          itemHasTag(*held.item(), "minecraft:breaks_decorated_pots")
              .value_or(false) &&
          !stackHasEnchantmentTag(
              held, "#minecraft:prevents_decorated_pot_shattering")) {
        destroyState = old.with(PropertyKind::Cracked, std::uint8_t{1});
        world_->setBlock(targetPos, destroyState, 260);
      }
      // Creative destruction has no drops, including the counterpart base of
      // a piston head. Keep setBlock's normal update/removal paths.
      destroyState.block().playerWillDestroy(*world_, targetPos, destroyState,
                                             creative);
      // ServerPlayerGameMode.destroyBlock -> Level.removeBlock(pos, false):
      // creative breaking keeps the water of a waterlogged host.
      const bool removed = world_->removeBlock(targetPos);
      if (removed && !destroyState.isAir()) {
        world_->gameEvent(GameEventId::BlockDestroy, targetPos,
                          GameEventContext::of(playerEntity_.get(),
                                               destroyState));
      }
      if (survival && removed && !destroyState.isAir()) {
        if (blockCanHarvestWithTool(destroyState, held)) {
          BlockLootOptions opts;
          opts.tool = &held;
          opts.breaker = playerEntity_.get();
          opts.blockEntity = capturedBe.get();
          world_->dropBlockLoot(targetPos, destroyState, opts);
          destroyState.block().playerDestroy(*world_, targetPos, destroyState);
        }
        if ((destroyState.is(Blocks::BEEHIVE) ||
             destroyState.is(Blocks::BEE_NEST)) &&
            !stackHasEnchantmentTag(
                held, "#minecraft:prevents_bee_spawns_when_mining")) {
          if (auto hive = blockEntityCast<BeehiveBlockEntity>(capturedBe)) {
            hive->emptyAllLivingFromHive(*world_, targetPos, destroyState,
                                         playerEntity_.get(),
                                         BeeReleaseStatus::Emergency);
            world_->updateNeighbourForOutputSignal(targetPos,
                                                   destroyState.block());
            hive->angerNearbyBees(*world_, targetPos, playerEntity_.get());
          }
        }
        if (old.block().metadata().hardness > 0.0f && !held.empty() &&
            held.item() && held.item()->isDamageable()) {
          const ItemBehaviorKind bk = held.item()->behavior();
          int toolDamage = 0;
          if (bk == ItemBehaviorKind::Pickaxe || bk == ItemBehaviorKind::Axe ||
              bk == ItemBehaviorKind::Shovel || bk == ItemBehaviorKind::Hoe ||
              bk == ItemBehaviorKind::Shears) {
            toolDamage = 1;
          } else if (bk == ItemBehaviorKind::Sword ||
                     bk == ItemBehaviorKind::Spear) {
            toolDamage = 2;
          }
          if (toolDamage > 0) {
            ItemStack damaged = held;
            const bool broken =
                damaged.hurtAndBreak(toolDamage, false, &world_->random);
            if (!inventory_[selectedSlot_].empty())
              setSlot(selectedSlot_, std::move(damaged));
            else if (playerEntity_)
              playerEntity_->setItemSlot(EquipmentSlot::MainHand,
                                         std::move(damaged));
            if (broken && playerEntity_)
              playerEntity_->broadcastBreakEvent(*world_,
                                                 EquipmentSlot::MainHand);
          }
        }
        if (isGuardedByPiglins(old)) {
          PiglinAi::angerNearbyPiglins(*world_, *playerEntity_, true);
        }
      }
    };

    // TODO: Adventure mode can_break component whitelist.
    if (canInteract(p) && !spectator && !adventure) {
      const auto old = world_->getBlock(p);
      if (action == 0) {
        if (creative) {
          clearBlockDestructionProgress();
          destroyBlockNow(p, old);
        } else {
          const float hardness = old.block().metadata().hardness;
          if (old.isAir() || hardness < 0.0f) {
            clearBlockDestructionProgress();
          } else {
            const float progress = blockDestroyProgress(old, currentHeld());
            if (progress >= 1.0f) {
              clearBlockDestructionProgress();
              destroyBlockNow(p, old);
            } else {
              if (isDestroyingBlock_ && !(destroyPos_ == p))
                broadcastBlockDestruction(breakerEntityId(), destroyPos_, -1);
              isDestroyingBlock_ = true;
              destroyPos_ = p;
              destroyStartTick_ = world_->gameTime();
              const int stage = static_cast<int>(progress * 10.0f);
              broadcastBlockDestruction(breakerEntityId(), p, stage);
              lastSentDestroyState_ = stage;
            }
          }
        }
      } else if (action == 1) {
        if (isDestroyingBlock_ && !(destroyPos_ == p))
          broadcastBlockDestruction(breakerEntityId(), destroyPos_, -1);
        isDestroyingBlock_ = false;
        lastSentDestroyState_ = -1;
        broadcastBlockDestruction(breakerEntityId(), p, -1);
      } else if (action == 2 && survival && isDestroyingBlock_ &&
                 p == destroyPos_) {
        isDestroyingBlock_ = false;
        lastSentDestroyState_ = -1;
        broadcastBlockDestruction(breakerEntityId(), p, -1);
        const float hardness = old.block().metadata().hardness;
        if (!old.isAir() && hardness >= 0.0f) {
          const std::int64_t elapsed = std::max<std::int64_t>(
              0, world_->gameTime() - destroyStartTick_);
          const float progress = blockDestroyProgress(old, currentHeld());
          if (static_cast<float>(elapsed + 1) * progress >= 0.7f) {
            destroyBlockNow(p, old);
          }
        }
      }
    }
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
          const int useTicks = static_cast<int>(
              std::max<std::int64_t>(0, world_->gameTime() - active.startTick));
          ItemUseParams params;
          params.eyePos = position_ + Vec3{0, sneaking_ ? 1.27 : 1.62, 0};
          params.yaw = yaw_;
          params.pitch = pitch_;
          params.creative = !playerEntity_ || playerEntity_->creative;
          params.sneaking = sneaking_;
          params.mainHand = (active.handSlot != 40);
          params.reach = 5.0;
          params.player = playerEntity_.get();
          params.canVisitBlock = [&](Pos pos) {
            return world_->isLoaded(pos) && hasChunk(pos);
          };
          params.canInteract = [&](Pos pos) { return canInteract(pos); };
          params.findOrConsumeProjectile = [&](bool consume) {
            return findOrConsumeArrow(consume);
          };
          ItemStack updated = held;
          const ItemUseResult res =
              releaseUsingItem(*world_, updated, params, useTicks);
          if (res.consumesAction() && updated != held) {
            setSlot(active.handSlot, std::move(updated));
          }
        }
      }
    } else if (playerEntity_ && playerEntity_->isUsingItem()) {
      playerEntity_->stopUsingItem();
    }
  } else if (action == 6) {
    cancelActiveUse();
    if (playerEntity_ && playerEntity_->spectator)
      return;
    const auto held = inventory_[selectedSlot_];
    const auto offhand = inventory_[40];
    setSlot(selectedSlot_, offhand);
    setSlot(40, held);
    if (playerEntity_ && held != offhand) {
      world_->broadcastEntityEventToTrackingOnly(*playerEntity_,
                                                 EntityEvent::SwapHands);
    }
  } else if (action == 3 || action == 4) {
    if (activeUse_ && activeUse_->handSlot == selectedSlot_)
      cancelActiveUse();
    auto item = inventory_[selectedSlot_];
    if (!item.empty() && !teleportPending_ &&
        world_->isChunkLoaded(chunkCoord(position_.x),
                              chunkCoord(position_.z))) {
      int count = action == 3 ? item.count : 1;
      ItemStack dropped = item;
      dropped.count = count;
      world_->spawnItemAt(position_ + Vec3{0, 1.3, 0}, std::move(dropped));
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
  const float hitX = in.f32(), hitY = in.f32(), hitZ = in.f32();
  (void)in.bool_();
  (void)in.bool_();
  const int sequence = in.varInt();
  if (hand < 0 || hand > 1 || faceId < 0 || faceId > 5 || !in.empty() ||
      sequence < 0 || !std::isfinite(hitX) || !std::isfinite(hitY) ||
      !std::isfinite(hitZ) || std::abs(hitX - .5) > 1.0000001 ||
      std::abs(hitY - .5) > 1.0000001 || std::abs(hitZ - .5) > 1.0000001)
    throw ProtocolError("invalid block hit");
  const Direction face = static_cast<Direction>(faceId);
  const auto old = world_->getBlock(clicked);
  const int handSlot = hand ? 40 : selectedSlot_;
  ItemStack held = inventory_[handSlot];
  const bool clickedReplaceable =
      canReplaceForPlacement(old, held, hitY, face, true, sneaking_);
  const Pos target = clickedReplaceable ? clicked : clicked.relative(face);
  const bool creativeMode = !playerEntity_ || playerEntity_->creative;
  bool itemUseFailed = false;
  const auto tryItemUseOn = [&](Pos usePos) -> bool {
    if (held.empty() || !canInteract(usePos))
      return false;
    if (playerEntity_ && playerEntity_->isItemOnCooldown(held)) {
      itemUseFailed = true;
      return false;
    }
    ItemUseOnParams params;
    params.clickedPos = usePos;
    params.clickedFace = face;
    params.clickLocation = {usePos.x + hitX, usePos.y + hitY, usePos.z + hitZ};
    params.horizontalFacing = horizontal(yaw_);
    params.playerYaw = yaw_;
    params.playerPitch = pitch_;
    params.creative = creativeMode;
    params.secondaryActive = sneaking_;
    params.mainHand = (hand == 0);
    params.player = playerEntity_.get();
    ItemStack updatedHeld = held;
    const ItemUseResult res = useItemOnBlock(*world_, updatedHeld, params);
    if (res.outcome == InteractionOutcome::Fail)
      itemUseFailed = true;
    if (!res.consumesAction())
      return false;
    if (updatedHeld != held) {
      setSlot(handSlot, std::move(updatedHeld));
    }
    for (Pos p : res.updatedBlocks)
      sendBlockUpdate(p);
    if (res.outcome == InteractionOutcome::Consume && held.item() &&
        held.item()->behavior() == ItemBehaviorKind::Brush) {
      activeUse_ = ActiveItemUse{handSlot,
                                 world_->gameTime(),
                                 std::string(held.id()),
                                 200,
                                 false,
                                 usePos,
                                 face,
                                 true};
      setLivingUseFlags(true, hand == 1);
    }
    return true;
  };
  bool blockConsumed = false;
  // ServerPlayerGameMode.useItemOn: sneaking only bypasses block interaction when
  // either hand holds an item.
  const bool suppressBlockUse =
      sneaking_ &&
      (!inventory_[selectedSlot_].empty() || !inventory_[40].empty());
  const bool bypassBrushableBlockUse =
      !held.empty() && held.item() &&
      held.item()->behavior() == ItemBehaviorKind::Brush &&
      old.block().blockEntityType() == BlockEntityType::BrushableBlock;
  if (canInteract(clicked) && !suppressBlockUse && !bypassBrushableBlockUse) {
    bool consumeHeld = false;
    BlockUseContext useCtx;
    useCtx.playerHorizontalFacing = horizontal(yaw_);
    useCtx.playerYaw = yaw_;
    useCtx.playerPitch = pitch_;
    useCtx.clickedFace = face;
    useCtx.hitX = hitX;
    useCtx.hitY = hitY;
    useCtx.hitZ = hitZ;
    useCtx.sneaking = sneaking_;
    useCtx.creative = creativeMode;
    useCtx.heldItem = held.empty() ? nullptr : &held;
    useCtx.consumeHeldItem = &consumeHeld;
    useCtx.sourceEntity = playerEntity_.get();
    useCtx.userData = this;
    useCtx.openContainer = [](void *ud, Pos p, const BlockState &s) {
      auto *self = static_cast<Session *>(ud);
      if (s.is(Blocks::ENDER_CHEST)) {
        self->openEnderChestScreen(p);
      } else if (s.is(Blocks::LECTERN)) {
        self->openLecternScreen(p);
      } else {
        self->closeEnderOrLecternContainer(false);
        self->openContainerScreen(p, s);
      }
    };
    useCtx.sleepInBed = [](void *ud, Pos p) {
      auto *self = static_cast<Session *>(ud);
      (void)self->trySleepInBed(p);
    };
    useCtx.selectedHotbarSlot = selectedSlot_;
    useCtx.getHotbarSlot = [this](int slot) -> ItemStack {
      if (slot < 0 || slot > 8)
        return {};
      return inventory_[slot];
    };
    useCtx.setHotbarSlot = [this](int slot, ItemStack stack) {
      if (slot < 0 || slot > 8)
        return;
      setSlot(slot, std::move(stack));
    };
    useCtx.giveItem = [this](const ItemStack &stack) -> bool {
      if (stack.empty())
        return true;
      ItemStack rem = stack;
      for (int i = 0; i <= 35 && !rem.empty(); ++i) {
        if (!inventory_[i].empty() &&
            inventory_[i].isSameItemSameComponents(rem) &&
            inventory_[i].count < inventory_[i].maxStackSize()) {
          const int add = std::min(
              rem.count, inventory_[i].maxStackSize() - inventory_[i].count);
          ItemStack updated = inventory_[i];
          updated.count += add;
          setSlot(i, std::move(updated));
          rem.count -= add;
        }
      }
      for (int i = 0; i <= 35 && !rem.empty(); ++i) {
        if (inventory_[i].empty()) {
          const int take = std::min(rem.count, rem.maxStackSize());
          ItemStack placed = rem;
          placed.count = take;
          setSlot(i, std::move(placed));
          rem.count -= take;
        }
      }
      return rem.empty();
    };
    const bool usedItemOn = old.block().useItemOn(*world_, clicked, old, useCtx);
    if (usedItemOn && (consumeHeld || old.is(Blocks::COMPOSTER)) &&
        !creativeMode && !held.empty()) {
      ItemStack nextHeld = held;
      --nextHeld.count;
      setSlot(handSlot,
              nextHeld.count > 0 ? std::move(nextHeld) : ItemStack{});
    }
    const bool mayBuildHere =
        playerEntity_ ? playerEntity_->mayBuild
                      : (gameMode_ == 0 || gameMode_ == 1);
    const BlockEntityType oldBeType = old.block().blockEntityType();
    bool callUseWithoutItem = !usedItemOn;
    if (callUseWithoutItem &&
        (oldBeType == BlockEntityType::CommandBlock ||
         oldBeType == BlockEntityType::StructureBlock ||
         oldBeType == BlockEntityType::Jigsaw ||
         oldBeType == BlockEntityType::TestBlock ||
         oldBeType == BlockEntityType::TestInstanceBlock) &&
        !canUseGameMasterBlocks()) {
      callUseWithoutItem = false;
    }
    std::shared_ptr<SignBlockEntity> signBeforeUse;
    if (callUseWithoutItem && SignBlockEntity::matchesType(oldBeType)) {
      signBeforeUse = world_->getBlockEntity<SignBlockEntity>(clicked);
      if (signBeforeUse && !signBeforeUse->isWaxed &&
          (!mayBuildHere ||
           !signCanPlayerEdit(*signBeforeUse, playerEntity_.get()))) {
        callUseWithoutItem = false;
      }
    }
    const bool usedWithoutItem =
        callUseWithoutItem &&
        old.block().useWithoutItem(*world_, clicked, old, useCtx);
    blockConsumed = usedItemOn || usedWithoutItem;
    if (usedWithoutItem && signBeforeUse && !signBeforeUse->isWaxed) {
      tryOpenSignEditorAfterUse(clicked, old);
    }
  }
  const Item *heldItemDef = held.empty() ? nullptr : held.item();
  const bool hasBlockToPlace =
      heldItemDef && !heldItemDef->primaryBlockName().empty();
  const bool mayBuild =
      playerEntity_ ? playerEntity_->mayBuild : (gameMode_ == 0 || gameMode_ == 1);
  if (blockConsumed) {
    // Handled via Block::useItemOn / Block::useWithoutItem.
  } else if (!mayBuild) {
    // TODO: Adventure mode can_place_on component whitelist.
  } else if (canInteract(clicked) && tryItemUseOn(clicked)) {
    // Handled via 26.1 Item::useOn (Axe, Shovel, Hoe, Honeycomb, FlintAndSteel,
    // FireCharge, BoneMeal, Minecart, ArmorStand, ItemFrame, EndCrystal,
    // SolidBucket).
  } else if (itemUseFailed || !hasBlockToPlace) {
    // Non-block items (or explicit Fail from Item::useOn) do not fall through
    // into block placement.
  } else if (canInteract(clicked) && !held.empty() && isBucketItem(held.id())) {
    // BucketItem uses server-side raycast on use_item, not block placement.
  } else if (canInteract(clicked) && canInteract(target) && !held.empty() &&
             canReplaceForPlacement(world_->getBlock(target), held, hitY, face,
                                    clickedReplaceable, sneaking_)) {
    const std::string placeBlockId(placementBlockNameForItem(held.id()));
    if (isSupportedBlock(placeBlockId) && placeBlockId != "minecraft:air" &&
        placeBlockId != "minecraft:water" && placeBlockId != "minecraft:lava") {
      BlockPlaceContext placeCtx;
      placeCtx.clickedPos = clicked;
      placeCtx.targetPos = target;
      placeCtx.clickedFace = face;
      placeCtx.horizontalFacing = horizontal(yaw_);
      placeCtx.playerYaw = yaw_;
      placeCtx.playerPitch = pitch_;
      placeCtx.hitX = hitX;
      placeCtx.hitY = hitY;
      placeCtx.hitZ = hitZ;
      placeCtx.sneaking = sneaking_;
      placeCtx.replacingClickedOnBlock = clickedReplaceable;
      placeCtx.heldItem = &held;
      placeCtx.sourceEntity = playerEntity_.get();
      const Block &placeBlock = blockByName(placeBlockId);
      auto placedState = placeBlock.getStateForPlacement(*world_, placeCtx);
      bool valid = placedState.has_value() &&
                   placedState->block().canSurvive(*world_, target, *placedState);
      if (valid) {
        BlockState state = *placedState;
        const bool selfSpectator = playerEntity_ && playerEntity_->isSpectator();
        const Aabb player =
            playerEntity_
                ? playerEntity_->boundingBox()
                : Aabb{position_.x - .3, position_.y, position_.z - .3,
                       position_.x + .3, position_.y + 1.8, position_.z + .3};
        for (const auto &box : collisionShape(*world_, target, state)) {
          const Aabb placed{target.x + box.x0 / 16, target.y + box.y0 / 16,
                            target.z + box.z0 / 16, target.x + box.x1 / 16,
                            target.y + box.y1 / 16, target.z + box.z1 / 16};
          if (!selfSpectator && placed.intersects(player))
            valid = false;
          // CollisionGetter.isUnobstructed / EntityGetter.isUnobstructed (EntityGetter.java:33-48)
          for (Entity *entity : world_->entitiesIn(placed))
            if (entity && !entity->isRemoved() && entity->blocksBuilding &&
                !entity->isSpectator() &&
                placed.intersects(entity->boundingBox()))
              valid = false;
        }
        if (valid && !isAirState(state)) {
          state = applyItemBlockStateComponent(held, state);
          world_->setBlock(target, state, 11);
          state.block().setPlacedBy(*world_, target, state);
          world_->gameEvent(GameEventId::BlockPlace, target,
                            GameEventContext::of(playerEntity_.get(), state));
          if (SignBlockEntity::matchesType(state.block().blockEntityType())) {
            const bool hasBlockEntityData =
                held.components &&
                held.components->extraComponents.find(
                    "minecraft:block_entity_data") !=
                    held.components->extraComponents.end();
            if (!hasBlockEntityData) {
              if (auto sign = world_->getBlockEntity<SignBlockEntity>(target)) {
                if (playerEntity_)
                  sign->playerWhoMayEdit = playerEntity_->uuid;
                sendSignEditorPacket(target, true);
              }
            }
          }
          if (state.is(Blocks::DECORATED_POT) && held.components) {
            if (auto it = held.components->extraComponents.find(
                    "minecraft:pot_decorations");
                it != held.components->extraComponents.end() &&
                it->second.isList()) {
              world_->ensureBlockEntity(target, state);
              if (auto pot = decoratedPotEntityAt(*world_, target)) {
                const auto &list = it->second.asList();
                for (std::size_t idx = 0; idx < DecoratedPotBlockEntity::kSides;
                     ++idx) {
                  if (idx < list.size() && list[idx].isString() &&
                      !list[idx].asString().empty()) {
                    pot->sherds[idx] = list[idx].asString();
                  } else {
                    pot->sherds[idx] = "minecraft:brick";
                  }
                }
                pot->hasSherds = !pot->decorationsEmpty();
                storageSetChanged(*world_, target,
                                  BlockEntityType::DecoratedPot);
              }
            }
          }
          if (state.is(Blocks::LECTERN) && creativeMode && held.components) {
            if (auto it = held.components->extraComponents.find(
                    "minecraft:block_entity_data");
                it != held.components->extraComponents.end() &&
                it->second.isCompound()) {
              if (const nbt::Tag *bookTag = it->second.get("Book")) {
                if (auto book = decodeItemStackNbt(*bookTag);
                    book && !book->empty()) {
                  world_->ensureBlockEntity(target, state);
                  if (auto lectern = lecternEntityAt(*world_, target)) {
                    lectern->setBook(*book);
                    if (const nbt::Tag *pageTag = it->second.get("Page");
                        pageTag && pageTag->isInteger()) {
                      lectern->page = std::clamp(
                          static_cast<int>(pageTag->asNumber()), 0,
                          std::max(0, lectern->pageCount() - 1));
                    }
                    const BlockState curState = world_->getBlock(target);
                    if (propertyValue(curState, PropertyKind::HasBook, 0) ==
                        0) {
                      world_->setBlock(
                          target,
                          curState.with(PropertyKind::HasBook, std::uint8_t{1}),
                          3);
                    }
                    storageSetChanged(*world_, target,
                                      BlockEntityType::Lectern);
                  }
                }
              }
            }
          }
          if (state.is(Blocks::STRUCTURE_BLOCK) && playerEntity_) {
            world_->ensureBlockEntity(target, state);
            if (auto sb = structureBlockEntityAt(*world_, target)) {
              sb->author = playerEntity_->username;
              storageSetChanged(*world_, target,
                                BlockEntityType::StructureBlock);
            }
          }
          if (state.block().blockEntityType() ==
                  BlockEntityType::CommandBlock &&
              canUseGameMasterBlocks() && held.components) {
            if (auto it = held.components->extraComponents.find(
                    "minecraft:block_entity_data");
                it != held.components->extraComponents.end() &&
                it->second.isCompound()) {
              nbt::Tag patchTag = it->second;
              patchTag.put("id", nbt::Tag::makeString("minecraft:command_block"));
              patchTag.put("x", nbt::Tag::makeInt(target.x));
              patchTag.put("y", nbt::Tag::makeInt(target.y));
              patchTag.put("z", nbt::Tag::makeInt(target.z));
              if (auto loaded = loadBlockEntityFromNbt(patchTag, state)) {
                world_->setBlockEntity(std::move(loaded));
                if (auto cmd = commandBlockEntityAt(*world_, target))
                  cmd->setAutomatic(*world_, target, cmd->automatic);
              }
            }
          }
          if (held.components && !held.components->empty() &&
              isContainerBlockEntityType(blockEntityTypeForBlock(state))) {
            ensureContainerBlockEntity(*world_, target, state);
            if (auto cont = world_->containerEntity(target)) {
              const std::size_t nCopy = std::min(
                  held.components->containerItems.size(),
                  static_cast<std::size_t>(cont->containerSize()));
              for (std::size_t idx = 0; idx < nCopy; ++idx) {
                if (!held.components->containerItems[idx].empty()) {
                  cont->setItem(static_cast<int>(idx),
                                held.components->containerItems[idx]);
                }
              }
              if (held.components->customName &&
                  !held.components->customName->empty()) {
                if (!cont->extraNbt || !cont->extraNbt->isCompound()) {
                  cont->extraNbt =
                      std::make_unique<nbt::Tag>(nbt::Tag::makeCompound());
                }
                cont->extraNbt->put(
                    "CustomName",
                    nbt::Tag::makeString(*held.components->customName));
              }
              if (auto clIt = held.components->extraComponents.find(
                      "minecraft:container_loot");
                  clIt != held.components->extraComponents.end() &&
                  clIt->second.isCompound()) {
                if (const nbt::Tag *lt = clIt->second.get("loot_table");
                    lt && lt->isString() && !lt->asStringView().empty()) {
                  std::int64_t seed = 0;
                  if (const nbt::Tag *sd = clIt->second.get("seed");
                      sd && sd->isInteger()) {
                    seed = sd->asNumber();
                  }
                  cont->setLootTable(lt->asString(), seed);
                }
              }
              cont->setChanged(*world_);
            }
          }
          if (playerEntity_)
            applyItemUseCooldown(held, playerEntity_.get());
          if (!creativeMode) {
            ItemStack nextHeld = held;
            --nextHeld.count;
            setSlot(handSlot, nextHeld.count > 0 ? nextHeld : ItemStack{});
          }
        }
      }
      // TODO: other players' placement collision, exact Mth trigonometric
      // lookup ties, replaceable-by-item predicates, skull note overrides and
      // arbitrary items. Never force-load a chunk on placement.
    } else if (diagnostic) {
      diagnostic("TODO: unsupported placement item");
    }
  }
  sendBlockUpdate(clicked);
  sendBlockUpdate(target);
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
  if (!held.empty() && !teleportPending_) {
    const Item *heldDef = held.item();
    const bool isTimedConsumable =
        heldDef && (heldDef->isFood() || heldDef == &Items::POTION ||
                    heldDef == &Items::MILK_BUCKET);
    if (isTimedConsumable) {
      const bool onCooldown =
          playerEntity_ && playerEntity_->isItemOnCooldown(held);
      const bool creativeMode = !playerEntity_ || playerEntity_->creative;
      const bool needsFoodOrAlways =
          (heldDef == &Items::POTION || heldDef == &Items::MILK_BUCKET) ||
          !playerEntity_ || creativeMode || heldDef->canAlwaysEat() ||
          playerEntity_->foodData.needsFood();
      if (!onCooldown && needsFoodOrAlways) {
        const int useTicks =
            (heldDef->consumeSeconds() > 0.0f)
                ? static_cast<int>(
                      std::lround(heldDef->consumeSeconds() * 20.0f))
                : 32;
        activeUse_ = ActiveItemUse{handSlot, world_->gameTime(),
                                   std::string(held.id()), useTicks, true};
        setLivingUseFlags(true, hand == 1);
      }
      acknowledge(sequence);
      return;
    }

    ItemUseParams params;
    params.eyePos = position_ + Vec3{0, sneaking_ ? 1.27 : 1.62, 0};
    params.yaw = yaw_;
    params.pitch = pitch_;
    params.creative = !playerEntity_ || playerEntity_->creative;
    params.sneaking = sneaking_;
    params.mainHand = (hand == 0);
    params.reach = 5.0;
    params.player = playerEntity_.get();
    params.canVisitBlock = [&](Pos p) {
      return world_->isLoaded(p) && hasChunk(p);
    };
    params.canInteract = [&](Pos p) { return canInteract(p); };
    std::set<int> mapIdsBefore;
    if (heldDef == &Items::MAP) {
      for (const ItemStack &slotItem : inventory_) {
        if (slotItem.is(Items::FILLED_MAP) && slotItem.components &&
            slotItem.components->mapId) {
          mapIdsBefore.insert(*slotItem.components->mapId);
        }
      }
    }
    std::optional<int> createdMapId;
    params.creativeGiveItem = [&](const ItemStack &filled) {
      if (filled.is(Items::FILLED_MAP) && filled.components &&
          filled.components->mapId) {
        createdMapId = filled.components->mapId;
      }
      bool present = filled.is(Items::FILLED_MAP)
                         ? inventory_[40].isSameItemSameComponents(filled)
                         : inventory_[40].isSameItem(filled);
      for (int i = 0; i <= 35 && !present; ++i) {
        present = filled.is(Items::FILLED_MAP)
                      ? inventory_[i].isSameItemSameComponents(filled)
                      : inventory_[i].isSameItem(filled);
      }
      if (!present) {
        for (int i = 0; i <= 35; ++i) {
          if (inventory_[i].empty()) {
            setSlot(i, filled);
            break;
          }
        }
      }
    };
    params.findOrConsumeProjectile = [&](bool consume) {
      return findOrConsumeArrow(consume);
    };
    params.swapEquipment = [&](EquipSlotKind kind, const ItemStack &newItem)
        -> std::optional<ItemStack> {
      int invSlot = -1;
      switch (kind) {
      case EquipSlotKind::Feet:
        invSlot = 36;
        break;
      case EquipSlotKind::Legs:
        invSlot = 37;
        break;
      case EquipSlotKind::Chest:
        invSlot = 38;
        break;
      case EquipSlotKind::Head:
        invSlot = 39;
        break;
      default:
        return std::nullopt;
      }
      ItemStack old = inventory_[invSlot];
      setSlot(invSlot, newItem);
      return old;
    };
    ItemStack updated = held;
    const ItemUseResult res = useItemInAir(*world_, updated, params);
    if (res.consumesAction()) {
      if (updated != held)
        setSlot(handSlot, std::move(updated));
      if (heldDef &&
          (heldDef->behavior() == ItemBehaviorKind::WritableBook ||
           heldDef->behavior() == ItemBehaviorKind::WrittenBook)) {
        Writer ob;
        ob.varInt(hand);
        send("open_book", std::move(ob));
      }
      if (heldDef == &Items::MAP) {
        if (inventory_[handSlot].is(Items::FILLED_MAP) &&
            inventory_[handSlot].components &&
            inventory_[handSlot].components->mapId) {
          createdMapId = inventory_[handSlot].components->mapId;
        } else if (!createdMapId) {
          for (int i = 0; i <= 40; ++i) {
            const ItemStack &s = inventory_[i];
            if (s.is(Items::FILLED_MAP) && s.components && s.components->mapId &&
                !mapIdsBefore.contains(*s.components->mapId)) {
              createdMapId = s.components->mapId;
              break;
            }
          }
        }
        if (createdMapId) {
          if (const MapItemSavedData *mapData =
                  world_->getMapData(*createdMapId)) {
            sendMapItemData(*createdMapId, *mapData);
          }
        }
      }
      if (res.outcome == InteractionOutcome::Consume && heldDef) {
        const ItemBehaviorKind bk = heldDef->behavior();
        int durationTicks = 0;
        bool shouldActivate = false;
        if (bk == ItemBehaviorKind::Bow || bk == ItemBehaviorKind::Trident ||
            (bk == ItemBehaviorKind::Crossbow &&
             (!held.components ||
              held.components->chargedProjectiles.empty()))) {
          shouldActivate = true;
        } else if (bk == ItemBehaviorKind::Shield) {
          shouldActivate = true;
          durationTicks = 72000;
        } else if (bk == ItemBehaviorKind::Spyglass) {
          shouldActivate = true;
          durationTicks = 1200;
        } else if (bk == ItemBehaviorKind::Instrument) {
          shouldActivate = true;
          durationTicks = 140;
        }
        if (shouldActivate) {
          activeUse_ = ActiveItemUse{handSlot, world_->gameTime(),
                                     std::string(held.id()), durationTicks,
                                     false};
          setLivingUseFlags(true, hand == 1);
        }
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

bool Session::trySleepInBed(Pos bedPos) {
  if (!playerEntity_ || !world_ || !playerEntity_->isAlive() ||
      playerEntity_->isSpectator() || playerEntity_->isSleeping()) {
    return false;
  }
  BlockState state = world_->getBlock(bedPos);
  if (!state.block().isBed())
    return false;
  Direction facing = directionFromString(state.getView("facing", "north"));
  if (state.getView("part", "foot") != "head") {
    bedPos = bedPos.relative(facing);
    state = world_->getBlock(bedPos);
    if (!state.block().isBed() || state.getView("part", "foot") != "head")
      return false;
    facing = directionFromString(state.getView("facing", "north"));
  }

  if (!world_->dimension().bedWorks) {
    world_->removeBlock(bedPos);
    sendBlockUpdate(bedPos);
    const Pos footPos = bedPos.relative(opposite(facing));
    if (world_->getBlock(footPos).block().isBed()) {
      world_->removeBlock(footPos);
      sendBlockUpdate(footPos);
    }
    DamageSource dmg = DamageSource::fromKind(DamageKind::Explosion);
    dmg.isExplosion = true;
    world_->explode(nullptr,
                    {static_cast<double>(bedPos.x) + 0.5,
                     static_cast<double>(bedPos.y) + 0.5,
                     static_cast<double>(bedPos.z) + 0.5},
                    5.0f, true, &dmg, ExplosionInteraction::Block);
    return true;
  }

  if (propertyValue(state, PropertyKind::Occupied, 0) != 0) {
    bool kickedVillager = false;
    for (const auto &e : world_->entities) {
      if (e && e->typeName() == "minecraft:villager") {
        if (auto *living = dynamic_cast<LivingEntity *>(e.get());
            living && living->isSleeping() && living->sleepingPos() == bedPos) {
          living->stopSleeping(*world_);
          kickedVillager = true;
          break;
        }
      }
    }
    if (!kickedVillager) {
      sendOverlayTranslation("block.minecraft.bed.occupied");
      return false;
    }
  }

  const bool spawnChanged =
      !playerEntity_->respawnPos || *playerEntity_->respawnPos != bedPos ||
      playerEntity_->respawnDimensionId != currentDimensionId_;
  playerEntity_->respawnPos = bedPos;
  playerEntity_->respawnDimensionId = currentDimensionId_;
  playerEntity_->respawnYaw = yaw_;
  if (spawnChanged) {
    Writer chat;
    nbtTranslate(chat, "block.minecraft.set_spawn", {});
    chat.bool_(false);
    send("system_chat", std::move(chat));
  }

  const std::int64_t rawTime =
      worldClocks_ ? worldClocks_->state(BuiltinWorldClock::Overworld).totalTicks
                   : world_->dayTime();
  const std::int64_t tod = ((rawTime % 24000) + 24000) % 24000;
  const bool canSleepTime =
      world_->isThundering() ||
      (world_->isRaining() ? (tod >= 12010 && tod <= 23991)
                           : (tod >= 12542 && tod <= 23459));
  if (!canSleepTime) {
    sendOverlayTranslation("block.minecraft.bed.no_sleep");
    return false;
  }

  if (!playerEntity_->creative) {
    const Vec3 bedCenter{static_cast<double>(bedPos.x) + 0.5,
                         static_cast<double>(bedPos.y),
                         static_cast<double>(bedPos.z) + 0.5};
    const Aabb monsterBox{bedCenter.x - 8.0, bedCenter.y - 5.0,
                          bedCenter.z - 8.0, bedCenter.x + 8.0,
                          bedCenter.y + 5.0, bedCenter.z + 8.0};
    for (Entity *e : world_->entitiesIn(monsterBox)) {
      if (e && e->isAlive() && dynamic_cast<const Monster *>(e)) {
        sendOverlayTranslation("block.minecraft.bed.not_safe");
        return false;
      }
    }
  }

  if (!playerEntity_->sleepInBedAt(*world_, bedPos))
    return false;
  position_ = playerEntity_->position;
  wasSleeping_ = true;
  sendBlockUpdate(bedPos);
  return true;
}

} // namespace tuff::net
